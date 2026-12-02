// SPDX-License-Identifier: GPL-2.0-or-later
#include "gd32_usb.h"

#include "stm32f1xx.h"
#include "tusb.h"
#include "device/usbd_pvt.h"
#include <string.h>

enum {
    XINPUT_IN = 0x81,
    XINPUT_OUT = 0x01,
    XINPUT_DESCRIPTOR_SIZE = 17,
};

static const uint8_t *xinput_descriptor;
static xinput_report_t xinput_in;
static uint8_t xinput_out[GD32_USB_PACKET_SIZE];
static bool mounted;

void Vector8C(void) {
    tud_int_handler(0);
}

void Vector90(void) {
    tud_int_handler(0);
}

void dcd_connect(uint8_t port) {
    (void)port;
    GPIOA->CRH = (GPIOA->CRH & ~(0xfUL << 16)) | (4UL << 16);
}

void dcd_disconnect(uint8_t port) {
    (void)port;
    GPIOA->BRR = 1U << 12;
    GPIOA->CRH = (GPIOA->CRH & ~(0xfUL << 16)) | (2UL << 16);
}

bool gd32_usb_init(void) {
    RCC->APB2ENR |= RCC_APB2ENR_IOPAEN;
    (void)RCC->APB2ENR;
    dcd_disconnect(0);
    tusb_time_delay_ms_api(50);

    RCC->APB1ENR |= RCC_APB1ENR_USBEN;
    (void)RCC->APB1ENR;
    RCC->APB1RSTR |= RCC_APB1RSTR_USBRST;
    RCC->APB1RSTR &= ~RCC_APB1RSTR_USBRST;
    NVIC_ClearPendingIRQ(USB_HP_CAN1_TX_IRQn);
    NVIC_ClearPendingIRQ(USB_LP_CAN1_RX0_IRQn);
    NVIC_SetPriority(USB_HP_CAN1_TX_IRQn, 5);
    NVIC_SetPriority(USB_LP_CAN1_RX0_IRQn, 5);
    const tusb_rhport_init_t configuration = {.role = TUSB_ROLE_DEVICE, .speed = TUSB_SPEED_FULL};
    return tusb_init(0, &configuration);
}

void gd32_usb_task(void) {
    tud_task_ext(0, false);
    // TinyUSB resets the configuration on bus reset without an unmount callback.
    if (mounted && !tud_mounted()) tud_umount_cb();
}

bool gd32_usb_ready(void) {
    return tud_ready();
}

bool gd32_usb_suspended(void) {
    return tud_suspended();
}

void gd32_usb_wake(void) {
    tud_remote_wakeup();
}

void gd32_usb_disconnect(void) {
    if (tud_inited()) {
        tud_deinit(0);
        RCC->APB1ENR &= ~RCC_APB1ENR_USBEN;
    }
}

bool gd32_usb_hid_send(uint8_t interface, const void *packet, uint16_t size) {
    return tud_hid_n_ready(interface) && tud_hid_n_report(interface, 0, packet, size);
}

static const void *descriptor(uint8_t type, uint8_t index, uint16_t interface) {
    const void *data = NULL;
    gd32_usb_descriptor((uint16_t)type << 8 | index, interface, &data);
    return data;
}

const uint8_t *tud_descriptor_device_cb(void) {
    return descriptor(TUSB_DESC_DEVICE, 0, 0);
}

const uint8_t *tud_descriptor_configuration_cb(uint8_t index) {
    return descriptor(TUSB_DESC_CONFIGURATION, index, 0);
}

const uint16_t *tud_descriptor_string_cb(uint8_t index, uint16_t language) {
    return descriptor(TUSB_DESC_STRING, index, language);
}

const uint8_t *tud_hid_descriptor_report_cb(uint8_t instance) {
    return descriptor(HID_DESC_TYPE_REPORT, 0, instance);
}

void tud_mount_cb(void) {
    mounted = true;
    gd32_usb_mount_changed(true);
}

void tud_umount_cb(void) {
    mounted = false;
    gd32_usb_mount_changed(false);
}

void tud_suspend_cb(bool wake_allowed) {
    gd32_usb_suspend_changed(true, wake_allowed);
}

void tud_resume_cb(void) {
    gd32_usb_suspend_changed(false, false);
}

void tud_hid_set_protocol_cb(uint8_t instance, uint8_t protocol) {
    if (instance == GD32_USB_KEYBOARD) gd32_usb_protocol_changed(protocol);
}

void tud_hid_set_report_cb(uint8_t instance, uint8_t id, hid_report_type_t type, const uint8_t *data, uint16_t size) {
    // Interrupt OUT transfers use type INVALID in TinyUSB.
    if (type == HID_REPORT_TYPE_OUTPUT || (instance == GD32_USB_RAW && type == HID_REPORT_TYPE_INVALID)) {
        gd32_usb_set_report(instance, id, data, size);
    }
}

uint16_t tud_hid_get_report_cb(uint8_t instance, uint8_t id, hid_report_type_t type, uint8_t *data, uint16_t size) {
    return type == HID_REPORT_TYPE_INPUT ? gd32_usb_get_report(instance, id, data, size) : 0;
}

bool tud_vendor_control_xfer_cb(uint8_t port, uint8_t stage, const tusb_control_request_t *request) {
    if (stage != CONTROL_STAGE_SETUP) return true;
    const void *data = NULL;
    const uint16_t size = gd32_usb_vendor_descriptor(request->bmRequestType, request->bRequest, request->wValue, request->wIndex, &data);
    return size && tud_control_xfer(port, request, (void *)data, size);
}

static void xinput_init(void) {}

static uint16_t keyboard_open(uint8_t port, const tusb_desc_interface_t *interface, uint16_t available) {
    return interface->bInterfaceNumber == GD32_USB_KEYBOARD ? hidd_open(port, interface, available) : 0;
}

static void keyboard_reset(uint8_t port) {
    // The built-in HID class resets its shared interface data.
    (void)port;
}

static bool keyboard_control(uint8_t port, uint8_t stage, const tusb_control_request_t *request) {
    // TinyUSB's default HID handling tracks a single idle rate per interface.
    // Shared HID gives each input report its own idle rate.
    if (request->bmRequestType == 0x21 && request->bRequest == HID_REQ_CONTROL_SET_IDLE) {
        return stage != CONTROL_STAGE_SETUP ||
               (gd32_usb_idle_set(tu_u16_low(request->wValue), tu_u16_high(request->wValue)) &&
                tud_control_status(port, request));
    }
    if (request->bmRequestType == 0xa1 && request->bRequest == HID_REQ_CONTROL_GET_IDLE) {
        static uint8_t idle;
        return stage != CONTROL_STAGE_SETUP ||
               (gd32_usb_idle_get(tu_u16_low(request->wValue), &idle) &&
                tud_control_xfer(port, request, &idle, sizeof(idle)));
    }
    return hidd_control_xfer_cb(port, stage, request);
}

static void xinput_reset(uint8_t port) {
    (void)port;
    xinput_descriptor = NULL;
}

static uint16_t xinput_open(uint8_t port, const tusb_desc_interface_t *interface, uint16_t available) {
    const uint16_t total = sizeof(*interface) + XINPUT_DESCRIPTOR_SIZE + 2 * sizeof(tusb_desc_endpoint_t);
    if (interface->bInterfaceNumber != GD32_USB_XINPUT || interface->bInterfaceClass != 0xff ||
        interface->bInterfaceSubClass != 0x5d || interface->bInterfaceProtocol != 1 ||
        interface->bNumEndpoints != 2 || available < total) return 0;

    const uint8_t *class_desc = (const uint8_t *)interface + sizeof(*interface);
    const tusb_desc_endpoint_t *in = (const void *)(class_desc + XINPUT_DESCRIPTOR_SIZE);
    const tusb_desc_endpoint_t *out = (const void *)((const uint8_t *)in + sizeof(*in));
    if (class_desc[0] != XINPUT_DESCRIPTOR_SIZE || class_desc[1] != HID_DESC_TYPE_HID ||
        in->bEndpointAddress != XINPUT_IN || out->bEndpointAddress != XINPUT_OUT ||
        !usbd_edpt_open(port, in) || !usbd_edpt_open(port, out) ||
        !usbd_edpt_xfer(port, XINPUT_OUT, xinput_out, sizeof(xinput_out), false)) return 0;
    xinput_descriptor = class_desc;
    return total;
}

static bool xinput_control(uint8_t port, uint8_t stage, const tusb_control_request_t *request) {
    if (stage != CONTROL_STAGE_SETUP) return true;
    if (xinput_descriptor && request->bmRequestType == 0x81 && request->bRequest == TUSB_REQ_GET_DESCRIPTOR &&
        request->wValue == (HID_DESC_TYPE_HID << 8)) {
        return tud_control_xfer(port, request, (void *)xinput_descriptor, XINPUT_DESCRIPTOR_SIZE);
    }
    return false;
}

static bool xinput_complete(uint8_t port, uint8_t endpoint, xfer_result_t result, uint32_t size) {
    (void)result;
    (void)size;
    return endpoint != XINPUT_OUT || usbd_edpt_xfer(port, endpoint, xinput_out, sizeof(xinput_out), false);
}

const usbd_class_driver_t *usbd_app_driver_get_cb(uint8_t *count) {
    static const usbd_class_driver_t drivers[] = {
        {.name = "Shared HID",
         .init = xinput_init,
         .reset = keyboard_reset,
         .open = keyboard_open,
         .control_xfer_cb = keyboard_control,
         .xfer_cb = hidd_xfer_cb},
        {.name = "XInput",
         .init = xinput_init,
         .reset = xinput_reset,
         .open = xinput_open,
         .control_xfer_cb = xinput_control,
         .xfer_cb = xinput_complete},
    };
    *count = TU_ARRAY_SIZE(drivers);
    return drivers;
}

bool gd32_usb_xinput_send(const xinput_report_t *report) {
    if (!xinput_descriptor || !tud_ready() || !usbd_edpt_claim(0, XINPUT_IN)) return false;
    memcpy(&xinput_in, report, sizeof(xinput_in));
    return usbd_edpt_xfer(0, XINPUT_IN, (uint8_t *)&xinput_in, sizeof(xinput_in), false);
}
