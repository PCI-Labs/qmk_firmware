// SPDX-License-Identifier: GPL-2.0-or-later
#include "advanced_keys.h"
#include "gd32_calibration.h"
#include "pcilabs_common/analogkeys.h"
#include "pcilabs_common/profiles.h"
#include "pcilabs_common/scanfunctions.h"
#include "pcilabs_common/xinput_moon.h"
#include "raw_hid.h"
#include "usb_main.h"
#include <string.h>

enum {
    SOCD = 1, DKS, RAPPY, MOD_TAP, TOGGLE,
    FREE = 0, WAIT_CRT_REST = 0xFD, NORMAL = 0xFE, WAIT_REST = 0xFF,
    KEY_COUNT = 65, REST_DEPTH = 15, RAPPY_MARGIN = 5,
    TOGGLE_TERM = 200, PULSE_MS = 2,
    DKS_HYSTERESIS = 5, DKS_QUEUE_SIZE = 8,
    DKS_HOLD_DOWN, DKS_HOLD_UP, DKS_TAP,
    READ = 0, BEGIN, CHUNK, COMMIT,
    INVALID = 1, STALE = 2,
    CHUNK_SIZE = 24,
    CHUNK_COUNT = (ADVANCED_TABLE_SIZE + CHUNK_SIZE - 1) / CHUNK_SIZE
};

_Static_assert(sizeof(advanced_table_t) == ADVANCED_TABLE_SIZE, "Invalid advanced table layout");

static const uint8_t row_starts[] = {0, 14, 28, 41, 53, KEY_COUNT};
static advanced_table_t applied_table;
static const advanced_table_t *active;
static const advanced_table_t *pending_table;
static uint8_t assigned[DYNAMIC_KEYMAP_LAYER_COUNT][KEY_COUNT];
static uint8_t routes[KEY_COUNT];
static uint16_t locked_codes[KEY_COUNT];
static uint8_t code_owners[256];
static uint8_t layer_owners[DYNAMIC_KEYMAP_LAYER_COUNT];
static uint8_t extra_order[30];
static uint8_t extra_count;
static uint32_t usb_session;

typedef struct {
    uint16_t code;
    uint32_t started;
    uint8_t minimum;
    bool pending_release;
} output_t;

typedef struct {
    uint8_t events[DKS_QUEUE_SIZE];
    uint8_t head;
    uint8_t count;
    bool wants_hold;
    bool resync;
    bool cooling;
    uint32_t released_at;
} dks_row_t;

typedef struct {
    output_t output[4];
    rapid_trigger_state_t rt[2];
    uint8_t pair_inputs;
    uint8_t pair_output;
    uint8_t last_pressed;
    bool bypass;
    uint8_t stages;
    dks_row_t dks[4];
    bool pressed;
    bool long_press;
    bool latched;
    uint32_t pressed_at;
} runtime_t;

static runtime_t runtime[ADVANCED_LIMIT];
static advanced_table_t transfer;
static uint16_t transfer_epoch, transfer_crc;
static uint8_t transfer_token, transfer_kind, next_chunk;

static uint16_t le16(const uint8_t *bytes) {
    return bytes[0] | (uint16_t)bytes[1] << 8;
}

static keypos_t position(uint8_t id) {
    uint8_t row = 0;
    while (id >= row_starts[row + 1]) ++row;
    return (keypos_t){.row = row, .col = id - row_starts[row]};
}

static bool physical_key(uint8_t id) {
    if (id >= KEY_COUNT) return false;
    const keypos_t key = position(id);
    return g_led_config.matrix_co[key.row][key.col] != NO_LED;
}

static bool momentary(uint16_t code) {
    return code == MO(1) || code == MO(2);
}

static bool bind_valid(uint16_t code, bool hold) {
    return IS_BASIC_KEYCODE(code) || IS_MODIFIER_KEYCODE(code) || IS_SYSTEM_KEYCODE(code) ||
           IS_CONSUMER_KEYCODE(code) || IS_MOUSE_KEYCODE(code) || (hold && momentary(code));
}

static bool pair_mode(uint8_t mode) {
    return mode == SOCD || mode == RAPPY;
}

static bool dks_masks(uint8_t flags, uint8_t *taps, uint8_t *holds) {
    *taps = 0;
    *holds = 0;
    if (flags & 0x80) {
        *taps = flags & 0x0F;
        *holds = (flags >> 4) & 7;
    } else if (flags > 31) {
        return false;
    } else if (flags & 0x10) {
        const uint8_t start = flags & 3, end = (flags >> 2) & 3;
        if (start >= end) return false;
        *holds = (1 << end) - (1 << start);
    } else {
        *taps = flags;
    }
    return (*taps | *holds) && !(*taps & *holds);
}

static bool table_valid(const advanced_table_t *table) {
    if ((table->tick_rate && table->tick_rate != 30 && table->tick_rate != 60) || table->count > ADVANCED_LIMIT) return false;
    bool used[DYNAMIC_KEYMAP_LAYER_COUNT][KEY_COUNT] = {{false}};
    for (uint8_t i = 0; i < table->count; ++i) {
        const uint8_t *entry = table->entries[i];
        const uint8_t mode = entry[0], layer = entry[1];
        if (mode < SOCD || mode > TOGGLE || layer >= DYNAMIC_KEYMAP_LAYER_COUNT) return false;
        const uint8_t count = pair_mode(mode) ? 2 : 1;
        if (count == 1 && entry[3] != UINT8_MAX) return false;
        for (uint8_t j = 0; j < count; ++j) {
            const uint8_t id = entry[2 + j];
            if (!physical_key(id) || used[layer][id]) return false;
            used[layer][id] = true;
        }
        if (pair_mode(mode)) {
            if ((mode == SOCD && entry[4] > 7) || (mode == RAPPY && entry[4])) return false;
            for (uint8_t j = 5; j <= 10; j += 5) {
                const uint16_t actuation = le16(entry + j + 1);
                if (entry[j] > continuous_dynamic_actuation || actuation > 1023) return false;
                if (entry[j] == static_actuation && (!actuation || actuation > 400)) return false;
            }
        } else if (mode == MOD_TAP) {
            const uint16_t term = le16(entry + 8);
            if (!bind_valid(le16(entry + 4), false) || !bind_valid(le16(entry + 6), true) || term < 10 || term > 1000) return false;
        } else if (mode == DKS) {
            const uint16_t upper = le16(entry + 4), lower = le16(entry + 6);
            if (upper < 6 || lower > 400 || upper + DKS_HYSTERESIS > lower) return false;
            uint8_t count = 0;
            for (uint8_t j = 0; j < 4; ++j) {
                const uint16_t code = le16(entry + 8 + j * 2);
                const uint8_t flags = entry[16 + j];
                if (!code && !flags) continue;
                uint8_t taps, holds;
                if (!dks_masks(flags, &taps, &holds) || !bind_valid(code, taps == 0)) return false;
                ++count;
            }
            if (!count) return false;
        }
    }
    return true;
}

static void edge(uint8_t id, uint16_t code, bool down) {
    if (code > KC_TRNS) action_exec_with_keycode(MAKE_KEYEVENT(position(id).row, position(id).col, down), code);
}

static void send_extra(uint8_t code, bool system) {
    if (system) host_system_send(code ? KEYCODE2SYSTEM(code) : 0);
    else host_consumer_send(code ? KEYCODE2CONSUMER(code) : 0);
}

bool pcilabs_advanced_code_edge(uint8_t code, bool pressed) {
    // Match keyboard usages across ordinary QMK actions and generated events.
    if (code < KC_A || code > KC_RIGHT_GUI) return true;
    uint8_t *count = &code_owners[code];
    const bool advanced = active && active->count;
    if (pressed) {
        const uint8_t previous = *count;
        if (*count < UINT8_MAX) ++*count;
        if (advanced && previous) return false;
    } else {
        if (!*count) return true;
        if (--*count && advanced) return false;
    }
    const bool system = IS_SYSTEM_KEYCODE(code);
    if (!system && !IS_CONSUMER_KEYCODE(code)) return true;
    if (pressed) {
        for (uint8_t i = 0; i < extra_count; ++i) {
            if (extra_order[i] != code) continue;
            --extra_count;
            memmove(extra_order + i, extra_order + i + 1, extra_count - i);
            break;
        }
        extra_order[extra_count++] = code;
        if (advanced) send_extra(code, system);
    } else {
        for (uint8_t i = 0; i < extra_count; ++i) {
            if (extra_order[i] != code) continue;
            --extra_count;
            memmove(extra_order + i, extra_order + i + 1, extra_count - i);
            break;
        }
        uint8_t latest = 0;
        for (uint8_t i = 0; i < extra_count; ++i) {
            if (IS_SYSTEM_KEYCODE(extra_order[i]) == system) latest = extra_order[i];
        }
        if (advanced) send_extra(latest, system);
    }
    return !advanced;
}

void pcilabs_advanced_layer_edge(uint8_t layer, bool pressed) {
    if (layer >= DYNAMIC_KEYMAP_LAYER_COUNT) {
        if (pressed) layer_on(layer);
        else layer_off(layer);
        return;
    }
    uint8_t *count = &layer_owners[layer];
    if (pressed) {
        if ((*count)++ == 0) layer_on(layer);
    } else if (!*count || --*count == 0) layer_off(layer);
}

void pcilabs_advanced_reset_owners(void) {
    memset(code_owners, 0, sizeof(code_owners));
    memset(layer_owners, 0, sizeof(layer_owners));
    extra_count = 0;
}

static void stop_output(output_t *output, uint8_t id) {
    if (output->code) edge(id, output->code, false);
    *output = (output_t){0};
}

static void start_output(output_t *output, uint8_t id, uint16_t code, uint8_t minimum, uint32_t now) {
    if (code <= KC_TRNS) return;
    if (output->code != code) {
        stop_output(output, id);
        edge(id, code, true);
    }
    *output = (output_t){.code = code, .started = now, .minimum = minimum};
}

static void end_output(output_t *output, uint8_t id, uint32_t now) {
    if (!output->code) return;
    if (now - output->started >= output->minimum) stop_output(output, id);
    else output->pending_release = true;
}

static void clear_entry(uint8_t index) {
    const uint8_t *entry = active->entries[index];
    runtime_t *state = &runtime[index];
    for (uint8_t slot = 0; slot < 4; ++slot) {
        const uint8_t id = pair_mode(entry[0]) && slot == 1 ? entry[3] : entry[2];
        stop_output(&state->output[slot], id);
    }
    *state = (runtime_t){0};
}

static bool pair_crt(uint8_t id, uint8_t route) {
    if (!active || !route || route > active->count) return false;
    const uint8_t *entry = active->entries[route - 1];
    return pair_mode(entry[0]) && entry[entry[2] == id ? 5 : 10] == continuous_dynamic_actuation;
}

static bool waiting_for_rest(uint8_t route) {
    return route == WAIT_REST || route == WAIT_CRT_REST;
}

static void wait_for_rest(uint8_t id) {
    routes[id] = pair_crt(id, routes[id]) ? WAIT_CRT_REST : WAIT_REST;
}

void pcilabs_advanced_clear(void) {
    if (active) {
        for (uint8_t i = 0; i < active->count; ++i) clear_entry(i);
    }
    for (uint8_t i = 0; i < KEY_COUNT; ++i) {
        if (routes[i] != FREE && routes[i] != NORMAL && !waiting_for_rest(routes[i])) wait_for_rest(i);
    }
}

void pcilabs_advanced_load(const advanced_table_t *table) {
    pcilabs_advanced_clear();
    pending_table = NULL;
    active = NULL;
    if (table && table_valid(table)) {
        applied_table = *table;
        active = &applied_table;
    }
    memset(assigned, 0, sizeof(assigned));
    if (!active) return;
    for (uint8_t i = 0; i < active->count; ++i) {
        const uint8_t *entry = active->entries[i];
        assigned[entry[1]][entry[2]] = i + 1;
        if (pair_mode(entry[0])) assigned[entry[1]][entry[3]] = i + 1;
    }
}

static bool keyboard_allowed(uint8_t id) {
    const keypos_t key = position(id);
    const uint8_t mode = pcilabs_xinput_mode();
    return gd32_matrix_key_ready(key.row, key.col) &&
           (!(mode & PCILABS_XINPUT_ENABLED) || (mode & PCILABS_XINPUT_KEEP_TYPING) || !keys[key.row][key.col].gamepad_target);
}

static uint8_t effective_layer(void) {
    return get_highest_layer(layer_state | default_layer_state);
}

static uint16_t read_depth(uint8_t id) {
    const keypos_t key = position(id);
    return keys[key.row][key.col].value;
}

bool pcilabs_advanced_physical_released(void) {
    if (!active) return true;
    for (uint8_t i = 0; i < active->count; ++i) {
        const runtime_t *state = &runtime[i];
        if (state->pair_inputs || state->stages || state->pressed) return false;
    }
    return true;
}

bool pcilabs_advanced_input_down(uint8_t row, uint8_t col) {
    const uint8_t id = row_starts[row] + col;
    if (id >= row_starts[row + 1] || !active || !routes[id] || routes[id] > active->count) return false;
    const uint8_t index = routes[id] - 1;
    const uint8_t *entry = active->entries[index];
    const runtime_t *state = &runtime[index];
    if (!pair_mode(entry[0])) return state->pressed || state->stages;
    return state->pair_inputs & (entry[2] == id ? 1U : 2U);
}

static uint16_t advanced_travel(uint8_t id) {
    const keypos_t pos = position(id);
    const analog_key_t *key = &keys[pos.row][pos.col];
    return key->switch_travel ? key->switch_travel : 400;
}

static uint16_t dks_lower(const uint8_t *entry) {
    return MIN(le16(entry + 6), advanced_travel(entry[2]));
}

static uint16_t dks_upper(const uint8_t *entry) {
    return MIN(le16(entry + 4), dks_lower(entry) - DKS_HYSTERESIS);
}

static uint16_t rest_depth(uint8_t id, uint8_t route) {
    if (route == WAIT_CRT_REST || pair_crt(id, route)) return RT_REST_DEPTH / RT_DEPTH_SCALE;
    if (!route || route > ADVANCED_LIMIT) return REST_DEPTH;
    const uint8_t *entry = active->entries[route - 1];
    uint16_t threshold;
    if (entry[0] == DKS) threshold = dks_upper(entry);
    else if (pair_mode(entry[0])) threshold = le16(entry + (entry[2] == id ? 6 : 11));
    else {
        const keypos_t key = position(id);
        threshold = keys[key.row][key.col].actuation_point;
    }
    threshold = MIN(threshold, advanced_travel(id));
    return MIN(REST_DEPTH, threshold > DKS_HYSTERESIS ? threshold - DKS_HYSTERESIS : 0);
}

static key_config_t pair_config(const analog_key_t *base, const uint8_t *config) {
    key_config_t sample = pcilabs_effective_key_config(base);
    sample.mode = config[0];
    sample.actuation_point = le16(config + 1);
    sample.press_sensitivity = config[3];
    sample.release_sensitivity = config[4];
    pcilabs_normalize_key_config(&sample);
    return sample;
}

bool pcilabs_advanced_input_can_rearm(uint8_t row, uint8_t col, uint16_t depth) {
    if (!active || !active->count) return true;
    const uint8_t id = row_starts[row] + col;
    const uint8_t layer = effective_layer();
    if (id >= row_starts[row + 1] || layer >= DYNAMIC_KEYMAP_LAYER_COUNT || !assigned[layer][id]) return true;
    const uint8_t *entry = active->entries[assigned[layer][id] - 1];
    if (entry[0] == DKS) return depth < dks_upper(entry) * RT_DEPTH_SCALE;
    if (!pair_mode(entry[0])) return true;
    return pcilabs_key_can_rearm(pair_config(&keys[row][col], entry + (entry[2] == id ? 5 : 10)), depth, advanced_travel(id));
}

static bool pair_input(runtime_t *state, const uint8_t *config, uint8_t id, uint8_t index) {
    const keypos_t pos = position(id);
    const analog_key_t *base = &keys[pos.row][pos.col];
    const bool down = (state->pair_inputs & (1U << index)) != 0;
    return pcilabs_actuate(pair_config(base, config), &state->rt[index], down, base->depth, base->value, advanced_travel(id));
}

static void process_pair(runtime_t *state, const uint8_t *entry, uint8_t route, uint32_t now) {
    uint8_t inputs = 0;
    for (uint8_t i = 0; i < 2; ++i) {
        const uint8_t id = entry[2 + i];
        if (routes[id] == route && keyboard_allowed(id)) {
            if (pair_input(state, entry + 5 + i * 5, id, i)) inputs |= 1 << i;
        } else {
            state->rt[i] = (rapid_trigger_state_t){0};
            if (routes[id] == route) wait_for_rest(id);
        }
    }
    const uint8_t fresh = inputs & ~state->pair_inputs;
    if (fresh) state->last_pressed = fresh == 2 ? 2 : 1;
    if (inputs != 3) state->bypass = false;
    uint8_t output = inputs;
    if (inputs == 3) {
        if (entry[0] == SOCD) {
            if (fresh == 3 && (entry[4] & 4)) state->bypass = true;
            if (!state->bypass) {
                const uint8_t priority = entry[4] & 3;
                output = priority == 0 ? state->last_pressed : priority == 3 ? 0 : priority;
            }
        } else {
            const int16_t delta = (int16_t)read_depth(entry[2]) - (int16_t)read_depth(entry[3]);
            if (state->pair_output == 1) output = delta <= -RAPPY_MARGIN ? 2 : 1;
            else if (state->pair_output == 2) output = delta >= RAPPY_MARGIN ? 1 : 2;
            else output = delta >= 0 ? 1 : 2;
        }
    }
    for (uint8_t i = 0; i < 2; ++i) {
        if ((state->pair_output & (1 << i)) && !(output & (1 << i))) stop_output(&state->output[i], entry[2 + i]);
    }
    for (uint8_t i = 0; i < 2; ++i) {
        if ((output & (1 << i)) && !(state->pair_output & (1 << i))) {
            const uint8_t id = entry[2 + i];
            start_output(&state->output[i], id, locked_codes[id], 0, now);
        }
    }
    state->pair_inputs = inputs;
    state->pair_output = output;
}

static void dks_enqueue(dks_row_t *row, uint8_t event) {
    if (row->resync) return;
    if (row->count == DKS_QUEUE_SIZE) {
        // Drop overdue events and return to the current hold state.
        row->head = row->count = 0;
        row->resync = true;
        return;
    }
    row->events[(row->head + row->count) % DKS_QUEUE_SIZE] = event;
    ++row->count;
}

static void dks_stage(runtime_t *state, const uint8_t *entry, uint8_t step) {
    for (uint8_t i = 0; i < 4; ++i) {
        uint8_t taps, holds;
        if (!dks_masks(entry[16 + i], &taps, &holds)) continue;
        dks_row_t *row = &state->dks[i];
        const bool hold_after = (holds & (1 << step)) != 0;
        if (row->wants_hold != hold_after) {
            row->wants_hold = hold_after;
            dks_enqueue(row, hold_after ? DKS_HOLD_DOWN : DKS_HOLD_UP);
        }
        if (taps & (1 << step)) dks_enqueue(row, DKS_TAP);
    }
    state->stages |= 1 << step;
}

static void process_dks(runtime_t *state, const uint8_t *entry) {
    const uint16_t value = read_depth(entry[2]), upper = dks_upper(entry), lower = dks_lower(entry);
    if (!(state->stages & 1) && value >= upper) dks_stage(state, entry, 0);
    if ((state->stages & 1) && !(state->stages & 2) && value >= lower) dks_stage(state, entry, 1);
    if ((state->stages & 2) && !(state->stages & 4) && value <= lower - DKS_HYSTERESIS) dks_stage(state, entry, 2);
    if ((state->stages & 1) && value <= upper - DKS_HYSTERESIS) {
        dks_stage(state, entry, 3);
        state->stages = 0;
    }
}

static void dks_release(dks_row_t *row, output_t *output, uint8_t id, uint32_t now) {
    if (!output->code) return;
    end_output(output, id, now);
    if (!output->code) {
        row->cooling = true;
        row->released_at = now;
    }
}

static void service_dks(runtime_t *state, const uint8_t *entry, uint32_t now) {
    const uint8_t id = entry[2];
    const uint8_t minimum = active->tick_rate == 30 ? 34 : active->tick_rate == 60 ? 17 : 0;
    for (uint8_t slot = 0; slot < 4; ++slot) {
        dks_row_t *row = &state->dks[slot];
        output_t *output = &state->output[slot];
        if (output->pending_release) dks_release(row, output, id, now);
        if (output->pending_release) continue;
        if (row->resync) {
            row->resync = false;
            if (output->code && !row->wants_hold) dks_enqueue(row, DKS_HOLD_UP);
            if (!output->code && row->wants_hold) dks_enqueue(row, DKS_HOLD_DOWN);
        }
        if (row->cooling && now - row->released_at >= PULSE_MS) row->cooling = false;
        while (row->count && !row->cooling && !output->pending_release) {
            const uint8_t event = row->events[row->head];
            row->head = (row->head + 1) % DKS_QUEUE_SIZE;
            --row->count;
            if (event == DKS_HOLD_UP) {
                dks_release(row, output, id, now);
            } else {
                const uint16_t code = le16(entry + 8 + slot * 2);
                start_output(output, id, code, event == DKS_TAP ? MAX(minimum, PULSE_MS) : minimum, now);
                if (event == DKS_TAP) dks_release(row, output, id, now);
            }
        }
    }
}

static void service_outputs(runtime_t *state, const uint8_t *entry, uint32_t now) {
    for (uint8_t slot = 0; slot < 4; ++slot) {
        output_t *output = &state->output[slot];
        if (output->pending_release) end_output(output, entry[2], now);
    }
}

static void process_timed(runtime_t *state, const uint8_t *entry, bool down, uint8_t layer, uint32_t now) {
    const uint8_t id = entry[2];
    const bool toggle = entry[0] == TOGGLE;
    const uint16_t term = toggle ? TOGGLE_TERM : le16(entry + 8);
    const uint16_t hold = toggle ? locked_codes[id] : le16(entry + 6);
    output_t *output = &state->output[0];
    if (toggle && state->latched && layer != entry[1]) {
        state->latched = false;
        if (!state->long_press) stop_output(output, id);
    }
    if (down && !state->pressed) {
        state->pressed_at = now;
        state->long_press = false;
        state->pressed = true;
    }
    if (!state->pressed) return;
    if (!state->long_press && now - state->pressed_at >= term) {
        state->long_press = true;
        if (!state->latched) start_output(output, id, hold, down ? 0 : PULSE_MS, now);
    }
    if (down) return;
    state->pressed = false;
    if (state->long_press) {
        if (!state->latched) end_output(output, id, now);
    } else if (toggle) {
        if (layer == entry[1]) {
            state->latched = !state->latched;
            if (state->latched) start_output(output, id, hold, 0, now);
            else stop_output(output, id);
        }
    } else {
        start_output(output, id, le16(entry + 4), PULSE_MS, now);
        end_output(output, id, now);
    }
    state->long_press = false;
}

static bool table_inputs_at_rest(const advanced_table_t *table, const matrix_row_t *physical) {
    if (!table) return true;
    for (uint8_t i = 0; i < table->count; ++i) {
        const uint8_t *entry = table->entries[i];
        const uint8_t count = pair_mode(entry[0]) ? 2 : 1;
        for (uint8_t j = 0; j < count; ++j) {
            const keypos_t key = position(entry[2 + j]);
            if (!gd32_matrix_key_ready(key.row, key.col) || keys[key.row][key.col].depth > RT_REST_DEPTH ||
                (physical[key.row] & ((matrix_row_t)1 << key.col))) return false;
        }
    }
    return true;
}

void pcilabs_advanced_scan(matrix_row_t *keyboard, const matrix_row_t *physical, uint32_t now) {
    const uint32_t session = usb_xinput_session();
    if (session != usb_session) {
        usb_session = session;
        pcilabs_advanced_clear();
    }
    if (pending_table && pcilabs_advanced_physical_released() &&
        table_inputs_at_rest(active, physical) && table_inputs_at_rest(pending_table, physical)) {
        pcilabs_advanced_load(pending_table);
    }
    if (!active || !active->count) {
        for (uint8_t id = 0; id < KEY_COUNT; ++id) {
            if (!routes[id]) continue;
            if (waiting_for_rest(routes[id])) {
                const keypos_t key = position(id);
                keyboard[key.row] &= ~((matrix_row_t)1 << key.col);
            }
            const keypos_t key = position(id);
            if (gd32_matrix_key_ready(key.row, key.col) && keys[key.row][key.col].depth <= rest_depth(id, routes[id]) * RT_DEPTH_SCALE) routes[id] = FREE;
        }
        return;
    }
    const uint8_t layer = effective_layer();
    for (uint8_t id = 0; id < KEY_COUNT; ++id) {
        const keypos_t key = position(id);
        const matrix_row_t mask = (matrix_row_t)1 << key.col;
        if (routes[id] == FREE) {
            const uint8_t assignment = layer < DYNAMIC_KEYMAP_LAYER_COUNT ? assigned[layer][id] : 0;
            if (assignment && (keys[key.row][key.col].depth > rest_depth(id, assignment) * RT_DEPTH_SCALE || (physical[key.row] & mask)) &&
                !pcilabs_profile_shortcut_active(key.row, key.col) && keyboard_allowed(id)) {
                routes[id] = assignment;
                locked_codes[id] = keymap_key_to_keycode(layer_switch_get_layer(key), key);
            } else if (physical[key.row] & mask) routes[id] = NORMAL;
        }
        if (routes[id] && routes[id] != NORMAL) keyboard[key.row] &= ~mask;
    }
    for (uint8_t index = 0; index < active->count; ++index) {
        const uint8_t *entry = active->entries[index];
        const uint8_t id = entry[2], mode = entry[0], route = index + 1;
        runtime_t *state = &runtime[index];
        if (mode != DKS) service_outputs(state, entry, now);
        if (pair_mode(mode)) {
            if (entry[1] != layer && (routes[id] == route || routes[entry[3]] == route)) {
                if (routes[id] == route) wait_for_rest(id);
                if (routes[entry[3]] == route) wait_for_rest(entry[3]);
                clear_entry(index);
            } else {
                process_pair(state, entry, route, now);
            }
        } else if (!keyboard_allowed(id)) {
            clear_entry(index);
            if (mode == DKS && routes[id] == route) routes[id] = WAIT_REST;
        } else if (mode == DKS) {
            if (routes[id] == route) process_dks(state, entry);
            service_dks(state, entry, now);
        } else {
            const keypos_t key = position(id);
            const bool down = routes[id] == route && (physical[key.row] & ((matrix_row_t)1 << key.col));
            process_timed(state, entry, down, layer, now);
        }
    }
    for (uint8_t id = 0; id < KEY_COUNT; ++id) {
        if (routes[id] == FREE) continue;
        const keypos_t key = position(id);
        const matrix_row_t mask = (matrix_row_t)1 << key.col;
        if (gd32_matrix_key_ready(key.row, key.col) && !(physical[key.row] & mask) &&
            keys[key.row][key.col].depth <= rest_depth(id, routes[id]) * RT_DEPTH_SCALE) routes[id] = FREE;
    }
}

static uint16_t crc16(const uint8_t *bytes, size_t length) {
    uint16_t crc = UINT16_MAX;
    while (length--) {
        crc ^= (uint16_t)*bytes++ << 8;
        for (uint8_t bit = 0; bit < 8; ++bit) crc = (crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0);
    }
    return crc;
}

void pcilabs_advanced_receive(const uint8_t *data, uint8_t length, advanced_table_t *table, uint16_t epoch, bool armed) {
    if (length != 32 || data[1] != 1 || !table) return;
    const uint8_t token = data[2], op = data[3], index = data[6];
    uint8_t reply[32] = {ADVANCED_REPORT, 1, token, op, INVALID, index};
    const size_t offset = (size_t)index * CHUNK_SIZE;
    uint8_t *bytes = (uint8_t *)&transfer;
    if (le16(data + 4) != epoch) reply[4] = STALE;
    else if (op == READ && index < CHUNK_COUNT) {
        if (!index) {
            transfer = *table;
            transfer_crc = crc16(bytes, sizeof(transfer));
            transfer_token = token;
            transfer_epoch = epoch;
            transfer_kind = READ;
        }
        if (transfer_kind == READ && transfer_token == token && transfer_epoch == epoch) {
            reply[4] = 0;
            reply[6] = transfer_crc;
            reply[7] = transfer_crc >> 8;
            memcpy(reply + 8, bytes + offset, MIN(CHUNK_SIZE, sizeof(transfer) - offset));
        }
    } else if (armed && op == BEGIN && !index) {
        transfer_crc = le16(data + 8);
        transfer_token = token;
        transfer_epoch = epoch;
        transfer_kind = BEGIN;
        next_chunk = 0;
        reply[4] = 0;
    } else if (armed && transfer_kind == BEGIN && transfer_token == token && transfer_epoch == epoch) {
        if (op == CHUNK && index == next_chunk && index < CHUNK_COUNT) {
            memcpy(bytes + offset, data + 8, MIN(CHUNK_SIZE, sizeof(transfer) - offset));
            ++next_chunk;
            reply[4] = 0;
        } else if (op == COMMIT && !index && next_chunk == CHUNK_COUNT) {
            transfer_kind = COMMIT;
            if (crc16(bytes, sizeof(transfer)) == transfer_crc && table_valid(&transfer)) {
                if (memcmp(table, &transfer, sizeof(transfer))) {
                    *table = transfer;
                    pending_table = table;
                }
                reply[4] = 0;
            }
        }
    }
    raw_hid_send(reply, sizeof(reply));
}
