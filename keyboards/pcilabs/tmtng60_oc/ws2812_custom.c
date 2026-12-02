// SPDX-License-Identifier: GPL-2.0-or-later
#include "hal.h"
#include "gpio.h"
#include "wait.h"
#include "ws2812.h"
#include "gd32_lighting_load.h"
#include "gd32_scan_profile.h"

#define TIMER_CLOCK_MHZ (STM32_TIMCLK2 / 1000000U)
#define DWT_CLOCK_MHZ (GD32_SYSCLK_HZ / 1000000U)
_Static_assert(STM32_TIMCLK2 == GD32_TIMER0_HZ, "Unexpected RGB timer clock");
#define PULSE_TICKS(ns) (((ns) * TIMER_CLOCK_MHZ + 500U) / 1000U)
#define RESET_SLOTS ((WS2812_TRST_US * 1000U + WS2812_TIMING - 1U) / WS2812_TIMING + 2U)

enum {
    WS2812_PERIOD = PULSE_TICKS(WS2812_TIMING),
    WS2812_ZERO = PULSE_TICKS(WS2812_T0H),
    WS2812_ONE = PULSE_TICKS(WS2812_T1H),
    WS2812_FRAME_SLOTS = WS2812_LED_COUNT * 24U + RESET_SLOTS,
    // Keep dense multichannel effects within the measured single-color load.
    WS2812_LOAD_LIMIT = WS2812_LED_COUNT * RGB_MATRIX_MAXIMUM_BRIGHTNESS,
};

_Static_assert(WS2812_PERIOD > WS2812_ONE && WS2812_ONE > WS2812_ZERO && WS2812_ZERO > 0, "Invalid LED pulse timing");
_Static_assert(WS2812_ONE <= UINT8_MAX, "LED pulse exceeds the PWM buffer width");
_Static_assert(WS2812_FRAME_SLOTS <= UINT16_MAX, "LED frame exceeds one DMA transfer");

typedef struct {
    uint8_t pulse[WS2812_FRAME_SLOTS];
    uint16_t count;
    uint16_t load;
} ws2812_frame_t;

static const stm32_dma_stream_t *led_dma;
static ws2812_frame_t frames[2];
static uint8_t active_buffer;
static bool transmitting;
static bool pending;
static bool recovering;
static uint32_t error_at;
static volatile uint32_t latched_frame;
#ifdef GD32_SCAN_PROFILE
static volatile uint32_t latched_at;
#endif

gd32_lighting_sample_t gd32_lighting_sample(void) {
#ifdef GD32_SCAN_PROFILE
    uint32_t frame;
    uint32_t timestamp;
    // Both values are published by the same DMA interrupt.
    do {
        frame = latched_frame;
        timestamp = latched_at;
    } while (frame != latched_frame);
    return (gd32_lighting_sample_t){.sequence = frame >> 16, .load = (uint16_t)frame, .latched_at = timestamp};
#else
    const uint32_t frame = latched_frame;
    return (gd32_lighting_sample_t){.sequence = frame >> 16, .load = (uint16_t)frame};
#endif
}

static void start_frame_i(uint8_t index) {
    ws2812_frame_t *frame = &frames[index];
    active_buffer = index;
    transmitting = true;
    pending = false;

    TIM1->DIER = 0;
    TIM1->CCR1 = 0;
    TIM1->EGR = TIM_EGR_UG;

    dmaStreamSetMemory0(led_dma, frame->pulse);
    dmaStreamSetTransactionSize(led_dma, frame->count);
    // DMA zero-extends each byte to the timer's 16-bit compare value.
    dmaStreamSetMode(led_dma, STM32_DMA_CR_PL(1) | STM32_DMA_CR_DIR_M2P |
                              STM32_DMA_CR_PSIZE_HWORD | STM32_DMA_CR_MSIZE_BYTE |
                              STM32_DMA_CR_MINC | STM32_DMA_CR_TCIE | STM32_DMA_CR_TEIE);
    __DMB();
    dmaStreamEnable(led_dma);
    TIM1->DIER = TIM_DIER_UDE;
    TIM1->CR1 = TIM_CR1_ARPE | TIM_CR1_CEN;
}

static void led_dma_complete(void *arg, uint32_t flags) {
    (void)arg;
    osalSysLockFromISR();
    TIM1->DIER = 0;
    TIM1->CR1 = TIM_CR1_ARPE;
    dmaStreamDisable(led_dma);
    TIM1->CCR1 = 0;
    TIM1->EGR = TIM_EGR_UG;
    transmitting = false;

    if (flags & STM32_DMA_ISR_TEIF) {
        pending = false;
        recovering = true;
        error_at = DWT->CYCCNT;
    } else {
        const uint32_t sequence = (latched_frame >> 16) + 1;
#ifdef GD32_SCAN_PROFILE
        latched_at = DWT->CYCCNT;
#endif
        latched_frame = (sequence << 16) | frames[active_buffer].load;
        if (pending) start_frame_i(active_buffer ^ 1U);
    }
    osalSysUnlockFromISR();
}

void ws2812_init(void) {
    if (led_dma != NULL) return;

    // GD32 PA8/TIMER0_CH0. Its update request uses DMA0 CH4 (STM32 DMA1 stream 5).
    palClearLine(WS2812_DI_PIN);
    palSetLineMode(WS2812_DI_PIN, PAL_MODE_OUTPUT_PUSHPULL);
    led_dma = dmaStreamAlloc(STM32_DMA_STREAM_ID(1, 5), 6, led_dma_complete, NULL);
    if (led_dma == NULL) return;

    rccEnableTIM1(false);
    rccResetTIM1();
    TIM1->CR1 = TIM_CR1_ARPE;
    TIM1->PSC = 0;
    TIM1->ARR = WS2812_PERIOD - 1U;
    TIM1->CCMR1 = TIM_CCMR1_OC1PE | TIM_CCMR1_OC1M_1 | TIM_CCMR1_OC1M_2;
    TIM1->CCER = TIM_CCER_CC1E;
    TIM1->BDTR = TIM_BDTR_MOE;
    TIM1->EGR = TIM_EGR_UG;
    dmaStreamSetPeripheral(led_dma, &TIM1->CCR1);
    palSetLineMode(WS2812_DI_PIN, PAL_MODE_STM32_ALTERNATE_PUSHPULL);
}

void gd32_lighting_blank_at_startup(void) {
    // The LEDs keep their latched colors across an MCU reset. Clear the
    // previous frame before measuring the dark resting ADC values.
    ws2812_init();
    if (led_dma == NULL) return;

    rgb_led_t dark[WS2812_LED_COUNT] = {0};
    ws2812_setleds(dark, WS2812_LED_COUNT);
    wait_us((WS2812_FRAME_SLOTS * WS2812_TIMING + 999U) / 1000U + 2000U);
}

static uint8_t *encode_byte(uint8_t *pulse, uint8_t color) {
    for (uint8_t mask = 0x80U; mask; mask >>= 1) {
        *pulse++ = (color & mask) ? WS2812_ONE : WS2812_ZERO;
    }
    return pulse;
}

void ws2812_setleds(rgb_led_t *leds, uint16_t count) {
    if (led_dma == NULL) return;
    if (count > WS2812_LED_COUNT) count = WS2812_LED_COUNT;

    GD32_PROFILE_START(encode_start);
    uint32_t load = 0;
    for (uint16_t led = 0; led < count; ++led) {
        load += leds[led].r + leds[led].g + leds[led].b;
    }
    const uint16_t scale = load > WS2812_LOAD_LIMIT ?
        WS2812_LOAD_LIMIT * GD32_LED_LOAD_ONE / load : GD32_LED_LOAD_ONE;

    osalSysLock();
    pending = false;
    const uint8_t index = active_buffer ^ 1U;
    osalSysUnlock();

    ws2812_frame_t *frame = &frames[index];
    uint8_t *pulse = frame->pulse;
    uint32_t encoded_load = 0;
    for (uint16_t led = 0; led < count; ++led) {
        const uint8_t r = (leds[led].r * scale) >> GD32_LED_LOAD_SHIFT;
        const uint8_t g = (leds[led].g * scale) >> GD32_LED_LOAD_SHIFT;
        const uint8_t b = (leds[led].b * scale) >> GD32_LED_LOAD_SHIFT;
        encoded_load += r + g + b;
#if WS2812_BYTE_ORDER == WS2812_BYTE_ORDER_GRB
        pulse = encode_byte(pulse, g);
        pulse = encode_byte(pulse, r);
        pulse = encode_byte(pulse, b);
#elif WS2812_BYTE_ORDER == WS2812_BYTE_ORDER_RGB
        pulse = encode_byte(pulse, r);
        pulse = encode_byte(pulse, g);
        pulse = encode_byte(pulse, b);
#elif WS2812_BYTE_ORDER == WS2812_BYTE_ORDER_BGR
        pulse = encode_byte(pulse, b);
        pulse = encode_byte(pulse, g);
        pulse = encode_byte(pulse, r);
#else
#    error Unsupported WS2812 byte order
#endif
    }
    for (uint16_t slot = 0; slot < RESET_SLOTS; ++slot) *pulse++ = 0;
    frame->count = pulse - frame->pulse;
    frame->load = encoded_load * GD32_LED_LOAD_ONE / WS2812_LOAD_LIMIT;
    GD32_PROFILE_END(GD32_PROFILE_RGB_ENCODE, encode_start);

    osalSysLock();
    if (transmitting) {
        pending = true;
    } else if (!recovering || DWT->CYCCNT - error_at >= DWT_CLOCK_MHZ * WS2812_TRST_US) {
        recovering = false;
        start_frame_i(index);
    }
    osalSysUnlock();
}
