// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <stdbool.h>
#include <stdint.h>

enum {
    GD32_USB_KEYBOARD = 0,
    GD32_USB_RAW = 1,
    GD32_USB_CONSOLE = 2,
    GD32_USB_XINPUT = 3,
    GD32_USB_PACKET_SIZE = 32,
};

typedef struct __attribute__((packed)) {
    uint8_t type, size;
    uint16_t buttons;
    uint8_t left_trigger, right_trigger;
    int16_t left_x, left_y, right_x, right_y;
    uint8_t reserved[6];
} xinput_report_t;

_Static_assert(sizeof(xinput_report_t) == 20, "Invalid XInput report size");

bool gd32_usb_init(void);
void gd32_usb_task(void);
bool gd32_usb_ready(void);
bool gd32_usb_suspended(void);
void gd32_usb_wake(void);
void gd32_usb_disconnect(void);
bool gd32_usb_hid_send(uint8_t interface, const void *packet, uint16_t size);
bool gd32_usb_xinput_send(const xinput_report_t *report);

// Implemented by the application adapter. Descriptor types match USB 2.0.
uint16_t gd32_usb_descriptor(uint16_t value, uint16_t index, const void **data);
uint16_t gd32_usb_vendor_descriptor(uint8_t type, uint8_t request, uint16_t value, uint16_t index, const void **data);
void gd32_usb_mount_changed(bool mounted);
void gd32_usb_suspend_changed(bool suspended, bool wake_allowed);
void gd32_usb_protocol_changed(uint8_t protocol);
bool gd32_usb_idle_set(uint8_t id, uint8_t idle);
bool gd32_usb_idle_get(uint8_t id, uint8_t *idle);
void gd32_usb_set_report(uint8_t interface, uint8_t id, const uint8_t *data, uint16_t size);
uint16_t gd32_usb_get_report(uint8_t interface, uint8_t id, uint8_t *data, uint16_t size);
