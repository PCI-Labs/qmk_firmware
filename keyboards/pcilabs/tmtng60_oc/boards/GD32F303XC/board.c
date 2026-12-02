// SPDX-License-Identifier: GPL-2.0-or-later
#include "hal.h"


#define GD32_RCU_CFG1 (*(volatile uint32_t *)(RCC_BASE + 0x2CU))
#define GD32_PLL_MUL_30 ((1U << 27) | (13U << 18))
#define GD32_PLL_MUL_20 ((1U << 27) | (3U << 18))
#define GD32_RCU_ADDCTL (*(volatile uint32_t *)(RCC_BASE + 0xC0U))
#define GD32_RCU_ADDAPB1RST (*(volatile uint32_t *)(RCC_BASE + 0xE0U))
#define GD32_RCU_ADDAPB1EN (*(volatile uint32_t *)(RCC_BASE + 0xE4U))
#define GD32_IRC48MEN (1U << 16)
#define GD32_IRC48MSTB (1U << 17)
#define GD32_CK48MSEL (1U << 0)
#define GD32_CTC_GATE (1U << 27)
#define GD32_CTC_CTL0 (*(volatile uint32_t *)0x4000C800U)
#define GD32_CTC_CTL1 (*(volatile uint32_t *)0x4000C804U)
#define GD32_CTC_STAT (*(volatile uint32_t *)0x4000C808U)
#define GD32_CTC_INTC (*(volatile uint32_t *)0x4000C80CU)
#define GD32_CTC_SWREFPUL (1U << 7)
#define GD32_CTC_AUTOTRIM (1U << 6)
#define GD32_CTC_CNTEN (1U << 5)
#define GD32_CTC_TRIM_MASK (63U << 8)
#define GD32_CTC_CKOKIF (1U << 0)
#define GD32_CTC_ERRIF (1U << 2)
#define GD32_USB_DIV_2P5 (2U << 22)
#define GD32_PMU_LDO_HIGH (3U << 14)
#define GD32_PMU_HIGH_DRIVE (1U << 16)
#define GD32_PMU_SWITCH_HIGH_DRIVE (1U << 17)
#define DAPBOOT_READY 0x424CU

_Static_assert(STM32_HCLK == GD32_SYSCLK_HZ, "Incorrect ChibiOS CPU clock");
_Static_assert(STM32_PCLK1 == GD32_APB1_HZ && STM32_PCLK2 == GD32_APB2_HZ, "Incorrect APB clocks");
_Static_assert(STM32_TIMCLK1 == GD32_TIMER1_HZ && STM32_TIMCLK2 == GD32_TIMER0_HZ, "Incorrect timer clocks");
_Static_assert(STM32_HSECLK == 8000000U, "This board requires an 8 MHz crystal");
_Static_assert(GD32_APB2_HZ / 2U == GD32_ADC_CLOCK_HZ, "Incorrect ADC divider");
_Static_assert(STM32_USBCLK == GD32_USB_CLOCK_HZ, "Incorrect USB clock");
#if GD32_CLOCK_PROFILE == 160
_Static_assert(STM32_HSECLK * 20U == GD32_SYSCLK_HZ, "Incorrect OC PLL clock");
// Debugger-readable results. 0 = not run, 1 = locked, 2 = no convergence.
volatile uint32_t gd32_usb_trim_status;
volatile uint32_t gd32_usb_trim_value;
volatile uint32_t gd32_usb_trim_capture;
#endif

const PALConfig pal_default_config = {
    .PAData = {0, 0x44444444U, 0x44444444U},
    .PBData = {0, 0x44444444U, 0x44444444U},
    .PCData = {0, 0x44444444U, 0x44444444U},
    .PDData = {0, 0x44444444U, 0x44444444U},
};

static void gd32_clock_init(void) {
    // The bootloader may have left its PLL and USBD clock enabled.
    RCC->CR |= RCC_CR_HSION;
    while (!(RCC->CR & RCC_CR_HSIRDY)) {}
    RCC->CFGR &= ~RCC_CFGR_SW;
    while ((RCC->CFGR & RCC_CFGR_SWS) != RCC_CFGR_SWS_HSI) {}
    RCC->APB1ENR &= ~RCC_APB1ENR_USBEN;
    RCC->CR &= ~(RCC_CR_PLLON | RCC_CR_CSSON | RCC_CR_HSEON);
    while (RCC->CR & (RCC_CR_PLLRDY | RCC_CR_HSERDY)) {}

    RCC->CR &= ~RCC_CR_HSEBYP;
    RCC->CR |= RCC_CR_HSEON;
    while (!(RCC->CR & RCC_CR_HSERDY)) {}

    RCC->APB1ENR |= RCC_APB1ENR_PWREN;
    (void)RCC->APB1ENR;
    PWR->CR |= GD32_PMU_LDO_HIGH;
    // FMC_WS has only the wait-state field on the GD32F303.
    FLASH->ACR = 2U;

    GD32_RCU_CFG1 = 0;
#if GD32_CLOCK_PROFILE == 160
    // GD32F303 high-density RCU: PLLMF=0b010011 => x20, PREDV0=0.
    RCC->CFGR = GD32_PLL_MUL_20 | RCC_CFGR_PLLSRC |
                STM32_PPRE1_DIV4 | STM32_PPRE2_DIV2 | STM32_ADCPRE_DIV2;
    GD32_RCU_ADDCTL |= GD32_IRC48MEN;
    while (!(GD32_RCU_ADDCTL & GD32_IRC48MSTB)) {}
    GD32_RCU_ADDCTL |= GD32_CK48MSEL;
#else
    GD32_RCU_ADDCTL &= ~GD32_CK48MSEL;
    RCC->CFGR = GD32_PLL_MUL_30 | RCC_CFGR_PLLXTPRE | RCC_CFGR_PLLSRC | GD32_USB_DIV_2P5 |
                STM32_PPRE1_DIV2 | STM32_PPRE2_DIV2 | STM32_ADCPRE_DIV2;
#endif
    RCC->CR |= RCC_CR_PLLON;
    while (!(RCC->CR & RCC_CR_PLLRDY)) {}
    PWR->CR |= GD32_PMU_HIGH_DRIVE;
    while (!(PWR->CSR & GD32_PMU_HIGH_DRIVE)) {}
    PWR->CR |= GD32_PMU_SWITCH_HIGH_DRIVE;
    while (!(PWR->CSR & GD32_PMU_SWITCH_HIGH_DRIVE)) {}
    RCC->CFGR |= RCC_CFGR_SW_PLL;
    while ((RCC->CFGR & RCC_CFGR_SWS) != RCC_CFGR_SWS_PLL) {}
}

void __early_init(void) {
    gd32_clock_init();
}

uint32_t SystemCoreClock = GD32_SYSCLK_HZ;

void hal_lld_init(void) {
    // Preserve PMU high-drive mode after switching the core to the selected clock.
    rccResetAPB1(RCC_APB1RSTR_TIM2RST | RCC_APB1RSTR_USBRST);
    rccResetAPB2(RCC_APB2RSTR_AFIORST | RCC_APB2RSTR_IOPARST | RCC_APB2RSTR_IOPBRST |
                RCC_APB2RSTR_IOPCRST | RCC_APB2RSTR_IOPDRST | RCC_APB2RSTR_TIM1RST);
    rccEnableBKPInterface(true);
    PWR->CR |= PWR_CR_DBP;
    dmaInit();
    irqInit();
}

#if GD32_CLOCK_PROFILE == 160
// Calibrate IRC48M before USB starts. CTC has no USB-SOF hardware reference
// on this device. Use 1 ms software reference pulses timed by the HXTAL PLL.
// PA8 is both CTC_SYNC and the RGB data pin: hold it low during calibration.
// No interrupts or RTOS timing in this boot-only measurement.
static bool gd32_usb_trim_at_boot(void) {
    enum { REF_CYCLES = GD32_SYSCLK_HZ / 1000U, CKLIM = 29U,
           RELOAD = 48000U - 1U, MAX_PULSES = 96U, REQUIRED_STABLE = 3U, MAX_CAPTURE = 72U };
    const uint32_t primask = __get_PRIMASK();
    __disable_irq();
    // PAL has initialized GPIOA by boardInit. PA12 stays disconnected until
    // the existing QMK USB startup reconnects it. Keep PA8 quiet for CTC.
    usb_lld_disconnect_bus(NULL);
    palClearPad(GPIOA, 8);
    palSetPadMode(GPIOA, 8, PAL_MODE_OUTPUT_PUSHPULL);
    GD32_RCU_ADDAPB1EN |= GD32_CTC_GATE;
    (void)GD32_RCU_ADDAPB1EN;
    GD32_RCU_ADDAPB1RST |= GD32_CTC_GATE;
    GD32_RCU_ADDAPB1RST &= ~GD32_CTC_GATE;
    GD32_CTC_CTL0 = 32U << 8;
    // REFSEL=GPIO, REFPSC=/1. GPIO is held low; SWREFPUL supplies every edge.
    GD32_CTC_CTL1 = (CKLIM << 16) | RELOAD;
    GD32_CTC_INTC = 0xFU;
    GD32_CTC_CTL0 = (32U << 8) | GD32_CTC_CNTEN | GD32_CTC_AUTOTRIM;
    uint32_t next = DWT->CYCCNT;
    GD32_CTC_CTL0 |= GD32_CTC_SWREFPUL;
    uint32_t stable = 0;
    uint32_t best_capture = UINT32_MAX;
    uint32_t best_trim = 32U << 8;
    for (unsigned i = 0; i < MAX_PULSES; ++i) {
        const uint32_t measured_trim = GD32_CTC_CTL0 & GD32_CTC_TRIM_MASK;
        GD32_CTC_INTC = 0xFU;
        next += REF_CYCLES;
        while ((int32_t)(DWT->CYCCNT - next) < 0) {}
        GD32_CTC_CTL0 |= GD32_CTC_SWREFPUL;
        // Allow CTC clock-domain synchronization and capture/trim update.
        while ((uint32_t)(DWT->CYCCNT - next) < GD32_SYSCLK_HZ / 500000U) {}
        const uint32_t status = GD32_CTC_STAT;
        const uint32_t capture = status >> 16;
        gd32_usb_trim_capture = capture;
        if ((status & GD32_CTC_CKOKIF) && !(status & GD32_CTC_ERRIF) && capture <= MAX_CAPTURE) {
            if (capture < best_capture) {
                best_capture = capture;
                best_trim = measured_trim;
            }
            // Avoid getting stuck between two adjacent trim codes.
            if (++stable >= 8U) break;
        } else {
            stable = 0;
        }
    }
    // Disable automatic trim first, then set the best measured code in manual mode.
    GD32_CTC_CTL0 &= ~(GD32_CTC_CNTEN | GD32_CTC_AUTOTRIM);
    GD32_CTC_CTL0 = best_trim;
    stable = 0;
    if (best_capture <= MAX_CAPTURE) {
        // Validate the frozen code with three fresh 1 ms measurements.
        const uint32_t settle_start = DWT->CYCCNT;
        while ((uint32_t)(DWT->CYCCNT - settle_start) < REF_CYCLES) {}
        GD32_CTC_CTL0 = best_trim | GD32_CTC_CNTEN;
        GD32_CTC_INTC = 0xFU;
        next = DWT->CYCCNT;
        GD32_CTC_CTL0 |= GD32_CTC_SWREFPUL;
        for (unsigned i = 0; i < REQUIRED_STABLE; ++i) {
            GD32_CTC_INTC = 0xFU;
            next += REF_CYCLES;
            while ((int32_t)(DWT->CYCCNT - next) < 0) {}
            GD32_CTC_CTL0 |= GD32_CTC_SWREFPUL;
            while ((uint32_t)(DWT->CYCCNT - next) < GD32_SYSCLK_HZ / 500000U) {}
            const uint32_t status = GD32_CTC_STAT;
            gd32_usb_trim_capture = status >> 16;
            if ((status & GD32_CTC_CKOKIF) && !(status & GD32_CTC_ERRIF) &&
                gd32_usb_trim_capture <= MAX_CAPTURE) ++stable;
        }
    }
    // Freeze the trim and stop CTC counting before PA8 drives RGB.
    GD32_CTC_CTL0 = best_trim;
    GD32_CTC_INTC = 0xFU;
    gd32_usb_trim_value = best_trim >> 8;
    gd32_usb_trim_status = stable == REQUIRED_STABLE ? 1U : 2U;
    __set_PRIMASK(primask);
    return gd32_usb_trim_status == 1U;
}
#endif

void boardInit(void) {
    AFIO->MAPR = (AFIO->MAPR & ~AFIO_MAPR_SWJ_CFG) | AFIO_MAPR_SWJ_CFG_JTAGDISABLE;
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
#if GD32_CLOCK_PROFILE == 160
    if (!gd32_usb_trim_at_boot()) {
        // Do not enumerate on an unqualified USB clock. Recover via DAPBoot.
        usb_lld_disconnect_bus(NULL);
        for (;;) { __NOP(); }
    }
#endif
    BKP->DR10 = DAPBOOT_READY;

}
