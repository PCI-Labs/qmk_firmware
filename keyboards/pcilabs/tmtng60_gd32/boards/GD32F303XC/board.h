// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#define BOARD_GD32F303XC
#define BOARD_NAME "PCI Labs TMTNG60 GD32F303xC"

#define GD32_SYSCLK_HZ 120000000
#define GD32_APB_CLOCK_HZ 60000000
#define GD32_USB_CLOCK_HZ 48000000
#define GD32_ADC_CLOCK_HZ 30000000

// ChibiOS register layouts for the compatible USB, GPIO, DMA and FMC blocks.
#define STM32F103xE
#define STM32_HSECLK 8000000
#define STM32_LSECLK 32768

// The board uses an external D+ pull-up on PA12, as in the Moon profile.
#define usb_lld_connect_bus(usbp) palSetPadMode(GPIOA, 12, PAL_MODE_INPUT)
#define usb_lld_disconnect_bus(usbp) do { \
    palClearPad(GPIOA, 12); \
    palSetPadMode(GPIOA, 12, PAL_MODE_OUTPUT_PUSHPULL); \
} while (0)

#ifndef _FROM_ASM_
#    ifdef __cplusplus
extern "C" {
#    endif
void boardInit(void);
#    ifdef __cplusplus
}
#    endif
#endif
