// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#ifdef GD32_SCAN_PROFILE
#    include "hal.h"
#    include "gd32_lighting_load.h"

struct gd32_adc_frame;

enum {
    GD32_RGB_DIAGNOSTICS_REPORT = 0x18,
    GD32_RGB_KEY_COUNT = 61,
    GD32_RGB_KEY_KS20 = 1 << 12,
    GD32_RGB_KEY_DOWN = 1 << 13,
    GD32_RGB_KEY_READY = 1 << 14,
};

typedef struct {
    uint16_t adc_and_flags;
    uint16_t filtered_adc;
    uint16_t zero;
    uint16_t depth;
} gd32_rgb_key_sample_t;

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
extern volatile uint32_t gd32_scan_profile_rgb_drops;
extern volatile uint32_t gd32_scan_profile_adc_fallbacks;

void gd32_profile_record(uint8_t stage, uint32_t cycles);
void gd32_profile_frame(void);
void gd32_profile_rgb_drop(gd32_lighting_sample_t start, gd32_lighting_sample_t end,
                           uint32_t started_at, uint32_t sampled_at);
void gd32_profile_rgb_frame(const struct gd32_adc_frame *frame);
bool gd32_matrix_rgb_keys(gd32_rgb_key_sample_t keys[GD32_RGB_KEY_COUNT], uint16_t row_masks[MATRIX_ROWS]);
void gd32_profile_rgb_receive(const uint8_t *data, uint8_t length);

#    define GD32_PROFILE_START(name) const uint32_t name = DWT->CYCCNT
#    define GD32_PROFILE_END(stage, name) gd32_profile_record((stage), DWT->CYCCNT - (name))
#    define GD32_PROFILE_FRAME() gd32_profile_frame()
#    define GD32_PROFILE_ADC_ERROR() (++gd32_scan_profile_adc_errors)
#    define GD32_PROFILE_RGB_DROP(...) gd32_profile_rgb_drop(__VA_ARGS__)
#    define GD32_PROFILE_RGB_FRAME(frame) gd32_profile_rgb_frame(frame)
#    define GD32_PROFILE_ADC_FALLBACK() (++gd32_scan_profile_adc_fallbacks)
#else
#    define GD32_PROFILE_START(name) ((void)0)
#    define GD32_PROFILE_END(stage, name) ((void)0)
#    define GD32_PROFILE_FRAME() ((void)0)
#    define GD32_PROFILE_ADC_ERROR() ((void)0)
#    define GD32_PROFILE_RGB_DROP(...) ((void)0)
#    define GD32_PROFILE_RGB_FRAME(frame) ((void)0)
#    define GD32_PROFILE_ADC_FALLBACK() ((void)0)
#endif
