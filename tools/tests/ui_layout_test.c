#include "graphics_config.h"
#include "ui_layout.h"
#include "widescreen.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

static void check_true(const char *label, int cond) {
    if (!cond) {
        fprintf(stderr, "FAIL: %s\n", label);
        failures++;
    }
}

static void check_near(const char *label, float actual, float expected, float eps) {
    if (fabsf(actual - expected) > eps) {
        fprintf(stderr, "FAIL: %s (got %.6f, want %.6f)\n", label, actual, expected);
        failures++;
    }
}

static void test_parse_and_errors(void) {
    char err[256];
    sr_ui_layout_reset_for_test();
    const char *good =
        "[defaults]\n"
        "unknown_layer = \"unclassified\"\n"
        "[[region]]\n"
        "id = \"hud_tl\"\n"
        "screen_id = \"gameplay\"\n"
        "rect = [0, 0, 120, 60]\n"
        "anchor = \"LT\"\n"
        "scale_mode = \"integer\"\n"
        "layer = \"ui\"\n"
        "match = \"center\"\n"
        "[[region]]\n"
        "id = \"bg_fx\"\n"
        "screen_id = \"*\"\n"
        "rect = [0, 0, 480, 272]\n"
        "anchor = \"CM\"\n"
        "scale_mode = \"stretch\"\n"
        "layer = \"fullscreen_fx\"\n"
        "match = \"fullscreen\"\n"
        "[[region]]\n"
        "id = \"world_tag\"\n"
        "screen_id = \"st00,st01\"\n"
        "rect = [100, 50, 380, 220]\n"
        "anchor = \"CM\"\n"
        "scale_mode = \"world_overlay\"\n"
        "layer = \"world_overlay\"\n"
        "textured = true\n"
        "list_addr_min = 0x089b0000\n"
        "list_addr_max = 0x089c0000\n"
        "tex_key = \"abcd1234\"\n"
        "min_w = 8\n"
        "max_w = 64\n";
    check_true("parse valid TOML", sr_ui_layout_load_config_text(good, err, sizeof(err)));
    check_true("rule count == 3", sr_ui_layout_rule_count() == 3u);

    const char *bad_anchor =
        "[[region]]\nid = \"a\"\nscreen_id = \"*\"\nanchor = \"ZZ\"\n";
    check_true("reject bad anchor", !sr_ui_layout_load_config_text(bad_anchor, err, sizeof(err)));

    const char *bad_rect =
        "[[region]]\nid = \"a\"\nscreen_id = \"*\"\nrect = [100, 0, 50, 100]\n";
    check_true("reject inverted rect", !sr_ui_layout_load_config_text(bad_rect, err, sizeof(err)));

    const char *bad_oob =
        "[[region]]\nid = \"a\"\nscreen_id = \"*\"\nrect = [0, 0, 500, 272]\n";
    check_true("reject oob rect", !sr_ui_layout_load_config_text(bad_oob, err, sizeof(err)));

    const char *bad_widget =
        "[[region]]\nid = \"a\"\nscreen_id = \"*\"\nwidget = \"\"\n";
    check_true("reject empty widget", !sr_ui_layout_load_config_text(bad_widget, err, sizeof(err)));

    const char *missing_id =
        "[[region]]\nscreen_id = \"*\"\nanchor = \"CM\"\n";
    check_true("reject missing id", !sr_ui_layout_load_config_text(missing_id, err, sizeof(err)));

    const char *missing_screen =
        "[[region]]\nid = \"x\"\nanchor = \"CM\"\n";
    check_true("reject missing screen_id", !sr_ui_layout_load_config_text(missing_screen, err, sizeof(err)));

    const char *bad_scale =
        "[[region]]\nid = \"x\"\nscreen_id = \"*\"\nscale_mode = \"cubic\"\n";
    check_true("reject bad scale_mode", !sr_ui_layout_load_config_text(bad_scale, err, sizeof(err)));
}

static void test_classify_rules(void) {
    char err[256];
    SrUiClassification cls;
    sr_widescreen_reset_for_test();
    sr_ui_layout_reset_for_test();
    const char *cfg =
        "[[region]]\n"
        "id = \"fx_full\"\n"
        "screen_id = \"*\"\n"
        "rect = [0, 0, 480, 272]\n"
        "anchor = \"CM\"\n"
        "scale_mode = \"stretch\"\n"
        "layer = \"fullscreen_fx\"\n"
        "match = \"fullscreen\"\n"
        "[[region]]\n"
        "id = \"st00_marker\"\n"
        "screen_id = \"st00\"\n"
        "rect = [100, 50, 380, 200]\n"
        "anchor = \"CM\"\n"
        "scale_mode = \"world_overlay\"\n"
        "layer = \"world_overlay\"\n"
        "textured = true\n"
        "tex_key = \"deadbeef\"\n"
        "list_addr_min = 0x089b0000\n"
        "list_addr_max = 0x089bffff\n"
        "min_w = 8\n"
        "max_w = 40\n"
        "[[region]]\n"
        "id = \"hand\"\n"
        "screen_id = \"gameplay\"\n"
        "rect = [80, 210, 470, 272]\n"
        "anchor = \"CB\"\n"
        "scale_mode = \"auto\"\n"
        "layer = \"ui\"\n"
        "match = \"center\"\n";
    check_true("load classify rules", sr_ui_layout_load_config_text(cfg, err, sizeof(err)));

    /* Fullscreen match */
    check_true("classify fullscreen",
               sr_ui_layout_classify("title", 0x089b7f80u, NULL, "", 0, 6, 0,
                                     0.0f, 0.0f, 480.0f, 272.0f, &cls));
    check_true("fullscreen id", strcmp(cls.id, "fx_full") == 0);
    check_true("fullscreen layer", cls.layer == SR_UI_LAYER_FULLSCREEN_FX);

    /* Exact stage + tex_key + list_addr + width */
    check_true("classify world marker",
               sr_ui_layout_classify("st00", 0x089b7f80u, NULL, "deadbeef_0000_t8_16x16", 1, 6, 5,
                                     200.0f, 100.0f, 224.0f, 124.0f, &cls));
    check_true("world marker layer", cls.layer == SR_UI_LAYER_WORLD_OVERLAY);

    /* Gameplay wildcard matches st01, not title */
    check_true("gameplay matches st01",
               sr_ui_layout_classify("st01", 0x089b7f80u, NULL, "", 1, 6, 5,
                                     100.0f, 220.0f, 160.0f, 260.0f, &cls));
    check_true("hand anchor CB", cls.anchor == SR_UI_ANCHOR_CB);

    check_true("title misses gameplay rule",
               !sr_ui_layout_classify("title", 0x089b7f80u, NULL, "", 1, 6, 5,
                                      100.0f, 220.0f, 160.0f, 260.0f, &cls));
    check_true("unclassified fallback",
               !cls.classified && cls.layer == SR_UI_LAYER_UNCLASSIFIED &&
               cls.anchor == SR_UI_ANCHOR_CM && strcmp(cls.id, "unclassified") == 0);
}

static void test_anchors_and_transforms(void) {
    SrUiClassification cls;
    SrUiTransform tx;
    float ox, oy;
    int sx, sy, sw, sh;
    memset(&cls, 0, sizeof(cls));
    cls.classified = 1;
    cls.layer = SR_UI_LAYER_UI;
    cls.scale_mode = SR_UI_SCALE_AUTO;

    /* 21:9 output: 1260 x 544 (2x height, wider width) */
    const uint32_t w21 = 1260u, h21 = 544u;
    static const int k_anchors[9] = {
        SR_UI_ANCHOR_LT, SR_UI_ANCHOR_CT, SR_UI_ANCHOR_RT,
        SR_UI_ANCHOR_LM, SR_UI_ANCHOR_CM, SR_UI_ANCHOR_RM,
        SR_UI_ANCHOR_LB, SR_UI_ANCHOR_CB, SR_UI_ANCHOR_RB,
    };
    static const float k_want_ox[9] = {
        0.0f, 150.0f, 300.0f,
        0.0f, 150.0f, 300.0f,
        0.0f, 150.0f, 300.0f,
    };
    for (int i = 0; i < 9; i++) {
        cls.anchor = k_anchors[i];
        sr_ui_layout_compute_transform(&cls, w21, h21, 1.0f, SR_GRAPHICS_UI_SCALE_AUTO, &tx);
        check_near("21:9 scale_x", tx.scale_x, 2.0f, 1e-4f);
        check_near("21:9 scale_y", tx.scale_y, 2.0f, 1e-4f);
        check_near("21:9 offset_x", tx.offset_x, k_want_ox[i], 1e-3f);
        check_near("21:9 offset_y", tx.offset_y, 0.0f, 1e-3f);
    }

    /* Integer snapping with fractional scale */
    cls.anchor = SR_UI_ANCHOR_RB;
    sr_ui_layout_compute_transform(&cls, 1280u, 720u, 1.0f, SR_GRAPHICS_UI_SCALE_INTEGER, &tx);
    check_near("720p integer scale", tx.scale_x, 2.0f, 1e-4f);
    check_true("720p integer snap flag", tx.snap_integer == 1 && tx.filter_mode == SR_UI_FILTER_INTEGER);
    sr_ui_layout_map_point(&tx, 10.25f, 20.75f, &ox, &oy);
    check_near("integer snapped x", ox, roundf(ox), 1e-6f);
    check_near("integer snapped y", oy, roundf(oy), 1e-6f);

    /* Sharp bilinear mode */
    sr_ui_layout_compute_transform(&cls, 1280u, 720u, 1.0f, SR_GRAPHICS_UI_SCALE_SHARP_BILINEAR, &tx);
    check_true("sharp_bilinear filter", tx.filter_mode == SR_UI_FILTER_SHARP_BILINEAR && !tx.snap_integer);

    /* Fullscreen FX stretches */
    cls.layer = SR_UI_LAYER_FULLSCREEN_FX;
    sr_ui_layout_compute_transform(&cls, 1260u, 544u, 1.0f, SR_GRAPHICS_UI_SCALE_AUTO, &tx);
    check_near("fx stretch sx", tx.scale_x, 1260.0f / 480.0f, 1e-4f);
    check_near("fx stretch sy", tx.scale_y, 2.0f, 1e-4f);
    check_near("fx offset 0", tx.offset_x, 0.0f, 1e-4f);

    /* World overlay stretches */
    cls.layer = SR_UI_LAYER_WORLD_OVERLAY;
    sr_ui_layout_compute_transform(&cls, 1260u, 544u, 1.0f, SR_GRAPHICS_UI_SCALE_AUTO, &tx);
    check_near("world stretch sx", tx.scale_x, 1260.0f / 480.0f, 1e-4f);

    /* Unclassified defaults to centered 4:3 composition */
    cls.layer = SR_UI_LAYER_UNCLASSIFIED;
    cls.classified = 0;
    sr_ui_layout_compute_transform(&cls, 1260u, 544u, 1.0f, SR_GRAPHICS_UI_SCALE_AUTO, &tx);
    float w43 = 544.0f * (4.0f / 3.0f);
    float s43 = w43 / 480.0f;
    check_near("unclassified 4:3 scale", tx.scale_x, s43, 1e-4f);
    check_near("unclassified centered x", tx.offset_x, 0.5f * (1260.0f - 480.0f * s43), 1e-3f);
    check_near("unclassified centered y", tx.offset_y, 0.5f * (544.0f - 272.0f * s43), 1e-3f);

    /* Native 1.0x identity */
    cls.layer = SR_UI_LAYER_UI;
    cls.anchor = SR_UI_ANCHOR_LT;
    cls.classified = 1;
    sr_ui_layout_compute_transform(&cls, 480u, 272u, 1.0f, SR_GRAPHICS_UI_SCALE_AUTO, &tx);
    check_near("native sx", tx.scale_x, 1.0f, 1e-5f);
    check_near("native sy", tx.scale_y, 1.0f, 1e-5f);
    check_near("native ox", tx.offset_x, 0.0f, 1e-5f);
    check_near("native oy", tx.offset_y, 0.0f, 1e-5f);

    /* Scissor mapping: full-screen expands to whole output */
    cls.anchor = SR_UI_ANCHOR_RT;
    sr_ui_layout_compute_transform(&cls, 1260u, 544u, 1.0f, SR_GRAPHICS_UI_SCALE_AUTO, &tx);
    sr_ui_layout_map_scissor(&tx, 0, 0, 479, 271, 1260u, 544u, &sx, &sy, &sw, &sh);
    check_true("fullscreen scissor expanded", sx == 0 && sy == 0 && sw == 1260 && sh == 544);
    sr_ui_layout_map_scissor(&tx, 10, 20, 59, 69, 1260u, 544u, &sx, &sy, &sw, &sh);
    check_true("subrect scissor mapped", sx == 320 && sy == 40 && sw == 100 && sh == 100);
}

static void test_split_gating_and_telemetry(void) {
    SrUiClassification cls;
    SrUiStats st;
    sr_ui_layout_reset_for_test();
    sr_ui_layout_set_telemetry_active(1);
    sr_ui_layout_set_stage("st00");

    check_true("split off at native 1x auto",
               !sr_ui_layout_split_active(0, 1.0f, SR_GRAPHICS_UI_SCALE_AUTO));
    check_true("split on with hor+",
               sr_ui_layout_split_active(1, 1.0f, SR_GRAPHICS_UI_SCALE_AUTO));
    check_true("split on with ui_scale",
               sr_ui_layout_split_active(0, 1.25f, SR_GRAPHICS_UI_SCALE_AUTO));
    check_true("split on with integer",
               sr_ui_layout_split_active(0, 1.0f, SR_GRAPHICS_UI_SCALE_INTEGER));

    sr_ui_layout_classify("st00", 0x089b7f80u, NULL, "", 1, 6, 5, 10.0f, 10.0f, 50.0f, 30.0f, &cls);
    sr_ui_layout_record_draw(&cls, 0x089b7f80u, "", 1, 6, 5, 10.0f, 10.0f, 50.0f, 30.0f, 1);
    sr_ui_layout_note_split_frame(1260u, 544u);
    sr_ui_layout_note_split_lost();
    sr_ui_layout_get_stats(&st);
    check_true("telemetry total==1", st.total_through_draws == 1u);
    check_true("telemetry ui_pass==1", st.ui_pass_draws == 1u);
    check_true("telemetry split_frames==1", st.split_frames == 1u);
    check_true("telemetry split_lost==1", st.split_lost == 1u);
    check_true("telemetry output extent", st.output_w == 1260u && st.output_h == 544u);

    sr_ui_layout_set_stage("st01");
    sr_ui_layout_get_stats(&st);
    check_true("stage change resets samples",
               st.total_through_draws == 0u && st.sample_count == 0u &&
               st.split_frames == 0u && strcmp(st.stage, "st01") == 0);
    check_true("stage change keeps telemetry enabled", st.enabled == 1);
    sr_ui_layout_set_stage("st01");
    sr_ui_layout_set_telemetry_active(0);
    sr_ui_layout_set_telemetry_active(1);
    sr_ui_layout_get_stats(&st);
    check_true("same stage does not reset", st.enabled == 1);
}

static void test_builtin_defaults(void) {
    SrUiClassification cls;
    sr_ui_layout_reset_for_test();
    check_true("builtin defaults loaded", sr_ui_layout_rule_count() == 39u);

    check_true("init help bar classified",
               sr_ui_layout_classify("init", 0x089b7f80u, NULL,
                                     "01011b3564bf5756_d7a21812251e9665_t4_512x64",
                                     1, 5, 4, 155.0f, 231.0f, 368.0f, 272.0f, &cls) &&
               strcmp(cls.id, "init_help_bar") == 0 &&
               cls.anchor == SR_UI_ANCHOR_CB);

    check_true("st00 banner classified",
               sr_ui_layout_classify("st00", 0x089b8000u, NULL,
                                     "1ea1d569beea36b4_d97e338540fddc3a_t4_512x64",
                                     1, 5, 4, 68.0f, 104.0f, 412.0f, 151.0f, &cls) &&
               strcmp(cls.id, "st00_overlay_banner") == 0 &&
               cls.layer == SR_UI_LAYER_UI);

    check_true("st00 hud divider classified",
               sr_ui_layout_classify("st00", 0x089b7f80u, NULL, "", 0, 6, 4,
                                     2.0f, 186.0f, 478.0f, 188.0f, &cls) &&
               strcmp(cls.id, "st00_hud_divider") == 0 &&
               cls.layer == SR_UI_LAYER_UI);

    check_true("empty config rejected",
               !sr_ui_layout_load_config_text("[defaults]\nunknown_layer = \"unclassified\"\n",
                                              NULL, 0));
}

/* Classify a small draw emitted at address, as ge.c does. */
static SrUiClassification classify_at(uint32_t address, float x0, float y0, float x1, float y1) {
    SrUiClassification cls;
    sr_ui_layout_classify(
        "st01", 0u, sr_ui_widget_at(address, 0.5f * (x0 + x1), 0.5f * (y0 + y1)), "", 1, 6, 4,
        x0, y0, x1, y1, &cls);
    return cls;
}

static void test_widget_spans(void) {
    const SrUiWidget panel = {"lay_unitinfo", 1, 120.0f, 80.0f};
    const SrUiWidget hand = {"lay_card", 0, 0.0f, 0.0f};
    const SrUiWidget text = {"node_7fff", 0, 0.0f, 0.0f};
    const SrUiWidget popup = {"popup", 1, 300.0f, 150.0f};
    const float box[4] = {280.0f, 120.0f, 319.0f, 140.0f};
    const SrUiWidget *w;
    sr_ui_layout_reset_for_test();
    check_true("nothing tagged", sr_ui_widget_at(0x09889c00u, 0.0f, 0.0f) == NULL);

    /* The list is written through its uncached mirror and read back through either. */
    sr_ui_widget_begin(0x49889bf0u, 0x49889c00u, &panel);
    sr_ui_widget_end(0x49889d00u);
    sr_ui_widget_begin(0x49889bf0u, 0x49889d00u, &hand);
    sr_ui_widget_end(0x49889e00u);
    w = sr_ui_widget_at(0x09889cfcu, 0.0f, 0.0f);
    check_true("last command of a widget", w && strcmp(w->name, "lay_unitinfo") == 0);
    w = sr_ui_widget_at(0x49889d00u, 0.0f, 0.0f);
    check_true("first command of the next", w && strcmp(w->name, "lay_card") == 0);
    check_true("after the last widget", sr_ui_widget_at(0x09889e00u, 0.0f, 0.0f) == NULL);
    w = sr_ui_widget_named("lay_unitinfo");
    check_true("find by name", w && w->anchor_x == 120.0f);
    check_true("unknown name", sr_ui_widget_named("lay_posture") == NULL);

    /* The other buffer does not disturb this one; its restart drops the old tags. */
    sr_ui_widget_begin(0x499c9bf0u, 0x499c9c00u, &hand);
    sr_ui_widget_end(0x499c9d00u);
    check_true("double buffering", sr_ui_widget_at(0x09889c00u, 0.0f, 0.0f) != NULL);
    sr_ui_widget_begin(0x49889bf0u, 0x49889c80u, &hand);
    sr_ui_widget_end(0x49889d00u);
    check_true("restart drops old tags", sr_ui_widget_at(0x09889c00u, 0.0f, 0.0f) == NULL);
    check_true("restart keeps the other list", sr_ui_widget_at(0x099c9c00u, 0.0f, 0.0f) != NULL);

    /* One text node, partly on a world point. */
    sr_ui_widget_begin(0x49889bf0u, 0x49889e00u, &text);
    sr_ui_widget_part(box, &popup);
    sr_ui_widget_end(0x49889f00u);
    check_true("part of a widget",
               strcmp(classify_at(0x09889e10u, 298.0f, 120.0f, 310.0f, 140.0f).widget.name,
                      "popup") == 0);
    check_true("rest of a widget",
               strcmp(classify_at(0x09889e10u, 13.0f, 124.0f, 25.0f, 144.0f).id,
                      "target_info") == 0);
}

static void test_widget_rules(void) {
    static const char *const k_windows[] = {
        "mission_comp", "maru_eff", "lay_result", "lay_cdget", "lay_msgwin", "lay_cddtl",
        "node_fd", "lay_centerbtn",
    };
    static const char *const k_followers[] = {"lay_posture", "lay_enehelp", "popup", "callout"};
    static const float k_corners[][2] = {
        {20.0f, 20.0f}, {240.0f, 20.0f}, {460.0f, 20.0f}, {20.0f, 130.0f}, {240.0f, 130.0f},
        {460.0f, 130.0f}, {20.0f, 250.0f}, {240.0f, 250.0f}, {460.0f, 250.0f},
    };
    SrUiWidget panel = {"lay_unitinfo", 1, 120.0f, 80.0f};
    const SrUiWidget unknown = {"lay_unit", 0, 0.0f, 0.0f};
    SrUiClassification cls;
    SrUiTransform tx, right;
    float x, y;
    sr_widescreen_reset_for_test();
    sr_ui_layout_reset_for_test();

    /* 21:9 at 272 lines: the panel keeps its size and its distance from the unit. */
    sr_ui_layout_classify("st01", 0u, &panel, "", 1, 6, 4, 130.0f, 90.0f, 160.0f, 100.0f, &cls);
    check_true("panel rule", strcmp(cls.id, "panel_on_unit") == 0 && cls.layer == SR_UI_LAYER_UI);
    sr_ui_layout_compute_transform(&cls, 640u, 272u, 1.0f, 0, &tx);
    sr_ui_layout_map_point(&tx, 120.0f, 80.0f, &x, &y);
    check_near("anchor follows the 3D frame", x, 160.0f, 1e-3f);
    check_near("anchor height", y, 80.0f, 1e-3f);
    sr_ui_layout_map_point(&tx, 150.0f, 100.0f, &x, &y);
    check_near("offset keeps its size", x, 190.0f, 1e-3f);
    sr_ui_layout_compute_transform(&cls, 1280u, 544u, 1.5f, 0, &tx);
    sr_ui_layout_map_point(&tx, 120.0f, 80.0f, &x, &y);
    check_near("anchor ignores the ui scale", x, 320.0f, 1e-3f);
    sr_ui_layout_map_point(&tx, 150.0f, 80.0f, &x, &y);
    check_near("offset takes the ui scale", x, 410.0f, 1e-3f);

    /* Unit off screen: what the game kept on screen stays there. */
    cls.widget.anchor_x = -200.0f;
    sr_ui_layout_compute_transform(&cls, 640u, 272u, 1.0f, 0, &tx);
    sr_ui_layout_map_point(&tx, 2.0f, 80.0f, &x, &y);
    check_near("off-screen anchor is clamped", x, 2.0f, 1e-3f);

    /* No anchor yet: centred, not at the corner. */
    panel.has_anchor = 0;
    sr_ui_layout_classify("st01", 0u, &panel, "", 1, 6, 4, 130.0f, 90.0f, 160.0f, 100.0f, &cls);
    sr_ui_layout_compute_transform(&cls, 640u, 272u, 1.0f, 0, &tx);
    check_near("no anchor", tx.offset_x, 80.0f, 1e-3f);

    /* A widget moves in one piece, whatever rectangle its parts are in. */
    snprintf(panel.name, sizeof(panel.name), "lay_sysmenu");
    sr_ui_layout_classify("st01", 0u, &panel, "", 1, 6, 4, 0.0f, 61.0f, 150.0f, 77.0f, &cls);
    sr_ui_layout_compute_transform(&cls, 640u, 272u, 1.0f, 0, &tx);
    sr_ui_layout_classify("st01", 0u, &panel, "", 1, 6, 4, 145.0f, 115.0f, 294.0f, 131.0f, &cls);
    sr_ui_layout_compute_transform(&cls, 640u, 272u, 1.0f, 0, &right);
    check_true("submenu stays with its list", memcmp(&tx, &right, sizeof(tx)) == 0);

    /* So do windows, which reach into every region of the screen. */
    for (size_t i = 0; i < sizeof(k_windows) / sizeof(k_windows[0]); i++) {
        snprintf(panel.name, sizeof(panel.name), "%s", k_windows[i]);
        for (size_t j = 0; j < sizeof(k_corners) / sizeof(k_corners[0]); j++) {
            const float cx = k_corners[j][0], cy = k_corners[j][1];
            sr_ui_layout_classify("st01", 0u, &panel, "", 1, 6, 4, cx - 5.0f, cy - 5.0f,
                                  cx + 5.0f, cy + 5.0f, &cls);
            check_true(k_windows[i], strcmp(cls.id, "gameplay_window") == 0 &&
                                         cls.anchor == SR_UI_ANCHOR_CM);
        }
    }

    /* The message over the button prompt is centred like it; the target's data is at the left. */
    snprintf(panel.name, sizeof(panel.name), "node_7fff");
    sr_ui_layout_classify("st01", 0u, &panel, "", 1, 6, 4, 195.0f, 77.0f, 288.0f, 97.0f, &cls);
    check_true("centred message", strcmp(cls.id, "center_message") == 0);
    sr_ui_layout_classify("st01", 0u, &panel, "", 1, 6, 4, 13.0f, 124.0f, 25.0f, 144.0f, &cls);
    check_true("target data", strcmp(cls.id, "target_info") == 0);

    /* A callout and the sign of an enemy follow the unit. */
    for (size_t i = 0; i < sizeof(k_followers) / sizeof(k_followers[0]); i++) {
        snprintf(panel.name, sizeof(panel.name), "%s", k_followers[i]);
        panel.has_anchor = 1;
        panel.anchor_x = 360.0f;
        panel.anchor_y = 100.0f;
        sr_ui_layout_classify("st01", 0u, &panel, "", 1, 6, 4, 344.0f, 124.0f, 440.0f, 144.0f,
                              &cls);
        sr_ui_layout_compute_transform(&cls, 640u, 272u, 1.0f, 0, &tx);
        sr_ui_layout_map_point(&tx, 344.0f, 124.0f, &x, &y);
        check_near(k_followers[i], x, 464.0f, 1e-3f); /* 360 -> 480, and 16 to the left of it */
        check_near(k_followers[i], y, 124.0f, 1e-3f);
    }
    panel.has_anchor = 0;

    /* Two rules for the card panel compare a texture; keys are needed there and only there. */
    snprintf(panel.name, sizeof(panel.name), "lay_card");
    check_true("card panel wants a key", sr_ui_layout_wants_tex_key("st01", &panel));
    sr_ui_layout_classify(
        "st01", 0u, &panel, "bb67e294a5d25047_0000000000000000_t4_32x32", 1, 6, 4,
        200.0f, 200.0f, 220.0f, 220.0f, &cls);
    check_true("rule by texture", strcmp(cls.id, "hand_cursor") == 0);
    check_true("not in other stages", !sr_ui_layout_wants_tex_key("title", &panel));
    snprintf(panel.name, sizeof(panel.name), "lay_sysmenu");
    check_true("menu wants no key", !sr_ui_layout_wants_tex_key("st01", &panel));
    check_true("untagged draw wants no key", !sr_ui_layout_wants_tex_key("st01", NULL));

    /* The compass cube is 3D: what is behind it does not take the ui scale. */
    snprintf(panel.name, sizeof(panel.name), "compass_bg");
    sr_ui_layout_classify("st01", 0u, &panel, "", 1, 6, 4, 60.0f, 226.0f, 107.0f, 266.0f, &cls);
    sr_ui_layout_compute_transform(&cls, 1280u, 544u, 1.25f, SR_GRAPHICS_UI_SCALE_INTEGER, &tx);
    check_true("compass background", tx.scale_x == 2.0f && tx.offset_x == 160.0f &&
                                         tx.offset_y == 0.0f && !tx.snap_integer);

    /* Whole names only, and untagged draws fall through to the rectangles. */
    sr_ui_layout_classify("st01", 0u, &unknown, "", 1, 6, 4, 10.0f, 10.0f, 20.0f, 20.0f, &cls);
    check_true("prefix of a name", strcmp(cls.id, "gameplay_top_left") == 0);
    sr_ui_layout_classify("st01", 0u, NULL, "", 1, 6, 4, 10.0f, 10.0f, 20.0f, 20.0f, &cls);
    check_true("untagged draw", strcmp(cls.id, "gameplay_top_left") == 0 && !cls.widget.name[0]);
}

int main(void) {
    test_parse_and_errors();
    test_classify_rules();
    test_anchors_and_transforms();
    test_split_gating_and_telemetry();
    test_builtin_defaults();
    test_widget_spans();
    test_widget_rules();
    if (failures) {
        fprintf(stderr, "ui_layout tests: %d failure(s)\n", failures);
        return 1;
    }
    printf("ui_layout tests passed\n");
    return 0;
}
