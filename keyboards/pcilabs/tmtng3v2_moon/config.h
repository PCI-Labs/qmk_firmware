/*
Copyright 2024 Mkass420 (@Mkass420)
SPDX-License-Identifier: GPL-2.0-or-later
*/
#pragma once
#include "pcilabs_common/pcilabs_config_common.h"
#define PCILABS_BOARD_ID 5
#define USB_SERIAL_NUMBER_DYNAMIC
#define PCILABS_SERIAL_DESCRIPTOR
#define RAW_USAGE_PAGE 0xFF60
#define RAW_USAGE_ID 0x61
#define USB_POLLING_INTERVAL_MS 1
#define MATRIX_ROWS 1
#define MATRIX_COLS 3
#define MUXES 0
#define HALL_PINS \
    { A3, A2, A1 }

#define DYNAMIC_KEYMAP_LAYER_COUNT 3
#define PCILABS_TRAVEL_TELEMETRY
#define PCILABS_LAYERED_LIGHTING
#define RGB_MATRIX_MAXIMUM_BRIGHTNESS 127
#define RGB_MATRIX_DEFAULT_MODE RGB_MATRIX_CUSTOM_lighting_stack