# TMTNG60 GD32F303 — OC160/40, stage 1: clock bring-up

Исходная база: `pcilabs(1).rar`. Экспериментальный профиль OC160 включён по умолчанию в `rules.mk`. Код DAPBoot, linker script, EEPROM/Flash layout, протокол конфигуратора, сканер (кроме пересчёта таймингов), RT, RGB-эффекты и калибровка сенсоров не менялись. Это не реализация Circular DMA / 16K: сначала нужно подтвердить работоспособность тактирования.

## Сборка

Распаковать `tmtng60_oc/` в `keyboards/pcilabs/` существующего полного QMK-форка. Штатную папку `tmtng60_gd32/` и общую `pcilabs_common/` не заменять: новая цель использует уже существующие общие модули. USB-имя, VID/PID, identity и Flash layout сохранены для совместимости с конфигуратором и DAPBoot. Если штатная цель ранее была заменена OC-патчем, восстановить её из исходного архива `pcilabs(1).rar`. Перед сменой профиля очистить сборку, поскольку изменяется глобальная частота.

```sh
make clean
make pcilabs/tmtng60_oc:default GD32_CLOCK_PROFILE=160 GD32_SCAN_PROFILE=1
```

Сохранить BIN и ELF как OC160. Для первого запуска не менять `GD32_ADC_SAMPLE_TIME` и `GD32_MUX_SETTLE_US`.

Штатная цель (независимая сборка для отката):

```sh
make pcilabs/tmtng60_gd32:default
```

Альтернативно: контрольный профиль 120/30 внутри OC-цели:

```sh
make clean
make pcilabs/tmtng60_oc:default GD32_CLOCK_PROFILE=120 GD32_SCAN_PROFILE=1
```

Если QMK не стартует, использовать уже имеющуюся комбинацию удержания клавиш для принудительного входа DAPBoot при подключении питания. Прошивать только обычный application BIN. Не использовать `DAPBOOT_UPDATE_BIN` при разгоне: `rules.mk` разрешает такой режим только на 120 МГц. Сохранить заранее рабочий stock BIN и настройки/калибровку.

## Clock tree

| Параметр | 120 | 160 |
|---|---:|---:|
| PLL (8 МГц HXTAL) | /2 ×30 | ×20 |
| CPU / AHB | 120 МГц | 160 МГц |
| APB1 | 60 МГц | 40 МГц |
| APB2 | 60 МГц | 80 МГц |
| TIMER1 (STM32 TIM2), scanner | 120 МГц | 80 МГц |
| TIMER0 (STM32 TIM1), RGB | 120 МГц | 160 МГц |
| ADC | 30 МГц | 40 МГц |
| USB | PLL /2.5 | IRC48M, calibrated |
| FMC wait states | 2 | 2 |

GD32F303 high/extra-density PLLMF ×20 = binary 010011, register bits `(1<<27)|(3<<18)`. HXTAL direct, PREDV0=0. CPU, AHB, PLL output and TIMER0 operate beyond their rated limits; 40 MHz is the rated maximum ADC clock, but the complete clock tree is out of spec. No additional voltage increase and no reserved FMC wait-state values.

## IRC48M / CTC

No valid 160 MHz PLL divisor yields 48 MHz. Select IRC48M via RCU_ADDCTL. Before normal USB startup, in `boardInit()` enable CTC, hold PA8 (CTC_SYNC / RGB) low and PA12 (USB D+) disconnected. Use CTC software reference pulses 1 ms apart from the HXTAL-derived 160 MHz DWT timebase, IRQs masked during calibration. CTC reload=47999, CKLIM=29. Track best observed trim code, disable automatic trim, set the best code and recheck three independent captures with error <=72 ticks (nominal 0.15%). Stop CTC counting, retain trim and let regular QMK USB init reconnect D+. No dependence on LXTAL, no GPIO wiring changes. Startup-only calibration: runtime temperature/supply drift is not compensated and must be tested separately.

Debugger symbols (OC only): `gd32_usb_trim_status` (0=not reached, 1=accepted, 2=no convergence), `gd32_usb_trim_value` (0–63), `gd32_usb_trim_capture` (absolute CTC capture). On failure, USB remains disconnected and app waits indefinitely; recover using forced DAPBoot entry. Existing oscillator/PLL/PMU ready waits are not bounded. This is intentionally a bring-up build, not a production self-recovery implementation. If using a debugger, also verify RCC CFGR, ADDCTL, CTC status, actual frequency and USB enumeration.

## ADC and timing

`gd32_adc.c` distinguishes TIMER1 ticks from CPU/DWT cycles, including timeout and profiling timestamps. Existing DMA normal mode and all guards stay unchanged. With original sampling 28.5 cycles and MUX settle 2 us, timer slot=564 ticks @80 MHz, 16 slots=112.8 us (8865 Hz theoretical, before rearm etc). Stock is 928 ticks @120 MHz, 123.733 us. With experimental sampling 13.5 and settle 1 us, OC160 existing scanner has 424 ticks/slot, 84.8 us/frame (11792 Hz theoretical). Neither configuration guarantees 16K. Next stage: Circular DMA, 312 ticks/slot at 80 MHz (16.026 kHz nominal) and profiling CPU path. WS2812 PWM uses TIMER0 frequency, error-recovery delay uses DWT frequency.

## First boot and measurements

1. Keep a stock BIN available, verify hardware DAPBoot entry before installing OC.
2. Test OC with the current ADC sampling/settling settings and RGB off first. Check USB enumeration, keyboard reports, and stability across cold/warm resets.
3. If USB never appears: test stock recovery. Inspect PLL/clock registers or SWD (if available) and CTC diagnostic symbols; do not conclude PLL instability from USB absence alone.
4. Check DWT/real time (a 1 ms interval should be about 160000 cycles), ADC calibration, DMA failures, RGB PWM frequency and power-noise impact.
5. Test USB while temperature rises, repeated reconnection/suspend/resume, RGB effects, typing, all 61 keys, Advanced Keys, WebHID. Boot-time CTC capture alone is not proof of USB clock stability over temperature.
6. Back up profiles first; existing firmware can write internal Flash automatically. Overclock can cause read or write corruption, not just failure to boot. Do not rely on DAPBoot to restore corrupted user settings. Avoid loader updates, flash writes and production use until CPU/Flash stability is established.
7. Only then try `GD32_ADC_SAMPLE_TIME=2 GD32_MUX_SETTLE_US=1` as a separate experiment; compare raw signal noise and adjacent-channel crosstalk against stock.

## Validation performed here

- Extracted original archive and applied six source-file changes.
- Checked profile make selection (default 160, explicit 120, updater default 120, rejected updater 160 and invalid 999).
- Compiled `board.c` for both profiles using GCC `-fsyntax-only -Wall -Wextra -Werror` against a minimal mock HAL; this checks C syntax, not the actual ChibiOS API/ARM build.
- Preprocessed actual `board.h` for both profiles; checked APB, timer and ADC ratios, scanner timeout conversion and numerical slot/sample timestamp calculations.
- No complete QMK/ChibiOS tree or ARM toolchain in the supplied archive/environment, no target ELF/BIN generated, no hardware test. CTC behavior, flash timing at 160 MHz and exact ChibiOS integration remain unverified.

## Register references

GigaDevice GD32F30x User Manual Rev3.0, high/extra-density RCU chapter 5.3 (CFG0, CFG1, ADDCTL, ADDAPB1RST, ADDAPB1EN) and CTC chapter 6: https://www.gd32mcu.com/data/documents/userManual/GD32F30x_User_Manual_Rev3.0.pdf

GD32F303xx Datasheet Rev3.0, clock tree and pin definition (PA8 CTC_SYNC/TIMER0_CH0): https://www.gd32mcu.com/data/documents/datasheet/GD32F303xx_Datasheet_Rev3.0.pdf
