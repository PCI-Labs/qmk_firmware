# SPDX-License-Identifier: GPL-2.0-or-later
# MCU and pinned libraries use the same ABI as the original GD32 application.
CPPFLAGS += -DTHUMB_PRESENT -DTHUMB_NO_INTERWORKING -DCORTEX_USE_FPU=TRUE -DLTO_ENABLE
CPPFLAGS += -DMCU_STM32 -DQMK_MCU_FAMILY_STM32 -DQMK_MCU_SERIES_STM32F1XX
CPPFLAGS += -DPROTOCOL_CHIBIOS -DPLATFORM_SUPPORTS_SYNCHRONIZATION -DBOOTLOADER_CUSTOM
CPPFLAGS += -DPCILABS_GD32_FLOAT_LUT -DPCILABS_GD32_TINYUSB -DUSB_MAX_ENDPOINTS=7
CPPFLAGS += -DFIXED_CONTROL_ENDPOINT_SIZE=64 -DFIXED_NUM_CONFIGURATIONS=1
CPPFLAGS += -DQMK_KEYBOARD=\"pcilabs/tmtng60_gd32\" -DQMK_KEYBOARD_H=\"default_keyboard.h\"
CPPFLAGS += -DQMK_KEYMAP=\"default\" -DQMK_KEYMAP_H=\"default.h\" -DQMK_KEYMAP_CONFIG_H=\"board/keymaps/default/config.h\"
CPPFLAGS += -DKEYMAP_C=\"board/keymaps/default/keymap.c\"
CPPFLAGS += -DKEYBOARD_pcilabs -DKEYBOARD_pcilabs_tmtng60_gd32

CPPFLAGS += -DEEPROM_ENABLE -DEEPROM_VENDOR -DEEPROM_DRIVER -DEEPROM_WEAR_LEVELING
CPPFLAGS += -DWEAR_LEVELING_ENABLE -DWEAR_LEVELING_EMBEDDED_FLASH -DHAL_USE_EFL
CPPFLAGS += -DRGB_MATRIX_ENABLE -DRGB_MATRIX_WS2812 -DRGB_MATRIX_CUSTOM_KB -DUSE_CIE1931_CURVE
CPPFLAGS += -DFNV_ENABLE -DWS2812_CUSTOM -DDEFERRED_EXEC_ENABLE -DDYNAMIC_KEYMAP_ENABLE
CPPFLAGS += -DGRAVE_ESC_ENABLE -DMAGIC_ENABLE -DMOUSEKEY_ENABLE -DMOUSE_ENABLE -DMOUSE_SHARED_EP
CPPFLAGS += -DUNICODE_ENABLE -DUNICODE_COMMON_ENABLE -DSEND_STRING_ENABLE -DSPACE_CADET_ENABLE
CPPFLAGS += -DXINPUT_ENABLE -DKEYBOARD_SHARED_EP -DSHARED_EP_ENABLE
CPPFLAGS += -DEXTRAKEY_ENABLE -DRAW_ENABLE -DCONSOLE_ENABLE -DNKRO_ENABLE
CPPFLAGS += -DPRINTF_SUPPORT_DECIMAL_SPECIFIERS=0 -DPRINTF_SUPPORT_EXPONENTIAL_SPECIFIERS=0
CPPFLAGS += -DPRINTF_SUPPORT_LONG_LONG=0 -DPRINTF_SUPPORT_WRITEBACK_SPECIFIER=0
CPPFLAGS += -DSUPPORT_MSVC_STYLE_INTEGER_SPECIFIERS=0 -DPRINTF_ALIAS_STANDARD_FUNCTION_NAMES=1

QMK := vendor/qmk
CHIBIOS := $(QMK)/lib/chibios
ARMCMX := $(CHIBIOS)/os/common/startup/ARMCMx
STM32_HAL := $(CHIBIOS)/os/hal/ports/STM32

CPPFLAGS += -Iusb -Ivendor/tinyusb/src -Iruntime -Iboard/keymaps/default -I. -Iboard -Iboard/mcu
CPPFLAGS += -I$(QMK) -I$(QMK)/lib/lufa -I$(QMK)/lib/fnv -I$(QMK)/lib/printf/src -I$(QMK)/lib/printf/src/printf
CPPFLAGS += $(addprefix -I$(QMK)/,tmk_core tmk_core/protocol tmk_core/protocol/chibios/lufa_utils)
CPPFLAGS += $(addprefix -I$(QMK)/,quantum quantum/keymap_extras quantum/process_keycode quantum/sequencer quantum/logging)
CPPFLAGS += $(addprefix -I$(QMK)/,quantum/rgb_matrix quantum/rgb_matrix/animations quantum/rgb_matrix/animations/runners)
CPPFLAGS += $(addprefix -I$(QMK)/,quantum/unicode quantum/send_string quantum/wear_leveling drivers)
CPPFLAGS += $(addprefix -I$(QMK)/,drivers/eeprom drivers/wear_leveling platforms platforms/chibios)
CPPFLAGS += $(addprefix -I$(QMK)/,platforms/chibios/drivers platforms/chibios/drivers/eeprom platforms/chibios/drivers/wear_leveling)
CPPFLAGS += -I$(QMK)/platforms/chibios/boards/common/configs
CPPFLAGS += -I$(ARMCMX)/compilers/GCC -I$(ARMCMX)/devices/STM32F1xx
CPPFLAGS += $(addprefix -I$(CHIBIOS)/os/common/,portability/GCC ext/ARM/CMSIS/Core/Include ext/ST/STM32F1xx)
CPPFLAGS += $(addprefix -I$(CHIBIOS)/os/,license hal/include hal/osal/os-less/ARMCMx hal/osal/lib hal/ports/common/ARMCMx hal/lib/streams various)
CPPFLAGS += -I$(STM32_HAL)/STM32F1xx
CPPFLAGS += $(addprefix -I$(STM32_HAL)/LLD/,CANv1 DACv1 DMAv1 GPIOv1 I2Cv1 RTCv1 SDIOv1 SPIv1 SYSTICKv1 TIMv1 USART USARTv1 USBv1 xWDGv1)

CPPFLAGS += -include board/config.h -include board/info_config.h -include board/keymaps/default/config.h
CPPFLAGS += -include $(QMK)/platforms/chibios/config.h
CPPFLAGS += -include $(QMK)/platforms/chibios/drivers/wear_leveling/wear_leveling_efl_config.h
CPPFLAGS += -include $(QMK)/quantum/rgb_matrix/post_config.h
