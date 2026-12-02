// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "pcilabs_common/analogkeys.h"

typedef struct {
    uint16_t adc;
    uint16_t load;
} gd32_rest_point_t;

typedef struct {
    gd32_rest_point_t rest[2];
    uint16_t type;
} gd32_rest_reference_t;

typedef gd32_rest_reference_t gd32_rest_table_t[MATRIX_ROWS][MATRIX_COLS];

typedef struct {
    gd32_rest_point_t probe;
    gd32_rest_point_t stable;
    gd32_rest_point_t previous_release;
    uint16_t filtered_adc;
    uint16_t still_since;
    uint16_t adjusted_at;
    uint16_t zero;
    uint16_t peak;
    int8_t trim;
    switch_type_t type;
    bool stroke;
    bool idle;
} gd32_rest_tracker_t;

enum { GD32_REST_POLL_MS = 10, GD32_REST_STABLE_MS = 300 };

bool gd32_rest_observe(gd32_rest_tracker_t *tracker, gd32_rest_reference_t *reference,
                       uint16_t adc, uint16_t load, uint16_t now, bool key_down);
void gd32_rest_interrupt(gd32_rest_tracker_t *tracker);
bool gd32_rest_reference_valid(const gd32_rest_reference_t *reference);
uint16_t gd32_rest_zero_scaled(const gd32_rest_reference_t *reference, uint16_t load);

enum { GD32_SWITCH_MIN_SPAN = 96, GD32_SWITCH_MAX_SPAN = 4095 };

typedef struct {
    uint16_t span;
    uint8_t travel;   // 0 = 4.0 mm, 1 = 3.5 mm, 2 = 3.2 mm.
    uint8_t polarity; // 0 = automatic, otherwise switch_type_t + 1.
} gd32_switch_setup_t;

typedef gd32_switch_setup_t gd32_switch_table_t[MATRIX_ROWS][MATRIX_COLS];
void gd32_rest_load(gd32_rest_table_t references, gd32_switch_table_t settings);
bool gd32_rest_save(const gd32_rest_table_t references, const gd32_switch_table_t settings);
void gd32_switch_receive(const uint8_t *data, uint8_t length);
void gd32_switch_cancel(void);
void gd32_rest_housekeeping(void);
bool gd32_matrix_at_rest(void);
bool gd32_matrix_key_ready(uint8_t row, uint8_t col);
