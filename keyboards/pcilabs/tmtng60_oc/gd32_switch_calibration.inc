// SPDX-License-Identifier: GPL-2.0-or-later
enum {
    SWITCH_REPORT = 0x17, SWITCH_BEGIN = 1, SWITCH_TARGET, SWITCH_STATUS, SWITCH_SKIP, SWITCH_COMMIT, SWITCH_CANCEL,
    SWITCH_IDLE = 0, SWITCH_WAIT_TOP, SWITCH_PRESS, SWITCH_RELEASE, SWITCH_DONE, SWITCH_RETRY,
    SWITCH_OK = 0, SWITCH_INVALID, SWITCH_BUSY, SWITCH_STORAGE, SWITCH_GONE,
    SWITCH_FAILURE_NONE = 0, SWITCH_FAILURE_SIGNAL, SWITCH_FAILURE_DIRECTION, SWITCH_FAILURE_REPEAT, SWITCH_FAILURE_LIGHTING,
    SWITCH_LOAD_TOLERANCE = 32, SWITCH_TOP_TOLERANCE = 12, SWITCH_TIMEOUT_MS = 120000,
};

static const uint16_t nominal_travel[] = {400, 350, 320};
static uint16_t nominal_adc[2][3];

static struct {
    gd32_rest_table_t rest;
    gd32_switch_table_t settings;
    matrix_row_t selected[MATRIX_ROWS];
    matrix_row_t muted[MATRIX_ROWS];
    matrix_row_t edited[MATRIX_ROWS];
    uint32_t last_request;
    uint16_t started_still;
    uint16_t top;
    uint16_t filtered_top;
    uint16_t load;
    uint16_t span;
    uint16_t first_span;
    uint16_t first_top;
    uint16_t first_load;
    uint8_t id, row, col, stage, attempts, travel, failure, detected;
    bool manual, still, falling, first_falling;
} wizard;

static uint16_t absolute_difference(int32_t a, int32_t b) {
    return a >= b ? a - b : b - a;
}

static void initialize_switch_adc(void) {
    for (uint8_t type = 0; type < 2; ++type) {
        for (uint8_t travel = 0; travel < 3; ++travel) {
            uint16_t adc = 1;
            while (adc < LUT_VALUE_COUNT - 1 && luts[type].values[adc] < nominal_travel[travel]) ++adc;
            nominal_adc[type][travel] = adc;
        }
    }
}

static void refresh_switch_scale(scan_key_t *scan_key, analog_key_t *key) {
    const gd32_switch_setup_t *setup = &switch_settings[scan_key->position.row][scan_key->position.col];
    key->switch_travel = nominal_travel[setup->travel];
    scan_key->span = setup->span;
    scan_key->gain = setup->span && key->lut
                         ? ((uint32_t)nominal_adc[key->switch_type][setup->travel] * 4096U + setup->span - 1U) / setup->span
                         : 4096U;
    scan_key->peak = 0;
    scan_key->peak_samples = 0;
}

static bool switch_wizard_muted(uint8_t row, uint8_t col) {
    return wizard.id && (wizard.muted[row] & ((matrix_row_t)1 << col));
}

void gd32_switch_cancel(void) {
    if (!wizard.id) return;
    for (uint8_t row = 0; row < MATRIX_ROWS; ++row) wait_rest[row] |= wizard.muted[row];
    wizard.id = 0;
    wizard.stage = SWITCH_IDLE;
    wizard.manual = false;
}

static void switch_wizard_tick(void) {
    if (wizard.id && timer_elapsed32(wizard.last_request) >= SWITCH_TIMEOUT_MS) gd32_switch_cancel();
}

static uint16_t compensate_excursion(uint16_t excursion, switch_type_t type, uint16_t lighting_gain) {
    const uint16_t start = TRAVEL_GAIN_START_ADC * RT_DEPTH_SCALE;
    if (excursion <= start) return excursion;
    const uint16_t gain = lighting_gain + (type == latenpow ? LATENPOW_TRAVEL_GAIN : 0);
    return excursion + (((uint32_t)(excursion - start) * gain) >> GD32_LED_LOAD_SHIFT);
}

static bool switch_at_top(uint16_t raw, uint16_t load, const gd32_rest_reference_t *rest) {
    if (!rest->rest[0].adc) return false;
    const uint16_t zero = gd32_rest_zero_scaled(rest, load) / RT_DEPTH_SCALE;
    return absolute_difference(raw, zero) <= SWITCH_TOP_TOLERANCE;
}

static void switch_wizard_mute(const scan_key_t *scan_key, analog_key_t *key) {
    wizard.muted[scan_key->position.row] |= scan_key->mask;
    key->down = false;
    key->rt = (rapid_trigger_state_t){0};
}

static void switch_wizard_arm(const scan_key_t *scan_key, analog_key_t *key, uint16_t depth, uint16_t load) {
    const mux_t pos = scan_key->position;
    const matrix_row_t mask = scan_key->mask;
    if (!(wizard.selected[pos.row] & mask) || (wizard.muted[pos.row] & mask)) return;

    const bool already_active = key->down || key->gamepad_target || pcilabs_advanced_input_down(pos.row, pos.col);
    if (already_active && depth > RT_REST_DEPTH &&
        !switch_at_top(key->raw, load, &applied_references[pos.row][pos.col])) return;

    switch_wizard_mute(scan_key, key);
}

static uint8_t switch_measured_travel(switch_type_t type, uint16_t span) {
    const uint16_t estimate = luts[type].values[MIN(span, LUT_VALUE_COUNT - 1)];
    if (estimate >= (nominal_travel[0] + nominal_travel[1]) / 2) return 0;
    if (estimate >= (nominal_travel[1] + nominal_travel[2]) / 2) return 1;
    return 2;
}

static void switch_retry(uint8_t reason) {
    wizard.stage = SWITCH_RETRY;
    wizard.failure = reason;
}

static void switch_wizard_observe(const scan_key_t *scan_key, analog_key_t *key,
                                  uint16_t load, uint16_t lighting_gain, uint16_t now) {
    if (!wizard.manual || wizard.stage < SWITCH_WAIT_TOP || wizard.stage > SWITCH_RELEASE ||
        wizard.row != scan_key->position.row || wizard.col != scan_key->position.col) return;

    const uint16_t raw = key->raw;
    if (!raw || raw >= 4095) {
        switch_retry(SWITCH_FAILURE_SIGNAL);
        return;
    }
    if (wizard.stage == SWITCH_WAIT_TOP) {
        if (!wizard.still || absolute_difference(raw, wizard.top) > SWITCH_TOP_TOLERANCE ||
            absolute_difference(load, wizard.load) > SWITCH_LOAD_TOLERANCE) {
            wizard.top = raw;
            wizard.filtered_top = raw * 8;
            wizard.load = load;
            wizard.started_still = now;
            wizard.still = true;
        } else {
            wizard.filtered_top += (int32_t)raw - wizard.filtered_top / 8;
            if ((uint16_t)(now - wizard.started_still) >= GD32_REST_STABLE_MS) {
                wizard.top = (wizard.filtered_top + 4) / 8;
                wizard.stage = SWITCH_PRESS;
                wizard.span = 0;
                wizard.still = false;
            }
        }
        return;
    }
    if (absolute_difference(load, wizard.load) > SWITCH_LOAD_TOLERANCE ||
        (wizard.attempts && absolute_difference(load, wizard.first_load) > SWITCH_LOAD_TOLERANCE)) {
        switch_retry(SWITCH_FAILURE_LIGHTING);
        return;
    }
    const int16_t delta = (int16_t)raw - wizard.top;
    const uint16_t motion = absolute_difference(raw, wizard.top);
    if (wizard.stage == SWITCH_PRESS && motion >= GD32_SWITCH_MIN_SPAN) {
        wizard.falling = delta < 0;
        wizard.stage = SWITCH_RELEASE;
    }
    if (wizard.stage != SWITCH_RELEASE) return;
    if ((wizard.falling ? delta < 0 : delta > 0) && motion > wizard.span) wizard.span = motion;
    if (motion > SWITCH_TOP_TOLERANCE) {
        wizard.still = false;
        return;
    }
    if (!wizard.still) {
        wizard.still = true;
        wizard.started_still = now;
        return;
    }
    if ((uint16_t)(now - wizard.started_still) < GD32_REST_STABLE_MS) return;

    const switch_type_t type = wizard.falling ? KS_20 : latenpow;
    const uint16_t span = compensate_excursion(wizard.span * RT_DEPTH_SCALE, type, lighting_gain) / RT_DEPTH_SCALE;
    if (span < GD32_SWITCH_MIN_SPAN || span > GD32_SWITCH_MAX_SPAN) {
        switch_retry(SWITCH_FAILURE_SIGNAL);
        return;
    }
    if (!wizard.attempts) {
        // A measured return can rearm a key whose old zero leaves its input active.
        switch_wizard_mute(scan_key, key);
        wizard.attempts = 1;
        wizard.first_span = span;
        wizard.first_falling = wizard.falling;
        wizard.first_top = wizard.top;
        wizard.first_load = wizard.load;
        wizard.still = false;
        wizard.stage = SWITCH_WAIT_TOP;
        return;
    }
    if (wizard.first_falling != wizard.falling) {
        switch_retry(SWITCH_FAILURE_DIRECTION);
        return;
    }
    if (absolute_difference(wizard.first_top, wizard.top) > SWITCH_TOP_TOLERANCE ||
        absolute_difference(wizard.first_span, span) > MAX(12, wizard.first_span / 20)) {
        switch_retry(SWITCH_FAILURE_REPEAT);
        return;
    }

    gd32_rest_reference_t rest = {
        .rest = {{.adc = (wizard.first_top + wizard.top + 1) / 2, .load = (wizard.first_load + wizard.load + 1) / 2}},
        .type = type,
    };
    const mux_t pos = scan_key->position;
    const gd32_rest_reference_t *saved = &references[pos.row][pos.col];
    if (saved->rest[0].adc && saved->type == type) {
        if (absolute_difference(saved->rest[0].load, wizard.load) >= GD32_LED_LOAD_ONE / 4) rest.rest[1] = saved->rest[0];
        else rest.rest[1] = saved->rest[1];
        if (!gd32_rest_reference_valid(&rest)) rest.rest[1] = (gd32_rest_point_t){0};
    }
    wizard.rest[pos.row][pos.col] = rest;
    const uint16_t measured_span = (wizard.first_span + span + 1) / 2;
    wizard.detected = type + 1;
    wizard.travel = switch_measured_travel(type, measured_span);
    wizard.settings[pos.row][pos.col] = (gd32_switch_setup_t){
        .span = measured_span,
        .travel = wizard.travel,
        .polarity = wizard.detected,
    };
    wizard.edited[pos.row] |= scan_key->mask;
    wizard.attempts = 2;
    wizard.stage = SWITCH_DONE;
}

static void track_switch_peak(scan_key_t *scan_key, const analog_key_t *key, uint16_t load,
                              uint16_t lighting_gain) {
    const mux_t pos = scan_key->position;
    const uint16_t excursion = switch_adc_excursion(key, scan_key->zero_scaled, lighting_gain);
    const uint16_t adc = excursion / RT_DEPTH_SCALE;
    const uint16_t expected = nominal_adc[key->switch_type][switch_settings[pos.row][pos.col].travel];
    const uint16_t base = scan_key->span ? scan_key->span : expected;
    if (scan_key->peak && absolute_difference(load, scan_key->peak_load) > SWITCH_LOAD_TOLERANCE) {
        scan_key->peak_samples = 0;
        scan_key->peak_load = UINT16_MAX;
    }
    if (adc > 8) {
        if (!scan_key->peak) {
            scan_key->peak = adc;
            scan_key->peak_load = load;
            scan_key->peak_samples = 1;
        } else if (scan_key->peak_load == UINT16_MAX) {
            scan_key->peak = MAX(scan_key->peak, adc);
        } else if (adc > scan_key->peak + 3) {
            scan_key->peak = adc;
            scan_key->peak_samples = 1;
        } else if (adc + 3 >= scan_key->peak && scan_key->peak_samples < UINT8_MAX) {
            ++scan_key->peak_samples;
        }
        return;
    }
    if (!scan_key->peak) return;

    const gd32_rest_tracker_t *tracker = &trackers[pos.row][pos.col];
    if (tracker->stroke || !tracker->idle) return;
    if (scan_key->peak_samples >= 3 && absolute_difference(load, scan_key->peak_load) <= SWITCH_LOAD_TOLERANCE &&
        absolute_difference(scan_key->peak, base) <= base / 10) {
        const int32_t error = (int32_t)scan_key->peak - base;
        // A bottom-derived zero is credible only if the released key agrees within the ADC noise band.
        const int32_t old_zero = scan_key->zero_scaled / RT_DEPTH_SCALE;
        const int32_t estimated_zero = old_zero + (key->switch_type == latenpow ? error : -error);
        if (absolute_difference(key->raw, old_zero) <= 6) {
            if (scan_key->span && absolute_difference(key->raw, estimated_zero) <= 6 &&
                absolute_difference(key->raw, old_zero) >= 2 && applied_trim[pos.row][pos.col] > -30 &&
                applied_trim[pos.row][pos.col] < 30) {
                applied_trim[pos.row][pos.col] += key->raw > old_zero ? 1 : -1;
                trackers[pos.row][pos.col].trim = applied_trim[pos.row][pos.col];
                update_zero(scan_key, load);
            }
            const int update = error > 0 ? MAX(1, error / 8) : MIN(-1, error / 8);
            scan_key->span = !scan_key->span ? scan_key->peak : error ? base + update : base;
            scan_key->gain = ((uint32_t)expected * 4096U + scan_key->span - 1U) / scan_key->span;
        }
    }
    scan_key->peak = 0;
}

static uint8_t switch_begin(const uint8_t *data) {
    if (wizard.id || timer_elapsed32(last_valid_at) > INPUT_TIMEOUT_MS) return SWITCH_BUSY;
    if (!data[4]) return SWITCH_INVALID;
    memset(wizard.selected, 0, sizeof(wizard.selected));
    memset(wizard.muted, 0, sizeof(wizard.muted));
    memset(wizard.edited, 0, sizeof(wizard.edited));
    bool selected = false;
    for (uint8_t row = 0; row < MATRIX_ROWS; ++row) {
        const uint16_t requested = data[5 + row * 2] | ((uint16_t)data[6 + row * 2] << 8);
        for (uint8_t index = 0; index < scan_key_count; ++index) {
            const scan_key_t *key = &scan_keys[index];
            if (key->position.row == row && (requested & key->mask)) wizard.selected[row] |= key->mask;
        }
        if (requested != wizard.selected[row]) return SWITCH_INVALID;
        selected |= requested != 0;
    }
    if (!selected) return SWITCH_INVALID;
    memcpy(wizard.rest, references, sizeof(wizard.rest));
    memcpy(wizard.settings, switch_settings, sizeof(wizard.settings));
    wizard.id = data[4];
    wizard.stage = SWITCH_IDLE;
    return SWITCH_OK;
}

static uint8_t switch_target(const uint8_t *data) {
    const uint8_t row = data[5], col = data[6], travel = data[7], polarity = data[8], manual = data[9];
    if (row >= MATRIX_ROWS || col >= MATRIX_COLS || travel >= 3 || polarity > 2 || manual > 1 ||
        !(wizard.selected[row] & ((matrix_row_t)1 << col))) return SWITCH_INVALID;

    wizard.row = row;
    wizard.col = col;
    wizard.travel = travel;
    wizard.manual = manual;
    wizard.attempts = 0;
    wizard.failure = SWITCH_FAILURE_NONE;
    wizard.detected = 0;
    wizard.still = false;
    wizard.edited[row] &= ~((matrix_row_t)1 << col);
    if (manual) {
        wizard.stage = SWITCH_WAIT_TOP;
    } else {
        const analog_key_t *key = &keys[row][col];
        if (polarity && (!key->lut || polarity != key->switch_type + 1)) return SWITCH_INVALID;
        wizard.settings[row][col] = switch_settings[row][col];
        if (wizard.settings[row][col].travel != travel) wizard.settings[row][col].span = 0;
        wizard.settings[row][col].travel = travel;
        wizard.settings[row][col].polarity = polarity;
        wizard.edited[row] |= (matrix_row_t)1 << col;
        wizard.stage = SWITCH_DONE;
    }
    return SWITCH_OK;
}

static uint8_t switch_commit(void) {
    if (wizard.manual && wizard.stage != SWITCH_DONE && wizard.stage != SWITCH_IDLE) return SWITCH_BUSY;
    if ((uint32_t)(timer_read32() - last_valid_at) > INPUT_TIMEOUT_MS) return SWITCH_BUSY;
    bool edited = false;
    const uint16_t load = applied_load;
    for (uint8_t index = 0; index < scan_key_count; ++index) {
        const scan_key_t *scan_key = &scan_keys[index];
        const mux_t pos = scan_key->position;
        const analog_key_t *key = &keys[pos.row][pos.col];
        if (!(wizard.edited[pos.row] & scan_key->mask)) continue;

        const gd32_rest_reference_t *rest = &wizard.rest[pos.row][pos.col];
        edited = true;
        if (rest->rest[0].adc) {
            const bool manual_zero = memcmp(rest, &references[pos.row][pos.col], sizeof(*rest)) != 0;
            const bool released = manual_zero ? switch_at_top(key->raw, load, rest)
                : absolute_difference(key->raw, scan_key->zero_scaled / RT_DEPTH_SCALE) <= SWITCH_TOP_TOLERANCE;
            if (!released) return SWITCH_BUSY;
        } else if (key->lut || trackers[pos.row][pos.col].stroke) {
            return SWITCH_BUSY;
        }
    }
    if (!edited) {
        gd32_switch_cancel();
        return SWITCH_OK;
    }
    if (!gd32_rest_save(wizard.rest, wizard.settings)) return SWITCH_STORAGE;
    memcpy(references, wizard.rest, sizeof(references));
    for (uint8_t index = 0; index < scan_key_count; ++index) {
        scan_key_t *scan_key = &scan_keys[index];
        const mux_t pos = scan_key->position;
        if (!(wizard.edited[pos.row] & scan_key->mask)) continue;
        analog_key_t *key = &keys[pos.row][pos.col];
        const gd32_rest_reference_t *rest = &references[pos.row][pos.col];
        gd32_switch_setup_t *setup = &switch_settings[pos.row][pos.col];
        const gd32_switch_setup_t replacement = wizard.settings[pos.row][pos.col];
        const bool new_rest = memcmp(rest, &applied_references[pos.row][pos.col], sizeof(*rest)) != 0;
        const bool new_scale = new_rest || setup->travel != replacement.travel || setup->span != replacement.span;
        *setup = replacement;
        if (new_rest) {
            applied_references[pos.row][pos.col] = *rest;
            trackers[pos.row][pos.col] = (gd32_rest_tracker_t){0};
            applied_trim[pos.row][pos.col] = 0;
            set_switch(key, rest->type, rest->rest[0].adc);
            update_zero(scan_key, load);
        }
        key->rt = (rapid_trigger_state_t){0};
        if (new_scale) refresh_switch_scale(scan_key, key);
    }
    save_pending = false;
    gd32_switch_cancel();
    return SWITCH_OK;
}

void gd32_switch_receive(const uint8_t *data, uint8_t length) {
    if (length != 32 || data[1] != 1) return;
    uint8_t reply[32] = {SWITCH_REPORT, 1, data[2], data[3], SWITCH_OK};
    switch (data[3]) {
        case 0: {
            const uint8_t row = data[5];
            if (row >= MATRIX_ROWS) { reply[4] = SWITCH_INVALID; break; }
            reply[5] = row;
            memset(&reply[6], 0xff, MATRIX_COLS);
            for (uint8_t index = 0; index < scan_key_count; ++index) {
                const mux_t pos = scan_keys[index].position;
                if (pos.row != row) continue;
                const gd32_switch_setup_t s = switch_settings[row][pos.col];
                const analog_key_t *key = &keys[row][pos.col];
                const uint8_t detected = key->lut ? key->switch_type + 1 : 0;
                reply[6 + pos.col] = s.travel | (s.polarity << 2) | (detected << 4) | (s.span ? 0x40 : 0);
            }
            break;
        }
        case SWITCH_BEGIN:
            reply[4] = switch_begin(data);
            if (reply[4] == SWITCH_OK) wizard.last_request = timer_read32();
            break;
        default:
            if (!wizard.id || data[4] != wizard.id) { reply[4] = SWITCH_GONE; break; }
            wizard.last_request = timer_read32();
            switch (data[3]) {
                case SWITCH_TARGET: reply[4] = switch_target(data); break;
                case SWITCH_STATUS: break;
                case SWITCH_SKIP:
                    if (wizard.manual) wizard.edited[wizard.row] &= ~((matrix_row_t)1 << wizard.col);
                    wizard.manual = false;
                    wizard.stage = SWITCH_IDLE;
                    break;
                case SWITCH_COMMIT: reply[4] = switch_commit(); break;
                case SWITCH_CANCEL: gd32_switch_cancel(); break;
                default: reply[4] = SWITCH_INVALID; break;
            }
    }
    if (data[3] != 0) {
        reply[5] = wizard.stage;
        reply[6] = wizard.attempts;
        reply[7] = wizard.failure;
        reply[8] = wizard.detected;
        reply[9] = wizard.detected ? wizard.travel : UINT8_MAX;
    }
    raw_hid_send(reply, sizeof(reply));
}
