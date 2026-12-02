// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "config.h"
#include "gd32_lighting_load.h"

typedef struct gd32_adc_frame {
    // Indexed by physical multiplexer address, then by the order in MUX_PINS.
    uint16_t samples[MUX_CHANNELS][MUXES];
    gd32_lighting_sample_t lighting;
#ifdef GD32_SCAN_PROFILE
    uint32_t started_at;
    uint32_t sampled_at;
#endif
} gd32_adc_frame_t;

static inline uint8_t gd32_mux_address(uint8_t step) {
    return step ^ (step >> 1);
}

void gd32_adc_init(void);
// Normal scans prefetch the next frame. Priming leaves the scanner idle.
bool gd32_adc_read_frame(gd32_adc_frame_t *frame, bool prefetch);
