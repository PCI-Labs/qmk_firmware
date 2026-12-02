// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <stdbool.h>
#include <stdint.h>

#define PCILABS_PROFILE_REPORT 0x14
#define PCILABS_LIGHTING_PRESET_REPORT 0x16
#ifdef PCILABS_ADVANCED_KEYS
void pcilabs_profiles_advanced_receive(const uint8_t *data, uint8_t length);
#endif
#define PCILABS_PROFILE_LIGHTING_BYTES (40 + 4 * (MATRIX_ROWS == 1 ? MATRIX_COLS : RGB_MATRIX_LED_COUNT))

void pcilabs_profiles_init(void);
bool pcilabs_profiles_enabled(void);
bool pcilabs_profiles_reset(void);
bool pcilabs_profiles_accept_settings(void);
bool pcilabs_profiles_presets_enabled(void);
void pcilabs_profiles_presets_receive(const uint8_t *data, uint8_t length);
void pcilabs_profiles_rgb_changed(void);
void pcilabs_profiles_receive(const uint8_t *data, uint8_t length);
bool pcilabs_profile_shortcut_active(uint8_t row, uint8_t col);
bool pcilabs_profile_key_event(uint16_t keycode, bool pressed);
uint16_t pcilabs_profile_get_keycode(uint8_t layer, uint8_t row, uint8_t col);
void pcilabs_profile_set_keycode(uint8_t layer, uint8_t row, uint8_t col, uint16_t keycode);
