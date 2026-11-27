// SPDX-License-Identifier: GPL-2.0-or-later
// Included by RGB Matrix for the mode declarations, implementation and dispatch.
RGB_MATRIX_EFFECT(analog_visualizer)
RGB_MATRIX_EFFECT(per_key_color)
RGB_MATRIX_EFFECT(lighting_stack)

#ifdef RGB_MATRIX_CUSTOM_EFFECT_IMPLS
#include QMK_KEYBOARD_H
#include "moon_lighting.h"
#include "pcilabs_common/profiles.h"
#include "gd32_scan_profile.h"
#include "pcilabs_common/rawhid.h"
#include "host.h"

_Static_assert(RGB_MATRIX_BREATHING == 5 && RGB_MATRIX_TYPING_HEATMAP == 31 &&
               RGB_MATRIX_DIGITAL_RAIN == 32 && RGB_MATRIX_SOLID_MULTISPLASH == 44 &&
               RGB_MATRIX_CUSTOM_lighting_stack == 47, "Moon HID effect numbering changed");

typedef struct {
    uint8_t effect;
    uint8_t strength;
    uint8_t speed;
    uint8_t hue;
    uint8_t saturation;
} moon_lighting_layer_t;

enum {
    MOON_PALETTE_COUNT = MATRIX_ROWS == 1 ? MATRIX_COLS : RGB_MATRIX_LED_COUNT,
    MOON_LAYER_COLOR = 128,
    MOON_CAPS_WHEN_OFF = 1,
    MOON_RT_VISUALIZER = 2,
    MOON_RGB_ENABLE = 4,
    MOON_RGB_DISABLE = 8,
    MOON_LED_UNSET = 0,
    MOON_KEY_ACTIVE = 1,
    MOON_KEY_RESET = 2,
    MOON_KEY_REST = 10,
    MOON_SPACE_FIRST_LED = 56,
    MOON_SPACE_LAST_LED = 60,
    MOON_SPACE_KEY_ID = 58
};

typedef struct {
    RGB rgb;
    uint8_t present;
} moon_key_color_t;

typedef struct {
    moon_key_color_t palette[MOON_PALETTE_COUNT];
    RGB color;
    uint8_t hue;
    uint8_t saturation;
    uint8_t flags;
    uint8_t layer_count;
    uint8_t color_set;
    moon_lighting_layer_t layers[MOON_LIGHTING_LAYER_LIMIT];
} moon_lighting_config_t;

static RGB pcilabs_rgb_from_bytes(const uint8_t *channels) {
    return (RGB){.r = channels[0], .g = channels[1], .b = channels[2]};
}

#include "moon_lighting_storage.inc"

static moon_key_color_t staged_palette[MOON_PALETTE_COUNT];
static uint8_t staged_transaction;
static uint8_t staged_count;
#include "pcilabs_common/profile_lighting.inc"
static uint8_t key_state[MATRIX_ROWS][MATRIX_COLS];
static bool caps_drawn_off;

#if MATRIX_ROWS == 1
static const uint8_t row_starts[] = {0, MATRIX_COLS};
#else
static const uint8_t row_starts[] = {0, 14, 28, 41, 53, RGB_MATRIX_LED_COUNT};
#endif

void pcilabs_lighting_track_key(uint8_t row, uint8_t col, bool active, uint16_t travel) {
    uint8_t *state = &key_state[row][col];
    if (active) {
        *state = MOON_KEY_ACTIVE;
    } else if (travel <= MOON_KEY_REST) {
        *state = MOON_LED_UNSET;
    } else if (*state == MOON_KEY_ACTIVE) {
        *state = MOON_KEY_RESET;
    }
}

// The neighbouring LEDs have their own palette slots even though the matrix
// has only one Hall sensor for the physical Space key.
static bool pcilabs_space_neighbour_led(uint8_t led) {
    return led >= MOON_SPACE_FIRST_LED && led <= MOON_SPACE_LAST_LED && led != MOON_SPACE_KEY_ID;
}

static void pcilabs_lighting_led_position(uint8_t led, uint8_t *row, uint8_t *col) {
    *row = 0;
#if MATRIX_ROWS == 1
    for (*col = 0; *col < MATRIX_COLS; ++*col) {
        if (g_led_config.matrix_co[0][*col] == led) return;
    }
#else
    while (led >= row_starts[*row + 1]) ++*row;
    *col = (*row & 1) ? row_starts[*row + 1] - led - 1 : led - row_starts[*row];
    if (led >= MOON_SPACE_FIRST_LED && led <= MOON_SPACE_LAST_LED) *col = MOON_SPACE_KEY_ID - row_starts[4];
#endif
}

void pcilabs_lighting_stage_palette(const uint8_t *report, uint8_t length) {
    if (length < 5 || report[1] != MOON_LIGHTING_VERSION) return;
    const uint8_t transaction = report[2];
    const uint8_t start = report[3];
    const uint8_t count = report[4];
    if (!transaction || !count || count > 6 || count > (length - 5) / 4 ||
        start >= MOON_PALETTE_COUNT || count > MOON_PALETTE_COUNT - start) return;

    if (!start) {
        staged_transaction = transaction;
        staged_count = 0;
    }
    if (transaction != staged_transaction || start != staged_count) return;
    for (uint8_t i = 0; i < count; ++i) {
        const uint8_t *entry = &report[5 + i * 4];
        staged_palette[start + i] = entry[0]
            ? (moon_key_color_t){.rgb = pcilabs_rgb_from_bytes(entry + 1), .present = 1}
            : (moon_key_color_t){0};
    }
    staged_count += count;
}

static bool pcilabs_valid_lighting_effect(uint8_t effect) {
    return effect >= RGB_MATRIX_ALPHAS_MODS && effect <= RGB_MATRIX_SOLID_MULTISPLASH;
}

bool pcilabs_lighting_apply(const uint8_t *report, uint8_t length) {
    if (length < 4 || report[1] != MOON_LIGHTING_VERSION) return false;
    const uint8_t transaction = report[2];
    const uint8_t flags = report[3];

    if (!transaction && (flags == MOON_RGB_ENABLE || flags == MOON_RGB_DISABLE)) {
        if (flags == MOON_RGB_ENABLE) rgb_matrix_enable();
        else rgb_matrix_disable();
        return false;
    }

    if (length < 12 || flags & ~(MOON_CAPS_WHEN_OFF | MOON_RT_VISUALIZER)) return false;
    const uint8_t count = report[11];
    if (count > MOON_LIGHTING_LAYER_LIMIT || count > (length - 12) / 5) return false;
    moon_lighting_layer_t layers[MOON_LIGHTING_LAYER_LIMIT] = {0};
    for (uint8_t i = 0; i < count; ++i) {
        const uint8_t effect = report[12 + 5 * i] & ~MOON_LAYER_COLOR;
        if (!pcilabs_valid_lighting_effect(effect)) return false;
        for (uint8_t j = 0; j < i; ++j) {
            if ((layers[j].effect & ~MOON_LAYER_COLOR) == effect) return false;
        }
        memcpy(&layers[i], &report[12 + 5 * i], sizeof(layers[i]));
    }

    bool changed = false;
    if (transaction) {
        if (staged_transaction != transaction || staged_count != MOON_PALETTE_COUNT) return false;
        changed = memcmp(lighting_config.palette, staged_palette, sizeof(staged_palette)) != 0;
        memcpy(lighting_config.palette, staged_palette, sizeof(staged_palette));
        staged_transaction = 0;
        staged_count = 0;
    }

    const RGB color = pcilabs_rgb_from_bytes(&report[4]);
    changed |= memcmp(&lighting_config.color, &color, sizeof(color)) != 0 ||
               lighting_config.hue != report[7] || lighting_config.saturation != report[8] ||
               lighting_config.flags != flags || lighting_config.layer_count != count || !lighting_config.color_set ||
               memcmp(lighting_config.layers, layers, sizeof(layers)) != 0;
    lighting_config.color = color;
    lighting_config.color_set = 1;
    lighting_config.hue = report[7];
    lighting_config.saturation = report[8];
    lighting_config.flags = flags;
    lighting_config.layer_count = count;
    memcpy(lighting_config.layers, layers, sizeof(layers));
    const HSV hsv = {report[7], report[8], MIN(report[9], RGB_MATRIX_MAXIMUM_BRIGHTNESS)};
    rgb_matrix_set_lighting_profile(hsv, report[10]);
    return changed;
}

void pcilabs_lighting_snapshot(uint8_t *out) {
    const HSV hsv = {rgb_matrix_get_hue(), rgb_matrix_get_sat(), UINT8_MAX};
    const bool stack = rgb_matrix_get_mode() == RGB_MATRIX_CUSTOM_lighting_stack;
    const RGB color = stack && lighting_config.color_set ? lighting_config.color : hsv_to_rgb(hsv);
    memset(out, 0, 32);
    out[0] = 14;
    out[1] = MOON_LIGHTING_VERSION;
    out[3] = lighting_config.flags;
    out[4] = color.r;
    out[5] = color.g;
    out[6] = color.b;
    out[7] = hsv.h;
    out[8] = hsv.s;
    out[9] = rgb_matrix_get_val();
    out[10] = rgb_matrix_get_speed();
    if (stack) {
        out[11] = lighting_config.layer_count;
        memcpy(out + 12, lighting_config.layers, sizeof(lighting_config.layers));
    } else if (pcilabs_valid_lighting_effect(rgb_matrix_get_mode())) {
        out[11] = 1;
        out[12] = rgb_matrix_get_mode();
        out[13] = UINT8_MAX;
        out[14] = rgb_matrix_get_speed();
    }
    out += 32;
    for (uint8_t led = 0; led < MOON_PALETTE_COUNT; led++) {
        const moon_key_color_t *entry = &lighting_config.palette[led];
        *out++ = entry->present;
        *out++ = entry->rgb.r;
        *out++ = entry->rgb.g;
        *out++ = entry->rgb.b;
    }
}

static bool pcilabs_lighting_draw_caps(bool rgb_on, bool allow_when_off) {
    const bool always_on = lighting_config.flags & MOON_CAPS_WHEN_OFF;
    const uint8_t brightness = rgb_on ? rgb_matrix_get_val() : 0;
    const bool white = host_keyboard_led_state().caps_lock && (brightness || (allow_when_off && always_on));
    const uint8_t level = white ? (brightness ? brightness : RGB_MATRIX_MAXIMUM_BRIGHTNESS / 4) : 0;
    if (white || !rgb_on) {
        rgb_matrix_set_color(g_led_config.matrix_co[MATRIX_ROWS == 1 ? 0 : 2][0], level, level, level);
    }
    const bool changed = white != caps_drawn_off;
    caps_drawn_off = !rgb_on && white;
    return changed;
}

typedef struct {
    moon_lighting_layer_t settings;
    RGB pixels[RGB_MATRIX_LED_COUNT];
    bool init;
} moon_lighting_frame_layer_t;

static moon_lighting_frame_layer_t frame_layers[MOON_LIGHTING_LAYER_LIMIT];
static uint8_t frame_count;
static uint8_t render_layer;
static uint8_t render_slice;
static uint8_t compose_slice;
static bool frame_rt;
static RGB frame_color;
static moon_key_color_t frame_palette[MOON_PALETTE_COUNT];
static HSV frame_hsv;

static uint8_t heatmap_buffer[MATRIX_ROWS][MATRIX_COLS];
static uint8_t rain_buffer[MATRIX_ROWS][MATRIX_COLS];

static bool pcilabs_lighting_has_heatmap(void) {
    if (rgb_matrix_config.mode == RGB_MATRIX_TYPING_HEATMAP) return true;
    if (rgb_matrix_config.mode != RGB_MATRIX_CUSTOM_lighting_stack) return false;
    for (uint8_t i = 0; i < lighting_config.layer_count; ++i) {
        if ((lighting_config.layers[i].effect & ~MOON_LAYER_COLOR) == RGB_MATRIX_TYPING_HEATMAP) return true;
    }
    return false;
}

static void pcilabs_lighting_heatmap_key_event(uint8_t row, uint8_t col) {
    if (!rgb_matrix_config.enable || !pcilabs_lighting_has_heatmap()) return;
    memcpy(g_rgb_frame_buffer, heatmap_buffer, sizeof(heatmap_buffer));
    process_rgb_matrix_typing_heatmap(row, col);
    memcpy(heatmap_buffer, g_rgb_frame_buffer, sizeof(heatmap_buffer));
}

static bool pcilabs_lighting_brightness_effect(uint8_t effect) {
    return effect == RGB_MATRIX_BREATHING || effect == RGB_MATRIX_BAND_VAL ||
           effect == RGB_MATRIX_BAND_PINWHEEL_VAL || effect == RGB_MATRIX_BAND_SPIRAL_VAL;
}

static void pcilabs_lighting_begin_frame(uint8_t mode, bool init) {
    moon_lighting_layer_t layers[MOON_LIGHTING_LAYER_LIMIT] = {0};
    frame_count = 0;
    if (mode == RGB_MATRIX_CUSTOM_lighting_stack) {
        frame_count = lighting_config.layer_count;
        memcpy(layers, lighting_config.layers, sizeof(layers));
    } else if (pcilabs_valid_lighting_effect(mode)) {
        frame_count = 1;
        layers[0] = (moon_lighting_layer_t){.effect = mode, .strength = UINT8_MAX, .speed = rgb_matrix_config.speed};
    }
    for (uint8_t i = 0; i < MOON_LIGHTING_LAYER_LIMIT; ++i) {
        if (init || frame_layers[i].settings.effect != layers[i].effect) {
            memset(frame_layers[i].pixels, 0, sizeof(frame_layers[i].pixels));
            frame_layers[i].init = true;
        }
        frame_layers[i].settings = layers[i];
    }
    render_layer = 0;
    render_slice = 0;
    compose_slice = 0;
    frame_rt = (lighting_config.flags & MOON_RT_VISUALIZER) || mode == RGB_MATRIX_CUSTOM_analog_visualizer;
    frame_hsv = rgb_matrix_config.hsv;
    memcpy(frame_palette, lighting_config.palette, sizeof(frame_palette));
    frame_color = hsv_to_rgb((HSV){frame_hsv.h, frame_hsv.s, UINT8_MAX});
    if (mode == RGB_MATRIX_CUSTOM_lighting_stack && lighting_config.color_set &&
        lighting_config.hue == frame_hsv.h && lighting_config.saturation == frame_hsv.s) {
        frame_color = lighting_config.color;
    }
}

static void pcilabs_lighting_render_layer(led_flags_t flags) {
    moon_lighting_frame_layer_t *layer = &frame_layers[render_layer];
    const uint8_t effect = layer->settings.effect & ~MOON_LAYER_COLOR;
    const bool brightness_effect = pcilabs_lighting_brightness_effect(effect);
    const HSV saved_hsv = rgb_matrix_config.hsv;
    const uint8_t saved_speed = rgb_matrix_config.speed;
    const bool custom_color = layer->settings.effect & MOON_LAYER_COLOR;
    rgb_matrix_config.hsv = (HSV){
        custom_color ? layer->settings.hue : frame_hsv.h,
        brightness_effect ? 0 : (custom_color ? layer->settings.saturation : frame_hsv.s),
        UINT8_MAX
    };
    rgb_matrix_config.speed = layer->settings.speed;
    rgb_matrix_effect_buffer = layer->pixels;

    uint8_t *native_buffer = NULL;
    if (effect == RGB_MATRIX_TYPING_HEATMAP) native_buffer = &heatmap_buffer[0][0];
    if (effect == RGB_MATRIX_DIGITAL_RAIN) native_buffer = &rain_buffer[0][0];
    if (native_buffer) memcpy(g_rgb_frame_buffer, native_buffer, sizeof(g_rgb_frame_buffer));
    const bool init = layer->init && (effect != RGB_MATRIX_TYPING_HEATMAP || !render_slice);
    effect_params_t params = {.iter = render_slice, .flags = flags, .init = init};
    const bool more = rgb_matrix_run_effect(effect, &params);
    if (native_buffer) memcpy(native_buffer, g_rgb_frame_buffer, sizeof(g_rgb_frame_buffer));

    rgb_matrix_effect_buffer = NULL;
    rgb_matrix_config.hsv = saved_hsv;
    rgb_matrix_config.speed = saved_speed;
    if (more) {
        ++render_slice;
    } else {
        layer->init = false;
        ++render_layer;
        render_slice = 0;
    }
}

static uint8_t pcilabs_lighting_mix(uint8_t lower, uint8_t upper, uint8_t amount) {
    return ((uint16_t)lower * (UINT8_MAX - amount) + (uint16_t)upper * amount + 127) / UINT8_MAX;
}

static bool pcilabs_lighting_render(uint8_t mode, effect_params_t *params) {
    GD32_PROFILE_START(render_start);
    if (params->iter == 0) pcilabs_lighting_begin_frame(mode, params->init);
    if (render_layer < frame_count) {
        pcilabs_lighting_render_layer(params->flags);
        GD32_PROFILE_END(GD32_PROFILE_RGB_RENDER, render_start);
        return true;
    }

    const struct rgb_matrix_limits_t limits = rgb_matrix_get_limits(compose_slice++);
    for (uint8_t led = limits.led_min_index; led < limits.led_max_index; ++led) {
        if (!HAS_ANY_FLAGS(g_led_config.flags[led], params->flags)) continue;
        uint8_t row, col;
        pcilabs_lighting_led_position(led, &row, &col);
        const uint8_t key = row_starts[row] + col;
        const bool space_neighbour = pcilabs_space_neighbour_led(led);
        const uint8_t palette_key = space_neighbour ? led : key;
        RGB pixel = palette_key < MOON_PALETTE_COUNT && frame_palette[palette_key].present ? frame_palette[palette_key].rgb : frame_color;

        for (uint8_t i = 0; i < frame_count; ++i) {
            const moon_lighting_frame_layer_t *layer = &frame_layers[i];
            uint8_t layer_led = led;
            if (!space_neighbour && key == MOON_SPACE_KEY_ID && ((layer->settings.effect & ~MOON_LAYER_COLOR) == RGB_MATRIX_TYPING_HEATMAP ||
                                            (layer->settings.effect & ~MOON_LAYER_COLOR) == RGB_MATRIX_DIGITAL_RAIN)) {
                layer_led = g_led_config.matrix_co[row][col];
            }
            const RGB upper = layer->pixels[layer_led];
            const uint8_t strength = layer->settings.strength;
            if (pcilabs_lighting_brightness_effect(layer->settings.effect & ~MOON_LAYER_COLOR)) {
                const uint8_t mask = pcilabs_lighting_mix(UINT8_MAX, upper.r, strength);
                pixel.r = pcilabs_lighting_mix(0, pixel.r, mask);
                pixel.g = pcilabs_lighting_mix(0, pixel.g, mask);
                pixel.b = pcilabs_lighting_mix(0, pixel.b, mask);
            } else if (upper.r || upper.g || upper.b) {
                pixel.r = pcilabs_lighting_mix(pixel.r, upper.r, strength);
                pixel.g = pcilabs_lighting_mix(pixel.g, upper.g, strength);
                pixel.b = pcilabs_lighting_mix(pixel.b, upper.b, strength);
            }
        }

        rgb_matrix_set_color(led, pcilabs_lighting_mix(0, pixel.r, frame_hsv.v),
                             pcilabs_lighting_mix(0, pixel.g, frame_hsv.v),
                             pcilabs_lighting_mix(0, pixel.b, frame_hsv.v));
    }
    GD32_PROFILE_END(GD32_PROFILE_RGB_RENDER, render_start);
    return rgb_matrix_check_finished_leds(limits.led_max_index);
}

static void pcilabs_lighting_draw_rt(led_flags_t flags) {
    if (!frame_rt || !frame_hsv.v) return;
    for (uint8_t led = 0; led < RGB_MATRIX_LED_COUNT; ++led) {
        if (!HAS_ANY_FLAGS(g_led_config.flags[led], flags)) continue;
        uint8_t row, col;
        pcilabs_lighting_led_position(led, &row, &col);
        if (col >= MATRIX_COLS || pcilabs_space_neighbour_led(led)) continue;
        const uint8_t state = key_state[row][col];
        if (state == MOON_KEY_ACTIVE) rgb_matrix_set_color(led, 0, frame_hsv.v, 0);
        if (state == MOON_KEY_RESET) rgb_matrix_set_color(led, frame_hsv.v, 0, 0);
    }
}

static bool analog_visualizer(effect_params_t *params) {
    return pcilabs_lighting_render(RGB_MATRIX_CUSTOM_analog_visualizer, params);
}

static bool per_key_color(effect_params_t *params) {
    return pcilabs_lighting_render(RGB_MATRIX_CUSTOM_per_key_color, params);
}

static bool lighting_stack(effect_params_t *params) {
    return pcilabs_lighting_render(RGB_MATRIX_CUSTOM_lighting_stack, params);
}
#endif
