// SPDX-License-Identifier: GPL-2.0-or-later
#include "rapid_trigger.h"

bool rapid_trigger_can_rearm(uint16_t depth, uint16_t actuation) {
    return depth <= RT_REST_DEPTH && depth < actuation * RT_DEPTH_SCALE;
}

void rapid_trigger_normalize(rapid_trigger_config_t *config, uint16_t range) {
    const uint16_t minimum = config->continuous ? RT_REST_DEPTH / RT_DEPTH_SCALE + 1 : 1;
    if (config->actuation < minimum) config->actuation = minimum;
    if (config->actuation > range) config->actuation = range;
    if (!config->press) config->press = 1;
    if (!config->release) config->release = 1;
}

static uint16_t release_distance(const rapid_trigger_config_t *config, uint16_t peak, uint16_t limit) {
    const uint16_t release = config->release * RT_DEPTH_SCALE;
    const uint16_t start = limit - RT_BOTTOM_BAND;
    if (peak <= start || config->deadzone <= config->release) return release;
    const uint16_t extra = (config->deadzone - config->release) * RT_DEPTH_SCALE;
    return release + (uint32_t)extra * (peak - start) / RT_BOTTOM_BAND;
}

bool rapid_trigger_step(rapid_trigger_state_t *state, const rapid_trigger_config_t *config, uint16_t depth, uint16_t range) {
    const uint16_t limit = range * RT_DEPTH_SCALE;
    const uint16_t actuation = config->actuation * RT_DEPTH_SCALE;
    if (depth > limit) depth = limit;
    if (config->continuous ? depth <= RT_REST_DEPTH : depth < actuation) {
        *state = (rapid_trigger_state_t){0};
        return false;
    }

    if (state->phase == RT_IDLE) {
        if (depth < actuation) return false;
        *state = (rapid_trigger_state_t){.phase = RT_DOWN, .extremum = depth};
        return true;
    }

    if (state->phase == RT_DOWN) {
        if (depth > state->extremum) state->extremum = depth;
        if (state->extremum - depth < release_distance(config, state->extremum, limit)) return true;
        *state = (rapid_trigger_state_t){.phase = RT_RELEASED, .extremum = depth};
        return false;
    }

    if (depth < state->extremum) state->extremum = depth;
    if (depth - state->extremum < config->press * RT_DEPTH_SCALE) return false;
    *state = (rapid_trigger_state_t){.phase = RT_DOWN, .extremum = depth};
    return true;
}
