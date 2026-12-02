// SPDX-License-Identifier: GPL-2.0-or-later
#include <string.h>
#include "gd32_calibration.h"
#include "pcilabs_common/analogkeys.h"
#include "pcilabs_common/profiles.h"
#include "pcilabs_common/xinput_moon.h"
#include "timer.h"
#include "usb_main.h"

enum xinput_target {
    XINPUT_UNASSIGNED,
    XINPUT_LX_NEG,
    XINPUT_LX_POS,
    XINPUT_LY_NEG,
    XINPUT_LY_POS,
    XINPUT_RX_NEG,
    XINPUT_RX_POS,
    XINPUT_RY_NEG,
    XINPUT_RY_POS,
    XINPUT_LT,
    XINPUT_RT,
    XINPUT_FIRST_BUTTON
};

enum {
    XINPUT_AXIS_REST_DEADZONE = 10, // 0.10 mm
    XINPUT_AXIS_SCALE = 1024,
    XINPUT_SAVE_DELAY_MS = 200
};

static const uint8_t key_row_starts[] = {0, 14, 28, 41, 53, 65};
_Static_assert(sizeof(key_row_starts) == MATRIX_ROWS + 1, "XInput key IDs do not match the matrix");

static uint8_t xinput_mode;
static xinput_report_t pending_report = {.size = sizeof(xinput_report_t)};
static bool save_pending;
static uint32_t settings_changed_at;

extern void values_save(void);

uint8_t pcilabs_xinput_mode(void) {
    return xinput_mode;
}

void pcilabs_xinput_load_mode(uint8_t mode) {
    xinput_mode = mode & PCILABS_XINPUT_MODE_MASK;
}

static void schedule_save(void) {
    save_pending = true;
    settings_changed_at = timer_read32();
}

void pcilabs_xinput_set_mode(uint8_t mode) {
    mode &= PCILABS_XINPUT_MODE_MASK;
    if (mode == xinput_mode) return;
    pcilabs_xinput_load_mode(mode);
    schedule_save();
}

void pcilabs_xinput_set_targets(const uint8_t *entries, uint8_t count) {
    bool changed = false;
    for (uint8_t i = 0; i < count; ++i) {
        const uint8_t key_id = entries[2 * i];
        const uint8_t target = entries[2 * i + 1];
        if (key_id >= key_row_starts[MATRIX_ROWS] || target > PCILABS_XINPUT_LAST_TARGET || target == 22) continue;

        uint8_t row = 0;
        while (key_id >= key_row_starts[row + 1]) ++row;
        analog_key_t *key = &keys[row][key_id - key_row_starts[row]];
        if (key->gamepad_target != target) {
            key->gamepad_target = target;
            changed = true;
        }
    }
    if (changed) schedule_save();
}

static uint16_t normalized_travel(const analog_key_t *key) {
    if (key->value <= XINPUT_AXIS_REST_DEADZONE) return 0;
    const uint16_t range = key->switch_travel ? key->switch_travel : 400;
    if (key->value >= range) return XINPUT_AXIS_SCALE;
    return (uint32_t)(key->value - XINPUT_AXIS_REST_DEADZONE) * XINPUT_AXIS_SCALE / (range - XINPUT_AXIS_REST_DEADZONE);
}

static int16_t stick_value(uint16_t negative, uint16_t positive) {
    const int32_t difference = (int32_t)positive - negative;
    const int32_t range = difference < 0 ? 32768 : 32767;
    return difference * range / XINPUT_AXIS_SCALE;
}

void gd32_xinput_neutralize(void) {
    pending_report = (xinput_report_t){.size = sizeof(pending_report)};
}

void pcilabs_xinput_update(const matrix_row_t *physical, matrix_row_t *keyboard) {
    memcpy(keyboard, physical, MATRIX_ROWS * sizeof(*keyboard));

    xinput_report_t next = {.size = sizeof(next)};
    if (!(xinput_mode & PCILABS_XINPUT_ENABLED)) {
        pending_report = next;
        return;
    }

    uint16_t travel[XINPUT_FIRST_BUTTON] = {0};
    const bool keep_typing = xinput_mode & PCILABS_XINPUT_KEEP_TYPING;
    for (uint8_t row = 0; row < MATRIX_ROWS; ++row) {
        for (uint8_t col = 0; col < MATRIX_COLS; ++col) {
            const analog_key_t *key = &keys[row][col];
            const uint8_t target = key->gamepad_target;
            if (target == XINPUT_UNASSIGNED || !gd32_matrix_key_ready(row, col) || pcilabs_profile_shortcut_active(row, col)) continue;

            const matrix_row_t bit = (matrix_row_t)1 << col;
            if (!keep_typing) keyboard[row] &= ~bit;

            if (target < XINPUT_FIRST_BUTTON) {
                // Multiple keys assigned to the same direction use the deepest press.
                const uint16_t depth = normalized_travel(key);
                if (depth > travel[target]) travel[target] = depth;
            } else if (physical[row] & bit) {
                next.buttons |= (uint16_t)1 << (target - XINPUT_FIRST_BUTTON);
            }
        }
    }

    next.left_x = stick_value(travel[XINPUT_LX_NEG], travel[XINPUT_LX_POS]);
    next.left_y = stick_value(travel[XINPUT_LY_NEG], travel[XINPUT_LY_POS]);
    next.right_x = stick_value(travel[XINPUT_RX_NEG], travel[XINPUT_RX_POS]);
    next.right_y = stick_value(travel[XINPUT_RY_NEG], travel[XINPUT_RY_POS]);
    next.left_trigger = travel[XINPUT_LT] * 255 / XINPUT_AXIS_SCALE;
    next.right_trigger = travel[XINPUT_RT] * 255 / XINPUT_AXIS_SCALE;
    pending_report = next;
}

void housekeeping_task_kb(void) {
    static xinput_report_t last_report;
    static uint32_t last_session;
    static uint32_t last_attempt;

    if (timer_elapsed32(last_attempt) >= 1) {
        last_attempt = timer_read32();
        usb_xinput_drain_output();
        const uint32_t session = usb_xinput_session();
        if (session != last_session || memcmp(&pending_report, &last_report, sizeof(last_report)) != 0) {
            if (usb_xinput_send(&pending_report)) {
                last_session = session;
                last_report = pending_report;
            }
        }
    }

    gd32_rest_housekeeping();

    if (save_pending && timer_elapsed32(settings_changed_at) >= XINPUT_SAVE_DELAY_MS) {
        save_pending = false;
        values_save();
    }
}
