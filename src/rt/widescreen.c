#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#include "widescreen.h"

#include "graphics_config.h"
#include "platform.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SR_WS_MAX_STAGES 128

typedef struct SrWsStageEntry {
    char name[48];
    int policy;
} SrWsStageEntry;

static const SrWsStageEntry k_default_stages[] = {
    /* 3D gameplay / cutscene stages: Hor+ allowed */
    { "a01", SR_WS_STAGE_ALLOW },
    { "a02", SR_WS_STAGE_ALLOW },
    { "a03", SR_WS_STAGE_ALLOW },
    { "ending", SR_WS_STAGE_ALLOW },
    { "epilogue", SR_WS_STAGE_ALLOW },
    { "prologue", SR_WS_STAGE_ALLOW },
    { "st00", SR_WS_STAGE_ALLOW },
    { "st01", SR_WS_STAGE_ALLOW },
    { "st02a", SR_WS_STAGE_ALLOW },
    { "st02b", SR_WS_STAGE_ALLOW },
    { "st03f1", SR_WS_STAGE_ALLOW },
    { "st03f2", SR_WS_STAGE_ALLOW },
    { "st04", SR_WS_STAGE_ALLOW },
    { "st05_demo", SR_WS_STAGE_ALLOW },
    { "st05b", SR_WS_STAGE_ALLOW },
    { "st05f1", SR_WS_STAGE_ALLOW },
    { "st05f2", SR_WS_STAGE_ALLOW },
    { "st06", SR_WS_STAGE_ALLOW },
    { "st07f1", SR_WS_STAGE_ALLOW },
    { "st07fb1", SR_WS_STAGE_ALLOW },
    { "st08", SR_WS_STAGE_ALLOW },
    { "st09f1", SR_WS_STAGE_ALLOW },
    { "st09f1_demo", SR_WS_STAGE_ALLOW },
    { "st09f2", SR_WS_STAGE_ALLOW },
    { "st09f3", SR_WS_STAGE_ALLOW },
    { "st09f4", SR_WS_STAGE_ALLOW },
    { "st09f5", SR_WS_STAGE_ALLOW },
    { "st09f6", SR_WS_STAGE_ALLOW },
    { "st09f6_demo", SR_WS_STAGE_ALLOW },
    { "st10", SR_WS_STAGE_ALLOW },
    { "st11f1", SR_WS_STAGE_ALLOW },
    { "st11f2", SR_WS_STAGE_ALLOW },
    { "st11f3", SR_WS_STAGE_ALLOW },
    { "st11f4", SR_WS_STAGE_ALLOW },
    { "st11f5", SR_WS_STAGE_ALLOW },
    { "st11f6", SR_WS_STAGE_ALLOW },
    /* 2D menus, briefing, and utility overlays: stay native */
    { "init", SR_WS_STAGE_NATIVE },
    { "title", SR_WS_STAGE_NATIVE },
    { "intermission", SR_WS_STAGE_NATIVE },
    { "pic_story_st00", SR_WS_STAGE_NATIVE },
    { "com", SR_WS_STAGE_NATIVE },
    { "lobby", SR_WS_STAGE_NATIVE },
    { "lastsave", SR_WS_STAGE_NATIVE },
    { "suspsave", SR_WS_STAGE_NATIVE },
};

static SrWsStageEntry s_stages[SR_WS_MAX_STAGES];
static size_t s_stage_count;
static int s_default_policy = SR_WS_STAGE_NATIVE;
static int s_initialized;
static int s_telemetry_active;
static uint32_t s_out_w;
static uint32_t s_out_h;
static SrWidescreenStats s_stats;

static void set_error(
    char *error, size_t error_size, int line,
    const char *msg, const char *detail) {
    if (!error || !error_size) return;
    if (line > 0 && detail)
        snprintf(error, error_size, "line %d: %s: %s", line, msg, detail);
    else if (line > 0)
        snprintf(error, error_size, "line %d: %s", line, msg);
    else if (detail)
        snprintf(error, error_size, "%s: %s", msg, detail);
    else
        snprintf(error, error_size, "%s", msg);
}

static char *trim_ws(char *s) {
    while (*s && isspace((unsigned char)*s)) s++;
    size_t len = strlen(s);
    while (len > 0 && isspace((unsigned char)s[len - 1])) {
        s[--len] = '\0';
    }
    return s;
}

static void strip_comment(char *s) {
    int in_quote = 0;
    for (char *p = s; *p; p++) {
        if (*p == '"') {
            in_quote = !in_quote;
        } else if (*p == '#' && !in_quote) {
            *p = '\0';
            return;
        }
    }
}

static char *unquote(char *s) {
    s = trim_ws(s);
    size_t len = strlen(s);
    if (len >= 2 && s[0] == '"' && s[len - 1] == '"') {
        s[len - 1] = '\0';
        return s + 1;
    }
    return s;
}

static int parse_policy_value(const char *val) {
    if (!val) return -1;
    if (strcmp(val, "native") == 0) return SR_WS_STAGE_NATIVE;
    if (strcmp(val, "allow") == 0) return SR_WS_STAGE_ALLOW;
    if (strcmp(val, "16:10") == 0) return SR_WS_STAGE_CAP_16_10;
    if (strcmp(val, "16:9") == 0) return SR_WS_STAGE_CAP_16_9;
    return -1;
}

static void load_builtin_defaults(void) {
    s_default_policy = SR_WS_STAGE_NATIVE;
    s_stage_count = 0;
    size_t n = sizeof(k_default_stages) / sizeof(k_default_stages[0]);
    for (size_t i = 0; i < n && s_stage_count < SR_WS_MAX_STAGES; i++) {
        s_stages[s_stage_count++] = k_default_stages[i];
    }
}

const char *sr_widescreen_aspect_name(int aspect_mode) {
    switch (aspect_mode) {
        case SR_GRAPHICS_ASPECT_NATIVE: return "native";
        case SR_GRAPHICS_ASPECT_16_9: return "16:9";
        case SR_GRAPHICS_ASPECT_16_10: return "16:10";
        case SR_GRAPHICS_ASPECT_21_9: return "21:9";
        case SR_GRAPHICS_ASPECT_4_3: return "4:3";
        case SR_GRAPHICS_ASPECT_STRETCH: return "stretch";
        default: return "unknown";
    }
}

const char *sr_widescreen_policy_name(int policy) {
    switch (policy) {
        case SR_WS_STAGE_NATIVE: return "native";
        case SR_WS_STAGE_ALLOW: return "allow";
        case SR_WS_STAGE_CAP_16_10: return "16:10";
        case SR_WS_STAGE_CAP_16_9: return "16:9";
        default: return "unknown";
    }
}

void sr_widescreen_reset_for_test(void) {
    load_builtin_defaults();
    s_initialized = 1;
    s_telemetry_active = 0;
    s_out_w = 0;
    s_out_h = 0;
    memset(&s_stats, 0, sizeof(s_stats));
    s_stats.requested_aspect = SR_GRAPHICS_ASPECT_NATIVE;
    s_stats.effective_aspect = SR_GRAPHICS_ASPECT_NATIVE;
    s_stats.stage_policy = SR_WS_STAGE_NATIVE;
    s_stats.target_aspect = SR_WS_NATIVE_ASPECT;
    s_stats.hor_plus_sx = 1.0f;
}

int sr_widescreen_load_config_text(
    const char *text, char *error, size_t error_size) {
    SrWsStageEntry parsed[SR_WS_MAX_STAGES];
    size_t parsed_count = 0;
    int parsed_default = SR_WS_STAGE_NATIVE;
    enum { SEC_NONE, SEC_POLICY, SEC_STAGES, SEC_OTHER } section = SEC_NONE;
    int line_no = 0;
    const char *cursor = text;

    if (error && error_size) error[0] = '\0';
    if (!text) {
        set_error(error, error_size, 0, "null widescreen config", NULL);
        return 0;
    }

    while (*cursor) {
        char line[512];
        size_t len = 0;
        while (cursor[len] && cursor[len] != '\n' && cursor[len] != '\r') {
            len++;
        }
        line_no++;
        if (len >= sizeof(line)) {
            set_error(error, error_size, line_no, "line too long", NULL);
            return 0;
        }
        memcpy(line, cursor, len);
        line[len] = '\0';
        cursor += len;
        while (*cursor == '\r' || *cursor == '\n') cursor++;

        strip_comment(line);
        char *entry = trim_ws(line);
        if (!entry[0]) continue;

        if (entry[0] == '[') {
            size_t elen = strlen(entry);
            if (entry[elen - 1] != ']') {
                set_error(error, error_size, line_no, "unclosed section", entry);
                return 0;
            }
            if (strcmp(entry, "[policy]") == 0) {
                section = SEC_POLICY;
            } else if (strcmp(entry, "[stages]") == 0) {
                section = SEC_STAGES;
            } else {
                section = SEC_OTHER;
            }
            continue;
        }

        if (section == SEC_OTHER || section == SEC_NONE) {
            continue;
        }

        char *eq = strchr(entry, '=');
        if (!eq) {
            set_error(error, error_size, line_no, "missing '='", entry);
            return 0;
        }
        *eq = '\0';
        char *key = unquote(entry);
        char *val = unquote(eq + 1);
        if (!key[0] || !val[0]) {
            set_error(error, error_size, line_no, "empty key or value", NULL);
            return 0;
        }

        int policy = parse_policy_value(val);
        if (policy < 0) {
            set_error(
                error, error_size, line_no,
                "invalid policy (expected native, allow, 16:10, or 16:9)", val);
            return 0;
        }

        if (section == SEC_POLICY) {
            if (strcmp(key, "default_mode") != 0) {
                set_error(error, error_size, line_no, "unknown policy key", key);
                return 0;
            }
            parsed_default = policy;
        } else if (section == SEC_STAGES) {
            if (strlen(key) >= sizeof(parsed[0].name)) {
                set_error(error, error_size, line_no, "stage name too long", key);
                return 0;
            }
            int updated = 0;
            for (size_t i = 0; i < parsed_count; i++) {
                if (strcmp(parsed[i].name, key) == 0) {
                    parsed[i].policy = policy;
                    updated = 1;
                    break;
                }
            }
            if (!updated) {
                if (parsed_count >= SR_WS_MAX_STAGES) {
                    set_error(error, error_size, line_no, "too many stage entries", key);
                    return 0;
                }
                snprintf(parsed[parsed_count].name, sizeof(parsed[0].name), "%s", key);
                parsed[parsed_count].policy = policy;
                parsed_count++;
            }
        }
    }

    memcpy(s_stages, parsed, parsed_count * sizeof(parsed[0]));
    s_stage_count = parsed_count;
    s_default_policy = parsed_default;
    s_initialized = 1;
    return 1;
}

int sr_widescreen_load_config_file(
    const char *path, char *error, size_t error_size) {
    if (error && error_size) error[0] = '\0';
    if (!path || !path[0]) {
        set_error(error, error_size, 0, "empty widescreen config path", NULL);
        return 0;
    }
    FILE *f = fopen(path, "rb");
    if (!f) {
        set_error(error, error_size, 0, "cannot open widescreen config", path);
        return 0;
    }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz < 0 || sz > 1024 * 1024) {
        fclose(f);
        set_error(error, error_size, 0, "invalid widescreen config size", path);
        return 0;
    }
    char *buf = (char *)malloc((size_t)sz + 1u);
    if (!buf) {
        fclose(f);
        set_error(error, error_size, 0, "out of memory reading config", path);
        return 0;
    }
    size_t got = sz > 0 ? fread(buf, 1, (size_t)sz, f) : 0;
    fclose(f);
    if (got != (size_t)sz) {
        free(buf);
        set_error(error, error_size, 0, "short read of widescreen config", path);
        return 0;
    }
    buf[sz] = '\0';
    int ok = sr_widescreen_load_config_text(buf, error, error_size);
    free(buf);
    return ok;
}

void sr_widescreen_init(void) {
    char error[256];
    char exe_path[SR_PATH_MAX];
    char candidate[SR_PATH_MAX + 64];
    const char *env_path;

    if (s_initialized) return;
    load_builtin_defaults();
    s_initialized = 1;
    memset(&s_stats, 0, sizeof(s_stats));
    s_stats.requested_aspect = SR_GRAPHICS_ASPECT_NATIVE;
    s_stats.effective_aspect = SR_GRAPHICS_ASPECT_NATIVE;
    s_stats.stage_policy = SR_WS_STAGE_NATIVE;
    s_stats.target_aspect = SR_WS_NATIVE_ASPECT;
    s_stats.hor_plus_sx = 1.0f;

    env_path = getenv("SR_WIDESCREEN_CONFIG");
    if (env_path && env_path[0]) {
        if (sr_widescreen_load_config_file(env_path, error, sizeof(error))) {
            fprintf(stderr, "widescreen: loaded %s (%zu stages)\n",
                    env_path, s_stage_count);
        } else {
            fprintf(stderr, "widescreen: %s (using built-in defaults)\n", error);
        }
        return;
    }

    if (sr_executable_path(exe_path, sizeof(exe_path))) {
        char *slash = strrchr(exe_path, '/');
        char *back = strrchr(exe_path, '\\');
        if (back && (!slash || back > slash)) slash = back;
        if (slash) {
            *slash = '\0';
            int n = snprintf(
                candidate, sizeof(candidate),
                "%s/config/widescreen_patches.toml", exe_path);
            if (n > 0 && (size_t)n < sizeof(candidate)) {
                FILE *probe = fopen(candidate, "rb");
                if (probe) {
                    fclose(probe);
                    if (sr_widescreen_load_config_file(
                            candidate, error, sizeof(error))) {
                        fprintf(stderr, "widescreen: loaded %s (%zu stages)\n",
                                candidate, s_stage_count);
                        return;
                    }
                    fprintf(stderr, "widescreen: %s\n", error);
                }
            }
        }
    }

    {
        static const char *k_rel = "config/widescreen_patches.toml";
        FILE *probe = fopen(k_rel, "rb");
        if (probe) {
            fclose(probe);
            if (sr_widescreen_load_config_file(k_rel, error, sizeof(error))) {
                fprintf(stderr, "widescreen: loaded %s (%zu stages)\n",
                        k_rel, s_stage_count);
                return;
            }
            fprintf(stderr, "widescreen: %s\n", error);
        }
    }
}

void sr_widescreen_extract_stage_name(
    const char *stage_dir, char *out, size_t out_size) {
    if (!out || !out_size) return;
    out[0] = '\0';
    if (!stage_dir || !stage_dir[0]) return;

    size_t end = strlen(stage_dir);
    while (end > 0 && (stage_dir[end - 1] == '/' || stage_dir[end - 1] == '\\')) {
        end--;
    }
    if (end == 0) return;

    size_t start = end;
    while (start > 0 && stage_dir[start - 1] != '/' && stage_dir[start - 1] != '\\') {
        start--;
    }
    size_t len = end - start;
    if (len >= out_size) len = out_size - 1u;
    memcpy(out, stage_dir + start, len);
    out[len] = '\0';
}

void sr_widescreen_set_stage(const char *stage) {
    if (!s_initialized) sr_widescreen_init();
    if (!stage || !stage[0]) {
        s_stats.stage[0] = '\0';
        s_stats.stage_policy = s_default_policy;
        return;
    }
    snprintf(s_stats.stage, sizeof(s_stats.stage), "%s", stage);
    s_stats.stage_policy = sr_widescreen_stage_policy(stage);
}

const char *sr_widescreen_current_stage(void) {
    return s_stats.stage;
}

float sr_widescreen_aspect_value(
    int aspect_mode, uint32_t out_w, uint32_t out_h) {
    switch (aspect_mode) {
        case SR_GRAPHICS_ASPECT_NATIVE:
            return SR_WS_NATIVE_ASPECT;
        case SR_GRAPHICS_ASPECT_16_9:
            return 16.0f / 9.0f;
        case SR_GRAPHICS_ASPECT_16_10:
            return 16.0f / 10.0f;
        case SR_GRAPHICS_ASPECT_21_9:
            return 21.0f / 9.0f;
        case SR_GRAPHICS_ASPECT_4_3:
            return 4.0f / 3.0f;
        case SR_GRAPHICS_ASPECT_STRETCH:
            if (out_w > 0 && out_h > 0)
                return (float)out_w / (float)out_h;
            return SR_WS_NATIVE_ASPECT;
        default:
            return SR_WS_NATIVE_ASPECT;
    }
}

int sr_widescreen_stage_policy(const char *stage) {
    if (!s_initialized) sr_widescreen_init();
    if (!stage || !stage[0]) return s_default_policy;
    for (size_t i = 0; i < s_stage_count; i++) {
        if (strcmp(s_stages[i].name, stage) == 0) {
            return s_stages[i].policy;
        }
    }
    return s_default_policy;
}

int sr_widescreen_resolve_stage_aspect(
    int requested_aspect, const char *stage,
    uint32_t out_w, uint32_t out_h,
    int *out_effective_mode, float *out_target_ar) {
    int effective = SR_GRAPHICS_ASPECT_NATIVE;
    float ar = SR_WS_NATIVE_ASPECT;
    int active = 0;

    if (requested_aspect != SR_GRAPHICS_ASPECT_NATIVE) {
        int policy = sr_widescreen_stage_policy(stage);
        if (policy != SR_WS_STAGE_NATIVE) {
            effective = requested_aspect;
            ar = sr_widescreen_aspect_value(requested_aspect, out_w, out_h);
            if (policy == SR_WS_STAGE_CAP_16_10 && ar > 1.6f) {
                ar = 1.6f;
                effective = SR_GRAPHICS_ASPECT_16_10;
            } else if (policy == SR_WS_STAGE_CAP_16_9 && ar > (16.0f / 9.0f)) {
                ar = 16.0f / 9.0f;
                effective = SR_GRAPHICS_ASPECT_16_9;
            }
            if (fabsf(ar - SR_WS_NATIVE_ASPECT) >= 1e-4f) {
                active = 1;
            }
        }
    }

    if (out_effective_mode) *out_effective_mode = effective;
    if (out_target_ar) *out_target_ar = ar;
    return active;
}

void sr_widescreen_set_output_extent(uint32_t w, uint32_t h) {
    s_out_w = w;
    s_out_h = h;
}

int sr_widescreen_compute_proj_sx(
    int requested_aspect, const char *stage,
    float *out_sx, float *out_target_ar) {
    float target_ar = SR_WS_NATIVE_ASPECT;
    int effective = SR_GRAPHICS_ASPECT_NATIVE;
    int active = sr_widescreen_resolve_stage_aspect(
        requested_aspect, stage, s_out_w, s_out_h, &effective, &target_ar);
    float sx = active ? (SR_WS_NATIVE_ASPECT / target_ar) : 1.0f;
    if (out_sx) *out_sx = sx;
    if (out_target_ar) *out_target_ar = target_ar;
    return active;
}

int sr_widescreen_effective_present_aspect(
    int requested_aspect, uint32_t out_w, uint32_t out_h) {
    int effective = SR_GRAPHICS_ASPECT_NATIVE;
    (void)sr_widescreen_resolve_stage_aspect(
        requested_aspect, s_stats.stage, out_w, out_h, &effective, NULL);
    return effective;
}

void sr_widescreen_set_telemetry_active(int active) {
    s_telemetry_active = active ? 1 : 0;
}

int sr_widescreen_telemetry_active(void) {
    return s_telemetry_active;
}

void sr_widescreen_note_proj(
    int requested_aspect, const char *stage,
    int hor_plus_active, float sx_scale, float target_ar,
    float m00, float m11) {
    int effective = SR_GRAPHICS_ASPECT_NATIVE;
    float resolved_ar = SR_WS_NATIVE_ASPECT;
    (void)sr_widescreen_resolve_stage_aspect(
        requested_aspect, stage, s_out_w, s_out_h, &effective, &resolved_ar);

    s_stats.requested_aspect = requested_aspect;
    s_stats.effective_aspect = hor_plus_active ? effective : SR_GRAPHICS_ASPECT_NATIVE;
    s_stats.hor_plus_active = hor_plus_active ? 1 : 0;
    if (stage && stage[0]) {
        snprintf(s_stats.stage, sizeof(s_stats.stage), "%s", stage);
    } else {
        s_stats.stage[0] = '\0';
    }
    s_stats.stage_policy = sr_widescreen_stage_policy(stage);
    s_stats.target_aspect = hor_plus_active ? target_ar : SR_WS_NATIVE_ASPECT;
    s_stats.hor_plus_sx = hor_plus_active ? sx_scale : 1.0f;
    s_stats.proj_calls++;
    if (hor_plus_active) s_stats.proj_patched_calls++;
    s_stats.last_proj_m00 = m00;
    s_stats.last_proj_m11 = m11;
    s_stats.last_aspect_ratio = (fabsf(m00) > 1e-6f) ? (m11 / m00) : 0.0f;
}

void sr_widescreen_note_cull(int mismatched) {
    s_stats.cull_aabb_calls++;
    if (mismatched) s_stats.cull_mismatched_proj++;
}

void sr_widescreen_get_stats(SrWidescreenStats *out) {
    if (!out) return;
    *out = s_stats;
}
