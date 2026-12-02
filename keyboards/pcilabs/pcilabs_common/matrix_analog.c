/*
Copyright 2023 RephlexZero (@RephlexZero)
Copyright 2024 Mkass420 (@Mkass420)
SPDX-License-Identifier: GPL-2.0-or-later
*/
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include "analogkeys.h"
#include "config.h"
#include "quantum.h"
#include "custom_analog.h"
#include "lut.h"
#include "scanfunctions.h"
#include <ch.h>
#include <hal.h>
#include "gpio.h"
#include "sma.h"
#ifdef XINPUT_ENABLE
#include "xinput_moon.h"
#endif
#ifdef PCILABS_LAYERED_LIGHTING
#include "moon_lighting.h"
#endif

#if MUXES == 0
pin_t matrix_pins[MATRIX_ROWS][MATRIX_COLS] = DIRECT_PINS;
#endif

analog_key_t keys[MATRIX_ROWS][MATRIX_COLS] = {0};



void matrix_init_common(void){
    generate_lut();
    lut_init();
    get_sensor_offsets();
    wait_ms(500);
    get_sensor_offsets();
    SMA_init();
   // deregister_startup();
}

__attribute__((weak)) void matrix_init_custom(void) {
    matrix_init_common();
}

matrix_row_t previous_matrix[MATRIX_ROWS];

#if MUXES == 0
bool matrix_scan_custom(matrix_row_t current_matrix[]) {
    matrix_row_t before[MATRIX_ROWS];
    memcpy(before, current_matrix, sizeof(before));
    for (uint8_t current_row = 0; current_row < MATRIX_ROWS; current_row++) {
        for (uint8_t current_col = 0; current_col < MATRIX_COLS; current_col++) {
            analog_key_t *key = &keys[current_row][current_col];
            key->raw = analogReadPin(matrix_pins[current_row][current_col]);
            SMA_filter(key);
            const int32_t index = key->offset + key->raw;
            key->value = (*key->lut)[MAX(0, MIN(index, LUT_VALUE_COUNT - 1))];
            const bool down = pcilabs_scan_key(key, key->value * RT_DEPTH_SCALE, true);
            pcilabs_set_matrix_key(&previous_matrix[current_row], current_col, down);
            pcilabs_apply_key_config_at_rest(key);
#ifdef PCILABS_LAYERED_LIGHTING
            pcilabs_lighting_track_key(current_row, current_col, (previous_matrix[current_row] >> current_col) & 1, key->value);
#endif
        }
    }
#ifdef XINPUT_ENABLE
    pcilabs_xinput_update(previous_matrix, current_matrix);
#else
    memcpy(current_matrix, previous_matrix, sizeof(previous_matrix));
#endif
    return memcmp(before, current_matrix, sizeof(before)) != 0;
}
#endif
