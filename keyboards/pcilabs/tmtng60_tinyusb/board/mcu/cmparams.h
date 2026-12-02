// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#define CORTEX_MODEL 4
#define CORTEX_HAS_FPU 1
#define CORTEX_PRIORITY_BITS 4
#define CORTEX_NUM_VECTORS 72

#ifndef _FROM_ASM_
#    include "board.h"

// Reuse the peripheral layout and IRQ names, with the actual Cortex-M4 CMSIS core.
#    define __CORE_CM3_H_GENERIC
#    define __CORE_CM3_H_DEPENDANT
#    include <stdint.h>
#    define __I volatile const
#    define __O volatile
#    define __IO volatile
#    include "stm32f1xx.h"
#    undef __IO
#    undef __O
#    undef __I
#    undef __CORE_CM3_H_GENERIC
#    undef __CORE_CM3_H_DEPENDANT
#    undef __FPU_PRESENT
#    define __FPU_PRESENT CORTEX_HAS_FPU
#    define __CM4_REV 0x0001U
#    include "core_cm4.h"
#endif
