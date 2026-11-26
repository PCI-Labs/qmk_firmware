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

void gd32_rest_load(gd32_rest_table_t references);
bool gd32_rest_save(const gd32_rest_table_t references);
void gd32_rest_housekeeping(void);
