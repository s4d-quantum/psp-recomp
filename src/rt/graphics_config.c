#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#include "graphics_config.h"

#include "platform.h"
#include "settings_path.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static SrGraphicsConfig s_config;
static char s_config_path[1024];
static int s_initialized;
static int s_first_run;
static int s_live_aspect_override;
static unsigned s_features = SR_GRAPHICS_FEATURE_ALL;

static int text_equal(const char *left, const char *right) {
    while (*left && *right) {
        if (tolower((unsigned char)*left) !=
            tolower((unsigned char)*right)) {
            return 0;
        }
        left++;
        right++;
    }
    return !*left && !*right;
}

static char *trim(char *text) {
    char *end;
    while (*text && isspace((unsigned char)*text)) text++;
    end = text + strlen(text);
    while (end > text && isspace((unsigned char)end[-1])) end--;
    *end = 0;
    return text;
}

static void set_error(
    char *error, size_t error_size, int line,
    const char *message, const char *detail) {
    if (!error || !error_size) return;
    if (line > 0 && detail)
        snprintf(
            error, error_size, "line %d: %s: %s",
            line, message, detail);
    else if (line > 0)
        snprintf(error, error_size, "line %d: %s", line, message);
    else if (detail)
        snprintf(error, error_size, "%s: %s", message, detail);
    else
        snprintf(error, error_size, "%s", message);
}

static int renderer_from_name(const char *name) {
    if (text_equal(name, "auto")) return SR_GRAPHICS_RENDERER_AUTO;
    if (text_equal(name, "d3d12")) return SR_GRAPHICS_RENDERER_D3D12;
    if (text_equal(name, "sw") || text_equal(name, "software"))
        return SR_GRAPHICS_RENDERER_SOFTWARE;
    if (text_equal(name, "vk") || text_equal(name, "vulkan"))
        return SR_GRAPHICS_RENDERER_VULKAN;
    return -1;
}

static int anti_aliasing_from_name(const char *name) {
    if (text_equal(name, "off") || text_equal(name, "none"))
        return SR_GRAPHICS_ANTI_ALIASING_OFF;
    if (text_equal(name, "smaa"))
        return SR_GRAPHICS_ANTI_ALIASING_SMAA;
    return -1;
}

static int toggle_from_name(const char *name) {
    if (text_equal(name, "off")) return 0;
    if (text_equal(name, "on")) return 1;
    return -1;
}

static int parse_float_range(
    const char *value, float min_v, float max_v, float *out) {
    char *end = NULL;
    double parsed;
    if (!value || !value[0] || !out) return 0;
    errno = 0;
    parsed = strtod(value, &end);
    if (errno || !end || end == value || *trim(end) != '\0')
        return 0;
    if (!(parsed == parsed)) return 0;
    if (parsed < (double)min_v || parsed > (double)max_v)
        return 0;
    *out = (float)parsed;
    return 1;
}

static int valid_float_range(float value, float min_v, float max_v) {
    return (value == value) && value >= min_v && value <= max_v;
}

static int quality_from_name(const char *name) {
    if (text_equal(name, "auto"))
        return SR_GRAPHICS_QUALITY_AUTO;
    if (text_equal(name, "manual"))
        return SR_GRAPHICS_QUALITY_MANUAL;
    return -1;
}

static int aspect_from_name(const char *name) {
    if (!name || !name[0]) return -1;
    if (text_equal(name, "native")) return SR_GRAPHICS_ASPECT_NATIVE;
    if (text_equal(name, "16:9")) return SR_GRAPHICS_ASPECT_16_9;
    if (text_equal(name, "16:10")) return SR_GRAPHICS_ASPECT_16_10;
    if (text_equal(name, "21:9")) return SR_GRAPHICS_ASPECT_21_9;
    if (text_equal(name, "4:3")) return SR_GRAPHICS_ASPECT_4_3;
    if (text_equal(name, "stretch")) return SR_GRAPHICS_ASPECT_STRETCH;
    return -1;
}

int sr_graphics_aspect_from_name(const char *name) {
    return aspect_from_name(name);
}

static int ui_scale_mode_from_name(const char *name) {
    if (!name) return -1;
    if (text_equal(name, "auto")) return SR_GRAPHICS_UI_SCALE_AUTO;
    if (text_equal(name, "integer")) return SR_GRAPHICS_UI_SCALE_INTEGER;
    if (text_equal(name, "sharp_bilinear"))
        return SR_GRAPHICS_UI_SCALE_SHARP_BILINEAR;
    return -1;
}

unsigned sr_graphics_turn_speed_from_text(const char *text) {
    if (!text || text[0] < '1' || text[0] > '0' + (int)SR_GRAPHICS_TURN_SPEED_MAX || text[1])
        return 0u;
    return (unsigned)(text[0] - '0');
}

const char *sr_graphics_pace_name(int group) {
    static const char *const names[SR_PACE_COUNT] = {"move", "cutin", "camera", "wait"};
    return group >= 0 && group < SR_PACE_COUNT ? names[group] : NULL;
}

static unsigned pace_from_digit(const char *text) {
    return text[0] >= '1' && text[0] <= '0' + (int)SR_GRAPHICS_PACE_MAX
        ? (unsigned)(text[0] - '0') : 0u;
}

int sr_graphics_pace_from_text(const char *text, uint32_t pace[SR_PACE_COUNT]) {
    uint32_t next[SR_PACE_COUNT];
    unsigned value;
    if (!text) return 0;
    value = pace_from_digit(text);
    if (value && !text[1]) {
        for (int i = 0; i < SR_PACE_COUNT; i++) pace[i] = value;
        return 1;
    }
    memcpy(next, pace, sizeof(next));
    for (;;) {
        int group = 0;
        size_t length = 0;
        for (; group < SR_PACE_COUNT; group++) {
            length = strlen(sr_graphics_pace_name(group));
            if (!strncmp(text, sr_graphics_pace_name(group), length) && text[length] == '=') break;
        }
        if (group == SR_PACE_COUNT) return 0;
        text += length + 1u;
        value = pace_from_digit(text);
        if (!value) return 0;
        next[group] = value;
        if (!*++text) break;
        if (*text++ != ',') return 0;
    }
    memcpy(pace, next, sizeof(next));
    return 1;
}

int sr_graphics_ui_scale_mode_from_name(const char *name) {
    return ui_scale_mode_from_name(name);
}

static int input_mode_from_name(const char *name) {
    if (text_equal(name, "auto")) return SR_GRAPHICS_INPUT_AUTO;
    if (text_equal(name, "gamepad")) return SR_GRAPHICS_INPUT_GAMEPAD;
    if (text_equal(name, "keyboard")) return SR_GRAPHICS_INPUT_KEYBOARD;
    if (text_equal(name, "mouse_keyboard"))
        return SR_GRAPHICS_INPUT_MOUSE_KEYBOARD;
    return -1;
}

void sr_graphics_config_defaults(SrGraphicsConfig *config) {
    if (!config) return;
#ifdef _WIN32
    config->renderer = SR_GRAPHICS_RENDERER_D3D12;
#else
    config->renderer = SR_GRAPHICS_RENDERER_VULKAN;
#endif
#ifdef __APPLE__
    config->quality_mode = SR_GRAPHICS_QUALITY_AUTO;
    config->internal_resolution = 1u;
#else
    config->quality_mode = SR_GRAPHICS_QUALITY_MANUAL;
    config->internal_resolution = 2u;
#endif
    config->texture_scale = 1u;
    config->d3d12_full_rate = 0u;
    config->anti_aliasing = SR_GRAPHICS_ANTI_ALIASING_OFF;
    config->skip_startup = 0u;
    config->post_chain[0] = '\0';
    config->post_cas_sharpness = 0.50f;
    config->post_bloom_threshold = 0.75f;
    config->post_bloom_strength = 0.35f;
    config->post_crt_strength = 0.50f;
    config->post_lcd_strength = 0.50f;
    config->aspect_mode = SR_GRAPHICS_ASPECT_NATIVE;
    config->ui_scale = 1.00f;
    config->ui_scale_mode = SR_GRAPHICS_UI_SCALE_AUTO;
    config->turn_speed = 1u;
    for (int i = 0; i < SR_PACE_COUNT; i++) config->pace[i] = 1u;
    config->input_mode = SR_GRAPHICS_INPUT_AUTO;
}

const char *sr_graphics_quality_name(int quality_mode) {
    switch (quality_mode) {
        case SR_GRAPHICS_QUALITY_AUTO: return "auto";
        case SR_GRAPHICS_QUALITY_MANUAL: return "manual";
        default: return NULL;
    }
}

const char *sr_graphics_renderer_name(int renderer) {
    switch (renderer) {
        case SR_GRAPHICS_RENDERER_AUTO: return "auto";
        case SR_GRAPHICS_RENDERER_D3D12: return "d3d12";
        case SR_GRAPHICS_RENDERER_SOFTWARE: return "sw";
        case SR_GRAPHICS_RENDERER_VULKAN: return "vk";
        default: return NULL;
    }
}

const char *sr_graphics_anti_aliasing_name(int anti_aliasing) {
    switch (anti_aliasing) {
        case SR_GRAPHICS_ANTI_ALIASING_OFF: return "off";
        case SR_GRAPHICS_ANTI_ALIASING_SMAA: return "smaa";
        default: return NULL;
    }
}

const char *sr_graphics_aspect_name(int aspect_mode) {
    switch (aspect_mode) {
        case SR_GRAPHICS_ASPECT_NATIVE: return "native";
        case SR_GRAPHICS_ASPECT_16_9: return "16:9";
        case SR_GRAPHICS_ASPECT_16_10: return "16:10";
        case SR_GRAPHICS_ASPECT_21_9: return "21:9";
        case SR_GRAPHICS_ASPECT_4_3: return "4:3";
        case SR_GRAPHICS_ASPECT_STRETCH: return "stretch";
        default: return NULL;
    }
}

const char *sr_graphics_ui_scale_mode_name(int ui_scale_mode) {
    switch (ui_scale_mode) {
        case SR_GRAPHICS_UI_SCALE_AUTO: return "auto";
        case SR_GRAPHICS_UI_SCALE_INTEGER: return "integer";
        case SR_GRAPHICS_UI_SCALE_SHARP_BILINEAR: return "sharp_bilinear";
        default: return NULL;
    }
}

const char *sr_graphics_input_mode_name(int input_mode) {
    switch (input_mode) {
        case SR_GRAPHICS_INPUT_AUTO: return "auto";
        case SR_GRAPHICS_INPUT_GAMEPAD: return "gamepad";
        case SR_GRAPHICS_INPUT_KEYBOARD: return "keyboard";
        case SR_GRAPHICS_INPUT_MOUSE_KEYBOARD: return "mouse_keyboard";
        default: return NULL;
    }
}

/* Some Windows editors put one at the start of a text file. */
static size_t byte_order_mark(const char *text) {
    return strncmp(text, "\xef\xbb\xbf", 3) == 0 ? 3u : 0u;
}

int sr_graphics_config_parse(
    SrGraphicsConfig *config, const char *text,
    char *error, size_t error_size) {
    unsigned seen = 0;
    int line_number = 0;
    const char *cursor = text;

    if (error && error_size) error[0] = 0;
    if (!config || !text) {
        set_error(error, error_size, 0, "invalid graphics config", NULL);
        return 0;
    }
    cursor += byte_order_mark(text);

    while (*cursor) {
        char line[512];
        size_t length = 0;
        char *entry;
        char *equals;
        char *name;
        char *value;
        unsigned setting;

        while (cursor[length] &&
               cursor[length] != '\n' &&
               cursor[length] != '\r') {
            length++;
        }
        line_number++;
        if (length >= sizeof(line)) {
            set_error(
                error, error_size, line_number,
                "line is too long", NULL);
            return 0;
        }
        memcpy(line, cursor, length);
        line[length] = 0;
        cursor += length;
        while (*cursor == '\r' || *cursor == '\n') cursor++;

        entry = trim(line);
        if (!entry[0] || entry[0] == '#' || entry[0] == ';') continue;
        equals = strchr(entry, '=');
        if (!equals) {
            set_error(
                error, error_size, line_number,
                "missing '='", NULL);
            return 0;
        }
        *equals = 0;
        name = trim(entry);
        value = trim(equals + 1);
        if (!name[0] || !value[0]) {
            set_error(
                error, error_size, line_number,
                "empty name or value", NULL);
            return 0;
        }

        if (text_equal(name, "quality")) {
            int quality_mode = quality_from_name(value);
            setting = 32u;
            if (quality_mode < 0) {
                set_error(
                    error, error_size, line_number,
                    "expected auto or manual", value);
                return 0;
            }
            if (seen & setting) {
                set_error(
                    error, error_size, line_number,
                    "duplicate setting", name);
                return 0;
            }
            seen |= setting;
            config->quality_mode = quality_mode;
        } else if (text_equal(name, "renderer")) {
            int renderer = renderer_from_name(value);
            setting = 1u;
            if (renderer < 0) {
                set_error(
                    error, error_size, line_number,
                    "expected auto, d3d12, sw, or vk", value);
                return 0;
            }
            if (seen & setting) {
                set_error(
                    error, error_size, line_number,
                    "duplicate setting", name);
                return 0;
            }
            seen |= setting;
            config->renderer = renderer;
        } else if (text_equal(name, "internal_resolution")) {
            char *end = NULL;
            unsigned long parsed;
            setting = 2u;
            if (seen & setting) {
                set_error(
                    error, error_size, line_number,
                    "duplicate setting", name);
                return 0;
            }
            errno = 0;
            parsed = strtoul(value, &end, 10);
            if (errno || !end || *trim(end) ||
                parsed < SR_GRAPHICS_SCALE_MIN ||
                parsed > SR_GRAPHICS_SCALE_MAX) {
                set_error(
                    error, error_size, line_number,
                    "internal_resolution must be an integer from 1 to 8",
                    value);
                return 0;
            }
            seen |= setting;
            config->internal_resolution = (uint32_t)parsed;
        } else if (text_equal(name, "texture_scale")) {
            char *end = NULL;
            unsigned long parsed;
            setting = 4u;
            if (seen & setting) {
                set_error(
                    error, error_size, line_number,
                    "duplicate setting", name);
                return 0;
            }
            errno = 0;
            parsed = strtoul(value, &end, 10);
            if (errno || !end || *trim(end) ||
                parsed < SR_TEXTURE_SCALE_MIN ||
                parsed > SR_TEXTURE_SCALE_MAX) {
                set_error(
                    error, error_size, line_number,
                    "texture_scale must be an integer from 1 to 5",
                    value);
                return 0;
            }
            seen |= setting;
            config->texture_scale = (uint32_t)parsed;
        } else if (text_equal(name, "d3d12_full_rate")) {
            char *end = NULL;
            unsigned long parsed;
            setting = 8u;
            if (seen & setting) {
                set_error(
                    error, error_size, line_number,
                    "duplicate setting", name);
                return 0;
            }
            errno = 0;
            parsed = strtoul(value, &end, 10);
            if (errno || !end || *trim(end) || parsed > 1u) {
                set_error(
                    error, error_size, line_number,
                    "d3d12_full_rate must be 0 or 1", value);
                return 0;
            }
            seen |= setting;
            config->d3d12_full_rate = (uint32_t)parsed;
        } else if (text_equal(name, "anti_aliasing")) {
            int anti_aliasing = anti_aliasing_from_name(value);
            setting = 16u;
            if (anti_aliasing < 0) {
                set_error(
                    error, error_size, line_number,
                    "expected off or smaa", value);
                return 0;
            }
            if (seen & setting) {
                set_error(
                    error, error_size, line_number,
                    "duplicate setting", name);
                return 0;
            }
            seen |= setting;
            config->anti_aliasing = anti_aliasing;
        } else if (text_equal(name, "skip_startup")) {
            int enabled = toggle_from_name(value);
            setting = 64u;
            if (enabled < 0) {
                set_error(
                    error, error_size, line_number,
                    "expected off or on", value);
                return 0;
            }
            if (seen & setting) {
                set_error(
                    error, error_size, line_number,
                    "duplicate setting", name);
                return 0;
            }
            seen |= setting;
            config->skip_startup = (uint32_t)enabled;
        } else if (text_equal(name, "post_chain")) {
            char post_error[256];
            setting = 128u;
            if (seen & setting) {
                set_error(
                    error, error_size, line_number,
                    "duplicate setting", name);
                return 0;
            }
            if (strlen(value) >= sizeof(config->post_chain)) {
                set_error(
                    error, error_size, line_number,
                    "post_chain is too long", NULL);
                return 0;
            }
            if (!sr_post_validate_chain_text(
                    value, post_error, sizeof(post_error))) {
                set_error(
                    error, error_size, line_number,
                    "invalid post_chain", post_error);
                return 0;
            }
            seen |= setting;
            if (text_equal(value, "off") || text_equal(value, "none"))
                config->post_chain[0] = '\0';
            else
                strcpy(config->post_chain, value);
        } else if (text_equal(name, "post_cas_sharpness")) {
            float parsed = 0.0f;
            setting = 256u;
            if (seen & setting) {
                set_error(
                    error, error_size, line_number,
                    "duplicate setting", name);
                return 0;
            }
            if (!parse_float_range(value, 0.0f, 1.0f, &parsed)) {
                set_error(
                    error, error_size, line_number,
                    "post_cas_sharpness must be a float from 0.0 to 1.0",
                    value);
                return 0;
            }
            seen |= setting;
            config->post_cas_sharpness = parsed;
        } else if (text_equal(name, "post_bloom_threshold")) {
            float parsed = 0.0f;
            setting = 512u;
            if (seen & setting) {
                set_error(
                    error, error_size, line_number,
                    "duplicate setting", name);
                return 0;
            }
            if (!parse_float_range(value, 0.0f, 2.0f, &parsed)) {
                set_error(
                    error, error_size, line_number,
                    "post_bloom_threshold must be a float from 0.0 to 2.0",
                    value);
                return 0;
            }
            seen |= setting;
            config->post_bloom_threshold = parsed;
        } else if (text_equal(name, "post_bloom_strength")) {
            float parsed = 0.0f;
            setting = 1024u;
            if (seen & setting) {
                set_error(
                    error, error_size, line_number,
                    "duplicate setting", name);
                return 0;
            }
            if (!parse_float_range(value, 0.0f, 2.0f, &parsed)) {
                set_error(
                    error, error_size, line_number,
                    "post_bloom_strength must be a float from 0.0 to 2.0",
                    value);
                return 0;
            }
            seen |= setting;
            config->post_bloom_strength = parsed;
        } else if (text_equal(name, "post_crt_strength")) {
            float parsed = 0.0f;
            setting = 2048u;
            if (seen & setting) {
                set_error(
                    error, error_size, line_number,
                    "duplicate setting", name);
                return 0;
            }
            if (!parse_float_range(value, 0.0f, 1.0f, &parsed)) {
                set_error(
                    error, error_size, line_number,
                    "post_crt_strength must be a float from 0.0 to 1.0",
                    value);
                return 0;
            }
            seen |= setting;
            config->post_crt_strength = parsed;
        } else if (text_equal(name, "post_lcd_strength")) {
            float parsed = 0.0f;
            setting = 4096u;
            if (seen & setting) {
                set_error(
                    error, error_size, line_number,
                    "duplicate setting", name);
                return 0;
            }
            if (!parse_float_range(value, 0.0f, 1.0f, &parsed)) {
                set_error(
                    error, error_size, line_number,
                    "post_lcd_strength must be a float from 0.0 to 1.0",
                    value);
                return 0;
            }
            seen |= setting;
            config->post_lcd_strength = parsed;
        } else if (text_equal(name, "aspect_mode")) {
            int aspect_mode = aspect_from_name(value);
            setting = 8192u;
            if (aspect_mode < 0) {
                set_error(
                    error, error_size, line_number,
                    "expected native, 16:9, 16:10, 21:9, 4:3, or stretch", value);
                return 0;
            }
            if (seen & setting) {
                set_error(
                    error, error_size, line_number,
                    "duplicate setting", name);
                return 0;
            }
            seen |= setting;
            config->aspect_mode = aspect_mode;
        } else if (text_equal(name, "ui_scale")) {
            float parsed = 0.0f;
            setting = 16384u;
            if (seen & setting) {
                set_error(
                    error, error_size, line_number,
                    "duplicate setting", name);
                return 0;
            }
            if (!parse_float_range(
                    value, SR_GRAPHICS_UI_SCALE_MIN,
                    SR_GRAPHICS_UI_SCALE_MAX, &parsed)) {
                set_error(
                    error, error_size, line_number,
                    "ui_scale must be a float from 0.50 to 4.00", value);
                return 0;
            }
            seen |= setting;
            config->ui_scale = parsed;
        } else if (text_equal(name, "ui_scale_mode")) {
            int mode = ui_scale_mode_from_name(value);
            setting = 32768u;
            if (mode < 0) {
                set_error(
                    error, error_size, line_number,
                    "expected auto, integer, or sharp_bilinear", value);
                return 0;
            }
            if (seen & setting) {
                set_error(
                    error, error_size, line_number,
                    "duplicate setting", name);
                return 0;
            }
            seen |= setting;
            config->ui_scale_mode = mode;
        } else if (text_equal(name, "input_mode")) {
            int mode = input_mode_from_name(value);
            setting = 65536u;
            if (mode < 0) {
                set_error(
                    error, error_size, line_number,
                    "expected auto, gamepad, keyboard, or mouse_keyboard",
                    value);
                return 0;
            }
            if (seen & setting) {
                set_error(
                    error, error_size, line_number,
                    "duplicate setting", name);
                return 0;
            }
            seen |= setting;
            config->input_mode = mode;
        } else if (text_equal(name, "turn_speed")) {
            unsigned speed = sr_graphics_turn_speed_from_text(value);
            setting = 131072u;
            if (!speed) {
                set_error(
                    error, error_size, line_number,
                    "turn_speed must be a whole number from 1 to 8", value);
                return 0;
            }
            if (seen & setting) {
                set_error(
                    error, error_size, line_number,
                    "duplicate setting", name);
                return 0;
            }
            seen |= setting;
            config->turn_speed = speed;
        } else if (!strncmp(name, "pace_", 5)) {
            uint32_t value_of[SR_PACE_COUNT] = {0};
            int group = 0;
            while (group < SR_PACE_COUNT && !text_equal(name + 5, sr_graphics_pace_name(group)))
                group++;
            if (group == SR_PACE_COUNT) {
                set_error(
                    error, error_size, line_number,
                    "unknown setting", name);
                return 0;
            }
            setting = 262144u << group;
            if (!value[0] || value[1] || !sr_graphics_pace_from_text(value, value_of)) {
                set_error(
                    error, error_size, line_number,
                    "pace settings must be whole numbers from 1 to 4", value);
                return 0;
            }
            if (seen & setting) {
                set_error(
                    error, error_size, line_number,
                    "duplicate setting", name);
                return 0;
            }
            seen |= setting;
            config->pace[group] = value_of[group];
        } else {
            set_error(
                error, error_size, line_number,
                "unknown setting", name);
            return 0;
        }
    }
    if (!(seen & 32u))
        config->quality_mode = SR_GRAPHICS_QUALITY_MANUAL;
    return 1;
}

static char *read_config(
    const char *path, char *error, size_t error_size) {
    FILE *file = fopen(path, "rb");
    long size;
    char *text;
    if (!file) {
        set_error(error, error_size, 0, "cannot open graphics config", path);
        return NULL;
    }
    if (fseek(file, 0, SEEK_END) != 0 ||
        (size = ftell(file)) < 0 ||
        size > 65536 ||
        fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        set_error(error, error_size, 0, "cannot size graphics config", path);
        return NULL;
    }
    text = (char *)malloc((size_t)size + 1u);
    if (!text) {
        fclose(file);
        set_error(error, error_size, 0, "out of memory reading", path);
        return NULL;
    }
    if (fread(text, 1, (size_t)size, file) != (size_t)size ||
        ferror(file)) {
        free(text);
        fclose(file);
        set_error(error, error_size, 0, "cannot read graphics config", path);
        return NULL;
    }
    text[size] = 0;
    fclose(file);
    return text;
}

int sr_graphics_config_init(void) {
    const char *override;
    char error[512];
    FILE *existing;
    char *text;
    SrGraphicsConfig parsed;

    if (s_initialized) return 1;
    s_live_aspect_override = 0;
    sr_graphics_config_defaults(&s_config);
    override = getenv("SR_GRAPHICS_CONFIG");
    if (override && strcmp(override, "0") == 0) {
        const char *aspect_env = getenv("SR_ASPECT_MODE");
        int env_aspect = aspect_from_name(aspect_env);
        if (env_aspect >= 0) s_config.aspect_mode = env_aspect;
        s_config_path[0] = 0;
        s_first_run = 0;
        s_initialized = 1;
        fprintf(
            stderr,
            "graphics: defaults (config disabled by SR_GRAPHICS_CONFIG=0)\n");
        return 1;
    }
    if (override && override[0]) {
        if (strlen(override) >= sizeof(s_config_path)) {
            fprintf(stderr, "graphics: SR_GRAPHICS_CONFIG path is too long\n");
            return 0;
        }
        strcpy(s_config_path, override);
    } else if (!sr_settings_path(
            "graphics.ini", s_config_path, sizeof(s_config_path),
            error, sizeof(error))) {
        fprintf(stderr, "graphics: %s\n", error);
        return 0;
    }

    errno = 0;
    existing = fopen(s_config_path, "rb");
    if (!existing) {
        if (errno != ENOENT) {
            fprintf(
                stderr, "graphics: cannot open %s: %s\n",
                s_config_path, strerror(errno));
            return 0;
        }
        {
            const char *aspect_env = getenv("SR_ASPECT_MODE");
            int env_aspect = aspect_from_name(aspect_env);
            if (env_aspect >= 0) s_config.aspect_mode = env_aspect;
        }
        s_first_run = 1;
        s_initialized = 1;
        fprintf(
            stderr, "graphics: first run; settings will be written to %s\n",
            s_config_path);
        return 1;
    }
    fclose(existing);

    text = read_config(s_config_path, error, sizeof(error));
    if (!text) {
        fprintf(stderr, "graphics: %s\n", error);
        return 0;
    }
    sr_graphics_config_defaults(&parsed);
    if (!sr_graphics_config_parse(
            &parsed, text, error, sizeof(error))) {
        free(text);
        fprintf(
            stderr, "graphics: invalid %s: %s\n",
            s_config_path, error);
        return 0;
    }
    free(text);
    s_config = parsed;
    {
        const char *aspect_env = getenv("SR_ASPECT_MODE");
        int env_aspect = aspect_from_name(aspect_env);
        if (env_aspect >= 0) s_config.aspect_mode = env_aspect;
    }
    s_first_run = 0;
    s_initialized = 1;
    fprintf(
        stderr,
        "graphics: loaded %s (renderer %s, quality %s, "
        "internal resolution %ux, "
        "texture scale %ux, D3D12 full-rate %s, anti-aliasing %s, "
        "startup skip %s)\n",
        s_config_path, sr_graphics_renderer_name(s_config.renderer),
        sr_graphics_quality_name(s_config.quality_mode),
        s_config.internal_resolution, s_config.texture_scale,
        s_config.d3d12_full_rate ? "on" : "off",
        sr_graphics_anti_aliasing_name(s_config.anti_aliasing),
        s_config.skip_startup ? "on" : "off");
    return 1;
}

int sr_graphics_config_first_run(void) {
    return s_first_run;
}

const SrGraphicsConfig *sr_graphics_config_get(void) {
    return s_initialized ? &s_config : NULL;
}

const char *sr_graphics_config_path(void) {
    return s_config_path;
}

static int validate_config(
    const SrGraphicsConfig *config, char *error, size_t error_size) {
    const char *renderer = sr_graphics_renderer_name(config->renderer);
    const char *quality = sr_graphics_quality_name(config->quality_mode);
    const char *anti_aliasing =
        sr_graphics_anti_aliasing_name(config->anti_aliasing);
    const char *aspect = sr_graphics_aspect_name(config->aspect_mode);
    const char *ui_scale_mode =
        sr_graphics_ui_scale_mode_name(config->ui_scale_mode);
    const char *input_mode = sr_graphics_input_mode_name(config->input_mode);
    if (!renderer || !quality || !anti_aliasing || !aspect ||
        !ui_scale_mode || !input_mode ||
        config->internal_resolution < SR_GRAPHICS_SCALE_MIN ||
        config->internal_resolution > SR_GRAPHICS_SCALE_MAX ||
        config->texture_scale < SR_TEXTURE_SCALE_MIN ||
        config->texture_scale > SR_TEXTURE_SCALE_MAX ||
        config->d3d12_full_rate > 1u ||
        config->skip_startup > 1u ||
        !sr_post_validate_chain_text(config->post_chain, NULL, 0) ||
        !valid_float_range(config->post_cas_sharpness, 0.0f, 1.0f) ||
        !valid_float_range(config->post_bloom_threshold, 0.0f, 2.0f) ||
        !valid_float_range(config->post_bloom_strength, 0.0f, 2.0f) ||
        !valid_float_range(config->post_crt_strength, 0.0f, 1.0f) ||
        !valid_float_range(config->post_lcd_strength, 0.0f, 1.0f) ||
        !valid_float_range(
            config->ui_scale, SR_GRAPHICS_UI_SCALE_MIN,
            SR_GRAPHICS_UI_SCALE_MAX) ||
        config->turn_speed < 1u || config->turn_speed > SR_GRAPHICS_TURN_SPEED_MAX) {
        set_error(
            error, error_size, 0,
            "graphics config contains invalid values", NULL);
        return 0;
    }
    for (int i = 0; i < SR_PACE_COUNT; i++) {
        if (config->pace[i] < 1u || config->pace[i] > SR_GRAPHICS_PACE_MAX) {
            set_error(
                error, error_size, 0,
                "graphics config contains invalid values", NULL);
            return 0;
        }
    }
    return 1;
}

int sr_graphics_config_set_live(
    const SrGraphicsConfig *config, char *error, size_t error_size) {
    if (error && error_size) error[0] = 0;
    if (!s_initialized || !config) {
        set_error(
            error, error_size, 0,
            "graphics config is not initialized", NULL);
        return 0;
    }
    if (!validate_config(config, error, error_size))
        return 0;
    s_config = *config;
    s_live_aspect_override = 1;
    return 1;
}

unsigned sr_graphics_features(void) {
    return s_features;
}

static void note_unused(const char *renderer, const char *setting) {
    fprintf(
        stderr, "graphics: %s has no effect with the %s renderer%s\n", setting, renderer,
#if defined(_WIN32) && !defined(SR_SDL3VK)
        "; it needs a build with the Vulkan renderer"
#else
        "; it needs renderer = vk"
#endif
    );
}

void sr_graphics_set_features(const char *renderer, unsigned features) {
    const char *layer = getenv("SR_UI_LAYER"), *open = getenv("SR_OVERLAY_OPEN");
    const char *chain = getenv("SR_POST_CHAIN");
    s_features = SR_GRAPHICS_FEATURE_ALL; /* to see what is asked for */
    if (!(features & SR_GRAPHICS_FEATURE_ASPECT) &&
        sr_graphics_effective_aspect() != SR_GRAPHICS_ASPECT_NATIVE)
        note_unused(renderer, "aspect_mode");
    if (!(features & SR_GRAPHICS_FEATURE_UI_SCALE) &&
        (sr_graphics_effective_ui_scale() != 1.0f ||
         sr_graphics_effective_ui_scale_mode() != SR_GRAPHICS_UI_SCALE_AUTO))
        note_unused(renderer, "ui_scale");
    if (!(features & SR_GRAPHICS_FEATURE_UI_LAYER) && layer && !strcmp(layer, "on"))
        note_unused(renderer, "--ui-layer on");
    if (!(chain && chain[0])) chain = s_initialized ? s_config.post_chain : "";
    if (!(features & SR_GRAPHICS_FEATURE_POST_CHAIN) && chain[0] && !text_equal(chain, "off"))
        note_unused(renderer, "post_chain");
    if (!(features & SR_GRAPHICS_FEATURE_OVERLAY) && open && open[0] && strcmp(open, "0") != 0)
        note_unused(renderer, "--overlay");
    s_features = features;
}

void sr_graphics_note_no_overlay(void) {
    static int noted;
    if (noted) return;
    noted = 1;
    fprintf(stderr, "graphics: the F1 settings need renderer = vk; use graphics.ini here\n");
}

int sr_graphics_effective_aspect(void) {
    if (!(s_features & SR_GRAPHICS_FEATURE_ASPECT)) return SR_GRAPHICS_ASPECT_NATIVE;
    if (s_initialized && s_live_aspect_override)
        return s_config.aspect_mode;
    {
        const char *env_override = getenv("SR_ASPECT_MODE");
        int parsed = aspect_from_name(env_override);
        if (parsed >= 0) return parsed;
    }
    if (s_initialized)
        return s_config.aspect_mode;
    return SR_GRAPHICS_ASPECT_NATIVE;
}

float sr_graphics_effective_ui_scale(void) {
    if (!(s_features & SR_GRAPHICS_FEATURE_UI_SCALE)) return 1.0f;
    if (s_initialized && s_live_aspect_override)
        return s_config.ui_scale;
    {
        const char *env_override = getenv("SR_UI_SCALE");
        float parsed = 0.0f;
        if (env_override && env_override[0] &&
            parse_float_range(
                env_override, SR_GRAPHICS_UI_SCALE_MIN,
                SR_GRAPHICS_UI_SCALE_MAX, &parsed)) {
            return parsed;
        }
    }
    if (s_initialized)
        return s_config.ui_scale;
    return 1.00f;
}

int sr_graphics_effective_ui_scale_mode(void) {
    if (!(s_features & SR_GRAPHICS_FEATURE_UI_SCALE)) return SR_GRAPHICS_UI_SCALE_AUTO;
    if (s_initialized && s_live_aspect_override)
        return s_config.ui_scale_mode;
    {
        const char *env_override = getenv("SR_UI_SCALE_MODE");
        if (env_override && env_override[0]) {
            int parsed = ui_scale_mode_from_name(env_override);
            if (parsed >= 0) return parsed;
        }
    }
    if (s_initialized)
        return s_config.ui_scale_mode;
    return SR_GRAPHICS_UI_SCALE_AUTO;
}

unsigned sr_graphics_effective_turn_speed(void) {
    if (!(s_initialized && s_live_aspect_override)) {
        unsigned parsed = sr_graphics_turn_speed_from_text(getenv("SR_TURN_SPEED"));
        if (parsed) return parsed;
    }
    return s_initialized ? s_config.turn_speed : 1u;
}

unsigned sr_graphics_effective_pace(int group) {
    static const char *text; /* looked up once: game hooks ask many times per frame */
    static int known;
    if (group < 0 || group >= SR_PACE_COUNT) return 1u;
    if (!known) {
        text = getenv("SR_PACE");
        known = 1;
    }
    if (text && !(s_initialized && s_live_aspect_override)) {
        uint32_t pace[SR_PACE_COUNT];
        for (int i = 0; i < SR_PACE_COUNT; i++) pace[i] = s_initialized ? s_config.pace[i] : 1u;
        if (sr_graphics_pace_from_text(text, pace)) return pace[group];
    }
    return s_initialized ? s_config.pace[group] : 1u;
}

/* Length of the setting's name at the start of a line, 0 for a comment or an empty line. */
static size_t setting_name(const char **line, size_t length) {
    const char *start = *line, *end = start + length, *name_end;
    while (start < end && isspace((unsigned char)*start)) start++;
    *line = start;
    if (start == end || *start == '#' || *start == ';') return 0;
    name_end = (const char *)memchr(start, '=', (size_t)(end - start));
    if (!name_end) return 0;
    while (name_end > start && isspace((unsigned char)name_end[-1])) name_end--;
    return (size_t)(name_end - start);
}

static int same_name(const char *left, const char *right, size_t length) {
    for (size_t i = 0; i < length; i++)
        if (tolower((unsigned char)left[i]) != tolower((unsigned char)right[i])) return 0;
    return 1;
}

/* The player's file with the new values: comments, empty lines and the order stay. Both texts are
 * valid configs, so no setting is there twice. Free the result. */
static char *merge_config(const char *old, const char *fresh) {
    static const char kHeader[] = "# PSP recomp graphics config v";
    const char *eol = strstr(old, "\r\n") ? "\r\n" : "\n";
    size_t skip = byte_order_mark(old), used = 0;
    unsigned written = 0;
    char *out = (char *)malloc(2u * (strlen(old) + strlen(fresh)) + 16u);
    if (!out) return NULL;
    memcpy(out, old, skip);
    used = skip;
    for (int pass = 0; pass < 2; pass++) { /* the lines of the file, then settings it lacks */
        const char *line = pass ? fresh : old + skip;
        for (unsigned bit = 1u; *line; bit <<= 1) {
            size_t length = strcspn(line, "\r\n"), breaks = strspn(line + length, "\r\n");
            const char *text = line, *from = line;
            size_t from_length = length, name_length = setting_name(&text, length);
            int header = !strncmp(line, kHeader, sizeof(kHeader) - 1u);
            if (!pass && (name_length || header)) {
                unsigned fresh_bit = 1u;
                for (const char *other = fresh; *other; fresh_bit <<= 1) {
                    size_t other_length = strcspn(other, "\r\n");
                    const char *other_text = other;
                    size_t other_name = setting_name(&other_text, other_length);
                    if (header ? !strncmp(other, kHeader, sizeof(kHeader) - 1u)
                               : other_name == name_length &&
                                     same_name(other_text, text, name_length)) {
                        from = other;
                        from_length = other_length;
                        written |= fresh_bit;
                        break;
                    }
                    other += other_length + strspn(other + other_length, "\r\n");
                }
            }
            if (!pass || (name_length && !(written & bit))) {
                memcpy(out + used, from, from_length);
                used += from_length;
                if (pass || !breaks) {
                    memcpy(out + used, eol, strlen(eol));
                    used += strlen(eol);
                } else {
                    memcpy(out + used, line + length, breaks);
                    used += breaks;
                }
            }
            line += length + breaks;
        }
    }
    out[used] = 0;
    return out;
}

int sr_graphics_config_save(
    const SrGraphicsConfig *config, char *error, size_t error_size) {
    char temporary[1100];
    char fresh[2048];
    char *old;
    char *merged = NULL;
    const char *renderer;
    const char *quality;
    const char *anti_aliasing;
    const char *aspect;
    const char *ui_scale_mode;
    const char *input_mode;
    FILE *file;
    int length;
    int ok;

    if (error && error_size) error[0] = 0;
    if (!s_initialized || !config || !s_config_path[0]) {
        set_error(
            error, error_size, 0,
            "graphics config cannot be saved", NULL);
        return 0;
    }
    if (!validate_config(config, error, error_size))
        return 0;
    renderer = sr_graphics_renderer_name(config->renderer);
    quality = sr_graphics_quality_name(config->quality_mode);
    anti_aliasing =
        sr_graphics_anti_aliasing_name(config->anti_aliasing);
    aspect = sr_graphics_aspect_name(config->aspect_mode);
    ui_scale_mode = sr_graphics_ui_scale_mode_name(config->ui_scale_mode);
    input_mode = sr_graphics_input_mode_name(config->input_mode);
    length = snprintf(
        temporary, sizeof(temporary), "%s.tmp", s_config_path);
    if (length < 0 || (size_t)length >= sizeof(temporary)) {
        set_error(
            error, error_size, 0,
            "temporary graphics config path is too long", NULL);
        return 0;
    }
    length = snprintf(
        fresh, sizeof(fresh),
        "# PSP recomp graphics config v8\n"
        "renderer = %s\n"
        "quality = %s\n"
        "internal_resolution = %u\n"
        "texture_scale = %u\n"
        "d3d12_full_rate = %u\n"
        "anti_aliasing = %s\n"
        "skip_startup = %s\n"
        "post_chain = %s\n"
        "post_cas_sharpness = %.2f\n"
        "post_bloom_threshold = %.2f\n"
        "post_bloom_strength = %.2f\n"
        "post_crt_strength = %.2f\n"
        "post_lcd_strength = %.2f\n"
        "aspect_mode = %s\n"
        "ui_scale = %.2f\n"
        "ui_scale_mode = %s\n"
        "input_mode = %s\n"
        "turn_speed = %u\n"
        "pace_move = %u\n"
        "pace_cutin = %u\n"
        "pace_camera = %u\n"
        "pace_wait = %u\n",
        renderer, quality, config->internal_resolution,
        config->texture_scale, config->d3d12_full_rate,
        anti_aliasing, config->skip_startup ? "on" : "off",
        config->post_chain[0] ? config->post_chain : "off",
        config->post_cas_sharpness,
        config->post_bloom_threshold,
        config->post_bloom_strength,
        config->post_crt_strength,
        config->post_lcd_strength,
        aspect,
        config->ui_scale,
        ui_scale_mode,
        input_mode,
        config->turn_speed,
        config->pace[SR_PACE_MOVE], config->pace[SR_PACE_CUTIN],
        config->pace[SR_PACE_CAMERA], config->pace[SR_PACE_WAIT]);
    if (length < 0 || (size_t)length >= sizeof(fresh)) {
        set_error(error, error_size, 0, "graphics config is too long", NULL);
        return 0;
    }
    old = read_config(s_config_path, NULL, 0);
    if (old) {
        SrGraphicsConfig parsed;
        sr_graphics_config_defaults(&parsed);
        if (sr_graphics_config_parse(&parsed, old, NULL, 0)) merged = merge_config(old, fresh);
        free(old);
    }
    file = fopen(temporary, "wb");
    if (!file) {
        free(merged);
        set_error(
            error, error_size, 0,
            "cannot create temporary graphics config", temporary);
        return 0;
    }
    ok = fputs(merged ? merged : fresh, file) >= 0 && sr_file_commit(file);
    free(merged);
    if (fclose(file) != 0) ok = 0;
    if (!ok) {
        sr_file_remove(temporary);
        set_error(
            error, error_size, 0,
            "cannot write temporary graphics config", temporary);
        return 0;
    }
    if (!sr_file_replace(temporary, s_config_path)) {
        char detail[256];
        snprintf(
            detail, sizeof(detail), "%s (%s)",
            s_config_path, strerror(errno));
        sr_file_remove(temporary);
        set_error(
            error, error_size, 0,
            "cannot publish graphics config", detail);
        return 0;
    }
    s_config = *config;
    s_first_run = 0;
    fprintf(
        stderr,
        "graphics: saved %s (renderer %s, quality %s, "
        "internal resolution %ux, "
        "texture scale %ux, D3D12 full-rate %s, anti-aliasing %s, "
        "startup skip %s)\n",
        s_config_path, renderer, quality,
        config->internal_resolution,
        config->texture_scale,
        config->d3d12_full_rate ? "on" : "off",
        anti_aliasing, config->skip_startup ? "on" : "off");
    return 1;
}

int sr_graphics_config_resolve_auto(
    const SrGraphicsAutoCaps *caps,
    SrGraphicsAutoSelection *selection,
    char *error, size_t error_size) {
    if (error && error_size)
        error[0] = 0;
    if (!s_initialized || !selection) {
        set_error(
            error, error_size, 0,
            "graphics config is not initialized", NULL);
        return 0;
    }
    if (s_config.quality_mode == SR_GRAPHICS_QUALITY_MANUAL) {
        memset(selection, 0, sizeof(*selection));
        selection->profile = SR_GRAPHICS_AUTO_PROFILE_MANUAL;
        selection->internal_resolution =
            s_config.internal_resolution;
        selection->texture_scale = s_config.texture_scale;
        selection->anti_aliasing = s_config.anti_aliasing;
        snprintf(
            selection->reason, sizeof(selection->reason),
            "persisted manual graphics settings");
        return 1;
    }
    if (!sr_graphics_auto_select(caps, selection)) {
        set_error(
            error, error_size, 0,
            "cannot select automatic graphics quality", NULL);
        return 0;
    }
    s_config.internal_resolution =
        selection->internal_resolution;
    s_config.texture_scale = selection->texture_scale;
    s_config.anti_aliasing = selection->anti_aliasing;
    return 1;
}

int sr_graphics_effective_scale(
    uint32_t *scale, char *error, size_t error_size) {
    const char *override;
    char *end = NULL;
    unsigned long parsed;
    if (error && error_size) error[0] = 0;
    if (!scale || !s_initialized) {
        set_error(
            error, error_size, 0,
            "graphics config is not initialized", NULL);
        return 0;
    }
    override = getenv("SR_D3D12_SCALE");
    if (!override || !override[0]) {
        *scale = s_config.internal_resolution;
        return 1;
    }
    errno = 0;
    parsed = strtoul(override, &end, 10);
    if (errno || !end || *end ||
        parsed < SR_GRAPHICS_SCALE_MIN ||
        parsed > SR_GRAPHICS_SCALE_MAX) {
        set_error(
            error, error_size, 0,
            "SR_D3D12_SCALE must be an integer from 1 to 8",
            override);
        return 0;
    }
    *scale = (uint32_t)parsed;
    return 1;
}

static int build_post_plan(
    const SrGraphicsConfig *config, const char *spec, SrPostChainPlan *plan,
    char *error, size_t error_size) {
    int include_smaa;

    if (error && error_size) error[0] = '\0';
    if (!config || !plan) {
        set_error(error, error_size, 0, "invalid post plan arguments", NULL);
        return 0;
    }

    include_smaa = (config->anti_aliasing == SR_GRAPHICS_ANTI_ALIASING_SMAA);
    if (!sr_post_parse_chain(spec, include_smaa, plan, error, error_size))
        return 0;

    plan->cas_sharpness = config->post_cas_sharpness;
    plan->bloom_threshold = config->post_bloom_threshold;
    plan->bloom_strength = config->post_bloom_strength;
    plan->crt_strength = config->post_crt_strength;
    plan->lcd_strength = config->post_lcd_strength;
    return 1;
}

int sr_graphics_post_plan_config(
    const SrGraphicsConfig *config, SrPostChainPlan *plan,
    char *error, size_t error_size) {
    return build_post_plan(
        config, config ? config->post_chain : NULL, plan, error, error_size);
}

int sr_graphics_post_plan(
    const SrGraphicsConfig *config, SrPostChainPlan *plan,
    char *error, size_t error_size) {
    const char *env_override = getenv("SR_POST_CHAIN");
    const char *spec = (env_override && env_override[0])
        ? env_override
        : (config ? config->post_chain : NULL);
    return build_post_plan(config, spec, plan, error, error_size);
}
