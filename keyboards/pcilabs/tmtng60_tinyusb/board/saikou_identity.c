/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "saikou_identity.h"
#include "raw_hid.h"

enum {
    UID_ADDRESS = 0x1FFFF7E8U,
    REPORT_SIZE = 32,
    REPORT_IDENTITY = 0x11,
    IDENTITY_VERSION = 1,
    TMTNG60_MODEL = 0x60,
};

static const char prefix[] = "SAIKOU";

const uint16_t *get_dynamic_usb_serial_descriptor(void);

bool saikou_read_uid(uint8_t uid[SAIKOU_UID_SIZE]) {
    const volatile uint32_t *signature = (const volatile uint32_t *)UID_ADDRESS;
    uint8_t any_set = 0;
    uint8_t all_set = 0xff;
    for (unsigned word = 0; word < 3; ++word) {
        // Match libopencm3's existing DapBoot serial: UID2, UID1, UID0,
        // with each word in little-endian byte order.
        const uint32_t value = signature[2 - word];
        for (unsigned byte = 0; byte < 4; ++byte) {
            const uint8_t digit_pair = (uint8_t)(value >> (8 * byte));
            uid[4 * word + byte] = digit_pair;
            any_set |= digit_pair;
            all_set &= digit_pair;
        }
    }
    return any_set != 0 && all_set != 0xff;
}

const uint16_t *get_dynamic_usb_serial_descriptor(void) {
    static uint16_t descriptor[1 + sizeof(prefix) - 1 + 2 * SAIKOU_UID_SIZE];
    static const char hex[] = "0123456789ABCDEF";
    uint8_t uid[SAIKOU_UID_SIZE];
    if (!saikou_read_uid(uid)) {
        descriptor[0] = 0x0302;  // Empty USB string for an invalid factory UID.
        return descriptor;
    }

    descriptor[0] = 0x0300 | sizeof(descriptor);
    unsigned index = 1;
    for (unsigned i = 0; i < sizeof(prefix) - 1; ++i) {
        descriptor[index++] = prefix[i];
    }
    for (unsigned i = 0; i < SAIKOU_UID_SIZE; ++i) {
        descriptor[index++] = hex[uid[i] >> 4];
        descriptor[index++] = hex[uid[i] & 15];
    }
    return descriptor;
}

bool saikou_identity_receive(const uint8_t *request, uint8_t length) {
    if (!length || request[0] != REPORT_IDENTITY) return false;
    if (length != REPORT_SIZE || request[1] != IDENTITY_VERSION) return true;

    uint8_t reply[REPORT_SIZE] = {REPORT_IDENTITY, IDENTITY_VERSION, request[2], TMTNG60_MODEL};
    if (saikou_read_uid(reply + 4)) {
        raw_hid_send(reply, sizeof(reply));
    }
    return true;
}
