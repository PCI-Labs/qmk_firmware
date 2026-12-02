// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

// Use Cortex SysTick for the 32-bit ChibiOS timebase. GD32 Timer1 is 16-bit.
#define CH_CFG_ST_TIMEDELTA 0

#include_next <chconf.h>
