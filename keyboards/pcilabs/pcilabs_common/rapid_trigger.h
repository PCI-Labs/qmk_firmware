// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <stdbool.h>
#include <stdint.h>

enum {
    RT_DEPTH_SCALE = 8,
    RT_REST_DEPTH = 10 * RT_DEPTH_SCALE,
    RT_BOTTOM_BAND = 70 * RT_DEPTH_SCALE,
};

enum {
    RT_IDLE,
    RT_DOWN,
    RT_RELEASED,
};

typedef struct {
    uint16_t extremum;
    uint8_t phase;
} rapid_trigger_state_t;

typedef struct {
    uint16_t actuation;
    uint8_t press;
    uint8_t release;
    uint8_t deadzone;
    bool continuous;
} rapid_trigger_config_t;

// Settings are in hundredths of a millimetre. Samples use RT_DEPTH_SCALE substeps.
bool rapid_trigger_can_rearm(uint16_t depth, uint16_t actuation);
void rapid_trigger_normalize(rapid_trigger_config_t *config, uint16_t range);
bool rapid_trigger_step(rapid_trigger_state_t *state, const rapid_trigger_config_t *config, uint16_t depth, uint16_t range);
