// SPDX-License-Identifier: GPL-2.0-or-later
#include "quantum.h"
#include "profiles.h"
#include "analogkeys.h"
#include "scanfunctions.h"
#include "hal.h"
#include "raw_hid.h"
#include <string.h>
#ifdef PCILABS_ADVANCED_KEYS
#    include "advanced_keys.h"
#    include "gd32_calibration.h"
#endif
#ifdef XINPUT_ENABLE
#    include "xinput_moon.h"
#endif

enum {
    PROFILE_START = 0x20000,
    PROFILE_END = 0x25000,
    PRESET_START = PROFILE_END,
    PRESET_END = 0x29000,
    BANK_SIZE = 2048,
    SLOT_COUNT = 4,
    SHORTCUT_COUNT = 5,
    NONE = 255,
    NAME_BYTES = 24,
    PRESET_COUNT = 8,
    PRESET_NAME_BYTES = 24,
    PRESET_LED_COUNT = 65,
    PRESET_ENTRY_BYTES = PRESET_NAME_BYTES + PRESET_LED_COUNT * 3,
    PRESET_CHUNK_BYTES = 21,
    COMMIT = 0x51A9,
    SLOT_FORMAT_V2 = 0x50524F02,
#ifdef PCILABS_ADVANCED_KEYS
    SLOT_FORMAT = 0x50524F03,
#else
    SLOT_FORMAT = SLOT_FORMAT_V2,
#endif
    DEVICE_FORMAT_V1 = 0x50444501,
    DEVICE_FORMAT = 0x50444502,
    PRESET_FORMAT = 0x504C0101,
};

typedef struct {
    key_config_t keys[MATRIX_ROWS][MATRIX_COLS];
    uint16_t keymap[DYNAMIC_KEYMAP_LAYER_COUNT][MATRIX_ROWS][MATRIX_COLS];
    rgb_config_t rgb;
    uint8_t xinput;
#ifdef PCILABS_LAYERED_LIGHTING
    uint8_t lighting[PCILABS_PROFILE_LIGHTING_BYTES];
#endif
} profile_settings_t;

typedef struct {
    profile_settings_t settings;
    uint8_t occupied;
    uint8_t preset;
    uint8_t name[NAME_BYTES];
} profile_slot_v2_t;

#ifdef PCILABS_ADVANCED_KEYS
typedef struct {
    union {
        profile_slot_v2_t legacy;
        struct {
            profile_settings_t settings;
            uint8_t occupied, preset, name[NAME_BYTES];
        };
    };
    advanced_table_t advanced;
} profile_slot_t;
#else
typedef profile_slot_v2_t profile_slot_t;
#endif

typedef struct {
    uint8_t layer, row, col;
} shortcut_t;

typedef struct {
    uint8_t active;
    shortcut_t shortcuts[SHORTCUT_COUNT];
    uint8_t rgb_override_mask;
    rgb_config_t rgb_overrides[SLOT_COUNT];
} profile_device_t;

typedef struct {
    uint8_t active;
    shortcut_t shortcuts[SHORTCUT_COUNT];
} profile_device_v1_t;

typedef struct __attribute__((packed)) {
    uint8_t name[PRESET_NAME_BYTES];
    uint8_t colors[PRESET_LED_COUNT * 3];
} preset_entry_t;

typedef struct __attribute__((packed)) {
    uint8_t count;
    preset_entry_t entries[PRESET_COUNT];
    uint8_t padding;
} preset_catalog_t;

typedef struct {
    uint32_t format, sequence, reserved;
    uint16_t crc, commit;
} record_header_t;

typedef struct {
    uint32_t base, offset, sequence;
} journal_t;

_Static_assert(sizeof(profile_slot_t) + sizeof(record_header_t) <= BANK_SIZE, "Profile exceeds one bank");
_Static_assert(sizeof(profile_slot_t) % 2 == 0 && sizeof(profile_device_t) % 2 == 0, "Flash requires halfwords");
_Static_assert(sizeof(preset_catalog_t) == 2 + PRESET_COUNT * PRESET_ENTRY_BYTES, "Unexpected preset catalog layout");
_Static_assert(sizeof(preset_catalog_t) + sizeof(record_header_t) <= BANK_SIZE, "Preset catalog exceeds one bank");
_Static_assert(sizeof(record_header_t) % _Alignof(profile_slot_t) == 0, "Unaligned flash payload");
_Static_assert(PROFILE_START + (SLOT_COUNT + 1) * 2 * BANK_SIZE == PROFILE_END, "Invalid profile region");
_Static_assert(PRESET_START + SLOT_COUNT * 2 * BANK_SIZE == PRESET_END, "Invalid preset region");

static profile_slot_t active_profile;
static profile_slot_t slot_buffer;
static journal_t slot_journals[SLOT_COUNT];
static journal_t device_journal;
static journal_t preset_journals[SLOT_COUNT];
static profile_device_t selected;
static preset_catalog_t preset_catalog;
static uint8_t preset_upload[PRESET_ENTRY_BYTES];
static uint8_t capacity;
static bool dirty;
static bool preset_storage;
static bool preset_upload_active;
static uint8_t preset_upload_slot, preset_upload_id, preset_upload_next_chunk;
static uint16_t preset_upload_crc;
static uint8_t requested = NONE;
static uint16_t epoch = 1;
static uint16_t revision = 1;
static bool writer_armed;
static uint32_t sector_size;

#ifdef PCILABS_LAYERED_LIGHTING
void pcilabs_profile_lighting_capture(uint8_t *data);
void pcilabs_profile_lighting_restore(const uint8_t *data);
#endif

static const void *address(uint32_t offset) {
    return flashGetOffsetAddress((BaseFlash *)&EFLD1, offset);
}

static uint16_t crc16(uint16_t crc, const void *data, size_t size) {
    const uint8_t *bytes = data;
    while (size--) {
        crc ^= (uint16_t)*bytes++ << 8;
        for (uint8_t bit = 0; bit < 8; ++bit) crc = (crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0);
    }
    return crc;
}

static uint16_t record_crc(const record_header_t *header, const void *payload, size_t size) {
    return crc16(crc16(UINT16_MAX, header, offsetof(record_header_t, crc)), payload, size);
}

static const void *read_record(uint32_t offset, uint32_t format, size_t size) {
    const record_header_t *header = address(offset);
    if (header->format != format || header->commit != COMMIT || header->crc != record_crc(header, header + 1, size)) return NULL;
    return header + 1;
}

static void load_journal(journal_t *journal, uint32_t base, uint32_t format, void *payload, size_t size) {
    *journal = (journal_t){.base = base};
    const size_t stride = (sizeof(record_header_t) + size + 7) & ~7;
    for (uint8_t bank = 0; bank < 2; ++bank) {
        for (size_t index = 0; index + stride <= BANK_SIZE; index += stride) {
            const uint32_t offset = base + bank * BANK_SIZE + index;
            const void *record = read_record(offset, format, size);
            if (!record) continue;
            const record_header_t *header = address(offset);
            if (journal->offset && (int32_t)(header->sequence - journal->sequence) <= 0) continue;
            journal->offset = offset;
            journal->sequence = header->sequence;
            if (payload) memcpy(payload, record, size);
        }
    }
}

static bool erase_bank(uint32_t bank) {
    BaseFlash *flash = (BaseFlash *)&EFLD1;
    for (uint32_t offset = bank; offset < bank + BANK_SIZE; offset += sector_size) {
        const flash_error_t status = flashStartEraseSector(flash, offset / sector_size);
        if ((status != FLASH_NO_ERROR && status != FLASH_BUSY_ERASING) || flashWaitErase(flash) != FLASH_NO_ERROR) return false;
    }
    return true;
}

static bool is_erased(const uint8_t *bytes, size_t size) {
    while (size--) if (*bytes++ != UINT8_MAX) return false;
    return true;
}

static bool write_record(uint32_t offset, bool erase, uint32_t format, uint32_t sequence, const void *payload, size_t size) {
    BaseFlash *flash = (BaseFlash *)&EFLD1;
    record_header_t header = {.format = format, .sequence = sequence, .commit = COMMIT};
    header.crc = record_crc(&header, payload, size);
    const record_header_t *written = address(offset);
    if (eflStart(&EFLD1, NULL) != HAL_RET_SUCCESS) return false;
    const bool success = (!erase || erase_bank(offset)) &&
                         flashProgram(flash, offset, offsetof(record_header_t, commit), (const uint8_t *)&header) == FLASH_NO_ERROR &&
                         flashProgram(flash, offset + sizeof(header), size, payload) == FLASH_NO_ERROR &&
                         written->crc == header.crc && written->crc == record_crc(written, written + 1, size) &&
                         flashProgram(flash, offset + offsetof(record_header_t, commit), sizeof(header.commit),
                                      (const uint8_t *)&header.commit) == FLASH_NO_ERROR &&
                         written->commit == COMMIT;
    eflStop(&EFLD1);
    return success;
}

static bool write_journal(journal_t *journal, uint32_t format, const void *payload, size_t size) {
    const size_t stride = (sizeof(record_header_t) + size + 7) & ~7;
    const uint32_t current_bank = journal->offset >= journal->base + BANK_SIZE ? journal->base + BANK_SIZE : journal->base;
    uint32_t offset = journal->offset ? journal->offset + stride : current_bank;
    while (offset + stride <= current_bank + BANK_SIZE && !is_erased(address(offset), stride)) offset += stride;
    const bool rotate = offset + stride > current_bank + BANK_SIZE;
    if (rotate) offset = current_bank == journal->base ? current_bank + BANK_SIZE : journal->base;
    if (!write_record(offset, rotate, format, journal->sequence + 1, payload, size)) return false;
    journal->offset = offset;
    ++journal->sequence;
    return true;
}

static uint8_t available_slots(void) {
    BaseFlash *flash = (BaseFlash *)&EFLD1;
    const flash_descriptor_t *descriptor = flashGetDescriptor(flash);
    uint32_t flash_size = descriptor->size;
#ifdef WEAR_LEVELING_EFL_FLASH_SIZE
    flash_size = MIN(flash_size, WEAR_LEVELING_EFL_FLASH_SIZE);
#elif defined(FLASHSIZE_BASE)
    flash_size = MIN(flash_size, (*(const volatile uint16_t *)FLASHSIZE_BASE) * 1024U);
#endif
    // Existing EEPROM and lighting use the final sectors. GD32 calibration starts at 0x3D800.
    if (flash_size < PROFILE_START + 2 * BANK_SIZE) return 0;
    const uint32_t end = MIN(PROFILE_END, MIN(0x3D800U, flash_size - 0x2000U));
    if (end < PROFILE_START + 8 * BANK_SIZE) return 0;
    sector_size = flashGetSectorSize(flash, 0);
    if (!sector_size || BANK_SIZE % sector_size || PROFILE_START % sector_size) return 0;
    const uint8_t count = (end - PROFILE_START) / (2 * BANK_SIZE) - 1;
    for (uint32_t offset = PROFILE_START; offset < PROFILE_START + (count + 1) * 2 * BANK_SIZE; offset += sector_size) {
        const flash_sector_t sector = offset / sector_size;
        if (sector >= descriptor->sectors_count || flashGetSectorOffset(flash, sector) != offset ||
            flashGetSectorSize(flash, sector) != sector_size) return 0;
    }
    return count;
}

static bool preset_storage_available(uint8_t slots) {
    if (!slots) return false;

    BaseFlash *flash = (BaseFlash *)&EFLD1;
    const flash_descriptor_t *descriptor = flashGetDescriptor(flash);
    uint32_t flash_size = descriptor->size;
#ifdef WEAR_LEVELING_EFL_FLASH_SIZE
    flash_size = MIN(flash_size, WEAR_LEVELING_EFL_FLASH_SIZE);
#elif defined(FLASHSIZE_BASE)
    flash_size = MIN(flash_size, (*(const volatile uint16_t *)FLASHSIZE_BASE) * 1024U);
#endif
    // Keep the existing EEPROM, lighting and GD32 calibration reservations intact.
    const uint32_t end = MIN(0x3D800U, flash_size >= 0x2000U ? flash_size - 0x2000U : 0U);
    if (PRESET_END > end || !sector_size || BANK_SIZE % sector_size || PRESET_START % sector_size) return false;

    for (uint32_t offset = PRESET_START; offset < PRESET_END; offset += sector_size) {
        const flash_sector_t sector = offset / sector_size;
        if (sector >= descriptor->sectors_count || flashGetSectorOffset(flash, sector) != offset ||
            flashGetSectorSize(flash, sector) != sector_size) return false;
    }
    return true;
}

static void load_preset_catalog(uint8_t slot) {
    memset(&preset_catalog, 0, sizeof(preset_catalog));
    if (!preset_storage || slot >= capacity || !preset_journals[slot].offset) return;
    const void *record = read_record(preset_journals[slot].offset, PRESET_FORMAT, sizeof(preset_catalog));
    if (record) memcpy(&preset_catalog, record, sizeof(preset_catalog));
    if (preset_catalog.count > PRESET_COUNT) memset(&preset_catalog, 0, sizeof(preset_catalog));
}

static bool clear_preset_catalog(uint8_t slot) {
    if (!preset_storage || slot >= capacity) return true;
    memset(&preset_catalog, 0, sizeof(preset_catalog));
    const bool success = write_journal(&preset_journals[slot], PRESET_FORMAT, &preset_catalog, sizeof(preset_catalog));
    load_preset_catalog(selected.active);
    return success;
}

bool pcilabs_profiles_enabled(void) {
    return capacity != 0;
}

bool pcilabs_profiles_presets_enabled(void) {
    return preset_storage;
}

bool pcilabs_profiles_accept_settings(void) {
    return !capacity || writer_armed;
}

static void capture(profile_settings_t *settings) {
    for (uint8_t row = 0; row < MATRIX_ROWS; ++row) {
        for (uint8_t col = 0; col < MATRIX_COLS; ++col) {
            memcpy(settings->keys[row][col].config_raw, keys[row][col].config_raw, EECONFIG_KEY_DATA_SIZE);
        }
    }
    settings->rgb = rgb_matrix_config;
#ifdef XINPUT_ENABLE
    settings->xinput = pcilabs_xinput_mode();
#endif
#ifdef PCILABS_LAYERED_LIGHTING
    pcilabs_profile_lighting_capture(settings->lighting);
#endif
}

static void restore(const profile_settings_t *settings) {
    for (uint8_t row = 0; row < MATRIX_ROWS; ++row) {
        for (uint8_t col = 0; col < MATRIX_COLS; ++col) {
            pcilabs_restore_key_config(&keys[row][col], settings->keys[row][col]);
        }
    }
#ifndef PCILABS_GD32_LUT_CALIBRATION
    lut_init();
#endif
#ifdef XINPUT_ENABLE
    pcilabs_xinput_load_mode(settings->xinput);
#endif
#ifdef PCILABS_LAYERED_LIGHTING
    pcilabs_profile_lighting_restore(settings->lighting);
#endif
    rgb_matrix_config = settings->rgb;
    if (capacity && selected.active < capacity && (selected.rgb_override_mask & (1U << selected.active))) {
        rgb_matrix_config = selected.rgb_overrides[selected.active];
    }
    if (rgb_matrix_config.enable) rgb_matrix_mode_noeeprom(rgb_matrix_config.mode);
}

static bool save_slot(uint8_t slot, const profile_slot_t *value) {
    journal_t *journal = &slot_journals[slot];
#ifdef PCILABS_ADVANCED_KEYS
    if (journal->offset && ((const record_header_t *)address(journal->offset))->format == SLOT_FORMAT_V2) {
        const uint32_t bank = journal->offset < journal->base + BANK_SIZE ? journal->base + BANK_SIZE : journal->base;
        if (!write_record(bank, true, SLOT_FORMAT, journal->sequence + 1, value, sizeof(*value))) return false;
        journal->offset = bank;
        ++journal->sequence;
        return true;
    }
#endif
    return write_journal(journal, SLOT_FORMAT, value, sizeof(*value));
}

static const profile_slot_t *saved_slot(uint8_t slot) {
    return (const profile_slot_t *)((const record_header_t *)address(slot_journals[slot].offset) + 1);
}

static void copy_slot(uint8_t slot, profile_slot_t *destination) {
#ifdef PCILABS_ADVANCED_KEYS
    if (((const record_header_t *)address(slot_journals[slot].offset))->format == SLOT_FORMAT_V2) {
        memset(destination, 0, sizeof(*destination));
        memcpy(&destination->legacy, saved_slot(slot), sizeof(destination->legacy));
        return;
    }
#endif
    *destination = *saved_slot(slot);
}

static bool occupied(uint8_t slot) {
    return slot < capacity && slot_journals[slot].offset && saved_slot(slot)->occupied == 1;
}

static void capture_active(void) {
    const uint8_t slot = selected.active;
    profile_settings_t *current = &active_profile.settings;
    capture(current);
    const profile_settings_t *saved = &saved_slot(slot)->settings;
#ifdef PCILABS_GD32_LUT_CALIBRATION
    // The scanner detects the sensor type independently of the profile.
    for (uint8_t row = 0; row < MATRIX_ROWS; ++row) {
        for (uint8_t col = 0; col < MATRIX_COLS; ++col) current->keys[row][col].switch_type = saved->keys[row][col].switch_type;
    }
#endif
    const rgb_config_t *saved_rgb = (selected.rgb_override_mask & (1U << slot))
                                        ? &selected.rgb_overrides[slot]
                                        : &saved->rgb;
    const size_t rgb_offset = offsetof(profile_settings_t, rgb);
    const size_t rgb_end = rgb_offset + sizeof(current->rgb);
    const size_t keymap_offset = offsetof(profile_settings_t, keymap);
    dirty = memcmp((const uint8_t *)current + keymap_offset, (const uint8_t *)saved + keymap_offset, rgb_offset - keymap_offset) != 0 ||
            memcmp((const uint8_t *)current + rgb_end, (const uint8_t *)saved + rgb_end, sizeof(*current) - rgb_end) != 0 ||
            memcmp(&current->rgb, saved_rgb, sizeof(current->rgb)) != 0;
    for (uint8_t row = 0; row < MATRIX_ROWS && !dirty; ++row) {
        for (uint8_t col = 0; col < MATRIX_COLS && !dirty; ++col) {
            key_config_t previous = saved->keys[row][col];
            key_config_t next = current->keys[row][col];
#ifdef PCILABS_GD32_LUT_CALIBRATION
            const analog_key_t *key = &keys[row][col];
            next.switch_type = previous.switch_type = key->lut ? key->switch_type : KS_20;
#endif
            pcilabs_normalize_key_config(&previous);
            pcilabs_normalize_key_config(&next);
            dirty = memcmp(&previous, &next, sizeof(next)) != 0;
        }
    }
#ifdef PCILABS_ADVANCED_KEYS
    if (((const record_header_t *)address(slot_journals[slot].offset))->format == SLOT_FORMAT_V2) {
        dirty |= active_profile.advanced.count != 0 || active_profile.advanced.tick_rate != 0;
    } else {
        dirty |= memcmp(&active_profile.advanced, &saved_slot(slot)->advanced, sizeof(advanced_table_t)) != 0;
    }
#endif
}

static bool save_device(const profile_device_t *value) {
    if (!write_journal(&device_journal, DEVICE_FORMAT, value, sizeof(*value))) return false;
    selected = *value;
    return true;
}

void pcilabs_profiles_rgb_changed(void) {
    if (!capacity || selected.active >= capacity) return;

    const uint8_t slot = selected.active;
    profile_device_t next = selected;
    next.rgb_override_mask |= 1U << slot;
    next.rgb_overrides[slot] = rgb_matrix_config;
    if (memcmp(&next, &selected, sizeof(next)) && !save_device(&next)) {
        capture_active();
        return;
    }

    active_profile.settings.rgb = rgb_matrix_config;
    capture_active();
}

void pcilabs_profiles_init(void) {
    capacity = available_slots();
    if (!capacity) return;

    memset(&selected, 0, sizeof(selected));
    selected.active = NONE;
    memset(selected.shortcuts, NONE, sizeof(selected.shortcuts));
    load_journal(&device_journal, PROFILE_START, DEVICE_FORMAT, &selected, sizeof(selected));
    profile_device_v1_t legacy_device = {.active = NONE};
    memset(legacy_device.shortcuts, NONE, sizeof(legacy_device.shortcuts));
    journal_t legacy_device_journal;
    load_journal(&legacy_device_journal, PROFILE_START, DEVICE_FORMAT_V1, &legacy_device, sizeof(legacy_device));
    if (legacy_device_journal.offset &&
        (!device_journal.offset || (int32_t)(legacy_device_journal.sequence - device_journal.sequence) >= 0)) {
        memset(&selected, 0, sizeof(selected));
        selected.active = legacy_device.active;
        memcpy(selected.shortcuts, legacy_device.shortcuts, sizeof(selected.shortcuts));
        device_journal = legacy_device_journal;
        const uint32_t bank = device_journal.offset < PROFILE_START + BANK_SIZE ? PROFILE_START + BANK_SIZE : PROFILE_START;
        if (!write_record(bank, true, DEVICE_FORMAT, device_journal.sequence + 1, &selected, sizeof(selected))) {
            capacity = 0;
            return;
        }
        device_journal.offset = bank;
        ++device_journal.sequence;
    }
    for (uint8_t slot = 0; slot < capacity; ++slot) {
        const uint32_t base = PROFILE_START + (slot + 1) * 2 * BANK_SIZE;
        load_journal(&slot_journals[slot], base, SLOT_FORMAT, NULL, sizeof(profile_slot_t));
#ifdef PCILABS_ADVANCED_KEYS
        journal_t legacy;
        load_journal(&legacy, base, SLOT_FORMAT_V2, NULL, sizeof(profile_slot_v2_t));
        if (legacy.offset && (!slot_journals[slot].offset || (int32_t)(legacy.sequence - slot_journals[slot].sequence) > 0)) {
            slot_journals[slot] = legacy;
        }
#endif
    }
    preset_storage = preset_storage_available(capacity);
    if (preset_storage) {
        for (uint8_t slot = 0; slot < capacity; ++slot) {
            const uint32_t base = PRESET_START + slot * 2 * BANK_SIZE;
            load_journal(&preset_journals[slot], base, PRESET_FORMAT, NULL, sizeof(preset_catalog_t));
        }
    }
    if (!occupied(selected.active)) {
        for (uint8_t slot = 0; slot < capacity; ++slot) {
            if (occupied(slot)) {
                selected.active = slot;
                break;
            }
        }
        if (!occupied(selected.active)) {
            profile_slot_t *first = &active_profile;
            memset(first, 0, sizeof(*first));
            first->occupied = 1;
            capture(&first->settings);
            for (uint8_t layer = 0; layer < DYNAMIC_KEYMAP_LAYER_COUNT; ++layer) {
                for (uint8_t row = 0; row < MATRIX_ROWS; ++row) {
                    for (uint8_t col = 0; col < MATRIX_COLS; ++col) first->settings.keymap[layer][row][col] = dynamic_keymap_get_keycode(layer, row, col);
                }
            }
            if (!save_slot(0, first)) {
                capacity = 0;
                return;
            }
            selected.active = 0;
        }
    }
    copy_slot(selected.active, &active_profile);
    restore(&active_profile.settings);
    active_profile.settings.rgb = rgb_matrix_config;
    load_preset_catalog(selected.active);
    preset_upload_active = false;
#ifdef PCILABS_ADVANCED_KEYS
    pcilabs_advanced_load(&active_profile.advanced);
#endif
}

static bool erase_profile_range(uint32_t start, uint32_t end) {
    for (uint32_t bank = start; bank < end; bank += BANK_SIZE) {
        const void *data = address(bank);
        if (is_erased(data, BANK_SIZE)) continue;
        if (!erase_bank(bank) || !is_erased(data, BANK_SIZE)) return false;
    }
    return true;
}

bool pcilabs_profiles_reset(void) {
    // A previous storage error can disable profiles in RAM while journals remain on flash.
    const uint8_t slots = available_slots();
    if (!slots) return true;
    const bool erase_presets = preset_storage_available(slots);
    if (eflStart(&EFLD1, NULL) != HAL_RET_SUCCESS) return false;
    const bool success = erase_profile_range(PROFILE_START, PROFILE_START + (slots + 1) * 2 * BANK_SIZE) &&
                         (!erase_presets || erase_profile_range(PRESET_START, PRESET_END));
    eflStop(&EFLD1);
    if (success) {
        capacity = 0;
        preset_storage = false;
        preset_upload_active = false;
#ifdef PCILABS_ADVANCED_KEYS
        pcilabs_advanced_load(NULL);
#endif
    }
    return success;
}

uint16_t pcilabs_profile_get_keycode(uint8_t layer, uint8_t row, uint8_t col) {
    return capacity ? active_profile.settings.keymap[layer][row][col] : dynamic_keymap_get_keycode(layer, row, col);
}

void pcilabs_profile_set_keycode(uint8_t layer, uint8_t row, uint8_t col, uint16_t keycode) {
    if (capacity) active_profile.settings.keymap[layer][row][col] = keycode;
    else dynamic_keymap_set_keycode(layer, row, col, keycode);
}

static uint16_t shortcut_code(uint8_t layer, uint8_t row, uint8_t col) {
    if (capacity) {
        for (uint8_t i = 0; i < SHORTCUT_COUNT; ++i) {
            const shortcut_t *bind = &selected.shortcuts[i];
            if (bind->layer == layer && bind->row == row && bind->col == col) return QK_KB_0 + i;
        }
    }
    return KC_NO;
}

uint16_t keymap_key_to_keycode(uint8_t layer, keypos_t key) {
    if (layer >= DYNAMIC_KEYMAP_LAYER_COUNT || key.row >= MATRIX_ROWS || key.col >= MATRIX_COLS) return KC_NO;
    const uint16_t shortcut = shortcut_code(layer, key.row, key.col);
    return shortcut ? shortcut : pcilabs_profile_get_keycode(layer, key.row, key.col);
}

bool pcilabs_profile_shortcut_active(uint8_t row, uint8_t col) {
    if (!capacity) return false;
    for (uint8_t i = 0; i < SHORTCUT_COUNT; ++i) {
        if (selected.shortcuts[i].row != row || selected.shortcuts[i].col != col) continue;
        return shortcut_code(layer_switch_get_layer((keypos_t){.row = row, .col = col}), row, col) != KC_NO;
    }
    return false;
}

bool pcilabs_profile_key_event(uint16_t keycode, bool pressed) {
    if (!capacity || keycode < QK_KB_0 || keycode > QK_KB_4) return true;
    if (pressed) {
        if (keycode == QK_KB_0) {
            for (uint8_t step = 1; step < capacity; ++step) {
                const uint8_t slot = (selected.active + step) % capacity;
                if (!occupied(slot)) continue;
                requested = slot;
                break;
            }
        } else {
            requested = keycode - QK_KB_1;
        }
    }
    return false;
}

static bool keys_released(void) {
#ifdef PCILABS_ADVANCED_KEYS
    if (!pcilabs_advanced_physical_released() || !gd32_matrix_at_rest()) return false;
#endif
    for (uint8_t row = 0; row < MATRIX_ROWS; ++row) if (matrix_get_row(row)) return false;
    return true;
}

enum { OK, INVALID, STALE, BUSY, STORAGE_ERROR, UNSAVED };

static uint8_t activate(uint8_t slot, bool discard) {
    if (!occupied(slot)) return INVALID;
    if (slot == selected.active) return OK;
    if (!keys_released()) return BUSY;
    if (!discard) {
        capture_active();
        if (dirty) return UNSAVED;
    }
    profile_device_t next = selected;
    next.active = slot;
    if (!save_device(&next)) return STORAGE_ERROR;
#ifdef PCILABS_ADVANCED_KEYS
    pcilabs_advanced_clear();
#endif
    clear_keyboard();
    layer_clear();
    copy_slot(slot, &active_profile);
    restore(&active_profile.settings);
    active_profile.settings.rgb = rgb_matrix_config;
    load_preset_catalog(slot);
    preset_upload_active = false;
#ifdef PCILABS_ADVANCED_KEYS
    pcilabs_advanced_load(&active_profile.advanced);
#endif
    dirty = false;
#ifdef PCILABS_GD32_LUT_CALIBRATION
    gd32_switch_cancel();
#endif
    ++epoch;
    writer_armed = false;
    return OK;
}

void housekeeping_task_user(void) {
    if (requested != NONE && activate(requested, true) != BUSY) requested = NONE;
}

static bool preset_name_valid(const uint8_t *name) {
    uint8_t length = 0;
    while (length < PRESET_NAME_BYTES && name[length]) ++length;
    if (!length) return false;
    for (uint8_t i = length; i < PRESET_NAME_BYTES; ++i) if (name[i]) return false;

    for (uint8_t i = 0; i < length;) {
        const uint8_t first = name[i++];
        if (first < 0x80) continue;
        uint8_t trailing;
        uint32_t codepoint;
        if (first >= 0xC2 && first <= 0xDF) {
            trailing = 1;
            codepoint = first & 0x1F;
        } else if (first >= 0xE0 && first <= 0xEF) {
            trailing = 2;
            codepoint = first & 0x0F;
        } else if (first >= 0xF0 && first <= 0xF4) {
            trailing = 3;
            codepoint = first & 0x07;
        } else {
            return false;
        }
        if (i + trailing > length) return false;
        for (uint8_t j = 0; j < trailing; ++j) {
            const uint8_t next = name[i++];
            if ((next & 0xC0) != 0x80) return false;
            codepoint = (codepoint << 6) | (next & 0x3F);
        }
        if ((trailing == 1 && codepoint < 0x80) || (trailing == 2 && codepoint < 0x800) ||
            (trailing == 3 && codepoint < 0x10000) || codepoint > 0x10FFFF ||
            (codepoint >= 0xD800 && codepoint <= 0xDFFF)) return false;
    }
    return true;
}

static void preset_reply_data(const uint8_t *request, uint8_t *reply, const uint8_t *payload, uint16_t length) {
    const uint8_t chunk = request[8];
    const uint8_t chunks = (length + PRESET_CHUNK_BYTES - 1) / PRESET_CHUNK_BYTES;
    if (chunk >= chunks) {
        reply[4] = INVALID;
        return;
    }
    const uint16_t offset = chunk * PRESET_CHUNK_BYTES;
    const uint8_t amount = MIN(PRESET_CHUNK_BYTES, length - offset);
    reply[5] = request[6];
    reply[6] = request[7];
    reply[7] = chunk;
    reply[8] = chunks;
    const uint16_t checksum = crc16(UINT16_MAX, payload, length);
    reply[9] = checksum;
    reply[10] = checksum >> 8;
    memcpy(reply + 11, payload + offset, amount);
}

void pcilabs_profiles_presets_receive(const uint8_t *data, uint8_t length) {
    if (length != 32 || data[1] != 1) return;
    uint8_t reply[32] = {0x16, 1, data[2], data[3]};
    const uint8_t operation = data[3];
    const uint8_t slot = data[6];
    const uint8_t item = data[7];
    const uint8_t chunk = data[8];
    reply[5] = slot;
    reply[6] = item;
    reply[7] = chunk;

    if (!preset_storage || !capacity || slot != selected.active || slot >= capacity ||
        (uint16_t)(data[4] | (uint16_t)data[5] << 8) != epoch) {
        reply[4] = STALE;
        goto send_reply;
    }
    if (preset_catalog.count > PRESET_COUNT) {
        reply[4] = INVALID;
        goto send_reply;
    }

    switch (operation) {
        case 0: {
            uint8_t names[1 + PRESET_COUNT * PRESET_NAME_BYTES] = {preset_catalog.count};
            for (uint8_t i = 0; i < preset_catalog.count; ++i) {
                memcpy(names + 1 + i * PRESET_NAME_BYTES, preset_catalog.entries[i].name, PRESET_NAME_BYTES);
            }
            preset_reply_data(data, reply, names, 1 + preset_catalog.count * PRESET_NAME_BYTES);
            break;
        }
        case 1:
            if (item >= preset_catalog.count) {
                reply[4] = INVALID;
                break;
            }
            preset_reply_data(data, reply, (const uint8_t *)&preset_catalog.entries[item], PRESET_ENTRY_BYTES);
            break;
        case 2: {
            const uint16_t expected_crc = data[9] | (uint16_t)data[10] << 8;
            const uint16_t expected_length = data[11] | (uint16_t)data[12] << 8;
            if (item != NONE || chunk || expected_length != PRESET_ENTRY_BYTES ||
                preset_catalog.count >= PRESET_COUNT) {
                reply[4] = INVALID;
                break;
            }
            preset_upload_active = true;
            preset_upload_slot = slot;
            preset_upload_id = preset_catalog.count;
            preset_upload_next_chunk = 0;
            preset_upload_crc = expected_crc;
            memset(preset_upload, 0, sizeof(preset_upload));
            reply[5] = slot;
            reply[6] = preset_upload_id;
            reply[7] = chunk;
            break;
        }
        case 3: {
            if (!preset_upload_active || preset_upload_slot != slot || item != preset_upload_id ||
                chunk != preset_upload_next_chunk || chunk >= (PRESET_ENTRY_BYTES + PRESET_CHUNK_BYTES - 1) / PRESET_CHUNK_BYTES) {
                reply[4] = INVALID;
                break;
            }
            const uint16_t offset = chunk * PRESET_CHUNK_BYTES;
            const uint8_t amount = MIN(PRESET_CHUNK_BYTES, PRESET_ENTRY_BYTES - offset);
            memcpy(preset_upload + offset, data + 9, amount);
            ++preset_upload_next_chunk;
            reply[5] = slot;
            reply[6] = item;
            reply[7] = chunk;
            break;
        }
        case 4: {
            const uint8_t expected_chunks = (PRESET_ENTRY_BYTES + PRESET_CHUNK_BYTES - 1) / PRESET_CHUNK_BYTES;
            if (!preset_upload_active || preset_upload_slot != slot || item != preset_upload_id || chunk ||
                preset_upload_next_chunk != expected_chunks ||
                crc16(UINT16_MAX, preset_upload, sizeof(preset_upload)) != preset_upload_crc ||
                !preset_name_valid(preset_upload)) {
                reply[4] = INVALID;
                preset_upload_active = false;
                break;
            }
            if (preset_catalog.count != preset_upload_id || preset_catalog.count >= PRESET_COUNT) {
                reply[4] = INVALID;
                preset_upload_active = false;
                break;
            }
            memcpy(&preset_catalog.entries[preset_catalog.count], preset_upload, PRESET_ENTRY_BYTES);
            ++preset_catalog.count;
            if (!write_journal(&preset_journals[slot], PRESET_FORMAT, &preset_catalog, sizeof(preset_catalog))) {
                --preset_catalog.count;
                reply[4] = STORAGE_ERROR;
            } else {
                reply[5] = slot;
                reply[6] = item;
            }
            preset_upload_active = false;
            break;
        }
        case 5:
            if (item >= preset_catalog.count || chunk) {
                reply[4] = INVALID;
                break;
            }
            for (uint8_t i = item; i + 1 < preset_catalog.count; ++i) {
                preset_catalog.entries[i] = preset_catalog.entries[i + 1];
            }
            memset(&preset_catalog.entries[--preset_catalog.count], 0, sizeof(preset_entry_t));
            if (!write_journal(&preset_journals[slot], PRESET_FORMAT, &preset_catalog, sizeof(preset_catalog))) {
                ++preset_catalog.count;
                load_preset_catalog(slot);
                reply[4] = STORAGE_ERROR;
            } else {
                reply[5] = slot;
                reply[6] = item;
                preset_upload_active = false;
            }
            break;
        default:
            reply[4] = INVALID;
            break;
    }

send_reply:
    raw_hid_send(reply, sizeof(reply));
}

static uint8_t mutate(const uint8_t *data) {
    const uint8_t slot = data[6];
    switch (data[3]) {
        case 2: {
            if (slot >= capacity || occupied(slot) || data[7] > 2) return INVALID;
            capture_active();
            slot_buffer = active_profile;
            slot_buffer.preset = data[7];
            memcpy(slot_buffer.name, data + 8, sizeof(slot_buffer.name));
            if (slot_buffer.preset) {
#ifdef PCILABS_ADVANCED_KEYS
                memset(&slot_buffer.advanced, 0, sizeof(slot_buffer.advanced));
#endif
                for (uint8_t row = 0; row < MATRIX_ROWS; ++row) {
                    for (uint8_t col = 0; col < MATRIX_COLS; ++col) {
                        key_config_t *key = &slot_buffer.settings.keys[row][col];
                        key->mode = slot_buffer.preset == 1 ? static_actuation : dynamic_actuation;
                        key->actuation_point = slot_buffer.preset == 1 ? 200 : 100;
                        if (slot_buffer.preset == 2) key->press_sensitivity = key->release_sensitivity = 20;
                    }
                }
            }
            if (!clear_preset_catalog(slot)) return STORAGE_ERROR;
            profile_device_t next = selected;
            next.rgb_override_mask &= ~(1U << slot);
            if (memcmp(&next, &selected, sizeof(next)) && !save_device(&next)) return STORAGE_ERROR;
            if (!save_slot(slot, &slot_buffer)) return STORAGE_ERROR;
            ++revision;
            return OK;
        }
        case 3:
            return activate(slot, data[7] != 0);
        case 4:
            if (slot != selected.active) return INVALID;
            capture_active();
            if (!dirty) return OK;
            if (!save_slot(slot, &active_profile)) return STORAGE_ERROR;
            dirty = false;
            if (selected.rgb_override_mask & (1U << slot)) {
                profile_device_t next = selected;
                next.rgb_override_mask &= ~(1U << slot);
                save_device(&next);
            }
            return OK;
        case 5: {
            if (!occupied(slot)) return INVALID;
            // Write the committed settings with the new name. RAM edits stay unsaved.
            copy_slot(slot, &slot_buffer);
            memcpy(slot_buffer.name, data + 8, sizeof(slot_buffer.name));
            if (!memcmp(slot_buffer.name, saved_slot(slot)->name, sizeof(slot_buffer.name))) return OK;
            if (!save_slot(slot, &slot_buffer)) return STORAGE_ERROR;
            if (slot == selected.active) memcpy(active_profile.name, slot_buffer.name, sizeof(active_profile.name));
            ++revision;
            return OK;
        }
        case 6: {
            if (!occupied(slot) || slot == selected.active) return INVALID;
            memset(&slot_buffer, 0, sizeof(slot_buffer));
            if (!save_slot(slot, &slot_buffer)) return STORAGE_ERROR;
            clear_preset_catalog(slot);
            profile_device_t next = selected;
            next.rgb_override_mask &= ~(1U << slot);
            if (memcmp(&next, &selected, sizeof(next))) save_device(&next);
            ++revision;
            return OK;
        }
        case 7:
            writer_armed = true;
            return OK;
        case 9: {
            if (!keys_released()) return BUSY;
            profile_device_t next = selected;
            memcpy(next.shortcuts, data + 6, sizeof(next.shortcuts));
            for (uint8_t i = 0; i < SHORTCUT_COUNT; ++i) {
                const shortcut_t *bind = &next.shortcuts[i];
                if (bind->layer == NONE && bind->row == NONE && bind->col == NONE) continue;
                if ((i > 0 && i > capacity) || bind->layer >= DYNAMIC_KEYMAP_LAYER_COUNT ||
                    bind->row >= MATRIX_ROWS || bind->col >= MATRIX_COLS ||
                    g_led_config.matrix_co[bind->row][bind->col] == NO_LED) return INVALID;
                for (uint8_t j = 0; j < i; ++j) {
                    if (!memcmp(bind, &next.shortcuts[j], sizeof(*bind))) return INVALID;
                }
            }
            if (!memcmp(&next, &selected, sizeof(next))) return OK;
            if (!save_device(&next)) return STORAGE_ERROR;
            ++revision;
            return OK;
        }
        default:
            return INVALID;
    }
}

#ifdef PCILABS_ADVANCED_KEYS
void pcilabs_profiles_advanced_receive(const uint8_t *data, uint8_t length) {
    if (capacity) pcilabs_advanced_receive(data, length, &active_profile.advanced, epoch, writer_armed);
}
#endif

void pcilabs_profiles_receive(const uint8_t *data, uint8_t length) {
    if (!capacity || length != 32 || data[1] != 1) return;
    const uint8_t op = data[3];
    uint8_t reply[32] = {PCILABS_PROFILE_REPORT, 1, data[2], op};
    if (op == 1) {
        const uint8_t slot = data[4];
        reply[4] = occupied(slot) ? OK : INVALID;
        reply[5] = slot;
        if (occupied(slot)) {
            const profile_slot_t *profile = saved_slot(slot);
            reply[6] = profile->preset;
            memcpy(reply + 7, profile->name, NAME_BYTES);
        }
    } else if (op == 8) {
        memcpy(reply + 5, selected.shortcuts, sizeof(selected.shortcuts));
    } else {
        const uint16_t expected = data[4] | (uint16_t)data[5] << 8;
        reply[4] = op == 0 ? OK : expected == epoch ? mutate(data) : STALE;
        capture_active();
        reply[5] = capacity;
        reply[6] = selected.active;
        for (uint8_t slot = 0; slot < capacity; ++slot) if (occupied(slot)) reply[7] |= 1U << slot;
        reply[8] = dirty ? 1U << selected.active : 0;
        reply[9] = epoch;
        reply[10] = epoch >> 8;
        reply[11] = revision;
        reply[12] = revision >> 8;
    }
    raw_hid_send(reply, sizeof(reply));
}
