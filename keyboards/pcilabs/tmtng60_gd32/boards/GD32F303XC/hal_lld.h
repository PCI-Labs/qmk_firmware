// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#define STM32_DMA_REQUIRED
#include_next "hal_lld.h"

// ChibiOS uses these constants for its tick timer, USB, and realtime delays.
// The native clock tree is programmed in board.c.
#undef PLATFORM_NAME
#define PLATFORM_NAME BOARD_NAME
#undef STM32_PLLCLKOUT
#define STM32_PLLCLKOUT GD32_SYSCLK_HZ
#undef STM32_SYSCLK
#define STM32_SYSCLK GD32_SYSCLK_HZ
#undef STM32_USBCLK
#define STM32_USBCLK GD32_USB_CLOCK_HZ
#undef STM32_ADCCLK
#define STM32_ADCCLK GD32_ADC_CLOCK_HZ

#undef STM32_HAS_GPIOE
#undef STM32_HAS_GPIOF
#undef STM32_HAS_GPIOG
#define STM32_HAS_GPIOE FALSE
#define STM32_HAS_GPIOF FALSE
#define STM32_HAS_GPIOG FALSE
