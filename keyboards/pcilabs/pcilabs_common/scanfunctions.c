/*
Copyright 2023 RephlexZero (@RephlexZero)
Copyright 2024 Mkass420 (@Mkass420)
SPDX-License-Identifier: GPL-2.0-or-later
*/
#include "scanfunctions.h"
#include <stdint.h>
#include <string.h>
#include "config.h"
#include "lut.h"
#include "printf.h"
#include "custom_analog.h"
#include "analogkeys.h"

void lut_init(void) {
    for (uint8_t row = 0; row < MATRIX_ROWS; row++) {
        for (uint8_t col = 0; col < MATRIX_COLS; col++) {
            analog_key_t *key = &keys[row][col];
            key->lut          = &luts[key->switch_type].values;
        }
    }
}

#ifndef PCILABS_GD32_LUT_CALIBRATION
void get_sensor_offsets(void) {
    matrix_scan();
    for (uint8_t row = 0; row < MATRIX_ROWS; row++) {
        for (uint8_t col = 0; col < MATRIX_COLS; col++) {
            analog_key_t *key = &keys[row][col];
            const uint16_t rest_adc_value = distance_to_adc(0, key->switch_type);
            const int32_t selection_offset = (int32_t)rest_adc_value - key->raw;
            if (selection_offset < -230) {
                key->switch_type = latenpow;
            } else if (selection_offset > -200) {
                key->switch_type = KS_20;
            }
            key->offset = (int32_t)distance_to_adc(0, key->switch_type) - key->raw;
            key->lut = &luts[key->switch_type].values;
        }
    }
}
#endif

static rapid_trigger_config_t rapid_config(key_config_t config) {
    return (rapid_trigger_config_t){
        .actuation = config.actuation_point,
        .press = config.press_sensitivity,
        .release = config.release_sensitivity,
        .deadzone = config.deadzone,
        .continuous = config.mode == continuous_dynamic_actuation,
    };
}

void pcilabs_normalize_key_config(key_config_t *config) {
    config->mode = pcilabs_base_mode(config->mode);
    if (config->switch_type > KS_20) config->switch_type = KS_20;
    if (config->mode == static_actuation) return;
    rapid_trigger_config_t rt = rapid_config(*config);
#ifdef PCILABS_GD32_LUT_CALIBRATION
    rapid_trigger_normalize(&rt, 1023);
#else
    rapid_trigger_normalize(&rt, switch_ranges[config->switch_type]);
#endif
    config->actuation_point = rt.actuation;
    config->press_sensitivity = rt.press;
    config->release_sensitivity = rt.release;
}

key_config_t pcilabs_key_config(const analog_key_t *key) {
    key_config_t config;
    memcpy(config.config_raw, key->config_raw, sizeof(config));
#ifdef PCILABS_GD32_LUT_CALIBRATION
    if (!key->lut) config.switch_type = KS_20;
#endif
    pcilabs_normalize_key_config(&config);
#ifdef PCILABS_GD32_LUT_CALIBRATION
    config.switch_type = key->switch_type;
#endif
    return config;
}

key_config_t pcilabs_effective_key_config(const analog_key_t *key) {
    if (!key->config_pending) return pcilabs_key_config(key);
    key_config_t config = key->previous_config;
#ifdef PCILABS_GD32_LUT_CALIBRATION
    config.switch_type = key->switch_type;
#endif
    pcilabs_normalize_key_config(&config);
    return config;
}

static void apply_key_config(analog_key_t *key, switch_type_t previous_type) {
    key->config_pending = false;
    key->rt = (rapid_trigger_state_t){0};
#ifndef PCILABS_GD32_LUT_CALIBRATION
    if (key->lut && key->switch_type != previous_type) {
        key->lut = &luts[key->switch_type].values;
        key->offset = (int32_t)distance_to_adc(0, key->switch_type) - key->raw;
    }
#else
    (void)previous_type;
#endif
}

void pcilabs_accept_key_config(analog_key_t *key, key_config_t config) {
    const key_config_t desired = pcilabs_key_config(key);
    const key_config_t effective = pcilabs_effective_key_config(key);
#ifdef PCILABS_GD32_LUT_CALIBRATION
    if (!key->lut) config.switch_type = KS_20;
#endif
    pcilabs_normalize_key_config(&config);
#ifdef PCILABS_GD32_LUT_CALIBRATION
    config.switch_type = key->switch_type;
#endif
    if (!memcmp(config.config_raw, desired.config_raw, sizeof(config))) return;

    memcpy(key->config_raw, config.config_raw, sizeof(config));
#ifdef PCILABS_GD32_LUT_CALIBRATION
    if (key->down || key->depth > RT_REST_DEPTH || effective.mode != static_actuation || config.mode != static_actuation) {
#else
    if (effective.mode != static_actuation || config.mode != static_actuation) {
#endif
        key->previous_config = effective;
        key->config_pending = true;
        return;
    }
    apply_key_config(key, effective.switch_type);
}

void pcilabs_restore_key_config(analog_key_t *key, key_config_t config) {
    const switch_type_t previous_type = key->switch_type;
#ifdef PCILABS_GD32_LUT_CALIBRATION
    // Preserve thresholds for either switch until the GD32 scanner detects its type.
    config.switch_type = KS_20;
#endif
    pcilabs_normalize_key_config(&config);
#ifdef PCILABS_GD32_LUT_CALIBRATION
    config.switch_type = previous_type;
#endif
    memcpy(key->config_raw, config.config_raw, sizeof(config));
    key->down = false;
    apply_key_config(key, previous_type);
}

bool pcilabs_actuate(key_config_t config, rapid_trigger_state_t *state, bool down, uint16_t depth, uint16_t value, uint16_t range) {
#ifdef PCILABS_GD32_LUT_CALIBRATION
    config.actuation_point = MIN(config.actuation_point, range);
#endif
    if (config.mode == static_actuation) {
        if (down) return value > MAX(config.actuation_point - config.release_hysteresis, 0);
        return value >= MIN(config.actuation_point + config.press_hysteresis, range);
    }
    const rapid_trigger_config_t rt = rapid_config(config);
    return rapid_trigger_step(state, &rt, depth, range);
}

bool pcilabs_scan_key(analog_key_t *key, uint16_t depth, bool enabled) {
    key->depth = depth;
    if (!enabled) return false;

    // An idle key below both its configured point and the shortest switch's
    // limit cannot actuate. Leave packed config decoding to active keys.
    if (!key->config_pending && !key->down && key->rt.phase == RT_IDLE &&
        depth < key->actuation_point * RT_DEPTH_SCALE &&
#ifdef PCILABS_GD32_LUT_CALIBRATION
        depth < (key->switch_travel ? key->switch_travel : 400) * RT_DEPTH_SCALE) return false;
#else
        depth < switch_ranges[latenpow] * RT_DEPTH_SCALE) return false;
#endif

    const key_config_t config = pcilabs_effective_key_config(key);
    key->down = pcilabs_actuate(config, &key->rt, key->down, depth, key->value, pcilabs_switch_limit(key, config));
    return key->down;
}

bool pcilabs_key_can_rearm(key_config_t config, uint16_t depth, uint16_t range) {
    uint16_t actuation = config.actuation_point;
#ifdef PCILABS_GD32_LUT_CALIBRATION
    actuation = MIN(actuation, range);
#endif
    if (config.mode == static_actuation) {
        if (!depth) return true;
        actuation = MIN(actuation + config.press_hysteresis, range);
    }
    return rapid_trigger_can_rearm(depth, actuation);
}

void pcilabs_apply_key_config_at_rest(analog_key_t *key) {
    const key_config_t config = pcilabs_key_config(key);
    if (key->config_pending && !key->down && pcilabs_key_can_rearm(config, key->depth, pcilabs_switch_limit(key, config))) {
        apply_key_config(key, key->previous_config.switch_type);
    }
}

void pcilabs_set_matrix_key(matrix_row_t *row, uint8_t col, bool down) {
    const matrix_row_t bit = (matrix_row_t)1 << col;
    if (down) *row |= bit;
    else *row &= ~bit;
}
