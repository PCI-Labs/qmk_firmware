// SPDX-License-Identifier: GPL-2.0-or-later
_Static_assert(sizeof(lighting_config) <= PCILABS_PROFILE_LIGHTING_BYTES, "Profile lighting storage is too small");

void pcilabs_profile_lighting_capture(uint8_t *data) {
    memcpy(data, &lighting_config, sizeof(lighting_config));
}

void pcilabs_profile_lighting_restore(const uint8_t *data) {
    memcpy(&lighting_config, data, sizeof(lighting_config));
    staged_transaction = 0;
    staged_count = 0;
}
