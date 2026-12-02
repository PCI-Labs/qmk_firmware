// SPDX-License-Identifier: GPL-2.0-or-later
#include "gd32_calibration.h"

#include <stddef.h>
#include <string.h>

#include "hal.h"

enum {
    REST_PAGE_SIZE = 2048,
    REST_PAGE_FIRST = 0x3D800,
    REST_PAGE_SECOND = 0x3E000,
    REST_MAGIC = 0x475A4552,
    REST_VERSION = 1,
    SWITCH_EXTENSION_MAGIC = 0x53574331,
    REST_COMMITTED = 0x51A9,
};

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t generation;
} rest_header_t;

typedef struct {
    rest_header_t header;
    gd32_rest_table_t references;
    uint32_t checksum;
    uint16_t commit;
} rest_record_t;

typedef struct {
    uint32_t magic;
    gd32_switch_table_t settings;
    uint32_t checksum;
} switch_extension_t;

_Static_assert(sizeof(gd32_switch_setup_t) == 4, "Unexpected switch settings size");
_Static_assert(sizeof(rest_record_t) + sizeof(switch_extension_t) <= REST_PAGE_SIZE, "Switch settings exceed one page");
_Static_assert(REST_PAGE_SIZE == STM32_FLASH_SECTOR_SIZE, "Incorrect erase geometry");
_Static_assert(REST_PAGE_SECOND + REST_PAGE_SIZE == 0x3E800, "Keep migration and settings pages free");
_Static_assert(sizeof(gd32_rest_reference_t) == 10, "Calibration data format changed");
_Static_assert(sizeof(rest_record_t) <= REST_PAGE_SIZE, "Calibration record exceeds one page");
_Static_assert(offsetof(rest_record_t, checksum) == sizeof(rest_header_t) + sizeof(gd32_rest_table_t),
               "Calibration checksum requires contiguous payload");
_Static_assert(offsetof(rest_record_t, commit) % sizeof(uint16_t) == 0, "Commit must be halfword aligned");

static uint32_t active_page;
static uint32_t generation;

static uint32_t update_checksum(uint32_t crc, const void *data, size_t size) {
    const uint8_t *bytes = data;
    for (size_t i = 0; i < size; ++i) {
        crc ^= bytes[i];
        for (uint8_t bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1) ^ ((crc & 1U) ? 0xEDB88320U : 0);
        }
    }
    return crc;
}

static bool valid_record(const rest_record_t *record) {
    if (record->commit != REST_COMMITTED || record->header.magic != REST_MAGIC ||
        record->header.version != REST_VERSION || ~update_checksum(UINT32_MAX, record, offsetof(rest_record_t, checksum)) != record->checksum) return false;

    for (uint8_t row = 0; row < MATRIX_ROWS; ++row) {
        for (uint8_t col = 0; col < MATRIX_COLS; ++col) {
            if (!gd32_rest_reference_valid(&record->references[row][col])) return false;
        }
    }
    return true;
}

static bool valid_switch_extension(const rest_record_t *record, const switch_extension_t *extension) {
    if (extension->magic != SWITCH_EXTENSION_MAGIC) return false;
    uint32_t crc = update_checksum(UINT32_MAX, &record->header, sizeof(record->header));
    crc = ~update_checksum(crc, extension, offsetof(switch_extension_t, checksum));
    if (crc != extension->checksum) return false;
    for (uint8_t row = 0; row < MATRIX_ROWS; ++row) {
        for (uint8_t col = 0; col < MATRIX_COLS; ++col) {
            const gd32_switch_setup_t setup = extension->settings[row][col];
            const gd32_rest_reference_t rest = record->references[row][col];
            if (setup.travel > 2 || setup.polarity > 2 || setup.span > GD32_SWITCH_MAX_SPAN ||
                (setup.span && (!rest.rest[0].adc || setup.span < GD32_SWITCH_MIN_SPAN)) ||
                (setup.polarity && (!rest.rest[0].adc || setup.polarity != rest.type + 1))) return false;
        }
    }
    return true;
}

void gd32_rest_load(gd32_rest_table_t references, gd32_switch_table_t settings) {
    BaseFlash *flash = (BaseFlash *)&EFLD1;
    const rest_record_t *first = flashGetOffsetAddress(flash, REST_PAGE_FIRST);
    const rest_record_t *second = flashGetOffsetAddress(flash, REST_PAGE_SECOND);
    const bool first_valid = valid_record(first);
    const bool second_valid = valid_record(second);
    if (!first_valid && !second_valid) return;

    const bool use_second = second_valid && (!first_valid || (int32_t)(second->header.generation - first->header.generation) > 0);
    const rest_record_t *latest = use_second ? second : first;
    active_page = use_second ? REST_PAGE_SECOND : REST_PAGE_FIRST;
    generation = latest->header.generation;
    memcpy(references, latest->references, sizeof(latest->references));
    const switch_extension_t *extension = (const void *)((const uint8_t *)latest + sizeof(*latest));
    if (valid_switch_extension(latest, extension)) memcpy(settings, extension->settings, sizeof(extension->settings));
}

bool gd32_rest_save(const gd32_rest_table_t references, const gd32_switch_table_t settings) {
    BaseFlash *flash = (BaseFlash *)&EFLD1;
    const uint32_t page = active_page == REST_PAGE_FIRST ? REST_PAGE_SECOND : REST_PAGE_FIRST;
    const rest_record_t *written = flashGetOffsetAddress(flash, page);
    const rest_header_t header = {REST_MAGIC, REST_VERSION, generation + 1};
    uint32_t crc = update_checksum(UINT32_MAX, &header, sizeof(header));
    crc = ~update_checksum(crc, references, sizeof(gd32_rest_table_t));
    const uint16_t commit = REST_COMMITTED;
    const uint32_t extension_magic = SWITCH_EXTENSION_MAGIC;
    uint32_t extension_crc = update_checksum(UINT32_MAX, &header, sizeof(header));
    extension_crc = update_checksum(extension_crc, &extension_magic, sizeof(extension_magic));
    extension_crc = ~update_checksum(extension_crc, settings, sizeof(gd32_switch_table_t));
    const uint32_t extension_offset = page + sizeof(*written);
    const switch_extension_t *extension = flashGetOffsetAddress(flash, extension_offset);

    if (eflStart(&EFLD1, NULL) != HAL_RET_SUCCESS) return false;

    const flash_error_t status = flashStartEraseSector(flash, page / REST_PAGE_SIZE);
    // Commit last so an interrupted write leaves the previous page usable.
    const bool success = (status == FLASH_NO_ERROR || status == FLASH_BUSY_ERASING) &&
                         flashWaitErase(flash) == FLASH_NO_ERROR &&
                         flashProgram(flash, page, sizeof(header), (const uint8_t *)&header) == FLASH_NO_ERROR &&
                         flashProgram(flash, page + offsetof(rest_record_t, references), sizeof(gd32_rest_table_t),
                                      (const uint8_t *)references) == FLASH_NO_ERROR &&
                         flashProgram(flash, page + offsetof(rest_record_t, checksum), sizeof(crc),
                                      (const uint8_t *)&crc) == FLASH_NO_ERROR &&
                         ~update_checksum(UINT32_MAX, written, offsetof(rest_record_t, checksum)) == crc &&
                         written->checksum == crc &&
                         flashProgram(flash, extension_offset, sizeof(extension_magic), (const uint8_t *)&extension_magic) == FLASH_NO_ERROR &&
                         flashProgram(flash, extension_offset + offsetof(switch_extension_t, settings), sizeof(gd32_switch_table_t), (const uint8_t *)settings) == FLASH_NO_ERROR &&
                         flashProgram(flash, extension_offset + offsetof(switch_extension_t, checksum), sizeof(extension_crc), (const uint8_t *)&extension_crc) == FLASH_NO_ERROR &&
                         valid_switch_extension(written, extension) &&
                         flashProgram(flash, page + offsetof(rest_record_t, commit), sizeof(commit),
                                      (const uint8_t *)&commit) == FLASH_NO_ERROR &&
                         written->commit == REST_COMMITTED;
    eflStop(&EFLD1);
    if (success) {
        active_page = page;
        generation = header.generation;
    }
    return success;
}
