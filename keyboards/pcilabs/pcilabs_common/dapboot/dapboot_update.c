// SPDX-License-Identifier: GPL-2.0-or-later
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "bootloader.h"
#include "hal.h"
#include "raw_hid.h"
#include "wait.h"

#include "dapboot_update_image.h"

#ifdef PCILABS_SAIKOU_IDENTITY
#include "saikou_identity.h"
#endif

enum {
    BOOT_BASE = 0x08000000U,
    BOOT_SLOT_SIZE = 8 * 1024,
    BOOT_VECTOR_SIZE = 0x150U,
    PAGE_SIZE = 2048U,
    PAGE_COUNT = BOOT_SLOT_SIZE / PAGE_SIZE,
    SRAM_BASE_ADDRESS = 0x20000000U,
    SRAM_END_ADDRESS = 0x2000C000U,
    // GD32F30x electronic signature and FMC option status.
    MEMORY_DENSITY_ADDRESS = 0x1FFFF7E0U,
    MEMORY_DENSITY = (48U << 16) | 256U,
    FMC_OPTION_ERRORS = 3U,  // OBERR and SPC.
    FMC_FIRST_8K_UNPROTECTED = 3U,  // One active-low WP bit per 4 KiB.
    FMC_STATUS_FLAGS = FLASH_SR_EOP | FLASH_SR_PGERR | FLASH_SR_WRPRTERR,
    FMC_ERRORS = FLASH_SR_PGERR | FLASH_SR_WRPRTERR,
    REPORT_SIZE = 32,
    UPDATE_REPORT_ID = 0x10,
    UPDATE_VERSION = 1,
    UPDATE_STATUS = 1,
    UPDATE_INSTALL = 2,
    RESET_DELAY_MS = 300,
};

typedef enum {
    READY = 0,
    ALREADY_INSTALLED,
    BAD_IMAGE,
    WRONG_DEVICE,
    FLASH_PROTECTED,
    WRITE_FAILED,
    INSTALLED,
    IMAGE_CHANGED,
    UID_MISMATCH,
} update_status_t;

_Static_assert(PAGE_COUNT == 4, "Incorrect GD32 boot slot geometry");
_Static_assert(BOOT_BASE + BOOT_SLOT_SIZE == 0x08002000U, "Boot slot must end at the QMK vectors");
_Static_assert(sizeof(dapboot_image) == BOOT_SLOT_SIZE, "Expected an image padded to the complete boot slot");
_Static_assert(DAPBOOT_IMAGE_SIZE > BOOT_VECTOR_SIZE && DAPBOOT_IMAGE_SIZE <= BOOT_SLOT_SIZE, "Invalid image size");

static const uint8_t protocol_magic[] = {'T', 'B', 'L', '1'};
static uint16_t page_buffer[PAGE_SIZE / sizeof(uint16_t)];

bool gd32_dapboot_update_receive(const uint8_t *data, uint8_t length);

static uint32_t read_le32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void write_le32(uint8_t *p, uint32_t value) {
    for (unsigned i = 0; i < 4; ++i) {
        p[i] = (uint8_t)(value >> (8 * i));
    }
}

static uint32_t crc32(const uint8_t *data, size_t length) {
    uint32_t crc = UINT32_MAX;
    for (size_t i = 0; i < length; ++i) {
        crc ^= data[i];
        for (unsigned bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1) ^ ((crc & 1U) ? 0xEDB88320U : 0);
        }
    }
    return ~crc;
}

static update_status_t preflight(void) {
    if (*(const volatile uint32_t *)MEMORY_DENSITY_ADDRESS != MEMORY_DENSITY) {
        return WRONG_DEVICE;
    }

    const uint32_t stack = read_le32(dapboot_image);
    const uint32_t reset = read_le32(dapboot_image + 4);
    const uint32_t entry = reset & ~1U;
    if (stack <= SRAM_BASE_ADDRESS || stack > SRAM_END_ADDRESS || stack % 8 != 0 ||
        !(reset & 1U) || entry < BOOT_BASE + BOOT_VECTOR_SIZE || entry >= BOOT_BASE + DAPBOOT_IMAGE_SIZE ||
        crc32(dapboot_image, BOOT_SLOT_SIZE) != DAPBOOT_IMAGE_CRC) {
        return BAD_IMAGE;
    }
    if (memcmp(dapboot_image, (const void *)BOOT_BASE, BOOT_SLOT_SIZE) == 0) {
        return ALREADY_INSTALLED;
    }
    if ((FLASH->OBR & FMC_OPTION_ERRORS) || (FLASH->WRPR & FMC_FIRST_8K_UNPROTECTED) != FMC_FIRST_8K_UNPROTECTED) {
        return FLASH_PROTECTED;
    }
    return READY;
}

// ChibiOS copies .ram0_init to SRAM at startup. All waits, instructions and
// program data stay in SRAM while FMC is busy. Mask IRQs to avoid vector reads.
static __attribute__((always_inline)) inline bool wait_fmc(uint32_t limit) {
    const uint32_t start = DWT->CYCCNT;
    bool timed_out = false;
    while (FLASH->SR & FLASH_SR_BSY) {
        if (DWT->CYCCNT - start >= limit) {
            timed_out = true;
        }
    }
    return !timed_out && !(FLASH->SR & FMC_ERRORS);
}

static __attribute__((section(".ram0_init.dapboot"), noinline, noclone))
bool rewrite_page(uint32_t address, const uint16_t *source, uint32_t limit) {
    if (address < BOOT_BASE || address >= BOOT_BASE + BOOT_SLOT_SIZE || address % PAGE_SIZE != 0) {
        return false;
    }
    volatile uint16_t *destination = (volatile uint16_t *)address;
    const uint32_t primask = __get_PRIMASK();
    __disable_irq();

    bool ok = false;
    if (FLASH->SR & FLASH_SR_BSY) {
        // Never return to Flash while an operation is outstanding.
        (void)wait_fmc(limit);
        goto done;
    }

    FLASH->SR = FMC_STATUS_FLAGS;
    if (FLASH->CR & FLASH_CR_LOCK) {
        FLASH->KEYR = 0x45670123U;
        FLASH->KEYR = 0xCDEF89ABU;
    }
    if (FLASH->CR & FLASH_CR_LOCK) {
        goto done;
    }

    FLASH->CR = FLASH_CR_PER;
    FLASH->AR = address;
    FLASH->CR = FLASH_CR_PER | FLASH_CR_STRT;
    if (!wait_fmc(limit)) {
        goto lock;
    }
    FLASH->SR = FMC_STATUS_FLAGS;
    FLASH->CR = FLASH_CR_PG;

    const unsigned words = PAGE_SIZE / sizeof(*source);
    const unsigned vector_words = address == BOOT_BASE ? 4U : 0U;
    for (unsigned i = 0; i < words; ++i) {
        // Write the initial MSP and reset vector after the rest of page zero.
        unsigned word = i + vector_words;
        if (word >= words) {
            word -= words;
        }
        if (source[word] != UINT16_MAX) {
            destination[word] = source[word];
            if (!wait_fmc(limit)) {
                goto lock;
            }
            FLASH->SR = FMC_STATUS_FLAGS;
        }
        if (destination[word] != source[word]) {
            goto lock;
        }
    }
    ok = true;

lock:
    FLASH->CR = FLASH_CR_LOCK;
    FLASH->SR = FMC_STATUS_FLAGS;
done:
    __DSB();
    __ISB();
    __set_PRIMASK(primask);
    return ok;
}

static update_status_t install(void) {
    // Keep the timeout clock enabled on both the 3v2 and the 60.
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
    const uint32_t limit = SystemCoreClock / 10U;  // 100 ms per FMC operation.
    for (unsigned i = 1; i <= PAGE_COUNT; ++i) {
        const unsigned offset = (i % PAGE_COUNT) * PAGE_SIZE;
        const uint32_t address = BOOT_BASE + offset;
        const uint8_t *expected = dapboot_image + offset;
        if (memcmp(expected, (const void *)address, PAGE_SIZE) == 0) {
            continue;
        }

        memcpy(page_buffer, expected, PAGE_SIZE);
        if (!rewrite_page(address, page_buffer, limit)) {
            return WRITE_FAILED;
        }
    }

    return memcmp(dapboot_image, (const void *)BOOT_BASE, BOOT_SLOT_SIZE) == 0 ? INSTALLED : WRITE_FAILED;
}

bool gd32_dapboot_update_receive(const uint8_t *data, uint8_t length) {
    if (data[0] != UPDATE_REPORT_ID) {
        return false;
    }
    if (length != REPORT_SIZE || data[1] != UPDATE_VERSION ||
        memcmp(data + 4, protocol_magic, sizeof(protocol_magic)) != 0 ||
        (data[2] != UPDATE_STATUS && data[2] != UPDATE_INSTALL)) {
        return true;
    }

    update_status_t status = preflight();
    if (data[2] == UPDATE_INSTALL && status != WRONG_DEVICE) {
#ifdef PCILABS_SAIKOU_IDENTITY
        uint8_t uid[SAIKOU_UID_SIZE];
        if (!saikou_read_uid(uid) || memcmp(data + 20, uid, sizeof(uid)) != 0) {
            status = UID_MISMATCH;
        } else
#endif
        if (read_le32(data + 12) != DAPBOOT_IMAGE_CRC) {
            status = IMAGE_CHANGED;
        } else if (status == READY) {
            status = install();
        }
    }

    uint8_t response[REPORT_SIZE] = {0};
    memcpy(response, data, 8);
    response[8] = status;
    write_le32(response + 12, DAPBOOT_IMAGE_CRC);
    if (status != WRONG_DEVICE) {
        write_le32(response + 16, crc32((const uint8_t *)BOOT_BASE, BOOT_SLOT_SIZE));
#ifdef PCILABS_SAIKOU_IDENTITY
        // Compare these read-only fingerprints before and after installation.
        write_le32(response + 20, crc32((const uint8_t *)0x0801F000U, 0x1000));  // Legacy settings.
        write_le32(response + 24, crc32((const uint8_t *)0x0803D800U, 0x1000));  // Hall calibration.
        write_le32(response + 28, crc32((const uint8_t *)0x0803E800U, 0x1800));  // Native settings.
#endif
    }
    raw_hid_send(response, sizeof(response));
    if (data[2] == UPDATE_INSTALL && (status == INSTALLED || status == ALREADY_INSTALLED)) {
        wait_ms(RESET_DELAY_MS);
        bootloader_jump();
    }
    return true;
}
