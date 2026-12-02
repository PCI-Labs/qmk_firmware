// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "matrix.h"

#define PCILABS_XINPUT_ENABLED 0x01
#define PCILABS_XINPUT_KEEP_TYPING 0x02
#define PCILABS_XINPUT_MODE_MASK 0x03
#define PCILABS_XINPUT_EEPROM_TAG 0xA0
#define PCILABS_XINPUT_LAST_TARGET 26

#ifdef PCILABS_GD32_LUT_CALIBRATION
void gd32_xinput_neutralize(void);
#endif
uint8_t pcilabs_xinput_mode(void);
void pcilabs_xinput_load_mode(uint8_t mode);
void pcilabs_xinput_set_mode(uint8_t mode);
void pcilabs_xinput_set_targets(const uint8_t *entries, uint8_t count);
void pcilabs_xinput_update(const matrix_row_t *physical, matrix_row_t *keyboard);
