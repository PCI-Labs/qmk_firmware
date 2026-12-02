// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <stdint.h>

enum { GD32_LED_LOAD_SHIFT = 10, GD32_LED_LOAD_ONE = 1U << GD32_LED_LOAD_SHIFT };

typedef struct {
    uint16_t sequence;
    uint16_t load;
#ifdef GD32_SCAN_PROFILE
    uint32_t latched_at;
#endif
} gd32_lighting_sample_t;

// The sequence and 0..1024 load are read together.
gd32_lighting_sample_t gd32_lighting_sample(void);
void gd32_lighting_blank_at_startup(void);
