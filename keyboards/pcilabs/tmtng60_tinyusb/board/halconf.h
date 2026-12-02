// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

// The board scanner owns both ADCs directly.
#define HAL_USE_ADC FALSE

#ifdef PCILABS_GD32_TINYUSB
#    define HAL_USE_USB FALSE
#    define HAL_USE_SERIAL_USB FALSE
#endif

#include_next <halconf.h>
