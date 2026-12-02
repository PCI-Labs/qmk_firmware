// SPDX-License-Identifier: GPL-2.0-or-later
#include "quantum.h"

#include "eeprom_driver.h"
#include "hal.h"

enum {
    FLASH_PAGE_SIZE_BYTES = 2048U,
    LEGACY_RGB_OFFSET = 0x1F400U,
    LEGACY_RGB_SIZE = 1024U,
    LEGACY_EEPROM_OFFSET = 0x1F800U,
    MIGRATION_OFFSET = 0x3E800U,
    GD32_RGB_OFFSET = 0x3F000U,
    GD32_EEPROM_OFFSET = 0x3F800U,
    MIGRATION_PENDING = 0xA9C3U,
    MIGRATION_COMPLETE = 0x6235U,
};

_Static_assert(WEAR_LEVELING_BACKING_SIZE == FLASH_PAGE_SIZE_BYTES, "The EEPROM journal must fit one page");
_Static_assert(STM32_FLASH_SECTOR_SIZE == FLASH_PAGE_SIZE_BYTES, "Incorrect erase geometry");
_Static_assert(STM32_FLASH_SECTORS_PER_BANK * FLASH_PAGE_SIZE_BYTES == WEAR_LEVELING_EFL_FLASH_SIZE,
               "Migration is defined for the 256 KiB board");

static bool is_erased(const uint8_t *region, size_t size) {
    for (size_t byte = 0; byte < size; ++byte) {
        if (region[byte] != UINT8_MAX) return false;
    }
    return true;
}

static bool copy_page(BaseFlash *flash, flash_offset_t destination, flash_offset_t source, size_t size) {
    const uint8_t *original = flashGetOffsetAddress(flash, source);
    const uint8_t *copy = flashGetOffsetAddress(flash, destination);
    if (memcmp(copy, original, size) == 0 && is_erased(copy + size, FLASH_PAGE_SIZE_BYTES - size)) return true;

    if (!is_erased(copy, FLASH_PAGE_SIZE_BYTES)) {
        const flash_error_t status = flashStartEraseSector(flash, destination / FLASH_PAGE_SIZE_BYTES);
        if (status != FLASH_NO_ERROR && status != FLASH_BUSY_ERASING) return false;
        if (flashWaitErase(flash) != FLASH_NO_ERROR) return false;
    }

    return flashProgram(flash, destination, size, original) == FLASH_NO_ERROR &&
           memcmp(copy, original, size) == 0;
}

bool gd32_skip_settings_migration(void) {
    BaseFlash *flash = (BaseFlash *)&EFLD1;
    const uint32_t offset = MIGRATION_OFFSET + sizeof(uint16_t);
    const volatile uint16_t *complete = flashGetOffsetAddress(flash, offset);
    if (*complete != UINT16_MAX) return true;

    if (eflStart(&EFLD1, NULL) != HAL_RET_SUCCESS) return false;
    const uint16_t mark = MIGRATION_COMPLETE;
    const bool saved = flashProgram(flash, offset, sizeof(mark), (const uint8_t *)&mark) == FLASH_NO_ERROR &&
                       *complete == mark;
    eflStop(&EFLD1);
    return saved;
}

static bool migrate_settings(void) {
    BaseFlash *flash = (BaseFlash *)&EFLD1;
    const volatile uint16_t *state = (const volatile uint16_t *)flashGetOffsetAddress(flash, MIGRATION_OFFSET);
    const uint8_t *old_eeprom = flashGetOffsetAddress(flash, LEGACY_EEPROM_OFFSET);
    const uint8_t *old_rgb = flashGetOffsetAddress(flash, LEGACY_RGB_OFFSET);
    if (state[1] != UINT16_MAX) return false;

    const bool pending = state[0] != UINT16_MAX;
    if (!pending) {
        // Only an unused native store may be populated from the previous firmware.
        if (!is_erased(flashGetOffsetAddress(flash, GD32_EEPROM_OFFSET), FLASH_PAGE_SIZE_BYTES) ||
            !is_erased(flashGetOffsetAddress(flash, GD32_RGB_OFFSET), FLASH_PAGE_SIZE_BYTES) ||
            (is_erased(old_eeprom, WEAR_LEVELING_BACKING_SIZE) && is_erased(old_rgb, LEGACY_RGB_SIZE))) return false;
    }

    if (eflStart(&EFLD1, NULL) != HAL_RET_SUCCESS) return false;

    // Copy the existing QMK journal and RGB records byte-for-byte so the existing
    // loaders can replay the journal and validate their normal checksums.
    const uint16_t start = MIGRATION_PENDING;
    const uint16_t complete = MIGRATION_COMPLETE;
    const bool copied = (pending || flashProgram(flash, MIGRATION_OFFSET, sizeof(start), (const uint8_t *)&start) == FLASH_NO_ERROR) &&
                        copy_page(flash, GD32_EEPROM_OFFSET, LEGACY_EEPROM_OFFSET, WEAR_LEVELING_BACKING_SIZE) &&
                        copy_page(flash, GD32_RGB_OFFSET, LEGACY_RGB_OFFSET, LEGACY_RGB_SIZE);
    if (copied) {
        // Once both destinations are verified, any programmed bit marks completion.
        flashProgram(flash, MIGRATION_OFFSET + sizeof(start), sizeof(complete), (const uint8_t *)&complete);
    }
    eflStop(&EFLD1);
    return copied;
}

void keyboard_pre_init_kb(void) {
    if (migrate_settings()) eeprom_driver_init();
    keyboard_pre_init_user();
}
