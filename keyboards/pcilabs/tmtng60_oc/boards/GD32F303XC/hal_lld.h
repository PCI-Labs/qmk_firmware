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
// Override after the STM32F103 compatibility header's native clock checks.
#undef STM32_HCLK
#define STM32_HCLK GD32_SYSCLK_HZ
#undef STM32_PCLK1
#define STM32_PCLK1 GD32_APB1_HZ
#undef STM32_PCLK2
#define STM32_PCLK2 GD32_APB2_HZ
#undef STM32_TIMCLK1
#define STM32_TIMCLK1 GD32_TIMER1_HZ
#undef STM32_TIMCLK2
#define STM32_TIMCLK2 GD32_TIMER0_HZ
#undef STM32_PPRE1
#if GD32_CLOCK_PROFILE == 160
#    define STM32_PPRE1 STM32_PPRE1_DIV4
#else
#    define STM32_PPRE1 STM32_PPRE1_DIV2
#endif
#undef STM32_PPRE2
#define STM32_PPRE2 STM32_PPRE2_DIV2

#undef STM32_HAS_GPIOE
#undef STM32_HAS_GPIOF
#undef STM32_HAS_GPIOG
#define STM32_HAS_GPIOE FALSE
#define STM32_HAS_GPIOF FALSE
#define STM32_HAS_GPIOG FALSE
