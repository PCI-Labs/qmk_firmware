// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

// Select the F1-compatible FSDEV register and PMA layout. Board-specific
// clocks, interrupts and external pull-up are owned by gd32_usb.c.
#define CFG_TUSB_MCU OPT_MCU_STM32F1
#define CFG_TUSB_OS OPT_OS_NONE
#define CFG_TUSB_RHPORT0_MODE (OPT_MODE_DEVICE | OPT_MODE_FULL_SPEED)
#define CFG_TUD_ENDPOINT0_SIZE 64
#define CFG_TUD_INTERFACE_MAX 4
#define CFG_TUD_ENDPPOINT_MAX 6
#define CFG_TUD_HID 3
#define CFG_TUD_HID_EP_BUFSIZE 32
#define CFG_TUD_TASK_EVENTS_PER_RUN 8
