/*
Copyright 2023 RephlexZero (@RephlexZero)
Copyright 2024 Mkass420 (@Mkass420)
SPDX-License-Identifier: GPL-2.0-or-later
*/
#include <math.h>
#include <stdint.h>
#include "config.h"
#include <stdlib.h>
#include "lut.h"
#include "util.h"
#ifdef PCILABS_GD32_FLOAT_LUT
#    define LUT_CONSTANT(value) value##f
#    define lut_exp expf
#    define lut_log logf
#else
#    include "printf.h"
#    define LUT_CONSTANT(value) value
#    define lut_exp exp
#    define lut_log log
#endif

lut_t luts[] = {
    [latenpow] = {
        .a = LUT_CONSTANT(0.200347233351), .b = LUT_CONSTANT(0.00609446727442),
        .c = LUT_CONSTANT(6.01110608723), .d = LUT_CONSTANT(1973.74076395),
    },
   // [KS_20]    = {.a = 5081.9120615, .b = -0.00594582173114, .c = -694.612151258, .d = 2959.65282546}
   //[latenpow]    = {.a = 16654600.6755, .b = -0.00955994866577, .c = -1278.75103145, .d = 16652478.4163},
  //255 [KS_20]    = {.a = 16654600.6755, .b = -0.00955994866577, .c = -1278.75103145, .d = 16652478.4163}
    [KS_20] = {
        .a = LUT_CONSTANT(5081.9120615), .b = LUT_CONSTANT(-0.00594582173114),
        .c = LUT_CONSTANT(-694.612151258), .d = LUT_CONSTANT(2959.65282546),
    },
};

uint16_t distance_to_adc(uint8_t distance, switch_type_t sw) {
    lut_scalar_t value;
    if (sw == latenpow) {
        value = luts[sw].a * lut_exp(luts[sw].b * distance + luts[sw].c) + luts[sw].d;
    } else if (sw == KS_20) {
        value = luts[sw].a * (1 - lut_exp(-luts[sw].b * (distance + luts[sw].c))) - luts[sw].d;
    } else {
        return 0;
    }
    return (uint16_t)MAX(0, MIN(value, ADC_RESOLUTION_MAX));
}

uint16_t adc_to_distance(uint16_t adc, switch_type_t sw) {
    lut_scalar_t value;
    if (sw == latenpow) {
        const lut_scalar_t ratio = (adc - luts[sw].d) / luts[sw].a;
#ifdef PCILABS_GD32_FLOAT_LUT
        if (ratio <= 0) return 0;
#endif
        value = (lut_log(ratio) - luts[sw].c) / luts[sw].b;
    } else if (sw == KS_20) {
        const lut_scalar_t ratio = 1 - (adc + luts[sw].d) / luts[sw].a;
#ifdef PCILABS_GD32_FLOAT_LUT
        if (ratio <= 0) return 0;
#endif
        value = lut_log(ratio) / -luts[sw].b - luts[sw].c;
    } else {
        return 0;
    }
    return (uint16_t)MAX(0, MIN(value, switch_ranges[sw]));
}

void generate_lut(void) {
    for (switch_type_t sw = latenpow; sw <= KS_20; ++sw) {
#ifdef PCILABS_GD32_FLOAT_LUT
        // GD32 only looks up positive travel from rest. Both switch curves saturate
        // before the end of this range, so further travel uses the last entry.
        const int32_t rest = distance_to_adc(0, sw);
        for (int32_t excursion = 0; excursion < LUT_VALUE_COUNT; ++excursion) {
            const int32_t adc = rest + (sw == latenpow ? excursion : -excursion);
            luts[sw].values[excursion] = adc_to_distance(MAX(0, MIN(adc, (ADC_RESOLUTION_MAX) - 1)), sw);
        }
#else
        for (uint16_t i = 0; i < LUT_VALUE_COUNT; i++) {
            printf("%d ", adc_to_distance(i, sw));
            luts[sw].values[i] = adc_to_distance(i, sw);
        }
        printf("/n/n/n");
#endif
    }
}
