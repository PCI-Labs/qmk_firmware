/*
Copyright 2024 Mkass420 (@Mkass420)
SPDX-License-Identifier: GPL-2.0-or-later
*/
#pragma once
#include "pcilabs_common/pcilabs_config_common.h"
#define PCILABS_BOARD_ID 2
#define PCILABS_ADVANCED_KEYS
#define PCILABS_FIRMWARE_PATCH 4
#define PCILABS_MIN_APP_PATCH 2
#define USB_SERIAL_NUMBER_DYNAMIC
#define PCILABS_SAIKOU_IDENTITY
#define RAW_USAGE_PAGE 0xFF60
#define RAW_USAGE_ID 0x61
#define PCILABS_TRAVEL_TELEMETRY
#define PCILABS_GD32_LUT_CALIBRATION

#define MATRIX_ROWS 5
#define MATRIX_COLS 14

#ifdef JOYSTICK_ENABLE
#    define JOYSTICK_AXIS_COUNT 5
#    define JOYSTICK_BUTTON_COUNT 14
#endif

#define MUXES 4
#define MUX_PINS \
    { A4, A1, A2, A3 }
#define MUX_SELECTOR_BITS 4
#define MUX_SELECTOR_PINS \
    { B15, B14, B13, B12 }

#define MUX_CHANNELS (1 << MUX_SELECTOR_BITS)


#define DYNAMIC_KEYMAP_LAYER_COUNT 3
#define DYNAMIC_KEYMAP_MACRO_COUNT 0
#define DYNAMIC_KEYMAP_MACRO_EEPROM_SIZE 0

// Keep QMK's current 1 KiB EEPROM layout; RGB colors use a separate internal-flash sector.
#define WEAR_LEVELING_BACKING_SIZE 2048
#define WEAR_LEVELING_LOGICAL_SIZE 1024
#define PCILABS_PER_KEY_RGB_LED_COUNT 65

#define PCILABS_LAYERED_LIGHTING
#define RGB_MATRIX_DEFAULT_MODE RGB_MATRIX_CUSTOM_lighting_stack

#ifndef GD32_ADC_SYNC
#    define GD32_ADC_SYNC 0
#endif

#ifndef GD32_MUX_SETTLE_US
#    define GD32_MUX_SETTLE_US 2
#endif

// A 28.5-cycle acquisition reduces sensor noise measured with RGB active.
#ifndef GD32_ADC_SAMPLE_TIME
#    define GD32_ADC_SAMPLE_TIME 3
#endif

#ifdef GD32_SMA_SAMPLE_EXP
#    if GD32_SMA_SAMPLE_EXP < 3 || GD32_SMA_SAMPLE_EXP > 5
#        error "Use a moving average of 8, 16, or 32 samples"
#    endif
#    undef SMA_SAMPLE_EXP
#    define SMA_SAMPLE_EXP GD32_SMA_SAMPLE_EXP
#endif

#define WEAR_LEVELING_EFL_FLASH_SIZE (256 * 1024)
