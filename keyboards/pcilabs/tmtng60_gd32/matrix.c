// SPDX-License-Identifier: GPL-2.0-or-later
#include "quantum.h"

#include "advanced_keys.h"
#include "gd32_adc.h"
#include "gd32_calibration.h"
#include "gd32_lighting_load.h"
#include "gd32_scan_profile.h"
#include "moon_lighting.h"
#include "pcilabs_common/analogkeys.h"
#include "pcilabs_common/lut.h"
#include "pcilabs_common/multiplexer/multiplexer.h"
#include "pcilabs_common/scanfunctions.h"
#include "pcilabs_common/sma.h"
#include "pcilabs_common/xinput_moon.h"

analog_key_t keys[MATRIX_ROWS][MATRIX_COLS];

typedef struct {
    mux_t position;
    uint8_t address;
    uint8_t mux;
    matrix_row_t mask;
} scan_key_t;

static scan_key_t scan_keys[MUX_CHANNELS * MUXES];
static uint8_t scan_key_count;
static gd32_adc_frame_t frame;
static uint16_t lut_rest_adc[KS_20 + 1];
static uint8_t initial_samples;
static gd32_rest_table_t references;
static gd32_rest_tracker_t trackers[MATRIX_ROWS][MATRIX_COLS];
static matrix_row_t seen_down[MATRIX_ROWS];
static uint16_t last_poll;
static uint32_t last_activity;
static uint32_t pending_since;
static uint32_t attempted_at;
static bool save_pending;
static bool attempted;
static uint16_t load_samples[SMA_SAMPLE_SIZE];
static uint32_t load_sum;
static uint8_t load_index;

enum {
    REST_SAVE_IDLE_MS = 2000,
    REST_SAVE_RETRY_MS = 60000,
    // At full travel the measured Latenpow span is about 730 ADC counts
    // with RGB dark, and about 630 counts in a bright single-color scene.
    TRAVEL_GAIN_START_ADC = 96,
    LATENPOW_TRAVEL_GAIN = 192,
    LED_TRAVEL_GAIN = 288,
};

static uint16_t filtered_lighting_load(void) {
    const uint16_t load = gd32_lighting_load();
    load_sum = load_sum - load_samples[load_index] + load;
    load_samples[load_index] = load;
    load_index = (load_index + 1) % SMA_SAMPLE_SIZE;
    return load_sum >> SMA_SAMPLE_EXP;
}

static void set_switch(analog_key_t *key, switch_type_t type, uint16_t rest) {
    key->switch_type = type;
    key->lut = &luts[type].values;
    key->offset = (int32_t)lut_rest_adc[type] - rest;
}

void gd32_rest_housekeeping(void) {
    if (!save_pending || timer_elapsed32(pending_since) < REST_SAVE_IDLE_MS ||
        timer_elapsed32(last_activity) < REST_SAVE_IDLE_MS ||
        (attempted && timer_elapsed32(attempted_at) < REST_SAVE_RETRY_MS)) return;

    attempted = true;
    attempted_at = timer_read32();
    GD32_PROFILE_START(save_start);
    save_pending = !gd32_rest_save(references);
    GD32_PROFILE_END(GD32_PROFILE_REST_FLASH, save_start);
}

static void init_scan_keys(void) {
    scan_key_count = 0;
    for (uint8_t step = 0; step < MUX_CHANNELS; ++step) {
        const uint8_t address = gd32_mux_address(step);
        for (uint8_t mux = 0; mux < MUXES; ++mux) {
            const mux_t position = mux_index[mux][address];
            if (position.row >= MATRIX_ROWS || position.col >= MATRIX_COLS) continue;
            scan_keys[scan_key_count++] = (scan_key_t){
                .position = position,
                .address = address,
                .mux = mux,
                .mask = (matrix_row_t)1 << position.col,
            };
        }
    }
}

static bool prime_filter(void) {
    while (initial_samples < SMA_SAMPLE_SIZE) {
        if (!gd32_adc_read_frame(frame, false)) return false;
        for (uint8_t index = 0; index < scan_key_count; ++index) {
            const scan_key_t *scan_key = &scan_keys[index];
            const mux_t position = scan_key->position;
            analog_key_t *key = &keys[position.row][position.col];
            const uint16_t sample = frame[scan_key->address][scan_key->mux];
            key->SMA.buf[initial_samples] = sample;
            key->SMA.sum += sample;
            if (initial_samples == SMA_SAMPLE_SIZE - 1) {
                key->raw = key->SMA.sum >> SMA_SAMPLE_EXP;
                const gd32_rest_reference_t *reference = &references[position.row][position.col];
                if (reference->rest[0].adc) {
                    set_switch(key, reference->type, reference->rest[0].adc);
                }
            }
        }
        ++initial_samples;
    }
    return true;
}

void matrix_init_custom(void) {
    gd32_lighting_blank_at_startup();
    gd32_adc_init();
    init_scan_keys();
    gd32_rest_load(references);
    generate_lut();
    lut_rest_adc[latenpow] = distance_to_adc(0, latenpow);
    lut_rest_adc[KS_20] = distance_to_adc(0, KS_20);
    prime_filter();
}

bool matrix_scan_custom(matrix_row_t current_matrix[]) {
    static matrix_row_t physical_matrix[MATRIX_ROWS];
    GD32_PROFILE_START(adc_start);
    const bool frame_ready = prime_filter() && gd32_adc_read_frame(frame, true);
    GD32_PROFILE_END(GD32_PROFILE_ADC, adc_start);
    if (!frame_ready) {
        GD32_PROFILE_ADC_ERROR();
        for (uint8_t row = 0; row < MATRIX_ROWS; ++row) {
            for (uint8_t col = 0; col < MATRIX_COLS; ++col) {
                gd32_rest_interrupt(&trackers[row][col]);
            }
        }
        last_activity = timer_read32();
        return false;
    }

    GD32_PROFILE_FRAME();
    GD32_PROFILE_START(matrix_start);
    matrix_row_t previous_matrix[MATRIX_ROWS];
    memcpy(previous_matrix, current_matrix, sizeof(previous_matrix));
    const uint16_t load = filtered_lighting_load();
    const uint16_t lighting_gain = (load * LED_TRAVEL_GAIN) >> GD32_LED_LOAD_SHIFT;
    const uint32_t now = timer_read32();
    const bool poll = (uint16_t)((uint16_t)now - last_poll) >= GD32_REST_POLL_MS;
    if (poll) last_poll = now;
    bool busy = false;

    for (uint8_t index = 0; index < scan_key_count; ++index) {
        const scan_key_t *scan_key = &scan_keys[index];
        const mux_t position = scan_key->position;
        analog_key_t *key = &keys[position.row][position.col];
        matrix_row_t *row = &physical_matrix[position.row];
        key->raw = frame[scan_key->address][scan_key->mux];
        SMA_filter(key);
        const matrix_row_t mask = scan_key->mask;
        if (poll) {
            gd32_rest_tracker_t *tracker = &trackers[position.row][position.col];
            gd32_rest_reference_t *reference = &references[position.row][position.col];
            const bool down = ((*row | seen_down[position.row]) & mask) != 0;
            seen_down[position.row] &= ~mask;
            if (gd32_rest_observe(tracker, reference, key->raw, load, now, down)) {
                if (!save_pending) pending_since = now;
                save_pending = true;
            }
            if (tracker->zero) set_switch(key, tracker->type, tracker->zero);
        }
        if (!key->lut) continue;

        const uint16_t resting = lut_rest_adc[key->switch_type];
        const int32_t delta = key->raw + key->offset - resting;
        const bool rising = key->switch_type == latenpow;
        int32_t excursion = rising ? delta : -delta;
        // Keep the region around rest on the original LUT. Once the
        // switch travels farther, compensate for the measured span loss.
        if (excursion > TRAVEL_GAIN_START_ADC) {
            const uint16_t gain = lighting_gain + (rising ? LATENPOW_TRAVEL_GAIN : 0);
            excursion += ((excursion - TRAVEL_GAIN_START_ADC) * gain) >> GD32_LED_LOAD_SHIFT;
        }
        key->value = excursion <= 0 ? 0 : (*key->lut)[MIN(excursion, LUT_VALUE_COUNT - 1)];
        matrix_read_mode_array[key->mode](row, position.col, key);
        const bool down = (*row & mask) != 0;
        if (down) seen_down[position.row] |= mask;
        busy |= down;
        pcilabs_lighting_track_key(position.row, position.col, down, key->value);
    }
    if (busy) last_activity = now;
    pcilabs_xinput_update(physical_matrix, current_matrix);
    pcilabs_advanced_scan(current_matrix, physical_matrix, now);
    const bool changed = memcmp(previous_matrix, current_matrix, sizeof(previous_matrix)) != 0;
    GD32_PROFILE_END(GD32_PROFILE_MATRIX, matrix_start);
    return changed;
}
