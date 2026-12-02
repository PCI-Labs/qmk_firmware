include $(CHIBIOS)/os/hal/ports/STM32/STM32F1xx/platform.mk

# The GD32 board supplies the HAL clock and reset initialization.
PLATFORMSRC := $(filter-out %/STM32F1xx/hal_lld.c,$(PLATFORMSRC))
