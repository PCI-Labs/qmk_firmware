// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

// Compatibility for the few QMK peripheral helpers that use these names.
#include "osal.h"

#define CH_CFG_USE_MEMCORE FALSE
#define chSysLock osalSysLock
#define chSysUnlock osalSysUnlock
#define chSysGetStatusAndLockX osalSysGetStatusAndLockX
#define chSysRestoreStatusX osalSysRestoreStatusX
#define chSysHalt osalSysHalt

void gd32_wait_us(uint32_t microseconds);
void gd32_wait_ms(uint32_t milliseconds);

#define chThdSleepMicroseconds gd32_wait_us
#define chThdSleepMilliseconds gd32_wait_ms
