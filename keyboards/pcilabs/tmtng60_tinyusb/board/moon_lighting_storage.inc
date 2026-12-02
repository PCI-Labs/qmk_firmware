// SPDX-License-Identifier: GPL-2.0-or-later
#include <hal.h>
#include <hal_flash.h>

enum {
    MOON_FLASH_MAGIC = 0xA5,
    MOON_FLASH_LEGACY = 1,
    MOON_FLASH_POSITIONAL_RGB = 2,
    MOON_FLASH_PRE_LAYER_SPEED = 3,
    MOON_FLASH_VERSION = 4,
    MOON_FLASH_LEGACY_RECORD_SIZE = 200,
    MOON_FLASH_HEADER_SIZE = 4,
    MOON_FLASH_PRE_LAYER_SPEED_RECORD_SIZE = 280,
    MOON_FLASH_RECORD_SIZE = 304
};

_Static_assert(sizeof(moon_lighting_config_t) + MOON_FLASH_HEADER_SIZE <= MOON_FLASH_RECORD_SIZE, "Lighting settings do not fit the record");

static moon_lighting_config_t lighting_config;

static bool pcilabs_lighting_storage_sector(flash_sector_t *sector, uint32_t *offset, uint32_t *size) {
    BaseFlash *flash = (BaseFlash *)&EFLD1;
    const flash_descriptor_t *descriptor = flashGetDescriptor(flash);
    uint32_t backing_bytes = 0;
    for (flash_sector_t index = descriptor->sectors_count; index > 0; --index) {
        const flash_sector_t current = index - 1;
        if (flashGetSectorOffset(flash, current) >= descriptor->size) continue;
        backing_bytes += flashGetSectorSize(flash, current);
        if (backing_bytes >= WEAR_LEVELING_BACKING_SIZE) {
            if (!current) return false;
            *sector = current - 1;
            *offset = flashGetSectorOffset(flash, *sector);
            *size = flashGetSectorSize(flash, *sector);
            return *offset >= 0x20000U && *size >= MOON_FLASH_RECORD_SIZE;
        }
    }
    return false;
}

static uint8_t pcilabs_lighting_crc8(const uint8_t *data, size_t length) {
    uint8_t checksum = 0;
    for (size_t i = 0; i < length; ++i) {
        checksum ^= data[i];
        for (uint8_t bit = 0; bit < 8; ++bit) {
            checksum = (checksum & 0x80) ? (checksum << 1) ^ 0x07 : checksum << 1;
        }
    }
    return checksum;
}

static uint16_t pcilabs_lighting_crc16(const uint8_t *data, size_t length) {
    uint16_t checksum = 0xFFFF;
    for (size_t i = 0; i < length; ++i) {
        checksum ^= (uint16_t)data[i] << 8;
        for (uint8_t bit = 0; bit < 8; ++bit) {
            checksum = (checksum & 0x8000) ? (checksum << 1) ^ 0x1021 : checksum << 1;
        }
    }
    return checksum;
}

bool pcilabs_set_key_rgb_color(uint8_t key, uint8_t red, uint8_t green, uint8_t blue) {
    if (key >= MOON_PALETTE_COUNT) return false;
    const moon_key_color_t color = {.rgb = {.r = red, .g = green, .b = blue}, .present = red || green || blue};
    if (!memcmp(&lighting_config.palette[key], &color, sizeof(color))) return false;
    lighting_config.palette[key] = color;
    return true;
}

void pcilabs_save_key_rgb_colors(void) {
    GD32_PROFILE_START(save_start);
    flash_sector_t sector;
    uint32_t offset, size;
    if (!pcilabs_lighting_storage_sector(&sector, &offset, &size)) return;

    BaseFlash *flash = (BaseFlash *)&EFLD1;
    const uint8_t *storage = (const uint8_t *)flashGetOffsetAddress(flash, offset);
    // Append after any existing records, including records from the old palette format.
    uint32_t end = size;
    while (end && storage[end - 1] == UINT8_MAX) --end;
    uint32_t slot = (end + MOON_FLASH_RECORD_SIZE - 1) / MOON_FLASH_RECORD_SIZE * MOON_FLASH_RECORD_SIZE;
    if (eflStart(&EFLD1, NULL) != HAL_RET_SUCCESS) return;
    if (slot + MOON_FLASH_RECORD_SIZE > size) {
        const flash_error_t status = flashStartEraseSector(flash, sector);
        if ((status != FLASH_NO_ERROR && status != FLASH_BUSY_ERASING) || flashWaitErase(flash) != FLASH_NO_ERROR) {
            eflStop(&EFLD1);
            GD32_PROFILE_END(GD32_PROFILE_RGB_FLASH, save_start);
            return;
        }
        slot = 0;
    }

    uint8_t record[MOON_FLASH_RECORD_SIZE];
    memset(record, UINT8_MAX, sizeof(record));
    const uint16_t checksum = pcilabs_lighting_crc16((const uint8_t *)&lighting_config, sizeof(lighting_config));
    record[0] = MOON_FLASH_MAGIC;
    record[1] = MOON_FLASH_VERSION;
    record[2] = checksum;
    record[3] = checksum >> 8;
    memcpy(&record[MOON_FLASH_HEADER_SIZE], &lighting_config, sizeof(lighting_config));
    // A record only becomes visible to the loader after the payload and CRC are written.
    if (flashProgram(flash, offset + slot + 2, sizeof(record) - 2, &record[2]) == FLASH_NO_ERROR) {
        flashProgram(flash, offset + slot, 2, record);
    }
    eflStop(&EFLD1);
    GD32_PROFILE_END(GD32_PROFILE_RGB_FLASH, save_start);
}

void pcilabs_load_key_rgb_colors(void) {
    flash_sector_t sector;
    uint32_t offset, size;
    memset(&lighting_config, 0, sizeof(lighting_config));
    if (!pcilabs_lighting_storage_sector(&sector, &offset, &size)) return;

    const uint8_t *storage = (const uint8_t *)flashGetOffsetAddress((BaseFlash *)&EFLD1, offset);
    bool found = false;
    for (uint32_t slot = 0; slot + MOON_FLASH_RECORD_SIZE <= size; slot += MOON_FLASH_RECORD_SIZE) {
        const uint8_t *record = &storage[slot];
        if (record[0] != MOON_FLASH_MAGIC || record[1] != MOON_FLASH_VERSION) continue;
        const uint8_t *payload = &record[MOON_FLASH_HEADER_SIZE];
        const uint16_t checksum = record[2] | (uint16_t)record[3] << 8;
        if (checksum != pcilabs_lighting_crc16(payload, sizeof(lighting_config))) continue;
        memcpy(&lighting_config, payload, sizeof(lighting_config));
        found = true;
    }
    if (found || MATRIX_ROWS == 1) return;

    uint8_t version = 0;
    const size_t prefix = offsetof(moon_lighting_config_t, layers);
    for (uint32_t slot = 0; slot + MOON_FLASH_PRE_LAYER_SPEED_RECORD_SIZE <= size; slot += MOON_FLASH_PRE_LAYER_SPEED_RECORD_SIZE) {
        const uint8_t *record = &storage[slot];
        if (record[0] != MOON_FLASH_MAGIC ||
            (record[1] != MOON_FLASH_POSITIONAL_RGB && record[1] != MOON_FLASH_PRE_LAYER_SPEED)) continue;
        const uint8_t *payload = &record[MOON_FLASH_HEADER_SIZE];
        const uint16_t checksum = record[2] | (uint16_t)record[3] << 8;
        if (checksum != pcilabs_lighting_crc16(payload, prefix + 2 * MOON_LIGHTING_LAYER_LIMIT)) continue;
        memcpy(&lighting_config, payload, prefix);
        for (uint8_t i = 0; i < MOON_LIGHTING_LAYER_LIMIT; ++i) {
            lighting_config.layers[i] = (moon_lighting_layer_t){
                .effect = payload[prefix + 2 * i], .strength = payload[prefix + 2 * i + 1],
                .speed = rgb_matrix_get_speed()
            };
        }
        version = record[1];
    }
    if (version == MOON_FLASH_POSITIONAL_RGB) {
        lighting_config.color = pcilabs_rgb_from_bytes((const uint8_t *)&lighting_config.color);
        for (uint8_t key = 0; key < MOON_PALETTE_COUNT; ++key) {
            RGB *color = &lighting_config.palette[key].rgb;
            *color = pcilabs_rgb_from_bytes((const uint8_t *)color);
        }
    }
    if (version) return;

    for (uint32_t slot = 0; slot + MOON_FLASH_LEGACY_RECORD_SIZE <= size; slot += MOON_FLASH_LEGACY_RECORD_SIZE) {
        const uint8_t *record = &storage[slot];
        const uint8_t *palette = &record[3];
        if (record[0] != MOON_FLASH_MAGIC || record[1] != MOON_FLASH_LEGACY ||
            record[2] != pcilabs_lighting_crc8(palette, MOON_PALETTE_COUNT * 3)) continue;
        for (uint8_t key = 0; key < MOON_PALETTE_COUNT; ++key) {
            pcilabs_set_key_rgb_color(key, palette[3 * key], palette[3 * key + 1], palette[3 * key + 2]);
        }
    }
}

void pcilabs_reset_key_rgb_colors(void) {
    memset(&lighting_config, 0, sizeof(lighting_config));
    pcilabs_save_key_rgb_colors();
}
