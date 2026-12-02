// SPDX-License-Identifier: GPL-2.0-or-later
#include "hal.h"
#include "timer.h"
#include "keyboard.h"
#include "deferred_exec.h"
#include "ch.h"

void protocol_setup(void);
void protocol_pre_init(void);
void protocol_post_init(void);
void protocol_pre_task(void);
void protocol_post_task(void);
void raw_hid_task(void);
void console_task(void);

static uint32_t timer_origin;

_Static_assert(OSAL_ST_FREQUENCY == 1000, "QMK timers use milliseconds");
_Static_assert(sizeof(systime_t) == sizeof(uint32_t), "Timer must wrap at 32 bits");

void timer_init(void) {
    timer_clear();
}

void timer_clear(void) {
    timer_origin = osalOsGetSystemTimeX();
}

uint32_t timer_read32(void) {
    return osalOsGetSystemTimeX() - timer_origin;
}

uint16_t timer_read(void) {
    return (uint16_t)timer_read32();
}

uint32_t timer_elapsed32(uint32_t start) {
    return timer_read32() - start;
}

uint16_t timer_elapsed(uint16_t start) {
    return (uint16_t)(timer_read() - start);
}

void gd32_wait_us(uint32_t microseconds) {
    // Keep each DWT subtraction within a single CYCCNT wrap even for long delays.
    while (microseconds) {
        const uint32_t chunk = microseconds > 1000000U ? 1000000U : microseconds;
        const uint32_t cycles = chunk * (GD32_SYSCLK_HZ / 1000000U);
        const uint32_t start = DWT->CYCCNT;
        while ((uint32_t)(DWT->CYCCNT - start) < cycles) {}
        microseconds -= chunk;
    }
}

void gd32_wait_ms(uint32_t milliseconds) {
    if (!milliseconds) {
        gd32_wait_us(1);
        return;
    }
    const uint32_t start = timer_read32();
    while (timer_elapsed32(start) < milliseconds) {}
}

int main(void) {
    halInit();
    __enable_irq();
    protocol_setup();
    keyboard_setup();
    protocol_pre_init();
    keyboard_init();
    protocol_post_init();

    while (true) {
        protocol_pre_task();
        keyboard_task();
        protocol_post_task();
        raw_hid_task();
        console_task();
        deferred_exec_task();
        housekeeping_task();
    }
}
