// SPDX-License-Identifier: GPL-2.0-or-later
#include "gd32_scan_profile.h"

#include <stddef.h>
#include <string.h>

#include "gd32_adc.h"
#include "raw_hid.h"
#include "usb_descriptor.h"
#include "wear_leveling.h"

volatile gd32_profile_stats_t gd32_scan_profile[GD32_PROFILE_STAGE_COUNT];
volatile uint32_t gd32_scan_profile_adc_errors;
volatile uint32_t gd32_scan_profile_rgb_drops;
volatile uint32_t gd32_scan_profile_adc_fallbacks;
volatile uint32_t gd32_scan_profile_rgb_overlap;
volatile uint32_t gd32_scan_profile_rgb_completed_drops;
volatile uint32_t gd32_scan_profile_rgb_ambiguous;

enum {
    RGB_DIAGNOSTICS_VERSION = 1,
    RGB_DIAGNOSTICS_HEADER_SIZE = 4,
    RGB_DIAGNOSTICS_PAYLOAD_SIZE = RAW_EPSIZE - RGB_DIAGNOSTICS_HEADER_SIZE,
};

typedef struct {
    uint32_t frame;
    uint32_t started_at;
    uint32_t sampled_at;
    uint32_t latched_at;
    uint16_t load;
    uint16_t sequence;
} rgb_frame_metadata_t;

typedef struct {
    rgb_frame_metadata_t metadata;
    uint32_t adc_errors;
    uint32_t rgb_overlap;
    uint32_t rgb_completed_drops;
    uint32_t rgb_ambiguous;
    uint32_t rgb_drops;
    uint16_t row_masks[MATRIX_ROWS];
    uint16_t reserved;
    gd32_rgb_key_sample_t keys[GD32_RGB_KEY_COUNT];
} rgb_diagnostic_frame_t;

_Static_assert(RAW_EPSIZE == 32, "RGB diagnostics require 32-byte reports");
_Static_assert(sizeof(gd32_rgb_key_sample_t) == 8, "RGB diagnostics key sample layout changed");
_Static_assert(offsetof(rgb_diagnostic_frame_t, keys) == 52, "RGB diagnostics header layout changed");
_Static_assert(sizeof(rgb_diagnostic_frame_t) < 256U * RGB_DIAGNOSTICS_PAYLOAD_SIZE,
               "RGB diagnostic frames must fit a one-byte chunk index");

static rgb_frame_metadata_t live_rgb;
static rgb_diagnostic_frame_t frozen_rgb;
static uint8_t frozen_token;

void gd32_profile_rgb_drop(gd32_lighting_sample_t start, gd32_lighting_sample_t end,
                           uint32_t started_at, uint32_t sampled_at) {
    ++gd32_scan_profile_rgb_drops;
    const uint16_t transitions = end.sequence - start.sequence;
    if (transitions != 1 || (int32_t)(end.latched_at - started_at) < 0) {
        ++gd32_scan_profile_rgb_ambiguous;
    } else if (end.latched_at - started_at <= sampled_at - started_at) {
        ++gd32_scan_profile_rgb_overlap;
    } else {
        ++gd32_scan_profile_rgb_completed_drops;
    }
}

void gd32_profile_rgb_frame(const gd32_adc_frame_t *frame) {
    ++live_rgb.frame;
    live_rgb.started_at = frame->started_at;
    live_rgb.sampled_at = frame->sampled_at;
    live_rgb.latched_at = frame->lighting.latched_at;
    live_rgb.load = frame->lighting.load;
    live_rgb.sequence = frame->lighting.sequence;
}

void gd32_profile_rgb_receive(const uint8_t *data, uint8_t length) {
    if (length != RAW_EPSIZE || data[1] != RGB_DIAGNOSTICS_VERSION || !live_rgb.frame) return;

    const uint16_t offset = data[3] * RGB_DIAGNOSTICS_PAYLOAD_SIZE;
    if (offset >= sizeof(frozen_rgb)) return;
    if (!offset) {
        if (!gd32_matrix_rgb_keys(frozen_rgb.keys, frozen_rgb.row_masks)) return;
        frozen_token = data[2];
        frozen_rgb.metadata = live_rgb;
        frozen_rgb.adc_errors = gd32_scan_profile_adc_errors;
        frozen_rgb.rgb_overlap = gd32_scan_profile_rgb_overlap;
        frozen_rgb.rgb_completed_drops = gd32_scan_profile_rgb_completed_drops;
        frozen_rgb.rgb_ambiguous = gd32_scan_profile_rgb_ambiguous;
        frozen_rgb.rgb_drops = gd32_scan_profile_rgb_drops;
    }
    if (!frozen_rgb.metadata.frame || frozen_token != data[2]) return;

    const size_t remaining = sizeof(frozen_rgb) - offset;
    uint8_t reply[RAW_EPSIZE] = {GD32_RGB_DIAGNOSTICS_REPORT, RGB_DIAGNOSTICS_VERSION, data[2], data[3]};
    memcpy(reply + RGB_DIAGNOSTICS_HEADER_SIZE, (const uint8_t *)&frozen_rgb + offset,
           remaining < RGB_DIAGNOSTICS_PAYLOAD_SIZE ? remaining : RGB_DIAGNOSTICS_PAYLOAD_SIZE);
    raw_hid_send(reply, sizeof(reply));
}

void gd32_profile_record(uint8_t stage, uint32_t cycles) {
    volatile gd32_profile_stats_t *stats = &gd32_scan_profile[stage];
    ++stats->count;
    stats->total_cycles += cycles;
    if (stats->max_cycles < cycles) stats->max_cycles = cycles;

    const uint32_t us = cycles / (GD32_SYSCLK_HZ / 1000000U);
    uint32_t bucket = us;
    if (us >= 8) {
        const uint32_t exponent = 31U - __builtin_clz(us);
        const uint32_t quarter = (us >> (exponent - 2U)) & 3U;
        bucket = 8U + (exponent - 3U) * 4U + quarter;
    }
    if (bucket >= GD32_PROFILE_BUCKET_COUNT) bucket = GD32_PROFILE_BUCKET_COUNT - 1;
    ++stats->histogram[bucket];
}

void gd32_profile_frame(void) {
    static uint32_t last_frame;
    static bool seen_frame;
    const uint32_t now = DWT->CYCCNT;
    if (seen_frame) gd32_profile_record(GD32_PROFILE_FRAME_PERIOD, now - last_frame);
    last_frame = now;
    seen_frame = true;
}

// Wrap the QMK EEPROM journal entry points only in profiling builds.
wear_leveling_status_t __real_wear_leveling_write(uint32_t address, const void *data, size_t length);
wear_leveling_status_t __real_wear_leveling_erase(void);

wear_leveling_status_t __wrap_wear_leveling_write(uint32_t address, const void *data, size_t length) {
    GD32_PROFILE_START(start);
    const wear_leveling_status_t result = __real_wear_leveling_write(address, data, length);
    GD32_PROFILE_END(GD32_PROFILE_EEPROM, start);
    return result;
}

wear_leveling_status_t __wrap_wear_leveling_erase(void) {
    GD32_PROFILE_START(start);
    const wear_leveling_status_t result = __real_wear_leveling_erase();
    GD32_PROFILE_END(GD32_PROFILE_EEPROM, start);
    return result;
}
