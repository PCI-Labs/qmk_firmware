// SPDX-License-Identifier: GPL-2.0-or-later
#include "hal.h"


#define GD32_RCU_CFG1 (*(volatile uint32_t *)(RCC_BASE + 0x2CU))
#define GD32_PLL_MUL_30 ((1U << 27) | (13U << 18))
#define GD32_USB_DIV_2P5 (2U << 22)
#define GD32_PMU_LDO_HIGH (3U << 14)
#define GD32_PMU_HIGH_DRIVE (1U << 16)
#define GD32_PMU_SWITCH_HIGH_DRIVE (1U << 17)
#define DAPBOOT_READY 0x424CU

_Static_assert(STM32_HCLK == GD32_SYSCLK_HZ, "Incorrect ChibiOS CPU clock");
_Static_assert(STM32_PCLK1 == GD32_APB_CLOCK_HZ && STM32_PCLK2 == GD32_APB_CLOCK_HZ, "Incorrect APB clocks");
_Static_assert((STM32_HSECLK / 2U) * 30U == GD32_SYSCLK_HZ, "This board requires an 8 MHz crystal");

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
    RCC->CFGR = GD32_PLL_MUL_30 | RCC_CFGR_PLLXTPRE | RCC_CFGR_PLLSRC | GD32_USB_DIV_2P5 |
                STM32_PPRE1_DIV2 | STM32_PPRE2_DIV2 | STM32_ADCPRE_DIV2;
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
    // Preserve PMU high-drive mode after switching the core to 120 MHz.
    rccResetAPB1(RCC_APB1RSTR_TIM2RST | RCC_APB1RSTR_USBRST);
    rccResetAPB2(RCC_APB2RSTR_AFIORST | RCC_APB2RSTR_IOPARST | RCC_APB2RSTR_IOPBRST |
                RCC_APB2RSTR_IOPCRST | RCC_APB2RSTR_IOPDRST | RCC_APB2RSTR_TIM1RST);
    rccEnableBKPInterface(true);
    PWR->CR |= PWR_CR_DBP;
    dmaInit();
    irqInit();
}

void boardInit(void) {
    AFIO->MAPR = (AFIO->MAPR & ~AFIO_MAPR_SWJ_CFG) | AFIO_MAPR_SWJ_CFG_JTAGDISABLE;
    BKP->DR10 = DAPBOOT_READY;
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;

}
