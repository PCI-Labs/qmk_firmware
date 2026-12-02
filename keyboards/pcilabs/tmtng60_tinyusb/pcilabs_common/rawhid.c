#include "rawhid.h"
#include "profiles.h"
#ifdef XINPUT_ENABLE
#    include "xinput_moon.h"
#endif
#include "pcilabs_common.h"
#include "analogkeys.h"
#include "scanfunctions.h"
#include "quantum.h"
#include "timer.h"
#include "deferred_exec.h"
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include "config.h"
#include "color.h"
#include "rgb_matrix.h"
#include "raw_hid.h"
#ifdef PCILABS_LAYERED_LIGHTING
#    include "moon_lighting.h"
#endif

#include "device_protocol.inc"
#ifdef PCILABS_GD32_LUT_CALIBRATION
#    include "gd32_calibration.h"
#endif

#ifdef GD32_SCAN_PROFILE
#    include "gd32_scan_profile.h"
#endif

#ifdef PCILABS_TRAVEL_TELEMETRY
#if MATRIX_ROWS != 1
#    include "multiplexer/multiplexer.h"
#endif

enum {
    TRAVEL_VERSION = 1, TRAVEL_HEADER_SIZE = 4, TRAVEL_REPORT_SIZE = 32,
    TRAVEL_STREAM_CONTROL = 0x19, TRAVEL_STREAM_DATA = 0x1A,
    TRAVEL_STREAM_MIN_PERIOD = 20, TRAVEL_STREAM_MAX_PERIOD = 100, TRAVEL_STREAM_LEASE = 1500,
};
_Static_assert(TRAVEL_HEADER_SIZE + MATRIX_COLS * sizeof(uint16_t) <= TRAVEL_REPORT_SIZE, "Travel report must fit one matrix row");

static uint16_t travel_snapshot[MATRIX_ROWS][MATRIX_COLS];
static uint8_t travel_sequence;
static bool travel_snapshot_valid;

static void capture_travel(uint16_t snapshot[MATRIX_ROWS][MATRIX_COLS]) {
    // Unsensed matrix positions remain 0xFFFF in the snapshot.
    memset(snapshot, 0xFF, sizeof(travel_snapshot));
#if MATRIX_ROWS == 1
    for (uint8_t col = 0; col < MATRIX_COLS; col++) snapshot[0][col] = keys[0][col].value;
#else
    for (uint8_t mux = 0; mux < MUXES; ++mux) {
        for (uint8_t channel = 0; channel < MUX_CHANNELS; ++channel) {
            const mux_t position = mux_index[mux][channel];
            if (position.row >= MATRIX_ROWS || position.col >= MATRIX_COLS) continue;
            snapshot[position.row][position.col] = keys[position.row][position.col].value;
        }
    }
#endif
}

static void encode_travel_row(uint8_t *report, const uint16_t *values) {
    for (uint8_t col = 0; col < MATRIX_COLS; ++col) {
        report[TRAVEL_HEADER_SIZE + col * 2] = (uint8_t)values[col];
        report[TRAVEL_HEADER_SIZE + col * 2 + 1] = (uint8_t)(values[col] >> 8);
    }
}

static void raw_hid_send_key_travel(const uint8_t *request, uint8_t length) {
    if (length < TRAVEL_HEADER_SIZE || request[1] != TRAVEL_VERSION || request[3] >= MATRIX_ROWS) return;

    const uint8_t sequence = request[2];
    const uint8_t row = request[3];
    if (row == 0) {
        capture_travel(travel_snapshot);
        travel_sequence = sequence;
        travel_snapshot_valid = true;
    } else if (!travel_snapshot_valid || sequence != travel_sequence) {
        return;
    }

    uint8_t report[TRAVEL_REPORT_SIZE] = {SEND_KEY_TRAVEL, TRAVEL_VERSION, sequence, row};
    encode_travel_row(report, travel_snapshot[row]);
    raw_hid_send(report, sizeof(report));
}

static uint16_t stream_snapshot[MATRIX_ROWS][MATRIX_COLS];
static uint32_t stream_renewed, stream_captured;
static uint8_t stream_period, stream_token, stream_sequence, stream_row;

void pcilabs_travel_stream_stop(void) {
    stream_period = 0;
}

static void travel_stream_control(const uint8_t *request, uint8_t length) {
    if (length != TRAVEL_REPORT_SIZE || request[1] != TRAVEL_VERSION) return;
    const uint8_t token = request[2];
    const uint8_t period = request[3];
    if (!period) {
        if (token == stream_token) pcilabs_travel_stream_stop();
        return;
    }
    if (period < TRAVEL_STREAM_MIN_PERIOD || period > TRAVEL_STREAM_MAX_PERIOD) return;
    const uint32_t now = timer_read32();
    if (!stream_period || token != stream_token) {
        stream_captured = now - period;
        stream_row = MATRIX_ROWS;
    }
    stream_period = period;
    stream_token = token;
    stream_renewed = now;
}

void pcilabs_travel_stream_task(bool (*try_send)(const uint8_t *, uint8_t)) {
    if (!stream_period) return;
    const uint32_t now = timer_read32();
    if (now - stream_renewed >= TRAVEL_STREAM_LEASE) {
        pcilabs_travel_stream_stop();
        return;
    }
    if (now - stream_captured >= stream_period) {
        // Drop any unfinished frame. Telemetry uses the latest scan and never waits on USB.
        capture_travel(stream_snapshot);
        stream_captured = now;
        stream_row = 0;
        ++stream_sequence;
    }
    if (stream_row >= MATRIX_ROWS) return;
    uint8_t report[TRAVEL_REPORT_SIZE] = {TRAVEL_STREAM_DATA, stream_token, stream_sequence, stream_row};
    encode_travel_row(report, stream_snapshot[stream_row]);
    if (try_send(report, sizeof(report))) ++stream_row;
}
#endif

#ifdef RGB_MATRIX_CUSTOM_KB
bool pcilabs_set_key_rgb_color(uint8_t key_id, uint8_t red, uint8_t green, uint8_t blue);
void pcilabs_save_key_rgb_colors(void);

#ifdef DEFERRED_EXEC_ENABLE
static deferred_token per_key_rgb_save_token;
static bool per_key_rgb_save_scheduled;

static uint32_t pcilabs_per_key_rgb_save_callback(uint32_t trigger_time, void *cb_arg) {
    pcilabs_save_key_rgb_colors();
    per_key_rgb_save_scheduled = false;
    return 0;
}
#endif

static void pcilabs_schedule_key_rgb_save(void) {
    if (pcilabs_profiles_enabled()) return;
#ifdef DEFERRED_EXEC_ENABLE
    if (per_key_rgb_save_scheduled && extend_deferred_exec(per_key_rgb_save_token, 500)) return;

    per_key_rgb_save_token = defer_exec(500, pcilabs_per_key_rgb_save_callback, NULL);
    per_key_rgb_save_scheduled = per_key_rgb_save_token != INVALID_DEFERRED_TOKEN;
    if (!per_key_rgb_save_scheduled) pcilabs_save_key_rgb_colors();
#else
    pcilabs_save_key_rgb_colors();
#endif
}
#endif

void raw_hid_send_rgb_settings(void){
    uint8_t data[32] = {0};
    data[0] = RECIEVE_RGB_SETTINGS;
    data[1] = rgb_matrix_get_hue();
    data[2] = rgb_matrix_get_sat();
    data[3] = rgb_matrix_get_val();
    data[4] = rgb_matrix_get_mode();
    data[5] = rgb_matrix_get_speed();
#ifdef PCILABS_LAYERED_LIGHTING
    data[6] = 0x4D;
    data[7] = MOON_LIGHTING_VERSION;
    data[8] = rgb_matrix_is_enabled();
#endif
    raw_hid_send(data, 32);
}

#ifdef PCILABS_GD32_TINYUSB
static uint8_t legacy_dump;
static uint16_t legacy_position;

void pcilabs_raw_dump_reset(void) {
    legacy_dump = 0;
    legacy_position = 0;
}

static void raw_hid_send_rebind_chunk(void) {
    enum { LAYER_KEYS = MATRIX_ROWS * MATRIX_COLS, TOTAL_KEYS = DYNAMIC_KEYMAP_LAYER_COUNT * LAYER_KEYS };
    uint8_t data[32] = {RECIEVE_KEY_REBIND};
    uint8_t offset = 1;
    for (uint8_t item = 0; item < 7 && legacy_position < TOTAL_KEYS; ++item, ++legacy_position) {
        const uint8_t layer = legacy_position / LAYER_KEYS;
        const uint8_t row = legacy_position % LAYER_KEYS / MATRIX_COLS;
        const uint8_t col = legacy_position % MATRIX_COLS;
        data[offset++] = layer;
        data[offset++] = row;
        data[offset++] = col;
        data[offset++] = pcilabs_profile_get_keycode(layer, row, col);
    }
    data[offset] = 69;
    raw_hid_send(data, sizeof(data));
    if (legacy_position == TOTAL_KEYS) pcilabs_raw_dump_reset();
}
#endif

void raw_hid_send_key_rebinds(void){
#ifdef PCILABS_GD32_TINYUSB
    legacy_dump = SEND_KEY_REBIND;
    legacy_position = 0;
#else
    /* new rebind structure: id, [layer, row, col, keycode], ..., 69 {finish marker} */
    // /* new rebind structure: id, [layer, row, col, keycode_low, keycode_high], ..., 69 {finish marker} */
    uint8_t data[32] = {0};
    data[0] = RECIEVE_KEY_REBIND;
    uint8_t data_idx = 1;
    for (uint8_t layer = 0; layer < DYNAMIC_KEYMAP_LAYER_COUNT; layer++){
        for (uint8_t row = 0; row < MATRIX_ROWS; row++) {
            for (uint8_t col = 0; col < MATRIX_COLS; col++) {
                uint8_t keycode = pcilabs_profile_get_keycode(layer, row, col); // TODO: make it 16 bit when software will be ready
                // uint16_t keycode = pcilabs_profile_get_keycode(layer, row, col);
                // uint8_t keycode_low  = keycode & 255;
                // uint8_t keycode_high = keycode >> 8;
                if(data_idx + 4 >= 31) {
                // if(data_idx + 5 >= 31) {
                    data[data_idx] = 69;
                    raw_hid_send(data, 32);
                    data_idx = 1;
                    memset(&data[1], 0, 31);
                }
                uint8_t rebind[4] = {layer, row, col, keycode};
                // uint8_t rebind[5] = {layer, row, col, keycode_low, keycode_high};
                memcpy(&data[data_idx], rebind, 4);
                data_idx += 4;
                // memcpy(&data[data_idx], rebind, 5);
                // data_idx += 5;
            }
        }
    }
    if(data[data_idx] != 0){
        data[data_idx + 1] = 69;
        raw_hid_send(data, 32);
    }
#endif
}

void raw_hid_send_key_config(uint8_t row_num, uint16_t row_val, const key_config_t *key_config) {
    /* new report structure:
        id, row_num, row_low, row_high, switch_type, mode,
        actuation_point_low, actuation_point_high, press_sensitivity,
        release_sensitivity, press_hysteresis, release_hysteresis
    */
    uint8_t data[32] = {0};
    data[0] = RECIEVE_KEY_CONFIG;
    data[1] = row_num;
    data[2] = (uint8_t)row_val;
    data[3] = (uint8_t)(row_val >> 8);
    memcpy(&data[4], key_config, EECONFIG_KEY_DATA_SIZE);
    raw_hid_send(data, 32);
}

static void raw_hid_send_key_config_row(uint8_t row) {
    key_config_t configs[MATRIX_COLS];
    for (uint8_t col = 0; col < MATRIX_COLS; ++col) {
        configs[col] = pcilabs_key_config(&keys[row][col]);
    }
    uint16_t sent = 0;
    for (uint8_t col = 0; col < MATRIX_COLS; ++col) {
        const uint16_t bit = (uint16_t)1 << col;
        if (sent & bit) continue;
        uint16_t matching = bit;
        for (uint8_t next = col + 1; next < MATRIX_COLS; ++next) {
            if (!memcmp(&configs[col], &configs[next], sizeof(configs[col]))) matching |= (uint16_t)1 << next;
        }
        raw_hid_send_key_config(row, matching, &configs[col]);
        sent |= matching;
    }
}

void raw_hid_send_all_key_configs(void) {
#ifdef PCILABS_GD32_TINYUSB
    legacy_dump = SEND_KEY_CONFIG;
    legacy_position = 0;
#else
    for (uint8_t row = 0; row < MATRIX_ROWS; ++row) raw_hid_send_key_config_row(row);
#endif
}

#ifdef PCILABS_GD32_TINYUSB
bool pcilabs_raw_dump_task(uint8_t available) {
    if (legacy_dump == SEND_KEY_REBIND) {
        if (available) raw_hid_send_rebind_chunk();
        return true;
    }
    if (legacy_dump == SEND_KEY_CONFIG) {
        if (available >= MATRIX_COLS) {
            raw_hid_send_key_config_row(legacy_position++);
            if (legacy_position == MATRIX_ROWS) pcilabs_raw_dump_reset();
        }
        return true;
    }
    return false;
}
#endif

#ifdef PCILABS_SAIKOU_IDENTITY
#include "saikou_identity.h"
#endif

#ifdef PCILABS_DAPBOOT_UPDATE
bool gd32_dapboot_update_receive(const uint8_t *data, uint8_t length);
#endif

void raw_hid_receive(uint8_t *data, uint8_t length) {
    if (!length) return;
#ifdef PCILABS_TRAVEL_TELEMETRY
    if (data[0] == TRAVEL_STREAM_CONTROL) {
        travel_stream_control(data, length);
        return;
    }
    if (data[0] == SEND_KEY_TRAVEL || data[0] == DEVICE_HELLO || data[0] == BOOTLOADER_JUMP ||
        data[0] == EEPROM_RESET || data[0] == 0x17) {
        pcilabs_travel_stream_stop();
    }
#endif
#ifdef PCILABS_SAIKOU_IDENTITY
    if (saikou_identity_receive(data, length)) return;
#endif
#ifdef PCILABS_DAPBOOT_UPDATE
    if (gd32_dapboot_update_receive(data, length)) return;
#endif
#ifdef GD32_SCAN_PROFILE
    if (data[0] == GD32_RGB_DIAGNOSTICS_REPORT) {
        gd32_profile_rgb_receive(data, length);
        return;
    }
#endif
#ifdef PCILABS_GD32_LUT_CALIBRATION
    if (data[0] == 0x17) {
        gd32_switch_receive(data, length);
        return;
    }
#endif
    if (data[0] == DEVICE_HELLO || data[0] == DEVICE_SNAPSHOT) {
        device_protocol_receive(data, length);
        return;
    }
    if (data[0] == PCILABS_LIGHTING_PRESET_REPORT) {
        pcilabs_profiles_presets_receive(data, length);
        return;
    }
    if (data[0] == PCILABS_PROFILE_REPORT) {
        pcilabs_profiles_receive(data, length);
        return;
    }
#ifdef PCILABS_ADVANCED_KEYS
    if (data[0] == 0x15) {
        pcilabs_profiles_advanced_receive(data, length);
        return;
    }
#endif
    report_id_t report_id = data[0];
    if (!pcilabs_profiles_accept_settings()) {
        switch (report_id) {
            case RECIEVE_RGB_SETTINGS:
            case RECIEVE_KEY_CONFIG:
            case RECIEVE_KEY_REBIND:
            case SWITCH_RGB_MODE:
            case RECEIVE_PER_KEY_RGB:
#ifdef XINPUT_ENABLE
            case RECEIVE_XINPUT_MODE:
            case RECEIVE_XINPUT_MAPPING:
#endif
#ifdef PCILABS_LAYERED_LIGHTING
            case RECEIVE_LIGHTING_STACK:
            case RECEIVE_LIGHTING_PALETTE:
#endif
                return;
            default:
                break;
        }
    }
    switch (report_id) {
        case SEND_KEYBOARD_DATA:;
            break;
        case RECIEVE_RGB_SETTINGS:;
            if (length < 6) break;
            uint8_t hue   = data[1];
            uint8_t sat   = data[2];
            uint8_t val   = data[3];
            uint8_t mode  = data[4];
            uint8_t speed = data[5];
            rgb_matrix_sethsv(hue, sat, val);
            rgb_matrix_mode(mode);
            rgb_matrix_set_speed(speed);
            break;
        case RECEIVE_PER_KEY_RGB: {
#ifdef RGB_MATRIX_CUSTOM_KB
            if (length < 2) break;
            uint8_t count = data[1] > 7 ? 7 : data[1];
            bool changed = false;
            for (uint8_t entry = 0; entry < count; entry++) {
                const uint8_t offset = 2 + entry * 4;
                if (length < offset + 4) break;
                changed |= pcilabs_set_key_rgb_color(
                    data[offset], data[offset + 1], data[offset + 2], data[offset + 3]
                );
            }
            if (changed) pcilabs_schedule_key_rgb_save();
#endif
            break;
        }
#ifdef PCILABS_LAYERED_LIGHTING
        case RECEIVE_LIGHTING_STACK:
            if (pcilabs_lighting_apply(data, length)) pcilabs_schedule_key_rgb_save();
            raw_hid_send_rgb_settings();
            break;
        case RECEIVE_LIGHTING_PALETTE:
            pcilabs_lighting_stage_palette(data, length);
            break;
#endif
#ifdef XINPUT_ENABLE
        case RECEIVE_XINPUT_MODE:
            if (length >= 2) pcilabs_xinput_set_mode(data[1]);
            break;
        case RECEIVE_XINPUT_MAPPING:
            if (length >= 2 && data[1] <= (length - 2) / 2) {
                pcilabs_xinput_set_targets(&data[2], data[1]);
            }
            break;
#endif
#ifdef PCILABS_TRAVEL_TELEMETRY
        case SEND_KEY_TRAVEL:
            raw_hid_send_key_travel(data, length);
            break;
#endif
        case RECIEVE_KEY_CONFIG:;
            if (length < 13 || data[1] >= MATRIX_ROWS || data[4] > KS_20 || data[5] > dynamic_keystroke || data[7] > 3) break;
            /* new report structure:
                id, row_num, row_low, row_high, switch_type, mode,
                actuation_point_low, actuation_point_high, press_sensitivity,
                release_sensitivity, press_hysteresis, release_hysteresis
            */
            uint8_t      row         = data[1];
            uint16_t     row_val     = (uint16_t)data[2] | (uint16_t)data[3] << 8;
            key_config_t new_config  = {
                .switch_type         = data[4],
                .mode                = pcilabs_base_mode(data[5]),
                .actuation_point     = (uint16_t)data[6] | (uint16_t)data[7] << 8,
                .press_sensitivity   = data[8],
                .release_sensitivity = data[9],
                .press_hysteresis    = data[10],
                .release_hysteresis  = data[11],
                .deadzone            = data[12]
            };
            for (uint8_t col = 0; col < MATRIX_COLS; col++) {
                if ((row_val >> col) & 1) {
#ifdef XINPUT_ENABLE
                    new_config.gamepad_target = keys[row][col].gamepad_target;
#endif
#ifdef PCILABS_GD32_LUT_CALIBRATION
                    new_config.switch_type = keys[row][col].switch_type;
#endif
                    pcilabs_accept_key_config(&keys[row][col], new_config);
                }
            }
            values_save();
            break;
        case RECIEVE_KEY_REBIND:;
            /* new rebind structure: id, [layer, row, col, keycode], ..., 69 {finish marker} */
            // /* new rebind structure: id, [layer, row, col, keycode_low, keycode_high], ..., 69 {finish marker} */
            for (uint8_t i = 1; i + 4 < length && data[i] != 69; i += 5) {
                uint8_t  layer   = data[i];
                uint8_t  row     = data[i + 1];
                uint8_t  col     = data[i + 2];
                //uint16_t keycode = data[i + 3];
                uint16_t keycode = (uint16_t)data[i + 3] | (uint16_t)data[i + 4] << 8;
                if (layer < DYNAMIC_KEYMAP_LAYER_COUNT && row < MATRIX_ROWS && col < MATRIX_COLS) {
                    pcilabs_profile_set_keycode(layer, row, col, keycode);
                }
            }
            break;
        case BOOTLOADER_JUMP:;
            bootloader_jump();
            break;
        case EEPROM_RESET:
            pcilabs_reset_settings();
            break;
        case SEND_RGB_SETTINGS:;
            raw_hid_send_rgb_settings();
            break;
        case SEND_KEY_CONFIG:;
            raw_hid_send_all_key_configs();
            break;
        case SEND_KEY_REBIND:;
            raw_hid_send_key_rebinds();
            break;
        case SWITCH_RGB_MODE:;
            if (data[1] == 1)
                rgb_matrix_step();
            else if (data[1] == 2)
                rgb_matrix_step_reverse();
            raw_hid_send_rgb_settings();
            break;
    }
}
