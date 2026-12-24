#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#include "ui_layout.h"

#include "graphics_config.h"
#include "platform.h"
#include "widescreen.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static SrUiRegionRule s_rules[SR_UI_MAX_RULES];
static size_t s_rule_count;
static int s_initialized;
static int s_telemetry_active;
static char s_stage[64];
static SrUiClassification s_current_draw;
static int s_has_current_draw;
static SrUiStats s_stats;

typedef struct WidgetSpan {
    uint32_t list, begin, end;
    uint32_t serial; /* of its parts */
    int parts;
    SrUiWidget widget;
} WidgetSpan;

typedef struct WidgetPart {
    uint32_t serial;
    float box[4];
    SrUiWidget widget;
} WidgetPart;

static WidgetSpan s_spans[SR_UI_MAX_WIDGET_SPANS]; /* ring; list 0 = free */
static size_t s_span_next;
static WidgetPart s_parts[SR_UI_MAX_WIDGET_PARTS]; /* ring */
static size_t s_part_next;
static uint32_t s_span_serial;
static int s_span_open;
static uint32_t s_span_list, s_span_last;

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

static int parse_bool_val(const char *s, int *out) {
    if (!s || !out) return 0;
    if (strcmp(s, "true") == 0 || strcmp(s, "1") == 0) {
        *out = 1;
        return 1;
    }
    if (strcmp(s, "false") == 0 || strcmp(s, "0") == 0) {
        *out = 0;
        return 1;
    }
    return 0;
}

static int parse_float_val(const char *s, float *out) {
    char *end = NULL;
    double v;
    if (!s || !s[0] || !out) return 0;
    errno = 0;
    v = strtod(s, &end);
    if (errno || !end || *end != '\0' || !isfinite(v)) return 0;
    *out = (float)v;
    return 1;
}

static int parse_u32_val(const char *s, uint32_t *out) {
    char *end = NULL;
    unsigned long v;
    if (!s || !s[0] || !out) return 0;
    errno = 0;
    v = strtoul(s, &end, 0);
    if (errno || !end || *end != '\0' || v > 0xfffffffful) return 0;
    *out = (uint32_t)v;
    return 1;
}

static int parse_rect_array(const char *raw, float out[4]) {
    char buf[128];
    char *p;
    size_t len;
    int idx = 0;
    if (!raw || !out) return 0;
    snprintf(buf, sizeof(buf), "%s", raw);
    p = trim_ws(buf);
    len = strlen(p);
    if (len < 2 || p[0] != '[' || p[len - 1] != ']') return 0;
    p[len - 1] = '\0';
    p++;
    while (*p && idx < 4) {
        char *comma = strchr(p, ',');
        char *tok;
        if (comma) *comma = '\0';
        tok = trim_ws(p);
        if (!parse_float_val(tok, &out[idx])) return 0;
        idx++;
        if (!comma) {
            p = tok + strlen(tok);
            break;
        }
        p = comma + 1;
    }
    p = trim_ws(p);
    if (idx != 4 || *p != '\0') return 0;
    if (out[0] < 0.0f || out[1] < 0.0f ||
        out[2] > SR_UI_NATIVE_WIDTH || out[3] > SR_UI_NATIVE_HEIGHT ||
        out[0] >= out[2] || out[1] >= out[3]) {
        return 0;
    }
    return 1;
}

const char *sr_ui_anchor_name(int anchor) {
    switch (anchor) {
        case SR_UI_ANCHOR_LT: return "LT";
        case SR_UI_ANCHOR_CT: return "CT";
        case SR_UI_ANCHOR_RT: return "RT";
        case SR_UI_ANCHOR_LM: return "LM";
        case SR_UI_ANCHOR_CM: return "CM";
        case SR_UI_ANCHOR_RM: return "RM";
        case SR_UI_ANCHOR_LB: return "LB";
        case SR_UI_ANCHOR_CB: return "CB";
        case SR_UI_ANCHOR_RB: return "RB";
        default: return "CM";
    }
}

int sr_ui_anchor_from_name(const char *name) {
    if (!name) return -1;
    if (strcmp(name, "LT") == 0) return SR_UI_ANCHOR_LT;
    if (strcmp(name, "CT") == 0) return SR_UI_ANCHOR_CT;
    if (strcmp(name, "RT") == 0) return SR_UI_ANCHOR_RT;
    if (strcmp(name, "LM") == 0) return SR_UI_ANCHOR_LM;
    if (strcmp(name, "CM") == 0) return SR_UI_ANCHOR_CM;
    if (strcmp(name, "RM") == 0) return SR_UI_ANCHOR_RM;
    if (strcmp(name, "LB") == 0) return SR_UI_ANCHOR_LB;
    if (strcmp(name, "CB") == 0) return SR_UI_ANCHOR_CB;
    if (strcmp(name, "RB") == 0) return SR_UI_ANCHOR_RB;
    return -1;
}

void sr_ui_anchor_xy(int anchor, float *ax, float *ay) {
    float x = 0.5f, y = 0.5f;
    switch (anchor) {
        case SR_UI_ANCHOR_LT: x = 0.0f; y = 0.0f; break;
        case SR_UI_ANCHOR_CT: x = 0.5f; y = 0.0f; break;
        case SR_UI_ANCHOR_RT: x = 1.0f; y = 0.0f; break;
        case SR_UI_ANCHOR_LM: x = 0.0f; y = 0.5f; break;
        case SR_UI_ANCHOR_CM: x = 0.5f; y = 0.5f; break;
        case SR_UI_ANCHOR_RM: x = 1.0f; y = 0.5f; break;
        case SR_UI_ANCHOR_LB: x = 0.0f; y = 1.0f; break;
        case SR_UI_ANCHOR_CB: x = 0.5f; y = 1.0f; break;
        case SR_UI_ANCHOR_RB: x = 1.0f; y = 1.0f; break;
        default: x = 0.5f; y = 0.5f; break;
    }
    if (ax) *ax = x;
    if (ay) *ay = y;
}

const char *sr_ui_layer_name(int layer) {
    switch (layer) {
        case SR_UI_LAYER_UI: return "ui";
        case SR_UI_LAYER_WORLD_OVERLAY: return "world_overlay";
        case SR_UI_LAYER_FULLSCREEN_FX: return "fullscreen_fx";
        case SR_UI_LAYER_UNCLASSIFIED: return "unclassified";
        default: return "unclassified";
    }
}

int sr_ui_layer_from_name(const char *name) {
    if (!name) return -1;
    if (strcmp(name, "ui") == 0) return SR_UI_LAYER_UI;
    if (strcmp(name, "world_overlay") == 0) return SR_UI_LAYER_WORLD_OVERLAY;
    if (strcmp(name, "fullscreen_fx") == 0) return SR_UI_LAYER_FULLSCREEN_FX;
    if (strcmp(name, "unclassified") == 0) return SR_UI_LAYER_UNCLASSIFIED;
    return -1;
}

const char *sr_ui_scale_mode_name(int scale_mode) {
    switch (scale_mode) {
        case SR_UI_SCALE_AUTO: return "auto";
        case SR_UI_SCALE_INTEGER: return "integer";
        case SR_UI_SCALE_SHARP_BILINEAR: return "sharp_bilinear";
        case SR_UI_SCALE_STRETCH: return "stretch";
        case SR_UI_SCALE_WORLD_OVERLAY: return "world_overlay";
        case SR_UI_SCALE_WORLD_ANCHOR: return "world_anchor";
        case SR_UI_SCALE_SCENE: return "scene";
        default: return "auto";
    }
}

int sr_ui_scale_mode_from_name(const char *name) {
    if (!name) return -1;
    if (strcmp(name, "auto") == 0) return SR_UI_SCALE_AUTO;
    if (strcmp(name, "integer") == 0) return SR_UI_SCALE_INTEGER;
    if (strcmp(name, "sharp_bilinear") == 0) return SR_UI_SCALE_SHARP_BILINEAR;
    if (strcmp(name, "stretch") == 0) return SR_UI_SCALE_STRETCH;
    if (strcmp(name, "world_overlay") == 0) return SR_UI_SCALE_WORLD_OVERLAY;
    if (strcmp(name, "world_anchor") == 0) return SR_UI_SCALE_WORLD_ANCHOR;
    if (strcmp(name, "scene") == 0) return SR_UI_SCALE_SCENE;
    return -1;
}

const char *sr_ui_match_mode_name(int match_mode) {
    switch (match_mode) {
        case SR_UI_MATCH_CENTER: return "center";
        case SR_UI_MATCH_CONTAINS: return "contains";
        case SR_UI_MATCH_INTERSECTS: return "intersects";
        case SR_UI_MATCH_FULLSCREEN: return "fullscreen";
        case SR_UI_MATCH_ANY: return "any";
        default: return "center";
    }
}

int sr_ui_match_mode_from_name(const char *name) {
    if (!name) return -1;
    if (strcmp(name, "center") == 0) return SR_UI_MATCH_CENTER;
    if (strcmp(name, "contains") == 0) return SR_UI_MATCH_CONTAINS;
    if (strcmp(name, "intersects") == 0) return SR_UI_MATCH_INTERSECTS;
    if (strcmp(name, "fullscreen") == 0) return SR_UI_MATCH_FULLSCREEN;
    if (strcmp(name, "any") == 0) return SR_UI_MATCH_ANY;
    return -1;
}

const char *sr_ui_policy_name(int policy) {
    switch (policy) {
        case SR_UI_POLICY_AUTO: return "auto";
        case SR_UI_POLICY_ON: return "on";
        case SR_UI_POLICY_OFF: return "off";
        default: return "auto";
    }
}

int sr_ui_layout_policy_from_name(const char *name) {
    if (!name) return -1;
    if (strcmp(name, "auto") == 0) return SR_UI_POLICY_AUTO;
    if (strcmp(name, "on") == 0) return SR_UI_POLICY_ON;
    if (strcmp(name, "off") == 0) return SR_UI_POLICY_OFF;
    return -1;
}

static void reset_stats_only(void) {
    memset(&s_stats, 0, sizeof(s_stats));
    s_stats.enabled = s_telemetry_active;
    s_stats.layer_policy = SR_UI_POLICY_AUTO;
    s_stats.ui_scale = 1.0f;
    s_stats.ui_scale_mode = SR_GRAPHICS_UI_SCALE_AUTO;
    if (s_stage[0]) {
        snprintf(s_stats.stage, sizeof(s_stats.stage), "%s", s_stage);
        snprintf(s_stats.screen, sizeof(s_stats.screen), "%s", s_stage);
    }
}

static void rule_init_defaults(SrUiRegionRule *r) {
    memset(r, 0, sizeof(*r));
    r->rect[0] = 0.0f;
    r->rect[1] = 0.0f;
    r->rect[2] = SR_UI_NATIVE_WIDTH;
    r->rect[3] = SR_UI_NATIVE_HEIGHT;
    r->anchor = SR_UI_ANCHOR_CM;
    r->scale_mode = SR_UI_SCALE_AUTO;
    r->layer = SR_UI_LAYER_UI;
    r->match_mode = SR_UI_MATCH_CENTER;
    r->textured_filter = -1;
}

static void load_builtin_defaults(void) {
    static const SrUiRegionRule k_defaults[] = {
        { "fullscreen_fx", "*", {0.0f, 0.0f, 480.0f, 272.0f}, SR_UI_ANCHOR_CM, SR_UI_SCALE_STRETCH, SR_UI_LAYER_FULLSCREEN_FX, SR_UI_MATCH_FULLSCREEN, 0u, 0u, "", -1, 0.0f, 0.0f, 0.0f, 0.0f, "" },
        { "init_help_bar", "init", {150.0f, 225.0f, 375.0f, 272.0f}, SR_UI_ANCHOR_CB, SR_UI_SCALE_AUTO, SR_UI_LAYER_UI, SR_UI_MATCH_CONTAINS, 0u, 0u, "01011b3564bf5756", 1, 0.0f, 0.0f, 0.0f, 0.0f, "" },
        { "init_help_button", "init", {320.0f, 245.0f, 375.0f, 272.0f}, SR_UI_ANCHOR_CB, SR_UI_SCALE_AUTO, SR_UI_LAYER_UI, SR_UI_MATCH_CONTAINS, 0u, 0u, "fb9130f18a7045f0", 1, 0.0f, 0.0f, 0.0f, 0.0f, "" },
        { "title_canvas", "title", {0.0f, 0.0f, 480.0f, 272.0f}, SR_UI_ANCHOR_CM, SR_UI_SCALE_AUTO, SR_UI_LAYER_UI, SR_UI_MATCH_CENTER, 0u, 0u, "", -1, 0.0f, 0.0f, 0.0f, 0.0f, "" },
        { "intermission_canvas", "intermission", {0.0f, 0.0f, 480.0f, 272.0f}, SR_UI_ANCHOR_CM, SR_UI_SCALE_AUTO, SR_UI_LAYER_UI, SR_UI_MATCH_CENTER, 0u, 0u, "", -1, 0.0f, 0.0f, 0.0f, 0.0f, "" },
        { "story_canvas", "pic_story_st00", {0.0f, 0.0f, 480.0f, 272.0f}, SR_UI_ANCHOR_CM, SR_UI_SCALE_AUTO, SR_UI_LAYER_UI, SR_UI_MATCH_CENTER, 0u, 0u, "", -1, 0.0f, 0.0f, 0.0f, 0.0f, "" },
        { "save_canvas", "suspsave,lastsave", {0.0f, 0.0f, 480.0f, 272.0f}, SR_UI_ANCHOR_CM, SR_UI_SCALE_AUTO, SR_UI_LAYER_UI, SR_UI_MATCH_CENTER, 0u, 0u, "", -1, 0.0f, 0.0f, 0.0f, 0.0f, "" },
        { "panel_on_unit", "gameplay", {0.0f, 0.0f, 480.0f, 272.0f}, SR_UI_ANCHOR_CM, SR_UI_SCALE_WORLD_ANCHOR, SR_UI_LAYER_UI, SR_UI_MATCH_ANY, 0u, 0u, "", -1, 0.0f, 0.0f, 0.0f, 0.0f, "lay_unitinfo,lay_unitlife" },
        { "on_world_point", "gameplay", {0.0f, 0.0f, 480.0f, 272.0f}, SR_UI_ANCHOR_CM, SR_UI_SCALE_WORLD_ANCHOR, SR_UI_LAYER_UI, SR_UI_MATCH_ANY, 0u, 0u, "", -1, 0.0f, 0.0f, 0.0f, 0.0f, "lay_posture,lay_enehelp,popup,callout" },
        { "life_bars", "gameplay", {0.0f, 0.0f, 480.0f, 272.0f}, SR_UI_ANCHOR_LT, SR_UI_SCALE_AUTO, SR_UI_LAYER_UI, SR_UI_MATCH_ANY, 0u, 0u, "", -1, 0.0f, 0.0f, 0.0f, 0.0f, "life_alt,node_84" },
        { "command_list", "gameplay", {0.0f, 0.0f, 480.0f, 272.0f}, SR_UI_ANCHOR_LT, SR_UI_SCALE_AUTO, SR_UI_LAYER_UI, SR_UI_MATCH_ANY, 0u, 0u, "", -1, 0.0f, 0.0f, 0.0f, 0.0f, "lay_sysmenu" },
        { "rest_counter", "gameplay", {0.0f, 0.0f, 480.0f, 272.0f}, SR_UI_ANCHOR_CT, SR_UI_SCALE_AUTO, SR_UI_LAYER_UI, SR_UI_MATCH_ANY, 0u, 0u, "", -1, 0.0f, 0.0f, 0.0f, 0.0f, "lay_rest" },
        { "equipment_right", "gameplay", {240.0f, 0.0f, 480.0f, 272.0f}, SR_UI_ANCHOR_RT, SR_UI_SCALE_AUTO, SR_UI_LAYER_UI, SR_UI_MATCH_CENTER, 0u, 0u, "", -1, 0.0f, 0.0f, 0.0f, 0.0f, "lay_eq" },
        { "equipment_left", "gameplay", {0.0f, 0.0f, 480.0f, 272.0f}, SR_UI_ANCHOR_LT, SR_UI_SCALE_AUTO, SR_UI_LAYER_UI, SR_UI_MATCH_ANY, 0u, 0u, "", -1, 0.0f, 0.0f, 0.0f, 0.0f, "lay_eq" },
        { "target_info", "gameplay", {0.0f, 100.0f, 150.0f, 165.0f}, SR_UI_ANCHOR_LT, SR_UI_SCALE_AUTO, SR_UI_LAYER_UI, SR_UI_MATCH_CENTER, 0u, 0u, "", -1, 0.0f, 0.0f, 0.0f, 0.0f, "node_7fff" },
        { "center_message", "gameplay", {160.0f, 60.0f, 320.0f, 200.0f}, SR_UI_ANCHOR_CM, SR_UI_SCALE_AUTO, SR_UI_LAYER_UI, SR_UI_MATCH_CENTER, 0u, 0u, "", -1, 0.0f, 0.0f, 0.0f, 0.0f, "node_7fff" },
        { "action_name_left", "gameplay", {0.0f, 0.0f, 240.0f, 272.0f}, SR_UI_ANCHOR_LM, SR_UI_SCALE_AUTO, SR_UI_LAYER_UI, SR_UI_MATCH_CENTER, 0u, 0u, "", -1, 0.0f, 0.0f, 0.0f, 0.0f, "node_a4,node_c8" },
        { "action_name_right", "gameplay", {0.0f, 0.0f, 480.0f, 272.0f}, SR_UI_ANCHOR_RM, SR_UI_SCALE_AUTO, SR_UI_LAYER_UI, SR_UI_MATCH_ANY, 0u, 0u, "", -1, 0.0f, 0.0f, 0.0f, 0.0f, "node_a4,node_c8" },
        { "compass", "gameplay", {0.0f, 0.0f, 480.0f, 272.0f}, SR_UI_ANCHOR_CB, SR_UI_SCALE_SCENE, SR_UI_LAYER_UI, SR_UI_MATCH_ANY, 0u, 0u, "", -1, 0.0f, 0.0f, 0.0f, 0.0f, "compass_bg" },
        { "quick_info", "gameplay", {0.0f, 0.0f, 480.0f, 272.0f}, SR_UI_ANCHOR_RB, SR_UI_SCALE_AUTO, SR_UI_LAYER_UI, SR_UI_MATCH_ANY, 0u, 0u, "", -1, 0.0f, 0.0f, 0.0f, 0.0f, "lay_quickinfo" },
        { "hand_cursor", "gameplay", {0.0f, 0.0f, 480.0f, 272.0f}, SR_UI_ANCHOR_CB, SR_UI_SCALE_AUTO, SR_UI_LAYER_UI, SR_UI_MATCH_ANY, 0u, 0u, "bb67e294a5d25047", -1, 0.0f, 0.0f, 0.0f, 0.0f, "lay_card" },
        { "card_preview_footer", "gameplay", {0.0f, 0.0f, 480.0f, 272.0f}, SR_UI_ANCHOR_LM, SR_UI_SCALE_AUTO, SR_UI_LAYER_UI, SR_UI_MATCH_ANY, 0u, 0u, "b9d075780b2267ac", -1, 40.0f, 0.0f, 0.0f, 0.0f, "lay_card" },
        { "card_preview", "gameplay", {0.0f, 40.0f, 190.0f, 198.0f}, SR_UI_ANCHOR_LM, SR_UI_SCALE_AUTO, SR_UI_LAYER_UI, SR_UI_MATCH_CENTER, 0u, 0u, "", -1, 0.0f, 0.0f, 0.0f, 0.0f, "lay_card,node_81" },
        { "hand", "gameplay", {0.0f, 0.0f, 480.0f, 272.0f}, SR_UI_ANCHOR_CB, SR_UI_SCALE_AUTO, SR_UI_LAYER_UI, SR_UI_MATCH_ANY, 0u, 0u, "", -1, 0.0f, 0.0f, 0.0f, 0.0f, "lay_card" },
        { "help_text", "gameplay", {0.0f, 0.0f, 480.0f, 272.0f}, SR_UI_ANCHOR_CB, SR_UI_SCALE_AUTO, SR_UI_LAYER_UI, SR_UI_MATCH_ANY, 0u, 0u, "", -1, 0.0f, 0.0f, 0.0f, 0.0f, "node_fb,node_fc" },
        { "talk_portrait_left", "gameplay", {0.0f, 0.0f, 200.0f, 184.0f}, SR_UI_ANCHOR_LB, SR_UI_SCALE_AUTO, SR_UI_LAYER_UI, SR_UI_MATCH_CENTER, 0u, 0u, "", -1, 0.0f, 0.0f, 0.0f, 0.0f, "lay_demotalk" },
        { "talk_portrait_right", "gameplay", {280.0f, 0.0f, 480.0f, 184.0f}, SR_UI_ANCHOR_RB, SR_UI_SCALE_AUTO, SR_UI_LAYER_UI, SR_UI_MATCH_CENTER, 0u, 0u, "", -1, 0.0f, 0.0f, 0.0f, 0.0f, "lay_demotalk" },
        { "talk_box", "gameplay", {0.0f, 0.0f, 480.0f, 272.0f}, SR_UI_ANCHOR_CB, SR_UI_SCALE_AUTO, SR_UI_LAYER_UI, SR_UI_MATCH_ANY, 0u, 0u, "", -1, 0.0f, 0.0f, 0.0f, 0.0f, "lay_demotalk" },
        { "gameplay_dialog", "gameplay", {0.0f, 0.0f, 480.0f, 272.0f}, SR_UI_ANCHOR_CM, SR_UI_SCALE_AUTO, SR_UI_LAYER_UI, SR_UI_MATCH_ANY, 0u, 0u, "", -1, 0.0f, 0.0f, 0.0f, 0.0f, "lay_codec,mission_st_chg,node_7f" },
        { "gameplay_window", "gameplay", {0.0f, 0.0f, 480.0f, 272.0f}, SR_UI_ANCHOR_CM, SR_UI_SCALE_AUTO, SR_UI_LAYER_UI, SR_UI_MATCH_ANY, 0u, 0u, "", -1, 0.0f, 0.0f, 0.0f, 0.0f, "mission_comp,maru_eff,lay_result,lay_cdget,lay_msgwin,lay_cddtl,node_fd,lay_centerbtn" },
        { "gameplay_top_left", "gameplay", {0.0f, 0.0f, 160.0f, 90.0f}, SR_UI_ANCHOR_LT, SR_UI_SCALE_AUTO, SR_UI_LAYER_UI, SR_UI_MATCH_CENTER, 0u, 0u, "", -1, 0.0f, 0.0f, 0.0f, 0.0f, "" },
        { "gameplay_top_right", "gameplay", {320.0f, 0.0f, 480.0f, 90.0f}, SR_UI_ANCHOR_RT, SR_UI_SCALE_AUTO, SR_UI_LAYER_UI, SR_UI_MATCH_CENTER, 0u, 0u, "", -1, 0.0f, 0.0f, 0.0f, 0.0f, "" },
        { "gameplay_top_center", "gameplay", {160.0f, 0.0f, 320.0f, 70.0f}, SR_UI_ANCHOR_CT, SR_UI_SCALE_AUTO, SR_UI_LAYER_UI, SR_UI_MATCH_CENTER, 0u, 0u, "", -1, 0.0f, 0.0f, 0.0f, 0.0f, "" },
        { "gameplay_left_mid", "gameplay", {0.0f, 70.0f, 150.0f, 200.0f}, SR_UI_ANCHOR_LM, SR_UI_SCALE_AUTO, SR_UI_LAYER_UI, SR_UI_MATCH_CENTER, 0u, 0u, "", -1, 0.0f, 0.0f, 0.0f, 0.0f, "" },
        { "gameplay_right_mid", "gameplay", {330.0f, 70.0f, 480.0f, 200.0f}, SR_UI_ANCHOR_RM, SR_UI_SCALE_AUTO, SR_UI_LAYER_UI, SR_UI_MATCH_CENTER, 0u, 0u, "", -1, 0.0f, 0.0f, 0.0f, 0.0f, "" },
        { "gameplay_bottom", "gameplay", {0.0f, 200.0f, 480.0f, 272.0f}, SR_UI_ANCHOR_CB, SR_UI_SCALE_AUTO, SR_UI_LAYER_UI, SR_UI_MATCH_CENTER, 0u, 0u, "", -1, 0.0f, 0.0f, 0.0f, 0.0f, "" },
        { "st00_overlay_banner", "st00", {60.0f, 100.0f, 420.0f, 155.0f}, SR_UI_ANCHOR_CM, SR_UI_SCALE_AUTO, SR_UI_LAYER_UI, SR_UI_MATCH_CONTAINS, 0u, 0u, "1ea1d569beea36b4", 1, 0.0f, 0.0f, 0.0f, 0.0f, "" },
        { "st00_overlay_banner_bg", "st00", {0.0f, 100.0f, 480.0f, 155.0f}, SR_UI_ANCHOR_CM, SR_UI_SCALE_AUTO, SR_UI_LAYER_UI, SR_UI_MATCH_CONTAINS, 0u, 0u, "", 0, 300.0f, 0.0f, 0.0f, 0.0f, "" },
        { "st00_hud_divider", "st00", {0.0f, 184.0f, 480.0f, 190.0f}, SR_UI_ANCHOR_CB, SR_UI_SCALE_AUTO, SR_UI_LAYER_UI, SR_UI_MATCH_CONTAINS, 0u, 0u, "", 0, 0.0f, 0.0f, 0.0f, 0.0f, "" },
    };
    size_t n = sizeof(k_defaults) / sizeof(k_defaults[0]);
    s_rule_count = 0;
    for (size_t i = 0; i < n && s_rule_count < SR_UI_MAX_RULES; i++) {
        s_rules[s_rule_count++] = k_defaults[i];
    }
}

void sr_ui_layout_reset_for_test(void) {
    load_builtin_defaults();
    s_initialized = 1;
    s_telemetry_active = 0;
    s_stage[0] = '\0';
    memset(&s_current_draw, 0, sizeof(s_current_draw));
    s_has_current_draw = 0;
    memset(s_spans, 0, sizeof(s_spans));
    memset(s_parts, 0, sizeof(s_parts));
    s_span_next = 0;
    s_span_open = 0;
    s_span_list = s_span_last = 0u;
    reset_stats_only();
}

static int finalize_rule(
    const SrUiRegionRule *rule, int line_no,
    char *error, size_t error_size) {
    if (!rule->id[0]) {
        set_error(error, error_size, line_no, "region missing required 'id'", NULL);
        return 0;
    }
    if (!rule->screen_id[0]) {
        set_error(error, error_size, line_no, "region missing required 'screen_id'", rule->id);
        return 0;
    }
    if (rule->rect[0] >= rule->rect[2] || rule->rect[1] >= rule->rect[3]) {
        set_error(error, error_size, line_no, "region has invalid rect", rule->id);
        return 0;
    }
    if (rule->list_addr_max != 0u && rule->list_addr_min > rule->list_addr_max) {
        set_error(error, error_size, line_no, "region list_addr_min > list_addr_max", rule->id);
        return 0;
    }
    return 1;
}

int sr_ui_layout_load_config_text(
    const char *text, char *error, size_t error_size) {
    SrUiRegionRule parsed[SR_UI_MAX_RULES];
    size_t parsed_count = 0;
    SrUiRegionRule cur;
    int in_region = 0;
    int cur_line = 0;
    enum { SEC_NONE, SEC_DEFAULTS, SEC_REGION, SEC_OTHER } section = SEC_NONE;
    int line_no = 0;
    const char *cursor = text;

    if (error && error_size) error[0] = '\0';
    if (!text) {
        set_error(error, error_size, 0, "null ui layout config", NULL);
        return 0;
    }

    rule_init_defaults(&cur);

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
            if (in_region) {
                if (!finalize_rule(&cur, cur_line, error, error_size)) return 0;
                if (parsed_count >= SR_UI_MAX_RULES) {
                    set_error(error, error_size, cur_line, "too many [[region]] rules", cur.id);
                    return 0;
                }
                parsed[parsed_count++] = cur;
                in_region = 0;
            }
            if (strcmp(entry, "[[region]]") == 0) {
                section = SEC_REGION;
                rule_init_defaults(&cur);
                in_region = 1;
                cur_line = line_no;
            } else if (strcmp(entry, "[defaults]") == 0) {
                section = SEC_DEFAULTS;
            } else if (entry[strlen(entry) - 1] == ']') {
                section = SEC_OTHER;
            } else {
                set_error(error, error_size, line_no, "unclosed section", entry);
                return 0;
            }
            continue;
        }

        if (section == SEC_NONE || section == SEC_OTHER || section == SEC_DEFAULTS) {
            continue;
        }

        char *eq = strchr(entry, '=');
        if (!eq) {
            set_error(error, error_size, line_no, "missing '='", entry);
            return 0;
        }
        *eq = '\0';
        char *key = unquote(entry);
        char *raw_val = trim_ws(eq + 1);
        char *val = unquote(raw_val);
        if (!key[0] || !raw_val[0]) {
            set_error(error, error_size, line_no, "empty key or value", NULL);
            return 0;
        }

        if (strcmp(key, "id") == 0) {
            if (!val[0] || strlen(val) >= sizeof(cur.id)) {
                set_error(error, error_size, line_no, "invalid region id", val);
                return 0;
            }
            snprintf(cur.id, sizeof(cur.id), "%s", val);
        } else if (strcmp(key, "screen_id") == 0) {
            if (!val[0] || strlen(val) >= sizeof(cur.screen_id)) {
                set_error(error, error_size, line_no, "invalid screen_id", val);
                return 0;
            }
            snprintf(cur.screen_id, sizeof(cur.screen_id), "%s", val);
        } else if (strcmp(key, "rect") == 0) {
            if (!parse_rect_array(raw_val, cur.rect)) {
                set_error(error, error_size, line_no, "invalid rect [x0,y0,x1,y1]", raw_val);
                return 0;
            }
        } else if (strcmp(key, "anchor") == 0) {
            int a = sr_ui_anchor_from_name(val);
            if (a < 0) {
                set_error(error, error_size, line_no, "invalid anchor (expected LT..RB)", val);
                return 0;
            }
            cur.anchor = a;
        } else if (strcmp(key, "scale_mode") == 0) {
            int sm = sr_ui_scale_mode_from_name(val);
            if (sm < 0) {
                set_error(error, error_size, line_no, "invalid scale_mode", val);
                return 0;
            }
            cur.scale_mode = sm;
        } else if (strcmp(key, "layer") == 0) {
            int ly = sr_ui_layer_from_name(val);
            if (ly < 0 || ly == SR_UI_LAYER_UNCLASSIFIED) {
                set_error(error, error_size, line_no, "invalid layer", val);
                return 0;
            }
            cur.layer = ly;
        } else if (strcmp(key, "match") == 0) {
            int mm = sr_ui_match_mode_from_name(val);
            if (mm < 0) {
                set_error(error, error_size, line_no, "invalid match mode", val);
                return 0;
            }
            cur.match_mode = mm;
        } else if (strcmp(key, "list_addr_min") == 0) {
            if (!parse_u32_val(val, &cur.list_addr_min)) {
                set_error(error, error_size, line_no, "invalid list_addr_min", val);
                return 0;
            }
        } else if (strcmp(key, "list_addr_max") == 0) {
            if (!parse_u32_val(val, &cur.list_addr_max)) {
                set_error(error, error_size, line_no, "invalid list_addr_max", val);
                return 0;
            }
        } else if (strcmp(key, "tex_key") == 0) {
            if (strlen(val) >= sizeof(cur.tex_key)) {
                set_error(error, error_size, line_no, "tex_key too long", val);
                return 0;
            }
            snprintf(cur.tex_key, sizeof(cur.tex_key), "%s", val);
        } else if (strcmp(key, "widget") == 0) {
            if (!val[0] || strlen(val) >= sizeof(cur.widget)) {
                set_error(error, error_size, line_no, "invalid widget list", val);
                return 0;
            }
            snprintf(cur.widget, sizeof(cur.widget), "%s", val);
        } else if (strcmp(key, "textured") == 0) {
            int bv = 0;
            if (!parse_bool_val(val, &bv)) {
                set_error(error, error_size, line_no, "invalid boolean for textured", val);
                return 0;
            }
            cur.textured_filter = bv;
        } else if (strcmp(key, "min_w") == 0) {
            if (!parse_float_val(val, &cur.min_w)) {
                set_error(error, error_size, line_no, "invalid min_w", val);
                return 0;
            }
        } else if (strcmp(key, "max_w") == 0) {
            if (!parse_float_val(val, &cur.max_w)) {
                set_error(error, error_size, line_no, "invalid max_w", val);
                return 0;
            }
        } else if (strcmp(key, "min_h") == 0) {
            if (!parse_float_val(val, &cur.min_h)) {
                set_error(error, error_size, line_no, "invalid min_h", val);
                return 0;
            }
        } else if (strcmp(key, "max_h") == 0) {
            if (!parse_float_val(val, &cur.max_h)) {
                set_error(error, error_size, line_no, "invalid max_h", val);
                return 0;
            }
        } else {
            set_error(error, error_size, line_no, "unknown region key", key);
            return 0;
        }
    }

    if (in_region) {
        if (!finalize_rule(&cur, cur_line, error, error_size)) return 0;
        if (parsed_count >= SR_UI_MAX_RULES) {
            set_error(error, error_size, cur_line, "too many [[region]] rules", cur.id);
            return 0;
        }
        parsed[parsed_count++] = cur;
    }

    if (parsed_count == 0) {
        set_error(error, error_size, 0, "no [[region]] rules in ui layout config", NULL);
        return 0;
    }

    memcpy(s_rules, parsed, parsed_count * sizeof(parsed[0]));
    s_rule_count = parsed_count;
    s_initialized = 1;
    return 1;
}

int sr_ui_layout_load_config_file(
    const char *path, char *error, size_t error_size) {
    if (error && error_size) error[0] = '\0';
    if (!path || !path[0]) {
        set_error(error, error_size, 0, "empty ui layout config path", NULL);
        return 0;
    }
    FILE *f = fopen(path, "rb");
    if (!f) {
        set_error(error, error_size, 0, "cannot open ui layout config", path);
        return 0;
    }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz < 0 || sz > 1024 * 1024) {
        fclose(f);
        set_error(error, error_size, 0, "invalid ui layout config size", path);
        return 0;
    }
    char *buf = (char *)malloc((size_t)sz + 1u);
    if (!buf) {
        fclose(f);
        set_error(error, error_size, 0, "out of memory reading ui layout", path);
        return 0;
    }
    size_t got = sz > 0 ? fread(buf, 1, (size_t)sz, f) : 0;
    fclose(f);
    if (got != (size_t)sz) {
        free(buf);
        set_error(error, error_size, 0, "short read of ui layout config", path);
        return 0;
    }
    buf[sz] = '\0';
    int ok = sr_ui_layout_load_config_text(buf, error, error_size);
    free(buf);
    return ok;
}

size_t sr_ui_layout_rule_count(void) {
    if (!s_initialized) sr_ui_layout_init();
    return s_rule_count;
}

void sr_ui_layout_init(void) {
    char error[256];
    char exe_path[SR_PATH_MAX];
    char candidate[SR_PATH_MAX + 64];
    const char *env_path;

    if (s_initialized) return;
    load_builtin_defaults();
    s_initialized = 1;
    reset_stats_only();

    env_path = getenv("SR_UI_LAYOUT");
    if (env_path && env_path[0]) {
        if (sr_ui_layout_load_config_file(env_path, error, sizeof(error))) {
            fprintf(stderr, "ui_layout: loaded %s (%zu rules)\n",
                    env_path, s_rule_count);
        } else {
            fprintf(stderr, "ui_layout: %s (using built-in defaults)\n", error);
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
                "%s/config/ui_layout.toml", exe_path);
            if (n > 0 && (size_t)n < sizeof(candidate)) {
                FILE *probe = fopen(candidate, "rb");
                if (probe) {
                    fclose(probe);
                    if (sr_ui_layout_load_config_file(
                            candidate, error, sizeof(error))) {
                        fprintf(stderr, "ui_layout: loaded %s (%zu rules)\n",
                                candidate, s_rule_count);
                        return;
                    }
                    fprintf(stderr, "ui_layout: %s\n", error);
                }
            }
        }
    }

    {
        static const char *k_rel = "config/ui_layout.toml";
        FILE *probe = fopen(k_rel, "rb");
        if (probe) {
            fclose(probe);
            if (sr_ui_layout_load_config_file(k_rel, error, sizeof(error))) {
                fprintf(stderr, "ui_layout: loaded %s (%zu rules)\n",
                        k_rel, s_rule_count);
                return;
            }
            fprintf(stderr, "ui_layout: %s\n", error);
        }
    }
}

void sr_ui_layout_set_stage(const char *stage) {
    const char *next = (stage && stage[0]) ? stage : "";
    if (strcmp(s_stage, next) == 0) return;
    snprintf(s_stage, sizeof(s_stage), "%s", next);
    reset_stats_only();
}

const char *sr_ui_layout_stage(void) {
    if (s_stage[0]) return s_stage;
    return "";
}

int sr_ui_layout_effective_policy(void) {
    const char *env = getenv("SR_UI_LAYER");
    if (env && env[0]) {
        int p = sr_ui_layout_policy_from_name(env);
        if (p >= 0) return p;
    }
    return SR_UI_POLICY_AUTO;
}

int sr_ui_layout_split_active(
    int hor_plus_active, float ui_scale, int ui_scale_mode) {
    int policy = sr_ui_layout_effective_policy();
    if (policy == SR_UI_POLICY_OFF) return 0;
    if (policy == SR_UI_POLICY_ON) return 1;
    if (hor_plus_active) return 1;
    if (fabsf(ui_scale - 1.0f) >= 1e-3f) return 1;
    if (ui_scale_mode != SR_GRAPHICS_UI_SCALE_AUTO) return 1;
    return 0;
}

static int stage_matches_token(const char *stage, const char *token) {
    if (!token || !token[0]) return 0;
    if (strcmp(token, "*") == 0) return 1;
    if (strcmp(token, "gameplay") == 0) {
        if (!stage || !stage[0]) return 0;
        return sr_widescreen_stage_policy(stage) != SR_WS_STAGE_NATIVE;
    }
    if (!stage || !stage[0]) return 0;
    return strcmp(stage, token) == 0;
}

static int stage_matches_list(const char *stage, const char *list) {
    char buf[96];
    char *p;
    if (!list || !list[0]) return 0;
    snprintf(buf, sizeof(buf), "%s", list);
    p = buf;
    while (*p) {
        char *comma = strchr(p, ',');
        char *tok;
        if (comma) *comma = '\0';
        tok = trim_ws(p);
        if (stage_matches_token(stage, tok)) return 1;
        if (!comma) break;
        p = comma + 1;
    }
    return 0;
}

static int widget_matches_list(const SrUiWidget *widget, const char *list) {
    size_t length;
    if (!widget || !widget->name[0]) return 0;
    length = strlen(widget->name);
    while (*list) {
        size_t token;
        list += strspn(list, ", ");
        token = strcspn(list, ", ");
        if (token == length && memcmp(list, widget->name, length) == 0) return 1;
        list += token;
    }
    return 0;
}

/* The guest reaches one buffer through its cached and uncached mirrors. */
#define LIST_ADDRESS(a) ((a) & 0x1fffffffu)

void sr_ui_widget_begin(uint32_t list, uint32_t address, const SrUiWidget *widget) {
    WidgetSpan *span = &s_spans[s_span_next];
    list = LIST_ADDRESS(list);
    address = LIST_ADDRESS(address);
    if (!list || !widget) return;
    if (list != s_span_list || address < s_span_last) {
        for (size_t i = 0; i < SR_UI_MAX_WIDGET_SPANS; i++)
            if (s_spans[i].list == list) s_spans[i].list = 0u;
        s_span_list = list;
    }
    s_span_last = address;
    span->list = list;
    span->begin = address;
    span->end = 0xffffffffu;
    span->serial = ++s_span_serial;
    span->parts = 0;
    span->widget = *widget;
    s_span_open = 1;
}

void sr_ui_widget_part(const float box[4], const SrUiWidget *widget) {
    WidgetPart *part = &s_parts[s_part_next];
    if (!s_span_open) return;
    part->serial = s_spans[s_span_next].serial;
    memcpy(part->box, box, sizeof(part->box));
    part->widget = *widget;
    s_part_next = (s_part_next + 1u) % SR_UI_MAX_WIDGET_PARTS;
    s_spans[s_span_next].parts++;
}

void sr_ui_widget_end(uint32_t address) {
    if (!s_span_open) return;
    s_spans[s_span_next].end = LIST_ADDRESS(address);
    s_span_next = (s_span_next + 1u) % SR_UI_MAX_WIDGET_SPANS;
    s_span_open = 0;
}

static const SrUiWidget *span_widget(const WidgetSpan *span, float x, float y) {
    for (size_t i = 0; span->parts && i < SR_UI_MAX_WIDGET_PARTS; i++) {
        const WidgetPart *part = &s_parts[i];
        if (part->serial == span->serial && x >= part->box[0] && y >= part->box[1] &&
            x <= part->box[2] && y <= part->box[3])
            return &part->widget;
    }
    return &span->widget;
}

const SrUiWidget *sr_ui_widget_at(uint32_t address, float x, float y) {
    address = LIST_ADDRESS(address);
    for (size_t i = 1; i <= SR_UI_MAX_WIDGET_SPANS; i++) {
        const WidgetSpan *span =
            &s_spans[(s_span_next + SR_UI_MAX_WIDGET_SPANS - i) % SR_UI_MAX_WIDGET_SPANS];
        if (span->list && address >= span->begin && address < span->end)
            return span_widget(span, x, y);
    }
    return NULL;
}

const SrUiWidget *sr_ui_widget_named(const char *name) {
    for (size_t i = 1; name && i <= SR_UI_MAX_WIDGET_SPANS; i++) {
        const WidgetSpan *span =
            &s_spans[(s_span_next + SR_UI_MAX_WIDGET_SPANS - i) % SR_UI_MAX_WIDGET_SPANS];
        if (span->list && span->end > span->begin && strcmp(span->widget.name, name) == 0)
            return &span->widget;
    }
    return NULL;
}

static int rect_matches(
    int match_mode, const float rule_rect[4],
    float min_x, float min_y, float max_x, float max_y) {
    float cx = 0.5f * (min_x + max_x);
    float cy = 0.5f * (min_y + max_y);
    float w = max_x - min_x;
    float h = max_y - min_y;
    switch (match_mode) {
        case SR_UI_MATCH_ANY:
            return 1;
        case SR_UI_MATCH_FULLSCREEN:
            return (min_x <= 4.0f && min_y <= 4.0f &&
                    max_x >= 476.0f && max_y >= 268.0f &&
                    w >= 470.0f && h >= 260.0f);
        case SR_UI_MATCH_CONTAINS:
            return (min_x >= rule_rect[0] - 0.5f &&
                    min_y >= rule_rect[1] - 0.5f &&
                    max_x <= rule_rect[2] + 0.5f &&
                    max_y <= rule_rect[3] + 0.5f);
        case SR_UI_MATCH_INTERSECTS:
            return (max_x >= rule_rect[0] && min_x <= rule_rect[2] &&
                    max_y >= rule_rect[1] && min_y <= rule_rect[3]);
        case SR_UI_MATCH_CENTER:
        default:
            return (cx >= rule_rect[0] && cx <= rule_rect[2] &&
                    cy >= rule_rect[1] && cy <= rule_rect[3]);
    }
}

int sr_ui_layout_wants_tex_key(const char *stage, const SrUiWidget *widget) {
    if (!s_initialized) sr_ui_layout_init();
    for (size_t i = 0; i < s_rule_count; i++) {
        const SrUiRegionRule *r = &s_rules[i];
        if (r->tex_key[0] && r->textured_filter != 0 &&
            stage_matches_list(stage, r->screen_id) &&
            (!r->widget[0] || widget_matches_list(widget, r->widget))) {
            return 1;
        }
    }
    return 0;
}

int sr_ui_layout_classify(
    const char *stage, uint32_t list_addr, const SrUiWidget *widget, const char *tex_key,
    int textured, int prim_type, uint32_t tex_fmt,
    float min_x, float min_y, float max_x, float max_y,
    SrUiClassification *out) {
    float w = max_x - min_x;
    float h = max_y - min_y;
    (void)prim_type;
    (void)tex_fmt;
    if (!s_initialized) sr_ui_layout_init();
    if (!out) return 0;
    if (widget) out->widget = *widget;
    else memset(&out->widget, 0, sizeof(out->widget));

    if (w < 0.0f) w = 0.0f;
    if (h < 0.0f) h = 0.0f;

    for (size_t i = 0; i < s_rule_count; i++) {
        const SrUiRegionRule *r = &s_rules[i];
        if (!stage_matches_list(stage, r->screen_id)) continue;
        if (r->widget[0] && !widget_matches_list(widget, r->widget)) continue;
        if (r->list_addr_min != 0u && list_addr < r->list_addr_min) continue;
        if (r->list_addr_max != 0u && list_addr > r->list_addr_max) continue;
        if (r->textured_filter >= 0 && (textured ? 1 : 0) != r->textured_filter) continue;
        if (r->tex_key[0]) {
            size_t klen = strlen(r->tex_key);
            if (!tex_key || strncmp(tex_key, r->tex_key, klen) != 0) continue;
        }
        if (r->min_w > 0.0f && w < r->min_w) continue;
        if (r->max_w > 0.0f && w > r->max_w) continue;
        if (r->min_h > 0.0f && h < r->min_h) continue;
        if (r->max_h > 0.0f && h > r->max_h) continue;
        if (!rect_matches(r->match_mode, r->rect, min_x, min_y, max_x, max_y)) continue;

        out->classified = 1;
        out->rule_index = (int)i;
        snprintf(out->id, sizeof(out->id), "%s", r->id);
        snprintf(out->screen_id, sizeof(out->screen_id), "%s",
                 (stage && stage[0]) ? stage : r->screen_id);
        out->anchor = r->anchor;
        out->scale_mode = r->scale_mode;
        out->layer = r->layer;
        return 1;
    }

    out->classified = 0;
    out->rule_index = -1;
    snprintf(out->id, sizeof(out->id), "unclassified");
    snprintf(out->screen_id, sizeof(out->screen_id), "%s",
             (stage && stage[0]) ? stage : "unknown");
    out->anchor = SR_UI_ANCHOR_CM;
    out->scale_mode = SR_UI_SCALE_AUTO;
    out->layer = SR_UI_LAYER_UNCLASSIFIED;
    return 0;
}

void sr_ui_layout_compute_transform(
    const SrUiClassification *cls, uint32_t out_w, uint32_t out_h,
    float ui_scale, int ui_scale_mode, SrUiTransform *out) {
    if (!out) return;
    if (out_w == 0u) out_w = 480u;
    if (out_h == 0u) out_h = 272u;
    if (ui_scale < SR_GRAPHICS_UI_SCALE_MIN) ui_scale = SR_GRAPHICS_UI_SCALE_MIN;
    if (ui_scale > SR_GRAPHICS_UI_SCALE_MAX) ui_scale = SR_GRAPHICS_UI_SCALE_MAX;

    if (!cls || cls->layer == SR_UI_LAYER_UNCLASSIFIED) {
        /* Safe default for unknown draws: centered 4:3 composition. */
        float w_43 = fminf((float)out_w, (float)out_h * (4.0f / 3.0f));
        float base_s = fminf(w_43 / SR_UI_NATIVE_WIDTH,
                             (float)out_h / SR_UI_NATIVE_HEIGHT) * ui_scale;
        int snap = 0;
        int filter = SR_UI_FILTER_DEFAULT;
        float s = base_s;
        if (ui_scale_mode == SR_GRAPHICS_UI_SCALE_INTEGER) {
            s = fmaxf(1.0f, floorf(base_s));
            filter = SR_UI_FILTER_INTEGER;
            snap = 1;
        } else if (ui_scale_mode == SR_GRAPHICS_UI_SCALE_SHARP_BILINEAR) {
            filter = SR_UI_FILTER_SHARP_BILINEAR;
        }
        out->scale_x = s;
        out->scale_y = s;
        out->offset_x = 0.5f * ((float)out_w - SR_UI_NATIVE_WIDTH * s);
        out->offset_y = 0.5f * ((float)out_h - SR_UI_NATIVE_HEIGHT * s);
        out->filter_mode = filter;
        out->snap_integer = snap;
        return;
    }

    if (cls->layer == SR_UI_LAYER_WORLD_OVERLAY ||
        cls->layer == SR_UI_LAYER_FULLSCREEN_FX ||
        cls->scale_mode == SR_UI_SCALE_STRETCH ||
        cls->scale_mode == SR_UI_SCALE_WORLD_OVERLAY) {
        out->scale_x = (float)out_w / SR_UI_NATIVE_WIDTH;
        out->scale_y = (float)out_h / SR_UI_NATIVE_HEIGHT;
        out->offset_x = 0.0f;
        out->offset_y = 0.0f;
        out->filter_mode = SR_UI_FILTER_DEFAULT;
        out->snap_integer = 0;
        return;
    }

    {
        int eff_mode = ui_scale_mode;
        if (cls->scale_mode == SR_UI_SCALE_INTEGER) {
            eff_mode = SR_GRAPHICS_UI_SCALE_INTEGER;
        } else if (cls->scale_mode == SR_UI_SCALE_SHARP_BILINEAR) {
            eff_mode = SR_GRAPHICS_UI_SCALE_SHARP_BILINEAR;
        } else if (cls->scale_mode == SR_UI_SCALE_SCENE) {
            eff_mode = SR_GRAPHICS_UI_SCALE_AUTO;
            ui_scale = 1.0f;
        }
        float base_s = ((float)out_h / SR_UI_NATIVE_HEIGHT) * ui_scale;
        float s = base_s;
        int filter = SR_UI_FILTER_DEFAULT;
        int snap = 0;
        float ax = 0.5f, ay = 0.5f;

        if (eff_mode == SR_GRAPHICS_UI_SCALE_INTEGER) {
            s = fmaxf(1.0f, floorf(base_s));
            filter = SR_UI_FILTER_INTEGER;
            snap = 1;
        } else if (eff_mode == SR_GRAPHICS_UI_SCALE_SHARP_BILINEAR) {
            filter = SR_UI_FILTER_SHARP_BILINEAR;
        }
        sr_ui_anchor_xy(cls->anchor, &ax, &ay);
        out->scale_x = s;
        out->scale_y = s;
        if (cls->scale_mode == SR_UI_SCALE_WORLD_ANCHOR && cls->widget.has_anchor) {
            /* The game keeps a widget on screen when its point is not: so does the clamp. */
            ax = fminf(fmaxf(cls->widget.anchor_x / SR_UI_NATIVE_WIDTH, 0.0f), 1.0f);
            ay = fminf(fmaxf(cls->widget.anchor_y / SR_UI_NATIVE_HEIGHT, 0.0f), 1.0f);
        }
        out->offset_x = ax * ((float)out_w - SR_UI_NATIVE_WIDTH * s);
        out->offset_y = ay * ((float)out_h - SR_UI_NATIVE_HEIGHT * s);
        out->filter_mode = filter;
        out->snap_integer = snap;
    }
}

void sr_ui_layout_map_point(
    const SrUiTransform *tx, float x, float y, float *ox, float *oy) {
    float px = x * tx->scale_x + tx->offset_x;
    float py = y * tx->scale_y + tx->offset_y;
    if (tx->snap_integer) {
        px = roundf(px);
        py = roundf(py);
    }
    if (ox) *ox = px;
    if (oy) *oy = py;
}

void sr_ui_layout_map_scissor(
    const SrUiTransform *tx, int sx1, int sy1, int sx2, int sy2,
    uint32_t out_w, uint32_t out_h,
    int *ox, int *oy, int *ow, int *oh) {
    int x0 = 0, y0 = 0, x1 = (int)out_w, y1 = (int)out_h;
    if (!(sx1 <= 0 && sy1 <= 0 && sx2 >= 479 && sy2 >= 271)) {
        float fx0 = 0.0f, fy0 = 0.0f, fx1 = 0.0f, fy1 = 0.0f;
        sr_ui_layout_map_point(tx, (float)sx1, (float)sy1, &fx0, &fy0);
        sr_ui_layout_map_point(tx, (float)(sx2 + 1), (float)(sy2 + 1), &fx1, &fy1);
        x0 = (int)floorf(fx0);
        y0 = (int)floorf(fy0);
        x1 = (int)ceilf(fx1);
        y1 = (int)ceilf(fy1);
        if (x0 < 0) x0 = 0;
        if (y0 < 0) y0 = 0;
        if (x1 > (int)out_w) x1 = (int)out_w;
        if (y1 > (int)out_h) y1 = (int)out_h;
    }
    if (x1 < x0) x1 = x0;
    if (y1 < y0) y1 = y0;
    if (ox) *ox = x0;
    if (oy) *oy = y0;
    if (ow) *ow = x1 - x0;
    if (oh) *oh = y1 - y0;
}

void sr_ui_layout_set_current_draw(const SrUiClassification *cls) {
    if (!cls) {
        s_has_current_draw = 0;
        return;
    }
    s_current_draw = *cls;
    s_has_current_draw = 1;
}

const SrUiClassification *sr_ui_layout_current_draw(void) {
    return s_has_current_draw ? &s_current_draw : NULL;
}

void sr_ui_layout_set_telemetry_active(int active) {
    s_telemetry_active = active ? 1 : 0;
    s_stats.enabled = s_telemetry_active;
}

int sr_ui_layout_telemetry_active(void) {
    return s_telemetry_active;
}

static void record_region_hit(const char *id) {
    for (size_t i = 0; i < s_stats.region_hit_count; i++) {
        if (strcmp(s_stats.region_hits[i].id, id) == 0) {
            s_stats.region_hits[i].count++;
            return;
        }
    }
    if (s_stats.region_hit_count < SR_UI_MAX_REGION_HITS) {
        SrUiRegionHit *h = &s_stats.region_hits[s_stats.region_hit_count++];
        snprintf(h->id, sizeof(h->id), "%s", id);
        h->count = 1u;
    }
}

void sr_ui_layout_record_draw(
    const SrUiClassification *cls, uint32_t list_addr, const char *tex_key,
    int textured, int prim_type, uint32_t tex_fmt,
    float min_x, float min_y, float max_x, float max_y, int ui_pass) {
    const char *screen = (s_stage[0]) ? s_stage : "unknown";
    const char *rid = (cls && cls->id[0]) ? cls->id : "unclassified";
    int layer = cls ? cls->layer : SR_UI_LAYER_UNCLASSIFIED;
    int anchor = cls ? cls->anchor : SR_UI_ANCHOR_CM;
    int classified = cls ? cls->classified : 0;

    s_stats.enabled = 1;
    snprintf(s_stats.stage, sizeof(s_stats.stage), "%s", s_stage);
    snprintf(s_stats.screen, sizeof(s_stats.screen), "%s", screen);
    s_stats.total_through_draws++;
    if (classified) s_stats.classified_draws++;
    else s_stats.unclassified_draws++;
    if (layer == SR_UI_LAYER_WORLD_OVERLAY) s_stats.world_overlay_draws++;
    if (layer == SR_UI_LAYER_FULLSCREEN_FX) s_stats.fullscreen_fx_draws++;
    if (ui_pass) s_stats.ui_pass_draws++;
    record_region_hit(rid);

    float qx0 = floorf(min_x + 0.5f);
    float qy0 = floorf(min_y + 0.5f);
    float qx1 = floorf(max_x + 0.5f);
    float qy1 = floorf(max_y + 0.5f);
    const char *tk = tex_key ? tex_key : "";
    const char *widget = cls ? cls->widget.name : "";

    for (size_t i = 0; i < s_stats.sample_count; i++) {
        SrUiDrawSample *s = &s_stats.samples[i];
        if (s->prim_type == prim_type &&
            s->textured == textured &&
            s->tex_fmt == tex_fmt &&
            s->layer == layer &&
            s->classified == classified &&
            s->list_addr == list_addr &&
            strcmp(s->screen, screen) == 0 &&
            strcmp(s->region_id, rid) == 0 &&
            strcmp(s->tex_key, tk) == 0 &&
            strcmp(s->widget, widget) == 0 &&
            fabsf(s->min_x - qx0) <= 1.0f &&
            fabsf(s->min_y - qy0) <= 1.0f &&
            fabsf(s->max_x - qx1) <= 1.0f &&
            fabsf(s->max_y - qy1) <= 1.0f) {
            s->count++;
            return;
        }
    }

    if (s_stats.sample_count < SR_UI_MAX_SAMPLES) {
        SrUiDrawSample *s = &s_stats.samples[s_stats.sample_count++];
        memset(s, 0, sizeof(*s));
        snprintf(s->screen, sizeof(s->screen), "%s", screen);
        snprintf(s->region_id, sizeof(s->region_id), "%s", rid);
        s->anchor = anchor;
        s->layer = layer;
        s->classified = classified;
        s->list_addr = list_addr;
        s->prim_type = prim_type;
        s->textured = textured ? 1 : 0;
        s->tex_fmt = tex_fmt;
        snprintf(s->tex_key, sizeof(s->tex_key), "%s", tk);
        snprintf(s->widget, sizeof(s->widget), "%s", widget);
        s->min_x = qx0;
        s->min_y = qy0;
        s->max_x = qx1;
        s->max_y = qy1;
        s->count = 1u;
    }
}

void sr_ui_layout_note_runtime_config(
    int split_active, int layer_policy, float ui_scale, int ui_scale_mode) {
    s_stats.split_active = split_active ? 1 : 0;
    s_stats.layer_policy = layer_policy;
    s_stats.ui_scale = ui_scale;
    s_stats.ui_scale_mode = ui_scale_mode;
}

void sr_ui_layout_note_split_frame(uint32_t out_w, uint32_t out_h) {
    s_stats.split_frames++;
    s_stats.output_w = out_w;
    s_stats.output_h = out_h;
}

void sr_ui_layout_note_split_lost(void) {
    s_stats.split_lost++;
}

void sr_ui_layout_get_stats(SrUiStats *out) {
    if (!out) return;
    if (s_stage[0] && !s_stats.stage[0]) {
        snprintf(s_stats.stage, sizeof(s_stats.stage), "%s", s_stage);
        snprintf(s_stats.screen, sizeof(s_stats.screen), "%s", s_stage);
    }
    *out = s_stats;
}
