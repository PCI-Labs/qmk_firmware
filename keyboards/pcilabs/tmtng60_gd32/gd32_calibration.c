// SPDX-License-Identifier: GPL-2.0-or-later
#include "gd32_calibration.h"

#include "gd32_lighting_load.h"

enum {
    REST_CANDIDATE_MS = 30,
    REST_STILL_ADC = 6,
    REST_STILL_LOAD = 64,
    REST_STROKE_ADC = 96,
    REST_LIMIT_ADC = 64,
    REST_MOTION_ADC = 16,
    REST_SAVE_ADC = 4,
    REST_ANCHOR_SPACING = GD32_LED_LOAD_ONE / 4,
    REST_ADJUST_MS = 100,
};

static int difference(uint16_t left, uint16_t right) {
    return (int)left - right;
}

static bool within(int delta, int limit) {
    return delta >= -limit && delta <= limit;
}

static bool plausible(uint16_t adc, switch_type_t type) {
    // Overlap accommodates switches at the edge of the two measured clusters.
    return type == latenpow ? adc >= 2075 && adc <= 2320 : adc >= 1880 && adc <= 2130;
}

static int signed_travel(int adc_delta, switch_type_t type) {
    return type == latenpow ? adc_delta : -adc_delta;
}

bool gd32_rest_reference_valid(const gd32_rest_reference_t *reference) {
    const gd32_rest_point_t first = reference->rest[0];
    const gd32_rest_point_t second = reference->rest[1];
    if (!first.adc) return !second.adc;
    if (reference->type > KS_20 || first.adc >= 4095 || first.load > GD32_LED_LOAD_ONE) return false;
    if (!second.adc) return true;
    return second.adc < 4095 && second.load <= GD32_LED_LOAD_ONE &&
           !within(difference(second.load, first.load), REST_ANCHOR_SPACING - 1) &&
           within(difference(second.adc, first.adc), REST_LIMIT_ADC);
}

static uint16_t reference_zero(const gd32_rest_reference_t *reference, uint16_t load, int scale) {
    const gd32_rest_point_t first = reference->rest[0];
    const gd32_rest_point_t second = reference->rest[1];
    if (!second.adc) return first.adc * scale;
    const int span = difference(second.load, first.load);
    const int offset = difference(load, first.load);
    if ((span > 0 && offset <= 0) || (span < 0 && offset >= 0)) return first.adc * scale;
    if ((span > 0 && offset >= span) || (span < 0 && offset <= span)) return second.adc * scale;
    return first.adc * scale + difference(second.adc, first.adc) * scale * offset / span;
}

uint16_t gd32_rest_zero_scaled(const gd32_rest_reference_t *reference, uint16_t load) {
    return reference_zero(reference, load, RT_DEPTH_SCALE);
}

void gd32_rest_interrupt(gd32_rest_tracker_t *tracker) {
    tracker->stable.adc = 0;
    tracker->idle = false;
}

static uint16_t still_time(gd32_rest_tracker_t *tracker, gd32_rest_point_t sample, uint16_t now, bool key_down) {
    if (key_down) {
        gd32_rest_interrupt(tracker);
        return 0;
    }
    if (!tracker->stable.adc ||
        !within(difference(sample.adc, tracker->stable.adc), REST_STILL_ADC) ||
        !within(difference(sample.load, tracker->stable.load), REST_STILL_LOAD)) {
        tracker->stable = sample;
        tracker->filtered_adc = sample.adc << 4;
        tracker->still_since = now;
        tracker->idle = false;
        return 0;
    }
    tracker->filtered_adc += (int)sample.adc - (tracker->filtered_adc >> 4);
    return (uint16_t)(now - tracker->still_since);
}

static bool observe_first_stroke(gd32_rest_tracker_t *tracker, gd32_rest_reference_t *reference,
                                 gd32_rest_point_t sample, uint16_t still_ms) {
    if (!tracker->stroke) {
        const int delta = difference(sample.adc, tracker->probe.adc);
        const switch_type_t type = delta > 0 ? latenpow : KS_20;
        if (tracker->probe.adc && plausible(tracker->probe.adc, type) &&
            signed_travel(delta, type) >= REST_STROKE_ADC &&
            within(difference(sample.load, tracker->probe.load), REST_ANCHOR_SPACING)) {
            tracker->type = type;
            tracker->zero = tracker->probe.adc;
            tracker->stroke = true;
        } else if (still_ms >= REST_CANDIDATE_MS && (plausible(sample.adc, latenpow) || plausible(sample.adc, KS_20))) {
            // A stable point farther from electrical center can be a held key.
            const uint16_t center = 2112;
            const int candidate_distance = difference(tracker->stable.adc, center);
            const int probe_distance = difference(tracker->probe.adc, center);
            if (!tracker->probe.adc || within(candidate_distance, probe_distance < 0 ? -probe_distance : probe_distance)) {
                tracker->probe = tracker->stable;
            }
        }
        return false;
    }

    const int excursion = signed_travel(difference(sample.adc, tracker->probe.adc), tracker->type);
    const int toward_press_limit = within(difference(sample.load, tracker->probe.load), REST_STILL_LOAD) ? REST_STILL_ADC : 32;
    if (still_ms < GD32_REST_STABLE_MS || !plausible(sample.adc, tracker->type) || excursion > toward_press_limit) return false;

    reference->rest[0] = (gd32_rest_point_t){tracker->filtered_adc >> 4, sample.load};
    reference->type = tracker->type;
    tracker->zero = reference->rest[0].adc;
    tracker->probe = (gd32_rest_point_t){0};
    tracker->stroke = false;
    tracker->idle = true;
    return true;
}

static bool update_reference(gd32_rest_reference_t *reference, gd32_rest_point_t endpoint) {
    const int first_distance = difference(endpoint.load, reference->rest[0].load);
    const int second_distance = difference(endpoint.load, reference->rest[1].load);
    gd32_rest_reference_t replacement = *reference;
    if (!reference->rest[1].adc && !within(first_distance, REST_ANCHOR_SPACING - 1)) {
        replacement.rest[1] = endpoint;
    } else {
        uint8_t index = 0;
        if (reference->rest[1].adc && !within(first_distance, REST_STILL_LOAD) &&
            within(second_distance, REST_STILL_LOAD)) index = 1;

        const gd32_rest_point_t old = reference->rest[index];
        if (!within(difference(endpoint.load, old.load), REST_STILL_LOAD) ||
            within(difference(endpoint.adc, old.adc), REST_SAVE_ADC - 1)) return false;

        // Keep the calibration load of this anchor. Move its ADC value by
        // the measured error at the endpoint's actual load.
        replacement.rest[index].adc += difference(endpoint.adc, reference_zero(reference, endpoint.load, 1));
    }

    if (!gd32_rest_reference_valid(&replacement)) return false;
    *reference = replacement;
    return true;
}

static bool observe_release(gd32_rest_tracker_t *tracker, gd32_rest_reference_t *reference,
                            gd32_rest_point_t endpoint, uint16_t position, int *base) {
    const gd32_rest_point_t previous = tracker->previous_release;
    const bool repeats = previous.adc && within(difference(endpoint.adc, previous.adc), REST_STILL_ADC) &&
                         within(difference(endpoint.load, previous.load), REST_STILL_LOAD);
    tracker->previous_release = endpoint;
    tracker->probe = (gd32_rest_point_t){position, endpoint.load};
    tracker->stroke = false;
    tracker->idle = true;

    const int travel = signed_travel(difference(endpoint.adc, *base), tracker->type);
    // Repeated returns must be separated by a fresh outward motion.
    if ((travel > 0 || !within(difference(endpoint.load, reference->rest[0].load), REST_STILL_LOAD)) &&
        !repeats) return false;

    const bool changed = update_reference(reference, endpoint);
    *base = reference_zero(reference, endpoint.load, 1);
    tracker->trim = difference(endpoint.adc, *base);
    return changed;
}

bool gd32_rest_observe(gd32_rest_tracker_t *tracker, gd32_rest_reference_t *reference,
                       uint16_t adc, uint16_t load, uint16_t now, bool key_down) {
    const gd32_rest_point_t sample = {adc, load};
    if (!reference->rest[0].adc) {
        return observe_first_stroke(tracker, reference, sample, still_time(tracker, sample, now, key_down));
    }

    tracker->type = reference->type;
    int base = reference_zero(reference, load, 1);
    const int excursion = signed_travel(difference(adc, base), tracker->type);
    // Both polarities increase as the switch travels down. Offset by one
    // so that zero can represent an unset starting position.
    const uint16_t position = 1 + (tracker->type == latenpow ? adc : 4095 - adc);
    if (!tracker->stroke) {
        if (!tracker->probe.adc || !within(difference(load, tracker->probe.load), REST_STILL_LOAD) ||
            position < tracker->probe.adc) {
            tracker->probe = (gd32_rest_point_t){position, load};
        }
        if (difference(position, tracker->probe.adc) >= REST_MOTION_ADC ||
            (excursion >= REST_STROKE_ADC && key_down)) {
            tracker->stroke = true;
            tracker->peak = position;
            gd32_rest_interrupt(tracker);
        }
    }
    if (tracker->stroke && position > tracker->peak) tracker->peak = position;

    // A displaced zero can leave the logical key down after it physically
    // returns. The retreat and a stable endpoint qualify the release.
    const bool returning = tracker->stroke && difference(tracker->peak, position) >= REST_MOTION_ADC &&
                           within(excursion, REST_LIMIT_ADC);
    const bool busy = tracker->stroke ? !returning : key_down;
    const uint16_t still_ms = still_time(tracker, sample, now, busy);
    bool changed = false;
    if (still_ms >= GD32_REST_STABLE_MS) {
        const gd32_rest_point_t endpoint = {tracker->filtered_adc >> 4, sample.load};
        const int settled = signed_travel(difference(endpoint.adc, base), tracker->type);
        if (returning && within(settled, REST_LIMIT_ADC)) {
            changed = observe_release(tracker, reference, endpoint, position, &base);
        } else if (!tracker->stroke && within(settled, REST_LIMIT_ADC) && settled <= 0) {
            tracker->idle = true;
        }

        if (tracker->idle && within(settled, REST_LIMIT_ADC) && (uint16_t)(now - tracker->adjusted_at) >= REST_ADJUST_MS) {
            const int target = difference(endpoint.adc, base);
            // A stationary sample can narrow a previous correction, or
            // move the zero away from a press. Toward-press updates require
            // the confirmed release above.
            if (signed_travel(target - tracker->trim, tracker->type) < 0) {
                tracker->trim += target > tracker->trim ? 1 : -1;
            }
            tracker->adjusted_at = now;
        }
    }
    tracker->zero = base + tracker->trim;
    return changed;
}
