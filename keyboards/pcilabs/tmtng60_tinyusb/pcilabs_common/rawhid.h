#pragma once
#include "analogkeys.h"
#include "stdint.h"

typedef enum {
    SEND_KEYBOARD_DATA,
    RECIEVE_RGB_SETTINGS,
    RECIEVE_KEY_CONFIG,
    RECIEVE_KEY_REBIND,
    BOOTLOADER_JUMP,
    EEPROM_RESET,
    SEND_RGB_SETTINGS,
    SEND_KEY_CONFIG,
    SEND_KEY_REBIND,
    SWITCH_RGB_MODE,
    RECEIVE_PER_KEY_RGB,
#ifdef XINPUT_ENABLE
    RECEIVE_XINPUT_MODE,
    RECEIVE_XINPUT_MAPPING,
#endif
#ifdef PCILABS_TRAVEL_TELEMETRY
    SEND_KEY_TRAVEL = 13,
#endif
#ifdef PCILABS_LAYERED_LIGHTING
    RECEIVE_LIGHTING_STACK = 14,
    RECEIVE_LIGHTING_PALETTE = 15,
#endif
} report_id_t;

void raw_hid_send_rgb_settings(void);
void raw_hid_send_key_rebinds(void);
void raw_hid_send_key_config(uint8_t, uint16_t, const key_config_t *);
void raw_hid_send_all_key_configs(void);

void raw_hid_receive(uint8_t *, uint8_t);

#ifdef PCILABS_GD32_TINYUSB
void pcilabs_raw_dump_reset(void);
bool pcilabs_raw_dump_task(uint8_t available);
#endif

#ifdef PCILABS_TRAVEL_TELEMETRY
void pcilabs_travel_stream_stop(void);
void pcilabs_travel_stream_task(bool (*try_send)(const uint8_t *, uint8_t));
#endif
