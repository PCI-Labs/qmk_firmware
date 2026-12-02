// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "analogkeys.h"
#include "quantum.h"

#ifndef PCILABS_GD32_LUT_CALIBRATION
void get_sensor_offsets(void);
#endif
void lut_init(void);

key_config_t pcilabs_key_config(const analog_key_t *key);
key_config_t pcilabs_effective_key_config(const analog_key_t *key);
void pcilabs_normalize_key_config(key_config_t *config);
void pcilabs_accept_key_config(analog_key_t *key, key_config_t config);
void pcilabs_restore_key_config(analog_key_t *key, key_config_t config);

static inline uint16_t pcilabs_switch_limit(const analog_key_t *key, key_config_t config) {
#ifdef PCILABS_GD32_LUT_CALIBRATION
    (void)config;
    return key->switch_travel ? key->switch_travel : 400;
#else
    (void)key;
    return switch_ranges[config.switch_type];
#endif
}

bool pcilabs_actuate(key_config_t config, rapid_trigger_state_t *state, bool down, uint16_t depth, uint16_t value, uint16_t range);
bool pcilabs_scan_key(analog_key_t *key, uint16_t depth, bool enabled);
bool pcilabs_key_can_rearm(key_config_t config, uint16_t depth, uint16_t range);
void pcilabs_apply_key_config_at_rest(analog_key_t *key);
void pcilabs_set_matrix_key(matrix_row_t *row, uint8_t col, bool down);
