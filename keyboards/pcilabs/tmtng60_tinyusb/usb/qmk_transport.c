// SPDX-License-Identifier: GPL-2.0-or-later
#include "gd32_usb.h"

#include "host.h"
#include "host_driver.h"
#include "raw_hid.h"
#include "pcilabs_common/rawhid.h"
#include "suspend.h"
#include "timer.h"
#include "usb_descriptor.h"
#include "usb_device_state.h"
#include <string.h>

_Static_assert((int)KEYBOARD_INTERFACE == GD32_USB_KEYBOARD && (int)RAW_INTERFACE == GD32_USB_RAW &&
                   (int)CONSOLE_INTERFACE == GD32_USB_CONSOLE && (int)XINPUT_INTERFACE == GD32_USB_XINPUT,
               "Unexpected USB interface order");
_Static_assert(RAW_EPSIZE == GD32_USB_PACKET_SIZE && SHARED_EPSIZE == GD32_USB_PACKET_SIZE &&
                   CONSOLE_EPSIZE == GD32_USB_PACKET_SIZE && XINPUT_EPSIZE == GD32_USB_PACKET_SIZE,
               "Unexpected USB endpoint size");

typedef struct {
    uint8_t bytes[GD32_USB_PACKET_SIZE];
    uint8_t size;
} packet_t;

typedef struct {
    packet_t *packets;
    uint8_t capacity, read, count;
} queue_t;

static packet_t keyboard_packets[12];
// Enough for the worst-case legacy response for one matrix row.
static packet_t raw_replies[MATRIX_COLS];
static packet_t raw_requests[4];
static queue_t keyboard_tx = {keyboard_packets, 12};
static queue_t raw_tx = {raw_replies, MATRIX_COLS};
static queue_t raw_rx = {raw_requests, 4};
static packet_t last_keyboard[REPORT_ID_COUNT + 1];
static packet_t last_raw;
static packet_t last_console;
static packet_t console_pending;
static uint32_t keyboard_sent_at[REPORT_ID_COUNT + 1];
static uint8_t idle_rates[REPORT_ID_COUNT + 1];
static uint16_t keyboard_deferred;
static uint32_t xinput_session;
static bool usb_mounted, wake_allowed;

// Keep counters in the ELF for bench analysis.
volatile uint32_t gd32_tinyusb_keyboard_overflows;
volatile uint32_t gd32_tinyusb_raw_overflows;

uint8_t keyboard_protocol = 1;
uint8_t keyboard_idle;
static uint8_t keyboard_led_state;

static bool enqueue(queue_t *queue, const void *bytes, uint8_t size) {
    if (queue->count == queue->capacity) return false;
    packet_t *packet = &queue->packets[(queue->read + queue->count) % queue->capacity];
    memcpy(packet->bytes, bytes, size);
    packet->size = size;
    ++queue->count;
    return true;
}

static void pop(queue_t *queue) {
    queue->read = (queue->read + 1) % queue->capacity;
    --queue->count;
}

static void flush(queue_t *queue, uint8_t interface, packet_t *last) {
    if (!queue->count) return;
    const packet_t *packet = &queue->packets[queue->read];
    if (gd32_usb_hid_send(interface, packet->bytes, packet->size)) {
        *last = *packet;
        pop(queue);
    }
}

static void flush_keyboard(void) {
    if (keyboard_tx.count) {
        const packet_t *packet = &keyboard_tx.packets[keyboard_tx.read];
        const uint8_t id = keyboard_protocol ? packet->bytes[0] : 0;
        if (gd32_usb_hid_send(GD32_USB_KEYBOARD, packet->bytes, packet->size)) {
            if (!(keyboard_deferred & (1U << id))) last_keyboard[id] = *packet;
            pop(&keyboard_tx);
            keyboard_sent_at[id] = timer_read32();
        }
    } else if (keyboard_deferred) {
        const uint8_t id = __builtin_ctz(keyboard_deferred);
        const packet_t *packet = &last_keyboard[id];
        if (gd32_usb_hid_send(GD32_USB_KEYBOARD, packet->bytes, packet->size)) {
            keyboard_deferred &= ~(1U << id);
            keyboard_sent_at[id] = timer_read32();
        }
    }
}

static void send_shared(const void *packet, uint8_t size) {
    if (!gd32_usb_ready()) return;
    flush_keyboard();
    if (!keyboard_deferred && enqueue(&keyboard_tx, packet, size)) {
        flush_keyboard();
        return;
    }
    // Drain queued edges first, then deliver the final state of each family.
    // A release can be the first report of its family since the FIFO filled.
    ++gd32_tinyusb_keyboard_overflows;
    const uint8_t id = keyboard_protocol ? *(const uint8_t *)packet : 0;
    memcpy(last_keyboard[id].bytes, packet, size);
    last_keyboard[id].size = size;
    keyboard_deferred |= 1U << id;
}

static uint8_t keyboard_leds(void) {
    return keyboard_led_state;
}

static void send_keyboard(report_keyboard_t *report) {
    if (keyboard_protocol) send_shared(report, KEYBOARD_REPORT_SIZE);
    else send_shared(&report->mods, 8);
}

static void send_nkro(report_nkro_t *report) {
    if (keyboard_protocol) send_shared(report, sizeof(*report));
}

static void send_mouse(report_mouse_t *report) {
    if (keyboard_protocol) send_shared(report, sizeof(*report));
}

static void send_extra(report_extra_t *report) {
    if (keyboard_protocol) send_shared(report, sizeof(*report));
}

static host_driver_t host_driver = {keyboard_leds, send_keyboard, send_nkro, send_mouse, send_extra};

uint32_t tusb_time_millis_api(void) {
    return timer_read32();
}

uint16_t gd32_usb_descriptor(uint16_t value, uint16_t index, const void **data) {
    return get_usb_descriptor(value, index, UINT16_MAX, data);
}

uint16_t gd32_usb_vendor_descriptor(uint8_t type, uint8_t request, uint16_t value, uint16_t index, const void **data) {
    return request == XINPUT_MS_VENDOR_CODE ? get_xinput_os_descriptor(type, value, index, data) : 0;
}

void gd32_usb_protocol_changed(uint8_t protocol) {
    keyboard_protocol = protocol;
    keyboard_tx.count = 0;
    keyboard_deferred = 0;
    memset(last_keyboard, 0, sizeof(last_keyboard));
}

static void clear_pending(void) {
    keyboard_tx.count = raw_tx.count = raw_rx.count = 0;
    keyboard_deferred = 0;
    pcilabs_raw_dump_reset();
#ifdef PCILABS_TRAVEL_TELEMETRY
    pcilabs_travel_stream_stop();
#endif
    last_raw.size = last_console.size = console_pending.size = 0;
    memset(last_keyboard, 0, sizeof(last_keyboard));
}

void gd32_usb_mount_changed(bool mounted) {
    usb_mounted = mounted;
    wake_allowed = false;
    keyboard_protocol = 1;
    keyboard_idle = keyboard_led_state = 0;
    memset(idle_rates, 0, sizeof(idle_rates));
    ++xinput_session;
    clear_pending();
    usb_device_state_set_configuration(mounted, mounted);
}

void gd32_usb_suspend_changed(bool suspended, bool allowed) {
    wake_allowed = allowed;
    if (suspended) {
        clear_pending();
        usb_device_state_set_suspend(usb_mounted, usb_mounted);
    } else {
        ++xinput_session;
        suspend_wakeup_init();
        usb_device_state_set_resume(usb_mounted, usb_mounted);
    }
}

bool gd32_usb_idle_set(uint8_t id, uint8_t idle) {
    if (id > REPORT_ID_COUNT) return false;
    keyboard_idle = idle;
    if (!id) memset(idle_rates, idle, sizeof(idle_rates));
    else idle_rates[id] = idle;
    return true;
}

bool gd32_usb_idle_get(uint8_t id, uint8_t *idle) {
    if (id > REPORT_ID_COUNT) return false;
    *idle = idle_rates[id];
    return true;
}

void gd32_usb_set_report(uint8_t interface, uint8_t id, const uint8_t *bytes, uint16_t size) {
    if (interface == GD32_USB_RAW && id == 0 && size == RAW_EPSIZE) {
        if (!enqueue(&raw_rx, bytes, size)) ++gd32_tinyusb_raw_overflows;
    } else if (interface == GD32_USB_KEYBOARD && size) {
        if (id == REPORT_ID_KEYBOARD || id == REPORT_ID_NKRO || (id == 0 && size == 1)) keyboard_led_state = bytes[0];
        else if (id == 0 && size == 2 && (bytes[0] == REPORT_ID_KEYBOARD || bytes[0] == REPORT_ID_NKRO)) keyboard_led_state = bytes[1];
    }
}

uint16_t gd32_usb_get_report(uint8_t interface, uint8_t id, uint8_t *data, uint16_t size) {
    const packet_t *packet = NULL;
    uint16_t offset = 0;
    uint16_t default_size = GD32_USB_PACKET_SIZE;
    if (interface == GD32_USB_KEYBOARD && id <= REPORT_ID_COUNT) {
        // GET_REPORT with ID 0 is also used for the keyboard's current report.
        const uint8_t effective_id = !keyboard_protocol ? 0 : (id ? id : REPORT_ID_KEYBOARD);
        packet = &last_keyboard[effective_id];
        offset = keyboard_protocol && id != 0;
        default_size = keyboard_protocol ? KEYBOARD_REPORT_SIZE : 8;
    } else if (interface == GD32_USB_RAW && id == 0) {
        packet = &last_raw;
    } else if (interface == GD32_USB_CONSOLE && id == 0) {
        packet = &last_console;
    }
    if (!packet) return 0;
    if (!packet->size) {
        if (size > default_size - offset) size = default_size - offset;
        memset(data, 0, size);
        if (interface == GD32_USB_KEYBOARD && keyboard_protocol && id == 0 && size) data[0] = REPORT_ID_KEYBOARD;
        return size;
    }
    if (size > packet->size - offset) size = packet->size - offset;
    memcpy(data, packet->bytes + offset, size);
    return size;
}

void protocol_setup(void) {
    usb_device_state_init();
}

void protocol_pre_init(void) {
    gd32_usb_init();
}

void protocol_post_init(void) {
    host_set_driver(&host_driver);
}

void protocol_pre_task(void) {
    gd32_usb_task();
    while (gd32_usb_suspended()) {
        suspend_power_down();
        if (wake_allowed && suspend_wakeup_condition()) gd32_usb_wake();
        gd32_usb_task();
    }
    flush_keyboard();
}

void protocol_post_task(void) {
    flush_keyboard();
    if (keyboard_tx.count || keyboard_deferred) return;
    const uint8_t first = keyboard_protocol ? 1 : 0;
    const uint8_t last = keyboard_protocol ? REPORT_ID_COUNT : 0;
    const uint32_t now = timer_read32();
    for (uint8_t id = first; id <= last; ++id) {
        const packet_t *packet = &last_keyboard[id];
        if (packet->size && idle_rates[id] && now - keyboard_sent_at[id] >= 4U * idle_rates[id] &&
            gd32_usb_hid_send(GD32_USB_KEYBOARD, packet->bytes, packet->size)) {
            keyboard_sent_at[id] = now;
            break;
        }
    }
}

void usb_disconnect(void) {
    gd32_usb_disconnect();
    gd32_usb_mount_changed(false);
}

bool usb_connected_state(void) {
    return usb_mounted;
}

bool usb_xinput_send(const xinput_report_t *report) {
    return gd32_usb_xinput_send(report);
}

void usb_xinput_drain_output(void) {
    // The TinyUSB class re-arms OUT on completion.
}

uint32_t usb_xinput_session(void) {
    return xinput_session;
}

void raw_hid_send(uint8_t *bytes, uint8_t size) {
    if (size != RAW_EPSIZE || !gd32_usb_ready()) return;
    flush(&raw_tx, GD32_USB_RAW, &last_raw);
    if (!enqueue(&raw_tx, bytes, size)) ++gd32_tinyusb_raw_overflows;
}

#ifdef PCILABS_TRAVEL_TELEMETRY
static bool send_travel_report(const uint8_t *bytes, uint8_t size) {
    return gd32_usb_hid_send(GD32_USB_RAW, bytes, size);
}
#endif

void raw_hid_task(void) {
    flush(&raw_tx, GD32_USB_RAW, &last_raw);
    if (!gd32_usb_ready() || pcilabs_raw_dump_task(raw_tx.capacity - raw_tx.count)) return;
    if (raw_rx.count && !raw_tx.count) {
        packet_t request = raw_rx.packets[raw_rx.read];
        pop(&raw_rx);
        raw_hid_receive(request.bytes, request.size);
        flush(&raw_tx, GD32_USB_RAW, &last_raw);
        return;
    }
#ifdef PCILABS_TRAVEL_TELEMETRY
    if (!raw_rx.count && !raw_tx.count && !keyboard_tx.count && !keyboard_deferred) {
        pcilabs_travel_stream_task(send_travel_report);
    }
#endif
}

int8_t sendchar(uint8_t byte) {
    if (!gd32_usb_ready() || console_pending.size == CONSOLE_EPSIZE) return 0;
    console_pending.bytes[console_pending.size++] = byte;
    return 1;
}

void console_task(void) {
    if (!console_pending.size) return;
    memset(console_pending.bytes + console_pending.size, 0, CONSOLE_EPSIZE - console_pending.size);
    if (gd32_usb_hid_send(GD32_USB_CONSOLE, console_pending.bytes, CONSOLE_EPSIZE)) {
        last_console = console_pending;
        last_console.size = CONSOLE_EPSIZE;
        console_pending.size = 0;
    }
}
