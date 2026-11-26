// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "../../../platforms/chibios/boards/STM32_F103_STM32DUINO/configs/mcuconf.h"

// The remaining settings describe the compatible ChibiOS peripheral drivers.
#undef STM32_NO_INIT
#define STM32_NO_INIT TRUE

// GD32F303xC has one bank of 128 physically erasable 2 KiB pages.
#define STM32_FLASH_SECTORS_PER_BANK 128
