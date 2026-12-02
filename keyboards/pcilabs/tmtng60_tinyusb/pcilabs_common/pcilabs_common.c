/*
 * pcilabs_common.c
 * 
 * Ensures that idle recalibration (get_sensor_offsets()) only happens
 * when ALL analog keys are truly at rest below a small threshold.
 * 
 * Copyright 2023 RephlexZero (@RephlexZero)
 * Copyright 2024 Mkass420 (@Mkass420)
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include <stdint.h>
#include <stdio.h>
#include <stdbool.h>
#include <string.h>
#include "analogkeys.h"
#include "config.h"
#include "quantum.h"
#include "eeprom.h"
#include "scanfunctions.h"
#include "print.h"
#include "rawhid.h"
#include "profiles.h"
#include "pcilabs_common.h"
#ifdef XINPUT_ENABLE
#    include "xinput_moon.h"
#endif
#include "lut.h"
#include "matrix.h"         // For matrix_scan(), matrix_get_row() if needed
#include "deferred_exec.h"  // For deferred_token, defer_exec(), extend_deferred_exec()

// -----------------------------------------------------------------------------
// External references
// -----------------------------------------------------------------------------
extern const key_config_t key_config_default;
extern lut_t              luts[];

#ifdef RGB_MATRIX_CUSTOM_KB
void pcilabs_load_key_rgb_colors(void);
void pcilabs_reset_key_rgb_colors(void);
bool pcilabs_erase_lighting_settings(void);
#endif

extern uint16_t PROGMEM keymaps[][MATRIX_ROWS][MATRIX_COLS];

// -----------------------------------------------------------------------------
// Bootmagic (if enabled)
// -----------------------------------------------------------------------------
#ifdef BOOTMAGIC_ENABLE
void bootmagic_scan(void) {
    matrix_scan(); // ensures 'keys' array is updated
    analog_key_t *key = &keys[BOOTMAGIC_ROW][BOOTMAGIC_COLUMN];

    switch_type_t sw        = key->switch_type;
    uint16_t      threshold = distance_to_adc(switch_ranges[sw] * 3 / 4, sw);
    uint16_t      raw_value = key->raw;

    // If above/below the threshold, jump to bootloader
    if (((luts[sw].b > 0) && (raw_value > threshold)) ||
        ((luts[sw].b < 0) && (raw_value < threshold))) {
        bootloader_jump();
    }
}
#endif

// -----------------------------------------------------------------------------
// Debug printing (if DEBUG_ENABLE) and Deferred Exec tokens
// -----------------------------------------------------------------------------
#ifdef DEFERRED_EXEC_ENABLE

#ifdef DEBUG_ENABLE
deferred_token debug_token;

/**
 * Debug print function, prints a row’s key info each time.
 */
bool debug_print(void) {
    static char    rowBuffer[MATRIX_COLS * 25];
    static uint8_t currentRow = 0;
    char          *bufferPtr  = rowBuffer;

    for (uint8_t col = 0; col < MATRIX_COLS; col++) {
        analog_key_t *key = &keys[currentRow][col];
        if (key->raw) {
            bufferPtr += snprintf(bufferPtr, sizeof(rowBuffer) - (bufferPtr - rowBuffer),
                                  "%5u  %5u  %6ld", key->value, key->raw, key->offset);
        } else {
            bufferPtr += snprintf(bufferPtr, sizeof(rowBuffer) - (bufferPtr - rowBuffer),
                                  " null   ");
        }
    }

    uprintf("%s\n", rowBuffer);
    currentRow++;

    if (currentRow >= MATRIX_ROWS) {
        currentRow = 0;
        uprintf("\n");
        return false;
    }

    return true;
}


uint32_t debug_print_callback(uint32_t trigger_time, void *cb_arg) {
    debug_print();
    return 100; 
}
#endif 


#ifndef PCILABS_GD32_LUT_CALIBRATION
deferred_token idle_recalibrate_token;


#define ANALOG_AT_REST_THRESHOLD 10


bool all_keys_fully_released(void) {

    matrix_scan();

    for (uint8_t row = 0; row < MATRIX_ROWS; row++) {
        for (uint8_t col = 0; col < MATRIX_COLS; col++) {
            analog_key_t *key = &keys[row][col];
         
            if (key->value > ANALOG_AT_REST_THRESHOLD) {
                return false;
            }
        }
    }
    return true;
}


uint32_t idle_recalibrate_callback(uint32_t trigger_time, void *cb_arg) {
    if (!all_keys_fully_released()) {
        return 1000;
    }
    get_sensor_offsets();
    return 1000;
}


bool process_record_kb(uint16_t keycode, keyrecord_t *record) {
 
    extend_deferred_exec(idle_recalibrate_token, 10000);
    return true; 
}

#endif
#endif


void values_save(void) {
    if (pcilabs_profiles_enabled()) return;
    eeconfig_kb_t kb_config;

    for (uint8_t row = 0; row < MATRIX_ROWS; row++) {
        for (uint8_t col = 0; col < MATRIX_COLS; col++) {
            memcpy(kb_config.key_configs[row][col].config_raw,
                   keys[row][col].config_raw,
                   EECONFIG_KEY_DATA_SIZE);
        }
    }
    kb_config.magic = eeconfig_magic_const;
#ifdef XINPUT_ENABLE
    // Matrix position (2, 13) has no sensor on TMTNG60 Moon. Its former padding byte
    // marks an XInput-aware settings block and stores the mode without growing EEPROM.
#if MATRIX_ROWS == 1
    eeconfig_update_user(0x544D0100U | pcilabs_xinput_mode());
#else
    kb_config.key_configs[2][13].gamepad_target = PCILABS_XINPUT_EEPROM_TAG | pcilabs_xinput_mode();
#endif
#endif
    eeconfig_update_kb_datablock(&kb_config.config_raw);
}

static void load_key_config(analog_key_t *key, const uint8_t config_raw[EECONFIG_KEY_DATA_SIZE]) {
    key_config_t config;
    memcpy(config.config_raw, config_raw, sizeof(config));
    pcilabs_restore_key_config(key, config);
}

void eeconfig_init_kb() {
    for (uint8_t row = 0; row < MATRIX_ROWS; row++) {
        for (uint8_t col = 0; col < MATRIX_COLS; col++) {
            load_key_config(&keys[row][col], key_config_default.config_raw);
        }
    }
#ifdef XINPUT_ENABLE
    pcilabs_xinput_load_mode(0);
#endif
    dynamic_keymap_reset();
    dynamic_keymap_macro_reset();
#ifdef RGB_MATRIX_CUSTOM_KB
    pcilabs_reset_key_rgb_colors();
#endif
    values_save();
}

#ifdef PCILABS_GD32_LUT_CALIBRATION
bool gd32_skip_settings_migration(void);
#endif

void pcilabs_reset_settings(void) {
#ifdef PCILABS_GD32_LUT_CALIBRATION
    if (!gd32_skip_settings_migration()) {
        uprintf("Settings reset: cannot disable legacy migration\n");
        return;
    }
#endif
#ifdef PCILABS_LAYERED_LIGHTING
    if (!pcilabs_erase_lighting_settings()) {
        uprintf("Settings reset: lighting erase failed\n");
        return;
    }
#endif
    if (!pcilabs_profiles_reset()) {
        uprintf("Settings reset: profile erase failed\n");
        return;
    }
    eeconfig_init();
    soft_reset_keyboard();
}

void values_load(void) {
    eeconfig_kb_t kb_config;
    eeconfig_read_kb_datablock(&kb_config.config_raw);
    if (kb_config.magic != eeconfig_magic_const) {
        eeconfig_init_kb();
        return;
    }

#ifdef XINPUT_ENABLE
#if MATRIX_ROWS == 1
    const uint32_t user = eeconfig_read_user();
    const uint8_t stored_mode = user;
    const bool has_xinput_data = (user & ~PCILABS_XINPUT_MODE_MASK) == 0x544D0100U;
    if (!has_xinput_data) {
        // Base remains at the same address. Move the legacy macro region before initializing Fn1/Fn2.
        const uintptr_t old_macro = EECONFIG_SIZE + 2 * MATRIX_COLS;
        const uintptr_t new_macro = EECONFIG_SIZE + 6 * MATRIX_COLS;
        const uint16_t size = dynamic_keymap_macro_get_buffer_size();
        for (uint16_t i = size; i > 0; i--) {
            const uint8_t value = eeprom_read_byte((const uint8_t *)(old_macro + i - 1));
            eeprom_update_byte((uint8_t *)(new_macro + i - 1), value);
        }
        if (size) eeprom_update_byte((uint8_t *)(new_macro + size - 1), 0);
        for (uint8_t layer = 1; layer < DYNAMIC_KEYMAP_LAYER_COUNT; layer++) {
            for (uint8_t col = 0; col < MATRIX_COLS; col++) dynamic_keymap_set_keycode(layer, 0, col, KC_TRNS);
        }
        eeconfig_update_user(0x544D0100U);
    }
#else
    const uint8_t stored_mode = kb_config.key_configs[2][13].gamepad_target;
    const bool has_xinput_data = (stored_mode & ~PCILABS_XINPUT_MODE_MASK) == PCILABS_XINPUT_EEPROM_TAG;
#endif
    pcilabs_xinput_load_mode(has_xinput_data ? stored_mode : 0);
#endif

    for (uint8_t row = 0; row < MATRIX_ROWS; row++) {
        for (uint8_t col = 0; col < MATRIX_COLS; col++) {
            load_key_config(&keys[row][col], kb_config.key_configs[row][col].config_raw);
#ifdef XINPUT_ENABLE
            if (!has_xinput_data || keys[row][col].gamepad_target > PCILABS_XINPUT_LAST_TARGET) {
                keys[row][col].gamepad_target = 0;
            }
#endif
        }
    }
}

// -----------------------------------------------------------------------------
// keyboard_post_init_kb
// -----------------------------------------------------------------------------
void keyboard_post_init_kb(void) {
#ifndef PCILABS_GD32_LUT_CALIBRATION
    get_sensor_offsets();
#endif

#ifdef DEFERRED_EXEC_ENABLE
#    ifdef DEBUG_ENABLE
    // Start periodic debug printing every 1000 ms
    debug_token = defer_exec(1000, debug_print_callback, NULL);
#    endif

#    ifndef PCILABS_GD32_LUT_CALIBRATION
    // Schedule first idle recalibration 3 seconds after startup
    // Then it repeats at the interval returned by idle_recalibrate_callback()
    idle_recalibrate_token = defer_exec(3000, idle_recalibrate_callback, NULL);
#    endif
#endif

    // Load user-stored values from EEPROM
    values_load();
#ifdef RGB_MATRIX_CUSTOM_KB
    pcilabs_load_key_rgb_colors();
#endif

    pcilabs_profiles_init();

    // Call user-level post init if defined
    keyboard_post_init_user();
}

// -----------------------------------------------------------------------------
// process_record_user
// -----------------------------------------------------------------------------
bool process_record_user(uint16_t keycode, keyrecord_t *record) {
    if (!pcilabs_profile_key_event(keycode, record->event.pressed)) return false;
    if (keycode == QK_CLEAR_EEPROM) {
        if (record->event.pressed) pcilabs_reset_settings();
        return false;
    }
#ifdef CONSOLE_ENABLE
    uprintf("KL: kc: 0x%04X, col: %2u, row: %2u, pressed: %u, time: %5u, int: %u, count: %u\n",
            keycode,
            record->event.key.col,
            record->event.key.row,
            record->event.pressed,
            record->event.time,
            record->tap.interrupted,
            record->tap.count);
#endif
    return true;
}

void post_process_record_kb(uint16_t keycode, keyrecord_t *record) {
#if defined(RGB_MATRIX_ENABLE) && !defined(RGB_MATRIX_DISABLE_KEYCODES)
#    ifdef RGB_TRIGGER_ON_KEYDOWN
    const bool rgb_trigger = record->event.pressed;
#    else
    const bool rgb_trigger = !record->event.pressed;
#    endif
    if (rgb_trigger && (IS_RGB_MATRIX_KEYCODE(keycode) || IS_UNDERGLOW_KEYCODE(keycode) || IS_RGB_KEYCODE(keycode))) {
        pcilabs_profiles_rgb_changed();
    }
#endif
    post_process_record_user(keycode, record);
}
