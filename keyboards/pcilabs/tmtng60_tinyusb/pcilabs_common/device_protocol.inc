// SPDX-License-Identifier: GPL-2.0-or-later
// Raw HID settings protocol. See firmware-protocol.md in the configurator.
enum {
    DEVICE_HELLO = 0x12,
    DEVICE_SNAPSHOT = 0x13,
    DEVICE_ENVELOPE_VERSION = 1,
    DEVICE_PROTOCOL_VERSION = 1,
    DEVICE_REPORT_SIZE = 32,
    DEVICE_CHUNK_SIZE = 24,
    DEVICE_CAPABILITIES = 0
#ifdef PCILABS_LAYERED_LIGHTING
    | 1
#endif
#ifdef XINPUT_ENABLE
    | 2
#endif
#ifdef PCILABS_TRAVEL_TELEMETRY
    | 4
#endif
    ,
#ifdef PCILABS_LAYERED_LIGHTING
    DEVICE_LED_COUNT = MATRIX_ROWS == 1 ? MATRIX_COLS : RGB_MATRIX_LED_COUNT,
    DEVICE_LIGHTING_BYTES = 32 + 4 * DEVICE_LED_COUNT,
#else
    DEVICE_LED_COUNT = MATRIX_ROWS == 1 ? MATRIX_COLS : 65,
    DEVICE_LIGHTING_BYTES = 0,
#endif
    DEVICE_SNAPSHOT_SIZE = 7 + MATRIX_ROWS * MATRIX_COLS * (10 + 2 * DYNAMIC_KEYMAP_LAYER_COUNT) + DEVICE_LIGHTING_BYTES,
};

_Static_assert(DEVICE_SNAPSHOT_SIZE <= 256 * DEVICE_CHUNK_SIZE, "Snapshot must fit one-byte chunk indices");

#ifndef PCILABS_FIRMWARE_PATCH
#define PCILABS_FIRMWARE_PATCH 0
#endif
#ifndef PCILABS_MIN_APP_PATCH
#define PCILABS_MIN_APP_PATCH 1
#endif

// The release packer and configurator both inspect this record in the binary.
static const uint8_t device_firmware_metadata[] __attribute__((used)) = {
    'T', 'M', 'T', 'N', 'G', 'F', 'W', '1', PCILABS_BOARD_ID, DEVICE_PROTOCOL_VERSION, 1, 0, PCILABS_FIRMWARE_PATCH + 1, 0, 5, PCILABS_MIN_APP_PATCH
};

static uint8_t device_snapshot[DEVICE_SNAPSHOT_SIZE];
static uint8_t device_snapshot_token;
static bool device_snapshot_valid;
static uint16_t device_snapshot_crc;

static void device_write_le16(uint8_t *out, uint16_t value) {
    out[0] = value;
    out[1] = value >> 8;
}

static uint16_t device_crc16(const uint8_t *data, uint16_t length) {
    uint16_t crc = 0xFFFF;
    while (length--) {
        crc ^= (uint16_t)*data++ << 8;
        for (uint8_t bit = 0; bit < 8; bit++) crc = (crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0);
    }
    return crc;
}

#ifndef PCILABS_SAIKOU_IDENTITY
const uint16_t *get_dynamic_usb_serial_descriptor(void);
#endif

static void device_read_uid(uint8_t *out) {
    const volatile uint32_t *signature = (const volatile uint32_t *)0x1FFFF7E8U;
    for (uint8_t word = 0; word < 3; word++) {
        const uint32_t value = signature[2 - word];
        for (uint8_t byte = 0; byte < 4; byte++) out[4 * word + byte] = value >> (8 * byte);
    }
}

#ifdef PCILABS_SERIAL_DESCRIPTOR
const uint16_t *get_dynamic_usb_serial_descriptor(void) {
    static uint16_t descriptor[25];
    static const char digits[] = "0123456789ABCDEF";
    uint8_t uid[12];
    device_read_uid(uid);
    descriptor[0] = 0x0300 | sizeof(descriptor);
    for (uint8_t i = 0; i < sizeof(uid); i++) {
        descriptor[2 * i + 1] = digits[uid[i] >> 4];
        descriptor[2 * i + 2] = digits[uid[i] & 15];
    }
    return descriptor;
}
#endif

static void device_capture_snapshot(uint8_t token) {
    uint8_t *out = device_snapshot;
    *out++ = rgb_matrix_get_hue();
    *out++ = rgb_matrix_get_sat();
    *out++ = rgb_matrix_get_val();
    *out++ = rgb_matrix_get_mode();
    *out++ = rgb_matrix_get_speed();
    *out++ = rgb_matrix_is_enabled();
#ifdef XINPUT_ENABLE
    *out++ = pcilabs_xinput_mode();
#else
    *out++ = 0;
#endif
    for (uint8_t row = 0; row < MATRIX_ROWS; row++) {
        for (uint8_t col = 0; col < MATRIX_COLS; col++) {
            const key_config_t config = pcilabs_key_config(&keys[row][col]);
            *out++ = config.switch_type;
            *out++ = config.mode;
            device_write_le16(out, config.actuation_point);
            out += 2;
            *out++ = config.press_sensitivity;
            *out++ = config.release_sensitivity;
            *out++ = config.press_hysteresis;
            *out++ = config.release_hysteresis;
            *out++ = config.deadzone;
#ifdef XINPUT_ENABLE
            *out++ = config.gamepad_target;
#else
            *out++ = 0;
#endif
        }
    }
    for (uint8_t layer = 0; layer < DYNAMIC_KEYMAP_LAYER_COUNT; layer++) {
        for (uint8_t row = 0; row < MATRIX_ROWS; row++) {
            for (uint8_t col = 0; col < MATRIX_COLS; col++) {
                device_write_le16(out, pcilabs_profile_get_keycode(layer, row, col));
                out += 2;
            }
        }
    }
#ifdef PCILABS_LAYERED_LIGHTING
    pcilabs_lighting_snapshot(out);
#endif
    device_snapshot_crc = device_crc16(device_snapshot, sizeof(device_snapshot));
    device_snapshot_token = token;
    device_snapshot_valid = true;
}

static void device_protocol_receive(const uint8_t *data, uint8_t length) {
    if (length != DEVICE_REPORT_SIZE || data[1] != DEVICE_ENVELOPE_VERSION) return;
    uint8_t response[DEVICE_REPORT_SIZE] = {data[0], data[1], data[2]};
    if (data[0] == DEVICE_HELLO) {
        // Volatile read keeps the metadata bytes present even with LTO.
        const volatile uint8_t *metadata = device_firmware_metadata;
        for (uint8_t i = 0; i < 8; i++) response[3 + i] = metadata[8 + i];
        response[11] = DEVICE_CAPABILITIES | (pcilabs_profiles_enabled() ? 8 : 0);
#ifdef PCILABS_ADVANCED_KEYS
        if (pcilabs_profiles_enabled()) response[11] |= 0x10 | 0x20;
#endif
        if (pcilabs_profiles_presets_enabled()) response[11] |= 0x40;
#ifdef PCILABS_GD32_LUT_CALIBRATION
        response[11] |= 0x80;
#endif
        response[12] = MATRIX_ROWS;
        response[13] = MATRIX_COLS;
        response[14] = DYNAMIC_KEYMAP_LAYER_COUNT;
        response[15] = DEVICE_LED_COUNT;
        device_read_uid(&response[16]);
        response[28] = 'T';
        response[29] = 'M';
#ifdef PCILABS_TRAVEL_TELEMETRY
        response[30] = 1; // HELLO extension version.
        response[31] = 1; // Travel streaming.
#endif
    } else {
        const uint16_t offset = (uint16_t)data[3] * DEVICE_CHUNK_SIZE;
        if (offset >= sizeof(device_snapshot)) return;
        if (!offset) device_capture_snapshot(data[2]);
        if (!device_snapshot_valid || data[2] != device_snapshot_token) return;
        const uint16_t remaining = sizeof(device_snapshot) - offset;
        response[3] = data[3];
        device_write_le16(&response[4], sizeof(device_snapshot));
        device_write_le16(&response[6], device_snapshot_crc);
        memcpy(&response[8], &device_snapshot[offset], remaining < DEVICE_CHUNK_SIZE ? remaining : DEVICE_CHUNK_SIZE);
    }
    raw_hid_send(response, sizeof(response));
}
