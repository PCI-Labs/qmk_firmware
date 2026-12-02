# GD32 clock setup with the compatible ChibiOS STM32F1 peripheral drivers.
ARMV = 7
MCU_FAMILY = STM32
MCU_SERIES = STM32F1xx
MCU_STARTUP = stm32f1xx
BOARD = GD32F303XC
USE_FPU = yes
USE_FPU_OPT = -mfloat-abi=hard -mfpu=fpv4-sp-d16

OPT_DEFS += -DPCILABS_GD32_FLOAT_LUT

EXTRAINCDIRS += keyboards/pcilabs/tmtng60_gd32/boards/GD32F303XC
PLATFORM_MK = keyboards/pcilabs/tmtng60_gd32/boards/GD32F303XC/platform.mk

MCU_LDSCRIPT = GD32F303xC-tmtng60-dapboot
BOOTLOADER = custom
SRC += keyboards/pcilabs/pcilabs_common/dapboot/bootloader.c

SRC += pcilabs_common/lut.c \
       pcilabs_common/sma.c \
       pcilabs_common/scanfunctions.c \
       pcilabs_common/rapid_trigger.c \
       pcilabs_common/pcilabs_common.c \
       pcilabs_common/profiles.c \
       pcilabs_common/rawhid.c \
       pcilabs_common/multiplexer/multiplexer.c
SRC += advanced_keys.c matrix.c gd32_adc.c flash_migration.c xinput_moon.c gd32_calibration.c gd32_calibration_flash.c saikou_identity.c

OPT_DEFS += -DXINPUT_ENABLE -DSHARED_EP_ENABLE -DKEYBOARD_SHARED_EP
RAW_ENABLE = yes
WAIT_FOR_USB = yes
NO_USB_STARTUP_CHECK = no
WEAR_LEVELING_DRIVER = embedded_flash
CUSTOM_MATRIX = lite
RGB_MATRIX_CUSTOM_KB = yes
OPT = 3
CFLAGS += -fplan9-extensions

ifeq ($(GD32_SCAN_PROFILE),1)
SRC += gd32_scan_profile.c
OPT_DEFS += -DGD32_SCAN_PROFILE
LDFLAGS += -Wl,--wrap=wear_leveling_write,--wrap=wear_leveling_erase
endif

# Optional overrides for bench measurements. The factory defaults are in config.h.
$(foreach var,GD32_ADC_SYNC GD32_MUX_SETTLE_US GD32_ADC_SAMPLE_TIME GD32_SMA_SAMPLE_EXP,\
    $(if $($(var)),$(eval OPT_DEFS += -D$(var)=$($(var)))))
