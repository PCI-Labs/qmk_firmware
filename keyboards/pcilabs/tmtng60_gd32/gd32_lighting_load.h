// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <stdint.h>

enum { GD32_LED_LOAD_SHIFT = 10, GD32_LED_LOAD_ONE = 1U << GD32_LED_LOAD_SHIFT };

// Total RGB drive of the last frame latched by the LEDs, on a 0..1024 scale.
uint16_t gd32_lighting_load(void);
void gd32_lighting_blank_at_startup(void);
