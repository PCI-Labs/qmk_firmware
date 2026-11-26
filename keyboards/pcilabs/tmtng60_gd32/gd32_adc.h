// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "config.h"

// Indexed by physical multiplexer address, then by the order in MUX_PINS.
typedef uint16_t gd32_adc_frame_t[MUX_CHANNELS][MUXES];

static inline uint8_t gd32_mux_address(uint8_t step) {
    return step ^ (step >> 1);
}

void gd32_adc_init(void);
// Normal scans prefetch the next frame. Priming leaves the scanner idle.
bool gd32_adc_read_frame(gd32_adc_frame_t frame, bool prefetch);
