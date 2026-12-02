// SPDX-License-Identifier: GPL-2.0-or-later
#include "quantum.h"
#include "raw_hid.h"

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
#include "pcilabs_common/xinput_moon.h"

analog_key_t keys[MATRIX_ROWS][MATRIX_COLS];

typedef struct {
    mux_t position;
    uint8_t address;
    uint8_t mux;
    matrix_row_t mask;
    uint16_t zero_scaled;
    uint16_t span, gain, peak, peak_load;
    uint8_t peak_samples;
} scan_key_t;

static scan_key_t scan_keys[MUX_CHANNELS * MUXES];
static uint8_t scan_key_count;
static gd32_adc_frame_t frame;
static uint16_t lut_rest_adc[KS_20 + 1];
static uint8_t initial_samples;
static gd32_rest_table_t references;
static gd32_switch_table_t switch_settings;
static gd32_rest_table_t applied_references;
static int8_t applied_trim[MATRIX_ROWS][MATRIX_COLS];
static matrix_row_t wait_rest[MATRIX_ROWS];
static uint32_t last_valid_at;
static bool valid_rest;
static bool input_neutralized;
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
static uint8_t sample_index;
static uint16_t applied_load;

static bool switch_wizard_muted(uint8_t row, uint8_t col);
static bool switch_wizard_active(void);
static void initialize_switch_adc(void);
static void refresh_switch_scale(scan_key_t *scan_key, analog_key_t *key);
static uint16_t compensate_excursion(uint16_t excursion, switch_type_t type, uint16_t lighting_gain);

enum {
    REST_SAVE_IDLE_MS = 2000,
    REST_SAVE_RETRY_MS = 60000,
    INPUT_TIMEOUT_MS = 20,
    // At full travel the measured Latenpow span is about 730 ADC counts
    // with RGB dark, and about 630 counts in a bright single-color scene.
    TRAVEL_GAIN_START_ADC = 96,
    LATENPOW_TRAVEL_GAIN = 192,
    LED_TRAVEL_GAIN = 288,
};

static uint16_t filter_lighting_load(uint16_t load) {
    load_sum = load_sum - load_samples[sample_index] + load;
    load_samples[sample_index] = load;
    sample_index = (sample_index + 1) % SMA_SAMPLE_SIZE;
    return load_sum >> SMA_SAMPLE_EXP;
}

static void set_switch(analog_key_t *key, switch_type_t type, uint16_t rest) {
    key->switch_type = type;
    key->lut = &luts[type].values;
    key->offset = (int32_t)lut_rest_adc[type] - rest;
}

bool gd32_matrix_at_rest(void) {
    return valid_rest;
}

bool gd32_matrix_key_ready(uint8_t row, uint8_t col) {
    return !(wait_rest[row] & ((matrix_row_t)1 << col)) && !switch_wizard_muted(row, col);
}

void gd32_rest_housekeeping(void) {
    if (switch_wizard_active() || !save_pending || timer_elapsed32(pending_since) < REST_SAVE_IDLE_MS ||
        timer_elapsed32(last_activity) < REST_SAVE_IDLE_MS ||
        (attempted && timer_elapsed32(attempted_at) < REST_SAVE_RETRY_MS)) return;

    attempted = true;
    attempted_at = timer_read32();
    GD32_PROFILE_START(save_start);
    save_pending = !gd32_rest_save(references, switch_settings);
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

#ifdef GD32_SCAN_PROFILE
bool gd32_matrix_rgb_keys(gd32_rgb_key_sample_t samples[GD32_RGB_KEY_COUNT], uint16_t row_masks[MATRIX_ROWS]) {
    memset(row_masks, 0, MATRIX_ROWS * sizeof(*row_masks));
    for (uint8_t index = 0; index < scan_key_count; ++index) {
        const scan_key_t *scan_key = &scan_keys[index];
        row_masks[scan_key->position.row] |= scan_key->mask;
    }
    uint8_t row_starts[MATRIX_ROWS];
    uint8_t count = 0;
    for (uint8_t row = 0; row < MATRIX_ROWS; ++row) {
        row_starts[row] = count;
        count += __builtin_popcount(row_masks[row]);
    }
    if (count != GD32_RGB_KEY_COUNT) return false;

    const uint8_t slot = (sample_index + SMA_SAMPLE_SIZE - 1) % SMA_SAMPLE_SIZE;
    for (uint8_t index = 0; index < scan_key_count; ++index) {
        const scan_key_t *scan_key = &scan_keys[index];
        const mux_t pos = scan_key->position;
        const analog_key_t *key = &keys[pos.row][pos.col];
        const uint16_t previous_columns = row_masks[pos.row] & (scan_key->mask - 1U);
        const uint8_t id = row_starts[pos.row] + __builtin_popcount(previous_columns);

        uint16_t adc = key->SMA.buf[slot];
        if (key->lut) {
            if (key->switch_type == KS_20) adc |= GD32_RGB_KEY_KS20;
            if (key->down) adc |= GD32_RGB_KEY_DOWN;
            if (gd32_matrix_key_ready(pos.row, pos.col)) adc |= GD32_RGB_KEY_READY;
        }
        samples[id] = (gd32_rgb_key_sample_t){
            .adc_and_flags = adc,
            .filtered_adc = key->raw,
            .zero = key->lut ? scan_key->zero_scaled : 0,
            .depth = key->lut ? key->depth : 0,
        };
    }
    return true;
}
#endif

static bool prime_filter(void) {
    while (initial_samples < SMA_SAMPLE_SIZE) {
        if (!gd32_adc_read_frame(&frame, false)) return false;
        filter_lighting_load(frame.lighting.load);
        for (uint8_t index = 0; index < scan_key_count; ++index) {
            scan_key_t *scan_key = &scan_keys[index];
            const mux_t position = scan_key->position;
            analog_key_t *key = &keys[position.row][position.col];
            const uint16_t sample = frame.samples[scan_key->address][scan_key->mux];
            key->SMA.buf[initial_samples] = sample;
            key->SMA.sum += sample;
            if (initial_samples == SMA_SAMPLE_SIZE - 1) {
                key->raw = key->SMA.sum >> SMA_SAMPLE_EXP;
                const gd32_rest_reference_t *reference = &references[position.row][position.col];
                if (reference->rest[0].adc) {
                    set_switch(key, reference->type, reference->rest[0].adc);
                    applied_references[position.row][position.col] = *reference;
                    scan_key->zero_scaled = gd32_rest_zero_scaled(reference, load_sum >> SMA_SAMPLE_EXP);
                    wait_rest[position.row] |= scan_key->mask;
                }
                refresh_switch_scale(scan_key, key);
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
    gd32_rest_load(references, switch_settings);
    generate_lut();
    initialize_switch_adc();
    lut_rest_adc[latenpow] = distance_to_adc(0, latenpow);
    lut_rest_adc[KS_20] = distance_to_adc(0, KS_20);
    prime_filter();
    applied_load = load_sum >> SMA_SAMPLE_EXP;
    last_valid_at = timer_read32();
}

static inline uint16_t switch_adc_excursion(const analog_key_t *key, uint16_t zero, uint16_t lighting_gain) {
    const int32_t raw = key->SMA.sum * RT_DEPTH_SCALE >> SMA_SAMPLE_EXP;
    const int32_t excursion = key->switch_type == latenpow ? raw - zero : zero - raw;
    return excursion > 0 ? compensate_excursion(excursion, key->switch_type, lighting_gain) : 0;
}

static inline uint16_t switch_round_bottom(uint16_t depth, uint16_t limit) {
    const uint16_t tolerance = (limit == 400 * RT_DEPTH_SCALE ? 20 : 10) * RT_DEPTH_SCALE;
    const uint16_t start = limit - 2 * tolerance;
    if (depth <= start) return depth;
    if (depth >= limit - tolerance) return limit;
    return start + 2 * (depth - start);
}

static inline uint16_t travel_scaled(const analog_key_t *key, const scan_key_t *scan_key, uint16_t lighting_gain) {
    const uint32_t excursion = (uint32_t)switch_adc_excursion(key, scan_key->zero_scaled, lighting_gain) * scan_key->gain >> 12;
    const uint16_t adc = excursion / RT_DEPTH_SCALE;
    const uint16_t limit = key->switch_travel * RT_DEPTH_SCALE;
    const uint16_t *lut = *key->lut;
    if (adc >= LUT_VALUE_COUNT - 1) return limit;
    const int32_t step = (int32_t)lut[adc + 1] - lut[adc];
    const uint16_t depth = lut[adc] * RT_DEPTH_SCALE + step * (excursion % RT_DEPTH_SCALE);
    return switch_round_bottom(depth, limit);
}

static void update_zero(scan_key_t *scan_key, uint16_t load) {
    const mux_t pos = scan_key->position;
    scan_key->zero_scaled = gd32_rest_zero_scaled(&applied_references[pos.row][pos.col], load) +
                            applied_trim[pos.row][pos.col] * RT_DEPTH_SCALE;
}

#include "gd32_switch_calibration.inc"

static bool switch_wizard_active(void) {
    return wizard.id != 0;
}

static __attribute__((noinline)) void refresh_lighting_zeros(uint16_t load) {
    applied_load = load;
    for (uint8_t index = 0; index < scan_key_count; ++index) {
        scan_key_t *scan_key = &scan_keys[index];
        const mux_t pos = scan_key->position;
        if (applied_references[pos.row][pos.col].rest[1].adc) update_zero(scan_key, load);
    }
}

static __attribute__((noinline)) uint16_t calibrate_key(scan_key_t *scan_key, analog_key_t *key, uint16_t depth,
                                                        uint16_t load, uint16_t lighting_gain, uint16_t now) {
    const mux_t pos = scan_key->position;
    gd32_rest_tracker_t *tracker = &trackers[pos.row][pos.col];
    gd32_rest_reference_t *reference = &references[pos.row][pos.col];
    gd32_rest_reference_t *applied = &applied_references[pos.row][pos.col];
    int8_t *trim = &applied_trim[pos.row][pos.col];
    const bool down = key->down || (seen_down[pos.row] & scan_key->mask);
    seen_down[pos.row] &= ~scan_key->mask;
    if (switch_wizard_active() || (key->config_pending && (down || depth > RT_REST_DEPTH))) return depth;
    if (gd32_rest_observe(tracker, reference, key->raw, load, now, down)) {
        if (!save_pending) pending_since = now;
        save_pending = true;
    }
    if (!key->lut && tracker->zero) {
        // The first stroke can use its preceding rest sample as a provisional zero.
        set_switch(key, tracker->type, tracker->zero);
        refresh_switch_scale(scan_key, key);
        scan_key->zero_scaled = tracker->zero * RT_DEPTH_SCALE;
        depth = travel_scaled(key, scan_key, lighting_gain);
    }
    const bool confirmed_rest = tracker->idle && !tracker->stroke &&
                                (uint16_t)(now - tracker->still_since) >= GD32_REST_STABLE_MS;
    if (reference->rest[0].adc && (confirmed_rest || (!key->down && depth <= RT_REST_DEPTH)) &&
        (memcmp(applied, reference, sizeof(*applied)) || *trim != tracker->trim)) {
        *applied = *reference;
        *trim = tracker->trim;
        update_zero(scan_key, load);
        return travel_scaled(key, scan_key, lighting_gain);
    }
    return depth;
}

static __attribute__((noinline)) void refill_filter(void) {
    for (uint8_t i = 0; i < SMA_SAMPLE_SIZE; ++i) load_samples[i] = frame.lighting.load;
    load_sum = (uint32_t)frame.lighting.load * SMA_SAMPLE_SIZE;
    sample_index = 0;

    for (uint8_t index = 0; index < scan_key_count; ++index) {
        const scan_key_t *scan_key = &scan_keys[index];
        const mux_t pos = scan_key->position;
        analog_key_t *key = &keys[pos.row][pos.col];
        const uint16_t sample = frame.samples[scan_key->address][scan_key->mux];
        for (uint8_t i = 0; i < SMA_SAMPLE_SIZE; ++i) key->SMA.buf[i] = sample;
        key->SMA.sum = (uint32_t)sample * SMA_SAMPLE_SIZE;
    }
}

static bool input_missing(matrix_row_t *keyboard, matrix_row_t *physical) {
    valid_rest = false;
    last_activity = timer_read32();
    for (uint8_t index = 0; index < scan_key_count; ++index) {
        const mux_t pos = scan_keys[index].position;
        gd32_rest_interrupt(&trackers[pos.row][pos.col]);
    }
    if (input_neutralized || last_activity - last_valid_at < INPUT_TIMEOUT_MS) return false;

    input_neutralized = true;
    bool changed = false;
    for (uint8_t row = 0; row < MATRIX_ROWS; ++row) {
        changed |= keyboard[row] != 0;
        keyboard[row] = physical[row] = seen_down[row] = 0;
    }
    for (uint8_t index = 0; index < scan_key_count; ++index) {
        const scan_key_t *scan_key = &scan_keys[index];
        const mux_t pos = scan_key->position;
        analog_key_t *key = &keys[pos.row][pos.col];
        key->rt = (rapid_trigger_state_t){0};
        key->down = false;
        wait_rest[pos.row] |= scan_key->mask;
    }
    pcilabs_advanced_clear();
    gd32_xinput_neutralize();
    return changed;
}

bool matrix_scan_custom(matrix_row_t current_matrix[]) {
    static matrix_row_t physical_matrix[MATRIX_ROWS];
    GD32_PROFILE_START(adc_start);
    const bool frame_ready = prime_filter() && gd32_adc_read_frame(&frame, true);
    GD32_PROFILE_END(GD32_PROFILE_ADC, adc_start);
    switch_wizard_tick();
    if (!frame_ready) {
        for (uint8_t index = 0; index < scan_key_count; ++index) scan_keys[index].peak = 0;
        return input_missing(current_matrix, physical_matrix);
    }

    GD32_PROFILE_FRAME();
    GD32_PROFILE_START(matrix_start);
    matrix_row_t previous_matrix[MATRIX_ROWS];
    memcpy(previous_matrix, current_matrix, sizeof(previous_matrix));
    if (input_neutralized) {
        refill_filter();
        input_neutralized = false;
    }
    // The load and every sensor share the same slot of this accepted frame.
    const uint8_t slot = sample_index;
    const uint16_t load = filter_lighting_load(frame.lighting.load);
    if (load != applied_load) refresh_lighting_zeros(load);
    const uint16_t lighting_gain = (load * LED_TRAVEL_GAIN) >> GD32_LED_LOAD_SHIFT;
    const uint32_t now = timer_read32();
    last_valid_at = now;
    const bool poll = (uint16_t)((uint16_t)now - last_poll) >= GD32_REST_POLL_MS;
    if (poll) last_poll = now;
    valid_rest = true;
    bool settings_ready = false;

    for (uint8_t index = 0; index < scan_key_count; ++index) {
        scan_key_t *scan_key = &scan_keys[index];
        const mux_t position = scan_key->position;
        analog_key_t *key = &keys[position.row][position.col];
        matrix_row_t *row = &physical_matrix[position.row];
        const uint16_t sample = frame.samples[scan_key->address][scan_key->mux];
        key->SMA.sum = key->SMA.sum + sample - key->SMA.buf[slot];
        key->SMA.buf[slot] = sample;
        key->raw = key->SMA.sum >> SMA_SAMPLE_EXP;

        const matrix_row_t mask = scan_key->mask;
        uint16_t depth = key->lut ? travel_scaled(key, scan_key, lighting_gain) : 0;
        if (poll) depth = calibrate_key(scan_key, key, depth, load, lighting_gain, now);
        if (wizard.id && poll) {
            switch_wizard_arm(scan_key, key, depth, load);
            if (wizard.manual) switch_wizard_observe(scan_key, key, load, lighting_gain, now);
        }

        if ((wait_rest[position.row] & mask) && key->lut) {
            const key_config_t config = pcilabs_effective_key_config(key);
            if (pcilabs_key_can_rearm(config, depth, key->switch_travel) &&
                pcilabs_advanced_input_can_rearm(position.row, position.col, depth)) wait_rest[position.row] &= ~mask;
        }
        const bool waiting = (wait_rest[position.row] & mask) != 0;
        if (waiting || depth > RT_REST_DEPTH) valid_rest = false;
        if (!key->lut) {
            if (trackers[position.row][position.col].stroke) valid_rest = false;
            continue;
        }

        key->value = depth / RT_DEPTH_SCALE;
        const bool muted = switch_wizard_muted(position.row, position.col);
        if (switch_wizard_active() || waiting || key->config_pending) scan_key->peak = 0;
        else if (depth > RT_REST_DEPTH || scan_key->peak) track_switch_peak(scan_key, key, load, lighting_gain);
        const bool down = pcilabs_scan_key(key, depth, !waiting && !muted);
        settings_ready |= key->config_pending && !waiting && !down && depth <= RT_REST_DEPTH;
        if (down) {
            *row |= mask;
            seen_down[position.row] |= mask;
            valid_rest = false;
        } else {
            *row &= ~mask;
        }
        pcilabs_lighting_track_key(position.row, position.col, down, key->value);
    }
    GD32_PROFILE_RGB_FRAME(&frame);
    if (!valid_rest) last_activity = now;
    pcilabs_xinput_update(physical_matrix, current_matrix);
    pcilabs_advanced_scan(current_matrix, physical_matrix, now);
    if (settings_ready) {
        for (uint8_t index = 0; index < scan_key_count; ++index) {
            const mux_t pos = scan_keys[index].position;
            analog_key_t *key = &keys[pos.row][pos.col];
            if (key->config_pending && key->lut && gd32_matrix_key_ready(pos.row, pos.col) &&
                !pcilabs_advanced_input_down(pos.row, pos.col)) pcilabs_apply_key_config_at_rest(key);
        }
    }
    const bool changed = memcmp(previous_matrix, current_matrix, sizeof(previous_matrix)) != 0;
    GD32_PROFILE_END(GD32_PROFILE_MATRIX, matrix_start);
    return changed;
}
