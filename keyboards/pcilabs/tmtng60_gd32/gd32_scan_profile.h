// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#ifdef GD32_SCAN_PROFILE
#    include "hal.h"

enum {
    GD32_PROFILE_FRAME_PERIOD,
    GD32_PROFILE_ADC,
    GD32_PROFILE_MATRIX,
    GD32_PROFILE_RGB_RENDER,
    GD32_PROFILE_RGB_ENCODE,
    GD32_PROFILE_REST_FLASH,
    GD32_PROFILE_RGB_FLASH,
    GD32_PROFILE_EEPROM,
    GD32_PROFILE_STAGE_COUNT,
    GD32_PROFILE_BUCKET_COUNT = 64,
};

typedef struct {
    uint32_t count;
    uint32_t max_cycles;
    uint64_t total_cycles;
    uint32_t histogram[GD32_PROFILE_BUCKET_COUNT];
} gd32_profile_stats_t;

extern volatile gd32_profile_stats_t gd32_scan_profile[GD32_PROFILE_STAGE_COUNT];
extern volatile uint32_t gd32_scan_profile_adc_errors;

void gd32_profile_record(uint8_t stage, uint32_t cycles);
void gd32_profile_frame(void);

#    define GD32_PROFILE_START(name) const uint32_t name = DWT->CYCCNT
#    define GD32_PROFILE_END(stage, name) gd32_profile_record((stage), DWT->CYCCNT - (name))
#    define GD32_PROFILE_FRAME() gd32_profile_frame()
#    define GD32_PROFILE_ADC_ERROR() (++gd32_scan_profile_adc_errors)
#else
#    define GD32_PROFILE_START(name) ((void)0)
#    define GD32_PROFILE_END(stage, name) ((void)0)
#    define GD32_PROFILE_FRAME() ((void)0)
#    define GD32_PROFILE_ADC_ERROR() ((void)0)
#endif
