// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <stdbool.h>
#include <stdint.h>

#define MOON_LIGHTING_VERSION 2
#define MOON_LIGHTING_LAYER_LIMIT 4

void pcilabs_lighting_track_key(uint8_t row, uint8_t col, bool active, uint16_t travel);
void pcilabs_lighting_stage_palette(const uint8_t *report, uint8_t length);
void pcilabs_lighting_snapshot(uint8_t *out);
bool pcilabs_lighting_apply(const uint8_t *report, uint8_t length);
