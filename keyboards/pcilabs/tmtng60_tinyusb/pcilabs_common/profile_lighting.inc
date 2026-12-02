// SPDX-License-Identifier: GPL-2.0-or-later
_Static_assert(sizeof(lighting_config) <= PCILABS_PROFILE_LIGHTING_BYTES, "Profile lighting storage is too small");

bool pcilabs_erase_lighting_settings(void) {
    flash_sector_t sector;
    uint32_t offset, size;
    if (!pcilabs_lighting_storage_sector(&sector, &offset, &size)) return true;

    BaseFlash *flash = (BaseFlash *)&EFLD1;
    if (eflStart(&EFLD1, NULL) != HAL_RET_SUCCESS) return false;

    bool erased = flashVerifyErase(flash, sector) == FLASH_NO_ERROR;
    if (!erased) {
        const flash_error_t status = flashStartEraseSector(flash, sector);
        erased = (status == FLASH_NO_ERROR || status == FLASH_BUSY_ERASING) &&
                 flashWaitErase(flash) == FLASH_NO_ERROR &&
                 flashVerifyErase(flash, sector) == FLASH_NO_ERROR;
    }

    eflStop(&EFLD1);
    return erased;
}

void pcilabs_profile_lighting_capture(uint8_t *data) {
    memcpy(data, &lighting_config, sizeof(lighting_config));
}

void pcilabs_profile_lighting_restore(const uint8_t *data) {
    memcpy(&lighting_config, data, sizeof(lighting_config));
    staged_transaction = 0;
    staged_count = 0;
}
