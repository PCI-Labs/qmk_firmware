// SPDX-License-Identifier: GPL-2.0-or-later
#include "gd32_scan_profile.h"
#include "wear_leveling.h"

volatile gd32_profile_stats_t gd32_scan_profile[GD32_PROFILE_STAGE_COUNT];
volatile uint32_t gd32_scan_profile_adc_errors;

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
