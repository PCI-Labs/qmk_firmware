// SPDX-License-Identifier: GPL-2.0-or-later
#include "gd32_adc.h"
#include "gd32_scan_profile.h"

#include "hal.h"
#include "pcilabs_common/multiplexer/multiplexer.h"
#include "wait.h"

enum {
    MUX_SELECTOR_MASK = 0xF000U,
    ADC_WORDS_PER_ADDRESS = 2,
    ADC_DMA_TIMEOUT_US = 25,
    ADC_CALIBRATION_TIMEOUT_US = 100,
    CPU_CYCLES_PER_US = GD32_SYSCLK_HZ / 1000000U,
};

#define ADC_DUAL_ROUTINE_PARALLEL (6U << ADC_CR1_DUALMOD_Pos)
#define ADC_TRIGGER_SOFTWARE (ADC_CR2_EXTTRIG | ADC_CR2_EXTSEL)
#define ADC_RESET_FLAGS (RCC_APB2RSTR_ADC1RST | RCC_APB2RSTR_ADC2RST)

_Static_assert(MUX_CHANNELS == 16 && MUXES == 4, "The ADC sequence is specific to this board");
_Static_assert(GD32_ADC_SAMPLE_TIME >= 0 && GD32_ADC_SAMPLE_TIME <= 7, "Invalid ADC sample time");
_Static_assert(GD32_MUX_SETTLE_US >= 1 && GD32_MUX_SETTLE_US <= 100, "Invalid multiplexer settling time");

static const stm32_dma_stream_t *adc_dma;
static volatile uint32_t sync_words[ADC_WORDS_PER_ADDRESS];
static uint32_t mux_gpio_words[MUX_CHANNELS];
static bool adc_ready;

#if !GD32_ADC_SYNC
enum {
    ADC_DMA_FRAME_WORDS = MUX_CHANNELS * ADC_WORDS_PER_ADDRESS,
    // Allow time for each DMA write on the APB before the next dependent event.
    DMA_GUARD_US = 1,
    PREFETCH_MAX_AGE_CYCLES = CPU_CYCLES_PER_US * 1000,
    TIMED_SCAN_MAX_FAILURES = 3,
};

#define ADC_TRIGGER_TIMER (ADC_CR2_EXTTRIG | (3U << ADC_CR2_EXTSEL_Pos))
#define FRAME_DMA_COMPLETE (DMA_ISR_TCIF1 | DMA_ISR_TCIF2 | DMA_ISR_TCIF7)
#define FRAME_DMA_ERROR (DMA_ISR_TEIF1 | DMA_ISR_TEIF2 | DMA_ISR_TEIF7)

_Static_assert(STM32_TIMCLK1 == GD32_TIMER1_HZ, "Unexpected scanner timer clock");
_Static_assert(GD32_SYSCLK_HZ % STM32_TIMCLK1 == 0, "Use an integral CPU-to-timer ratio");
_Static_assert(STM32_TIMCLK1 % 1000000U == 0, "Use integral timer ticks per microsecond");
enum {
    TIMER_TICKS_PER_US = STM32_TIMCLK1 / 1000000U,
    CPU_CYCLES_PER_TIMER_TICK = GD32_SYSCLK_HZ / STM32_TIMCLK1,
};
_Static_assert(STM32_TIMCLK1 % GD32_ADC_CLOCK_HZ == 0, "Use an integral timer-to-ADC clock ratio");

static const stm32_dma_stream_t *mux_dma;
static const stm32_dma_stream_t *stop_dma;
static uint32_t timer_control_words[MUX_CHANNELS];
static volatile uint32_t frame_words[2][ADC_DMA_FRAME_WORDS];
static uint32_t frame_started_at;
static uint32_t frame_timeout;
#ifdef GD32_SCAN_PROFILE
static uint32_t frame_sample_cycles;
#endif
static gd32_lighting_sample_t capture_lighting;
static uint8_t capture_buffer;
static uint8_t timed_failures;
static bool frame_in_progress;

static void init_timed_scanner(void) {
    // Native GD32 TIMER1 is TIM2 in the STM32-compatible headers. Its update
    // request uses DMA0 CH1, and its CH3 request uses DMA0 CH6.
    mux_dma = dmaStreamAlloc(STM32_DMA_STREAM_ID(1, 2), 0, NULL, NULL);
    if (mux_dma == NULL) return;
    stop_dma = dmaStreamAlloc(STM32_DMA_STREAM_ID(1, 7), 0, NULL, NULL);
    if (stop_dma == NULL) {
        dmaStreamFree(mux_dma);
        mux_dma = NULL;
        return;
    }

    dmaStreamSetPeripheral(mux_dma, &GPIOB->BSRR);
    dmaStreamSetMemory0(mux_dma, mux_gpio_words);
    dmaStreamSetMode(mux_dma, STM32_DMA_CR_PL(3) | STM32_DMA_CR_DIR_M2P |
                              STM32_DMA_CR_PSIZE_WORD | STM32_DMA_CR_MSIZE_WORD | STM32_DMA_CR_MINC);

    // The last CH3 request stops the timer even if USB or a flash operation
    // delays the main loop. The capture buffer then contains exactly one frame.
    for (uint8_t step = 0; step < MUX_CHANNELS - 1; ++step) timer_control_words[step] = TIM_CR1_CEN;
    timer_control_words[MUX_CHANNELS - 1] = 0;
    dmaStreamSetPeripheral(stop_dma, &TIM2->CR1);
    dmaStreamSetMemory0(stop_dma, timer_control_words);
    dmaStreamSetMode(stop_dma, STM32_DMA_CR_PL(3) | STM32_DMA_CR_DIR_M2P |
                               STM32_DMA_CR_PSIZE_WORD | STM32_DMA_CR_MSIZE_WORD | STM32_DMA_CR_MINC);

    // Twice the sampling time in ADC clock cycles. A 12-bit conversion adds
    // 12.5 cycles, and there are two simultaneous pairs per MUX address.
    static const uint16_t sample_cycles_x2[] = {3, 15, 27, 57, 83, 111, 143, 479};
    const uint32_t adc_sequence_ticks = (sample_cycles_x2[GD32_ADC_SAMPLE_TIME] + 25U) *
                                         (STM32_TIMCLK1 / GD32_ADC_CLOCK_HZ);
    const uint32_t trigger_ticks = (GD32_MUX_SETTLE_US + DMA_GUARD_US) * TIMER_TICKS_PER_US;
    const uint32_t stop_ticks = trigger_ticks + adc_sequence_ticks + DMA_GUARD_US * TIMER_TICKS_PER_US;
    const uint32_t slot_ticks = stop_ticks + DMA_GUARD_US * TIMER_TICKS_PER_US;
    frame_timeout = MUX_CHANNELS * slot_ticks * CPU_CYCLES_PER_TIMER_TICK +
                    ADC_DMA_TIMEOUT_US * CPU_CYCLES_PER_US;
#ifdef GD32_SCAN_PROFILE
    // End of the final ADC conversion, excluding the DMA stop guard.
    frame_sample_cycles = ((MUX_CHANNELS - 1U) * slot_ticks + trigger_ticks + adc_sequence_ticks) *
                          CPU_CYCLES_PER_TIMER_TICK;
#endif

    rccEnableTIM2(false);
    rccResetTIM2();
    TIM2->PSC = 0;
    TIM2->ARR = slot_ticks - 1;
    TIM2->CCR2 = trigger_ticks; // GD32 TIMER1_CH1 triggers ADC0.
    TIM2->CCR4 = stop_ticks;   // GD32 TIMER1_CH3 requests the timer-control DMA.
}

static void start_timed_frame(void) {
    ADC1->SR = 0;
    ADC2->SR = 0;
    TIM2->SR = 0;
    TIM2->CNT = 0;

    dmaStreamSetMemory0(adc_dma, frame_words[capture_buffer]);
    dmaStreamSetTransactionSize(adc_dma, ADC_DMA_FRAME_WORDS);
    dmaStreamSetTransactionSize(mux_dma, MUX_CHANNELS);
    dmaStreamSetTransactionSize(stop_dma, MUX_CHANNELS);
    __DMB();
    dmaStreamEnable(adc_dma);
    dmaStreamEnable(mux_dma);
    dmaStreamEnable(stop_dma);
    capture_lighting = gd32_lighting_sample();
    frame_started_at = DWT->CYCCNT;
    frame_in_progress = true;
    TIM2->DIER = TIM_DIER_UDE | TIM_DIER_CC4DE;
    TIM2->EGR = TIM_EGR_UG; // Write Gray step zero before the first compare.
    TIM2->CR1 = TIM_CR1_CEN;
}

static bool finish_timed_frame(void) {
    uint32_t status;
    do {
        status = DMA1->ISR;
    } while ((status & FRAME_DMA_COMPLETE) != FRAME_DMA_COMPLETE && !(status & FRAME_DMA_ERROR) &&
             DWT->CYCCNT - frame_started_at < frame_timeout);

    TIM2->DIER = 0;
    dmaStreamDisable(stop_dma);
    TIM2->CR1 = 0;
    dmaStreamDisable(mux_dma);
    dmaStreamDisable(adc_dma);
    frame_in_progress = false;
    __DMB();

    if ((status & FRAME_DMA_COMPLETE) == FRAME_DMA_COMPLETE && !(status & FRAME_DMA_ERROR)) {
        timed_failures = 0;
        return true;
    }

    adc_ready = false;
    if (++timed_failures >= TIMED_SCAN_MAX_FAILURES) {
        // Keep the keyboard usable if the timed path cannot complete on this board.
        GD32_PROFILE_ADC_FALLBACK();
        dmaStreamFree(stop_dma);
        dmaStreamFree(mux_dma);
        mux_dma = NULL;
        stop_dma = NULL;
        dmaStreamSetMemory0(adc_dma, sync_words);
    }
    return false;
}
#endif

static bool wait_for_calibration(uint32_t mask) {
    const uint32_t start = DWT->CYCCNT;
    const uint32_t cycles = CPU_CYCLES_PER_US * ADC_CALIBRATION_TIMEOUT_US;

    while ((ADC1->CR2 | ADC2->CR2) & mask) {
        if (DWT->CYCCNT - start >= cycles) return false;
    }
    return true;
}

static bool configure_adc_pair(void) {
    rccResetAPB2(ADC_RESET_FLAGS);

    ADC1->CR2 = ADC_CR2_ADON;
    ADC2->CR2 = ADC_CR2_ADON;
    wait_us(2);

    ADC1->CR2 |= ADC_CR2_RSTCAL;
    ADC2->CR2 |= ADC_CR2_RSTCAL;
    if (!wait_for_calibration(ADC_CR2_RSTCAL)) return false;
    ADC1->CR2 |= ADC_CR2_CAL;
    ADC2->CR2 |= ADC_CR2_CAL;
    if (!wait_for_calibration(ADC_CR2_CAL)) return false;

    // GD32 ADC0 (STM32 ADC1) is the master. PA4/PA1 and PA2/PA3 sample in pairs.
    ADC1->SMPR2 = (GD32_ADC_SAMPLE_TIME << (3 * 4)) | (GD32_ADC_SAMPLE_TIME << (3 * 2));
    ADC2->SMPR2 = (GD32_ADC_SAMPLE_TIME << (3 * 1)) | (GD32_ADC_SAMPLE_TIME << (3 * 3));
    ADC1->SQR1 = 1U << ADC_SQR1_L_Pos;
    ADC2->SQR1 = 1U << ADC_SQR1_L_Pos;
    ADC1->SQR3 = (4U << ADC_SQR3_SQ1_Pos) | (2U << ADC_SQR3_SQ2_Pos);
    ADC2->SQR3 = (1U << ADC_SQR3_SQ1_Pos) | (3U << ADC_SQR3_SQ2_Pos);
    ADC1->CR1 = ADC_CR1_SCAN | ADC_DUAL_ROUTINE_PARALLEL;
    ADC2->CR1 = ADC_CR1_SCAN;
    ADC2->CR2 = ADC_CR2_ADON | ADC_TRIGGER_SOFTWARE;
    uint32_t trigger = ADC_TRIGGER_SOFTWARE;
#if !GD32_ADC_SYNC
    if (mux_dma != NULL) trigger = ADC_TRIGGER_TIMER;
#endif
    ADC1->CR2 = ADC_CR2_ADON | trigger | ADC_CR2_DMA;
    return true;
}

void gd32_adc_init(void) {
    GPIOB->BSRR = MUX_SELECTOR_MASK << 16;
    multiplexer_init();
    for (uint8_t mux = 0; mux < MUXES; ++mux) {
        palSetLineMode(mux_pins[mux], PAL_MODE_INPUT_ANALOG);
    }

    for (uint8_t step = 0; step < MUX_CHANNELS; ++step) {
        // The selector bits are wired from most significant GPIO pin to least.
        const uint8_t address = gd32_mux_address(step);
        const uint32_t pins = ((address & 1U) << 15) | ((address & 2U) << 13) |
                              ((address & 4U) << 11) | ((address & 8U) << 9);
        mux_gpio_words[step] = pins | ((MUX_SELECTOR_MASK ^ pins) << 16);
    }

    // GD32 DMA0 CH0 is ChibiOS STM32 DMA1 stream 1.
    adc_dma = dmaStreamAlloc(STM32_DMA_STREAM_ID(1, 1), 0, NULL, NULL);
    if (adc_dma == NULL) return;
    dmaStreamSetPeripheral(adc_dma, &ADC1->DR);
    dmaStreamSetMemory0(adc_dma, sync_words);
    dmaStreamSetMode(adc_dma, STM32_DMA_CR_PL(2) | STM32_DMA_CR_PSIZE_WORD |
                              STM32_DMA_CR_MSIZE_WORD | STM32_DMA_CR_MINC);

#if !GD32_ADC_SYNC
    init_timed_scanner();
    if (!mux_dma) GD32_PROFILE_ADC_FALLBACK();
#endif
    rccEnableAPB2(RCC_APB2ENR_ADC1EN | RCC_APB2ENR_ADC2EN, false);
    adc_ready = configure_adc_pair();
}

static void unpack_samples(uint16_t samples[MUXES], const volatile uint32_t words[ADC_WORDS_PER_ADDRESS]) {
    const uint32_t first = words[0];
    const uint32_t second = words[1];
    samples[0] = first & 0xFFFU;
    samples[1] = (first >> 16) & 0xFFFU;
    samples[2] = second & 0xFFFU;
    samples[3] = (second >> 16) & 0xFFFU;
}

static bool read_mux_address(uint8_t step, uint16_t samples[MUXES]) {
    GPIOB->BSRR = mux_gpio_words[step];
    wait_us(GD32_MUX_SETTLE_US);

    ADC1->SR = 0;
    ADC2->SR = 0;
    dmaStreamSetTransactionSize(adc_dma, ADC_WORDS_PER_ADDRESS);
    dmaStreamEnable(adc_dma);

    const uint32_t start = DWT->CYCCNT;
    ADC1->CR2 |= ADC_CR2_SWSTART;
    uint32_t status;
    do {
        status = DMA1->ISR;
    } while (!(status & (DMA_ISR_TCIF1 | DMA_ISR_TEIF1)) &&
             DWT->CYCCNT - start < CPU_CYCLES_PER_US * ADC_DMA_TIMEOUT_US);
    dmaStreamDisable(adc_dma);

    if (!(status & DMA_ISR_TCIF1) || (status & DMA_ISR_TEIF1)) {
        adc_ready = false;
        return false;
    }
    __DMB();
    unpack_samples(samples, sync_words);
    return true;
}

#if !GD32_ADC_SYNC
static bool read_timed_frame(gd32_adc_frame_t *frame, bool prefetch) {
    const bool was_prefetched = frame_in_progress;
    if (!was_prefetched) start_timed_frame();
    if (!finish_timed_frame()) {
        GD32_PROFILE_ADC_ERROR();
        return false;
    }

    // Checking at consumption also rejects a completed prefetch from the previous scene.
    gd32_lighting_sample_t lighting = gd32_lighting_sample();
    if (capture_lighting.sequence != lighting.sequence) {
        GD32_PROFILE_RGB_DROP(capture_lighting, lighting, frame_started_at, frame_started_at + frame_sample_cycles);
        if (prefetch) start_timed_frame();
        return false;
    }
    if (was_prefetched && DWT->CYCCNT - frame_started_at >= PREFETCH_MAX_AGE_CYCLES) {
        start_timed_frame();
        if (!finish_timed_frame()) {
            GD32_PROFILE_ADC_ERROR();
            return false;
        }
        lighting = gd32_lighting_sample();
        if (capture_lighting.sequence != lighting.sequence) {
            GD32_PROFILE_RGB_DROP(capture_lighting, lighting, frame_started_at, frame_started_at + frame_sample_cycles);
            if (prefetch) start_timed_frame();
            return false;
        }
    }

    frame->lighting = capture_lighting;
#ifdef GD32_SCAN_PROFILE
    frame->started_at = frame_started_at;
    frame->sampled_at = frame_started_at + frame_sample_cycles;
#endif
    const volatile uint32_t *complete = frame_words[capture_buffer];
    if (prefetch) {
        capture_buffer ^= 1U;
        start_timed_frame();
    }
    for (uint8_t step = 0; step < MUX_CHANNELS; ++step) {
        unpack_samples(frame->samples[gd32_mux_address(step)], complete + step * ADC_WORDS_PER_ADDRESS);
    }
    return true;
}
#endif

bool gd32_adc_read_frame(gd32_adc_frame_t *frame, bool prefetch) {
    if (!adc_ready && adc_dma) adc_ready = configure_adc_pair();
    if (!adc_dma || !adc_ready) {
        GD32_PROFILE_ADC_ERROR();
        return false;
    }

#if GD32_ADC_SYNC
    (void)prefetch;
#else
    if (mux_dma != NULL) return read_timed_frame(frame, prefetch);
#endif
    frame->lighting = gd32_lighting_sample();
#ifdef GD32_SCAN_PROFILE
    frame->started_at = DWT->CYCCNT;
#endif
    for (uint8_t step = 0; step < MUX_CHANNELS; ++step) {
        if (!read_mux_address(step, frame->samples[gd32_mux_address(step)])) {
            GD32_PROFILE_ADC_ERROR();
            return false;
        }
    }
#ifdef GD32_SCAN_PROFILE
    frame->sampled_at = DWT->CYCCNT;
#endif
    const gd32_lighting_sample_t lighting = gd32_lighting_sample();
    if (frame->lighting.sequence != lighting.sequence) {
        GD32_PROFILE_RGB_DROP(frame->lighting, lighting, frame->started_at, frame->sampled_at);
        return false;
    }
    return true;
}
