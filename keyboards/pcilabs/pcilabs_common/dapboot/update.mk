ifneq ($(strip $(DAPBOOT_UPDATE_BIN)),)
# Give the service firmware a separate filename from the ordinary keymap.
override TARGET := $(TARGET)_dapboot_update
dapboot_update_dir := keyboards/pcilabs/pcilabs_common/dapboot
SRC += $(dapboot_update_dir)/dapboot_update.c
OPT_DEFS += -DPCILABS_DAPBOOT_UPDATE

DAPBOOT_UPDATE_PRODUCT ?= Tmtng Rewritten
dapboot_update_tools := $(dapboot_update_dir)/util
dapboot_update_header := $(INTERMEDIATE_OUTPUT)/src/dapboot_update_image.h

.PHONY: dapboot_update_image_input
$(dapboot_update_header): $(dapboot_update_tools)/embed_dapboot.py dapboot_update_image_input
	@python3 "$<" "$(DAPBOOT_UPDATE_BIN)" "$@" --product "$(DAPBOOT_UPDATE_PRODUCT)"

$(INTERMEDIATE_OUTPUT)/$(dapboot_update_dir)/dapboot_update.o: $(dapboot_update_header)
endif
