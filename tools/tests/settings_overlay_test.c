#include "present_layout.h"
#include "settings_overlay_state.h"

#include <stdio.h>
#include <string.h>

static int failures;

static void check_true(const char *name, int cond) {
    if (!cond) {
        fprintf(stderr, "FAIL: %s\n", name);
        failures++;
    }
}

static void check_u32(const char *name, uint32_t got, uint32_t expected) {
    if (got != expected) {
        fprintf(stderr, "FAIL: %s: got %u, expected %u\n", name, got, expected);
        failures++;
    }
}

static void check_str(const char *name, const char *got, const char *expected) {
    if (strcmp(got, expected) != 0) {
        fprintf(stderr, "FAIL: %s: got '%s', expected '%s'\n", name, got, expected);
        failures++;
    }
}

static void test_visibility_and_blocking(void) {
    SrSettingsOverlayState st;
    sr_overlay_state_init(&st, NULL);
    check_u32("default hidden", (uint32_t)st.visible, 0);
    check_u32("hidden does not block kb", (uint32_t)sr_overlay_state_blocks_keyboard(&st, 1), 0);
    check_u32("hidden does not block mouse", (uint32_t)sr_overlay_state_blocks_mouse(&st, 1), 0);

    sr_overlay_state_toggle(&st);
    check_u32("toggle opens", (uint32_t)st.visible, 1);
    check_u32("open blocks kb", (uint32_t)sr_overlay_state_blocks_keyboard(&st, 0), 1);
    check_u32("open blocks mouse", (uint32_t)sr_overlay_state_blocks_mouse(&st, 0), 1);

    sr_overlay_state_toggle(&st);
    check_u32("toggle closes", (uint32_t)st.visible, 0);

    sr_overlay_state_set_visible(&st, 1);
    check_u32("set visible 1", (uint32_t)st.visible, 1);
    sr_overlay_state_set_visible(&st, 0);
    check_u32("set visible 0", (uint32_t)st.visible, 0);
}

static void test_post_pass_sync_and_rebuild(void) {
    SrGraphicsConfig cfg;
    SrSettingsOverlayState st;
    SrPostChainPlan plan;
    char error[256];
    int changed = 0;

    sr_graphics_config_defaults(&cfg);
    cfg.anti_aliasing = SR_GRAPHICS_ANTI_ALIASING_SMAA;
    strcpy(cfg.post_chain, "bloom,crt,example_vignette");

    sr_overlay_state_init(&st, &cfg);
    check_u32("sync smaa", (uint32_t)st.pass_smaa, 1);
    check_u32("sync bloom", (uint32_t)st.pass_bloom, 1);
    check_u32("sync crt", (uint32_t)st.pass_crt, 1);
    check_u32("sync cas off", (uint32_t)st.pass_cas, 0);
    check_u32("sync lcd off", (uint32_t)st.pass_lcd, 0);
    check_str("sync custom", st.custom_passes, "example_vignette");

    /* SMAA-only fast path stays empty post_chain with !has_non_smaa */
    st.pass_bloom = 0;
    st.pass_crt = 0;
    st.custom_passes[0] = '\0';
    check_true(
        "apply smaa only",
        sr_overlay_state_apply_live(&st, &plan, &changed, error, sizeof(error)));
    check_u32("smaa only changed", (uint32_t)changed, 1);
    check_u32("smaa only uses_smaa", (uint32_t)plan.uses_smaa, 1);
    check_u32("smaa only !has_non_smaa", (uint32_t)plan.has_non_smaa, 0);
    check_str("smaa only empty chain", st.draft.post_chain, "");

    /* Multi-pass canonical order */
    st.pass_cas = 1;
    st.pass_lcd = 1;
    strcpy(st.custom_passes, " my_fx , other_fx ");
    check_true(
        "apply multipass",
        sr_overlay_state_apply_live(&st, &plan, &changed, error, sizeof(error)));
    check_str("canonical chain", st.draft.post_chain, "smaa,cas,lcd,my_fx,other_fx");
    check_u32("multipass count", (uint32_t)plan.count, 5);

    /* Invalid custom shader rejected cleanly */
    strcpy(st.custom_passes, "../bad_shader");
    check_true(
        "reject bad custom shader",
        !sr_overlay_state_apply_live(&st, &plan, &changed, error, sizeof(error)));
    check_true("bad custom error nonempty", error[0] != '\0');

    /* Raw post_chain preserves custom order and syncs anti_aliasing */
    st.use_raw_post_chain = 1;
    strcpy(st.draft.post_chain, "crt,cas");
    check_true(
        "apply raw chain",
        sr_overlay_state_apply_live(&st, &plan, &changed, error, sizeof(error)));
    check_str("raw preserved", st.draft.post_chain, "crt,cas");
    check_u32("raw turns off smaa", (uint32_t)st.draft.anti_aliasing, SR_GRAPHICS_ANTI_ALIASING_OFF);
    check_u32("raw pass 0 crt", (uint32_t)plan.passes[0].kind, SR_POST_PASS_CRT);
    check_u32("raw pass 1 cas", (uint32_t)plan.passes[1].kind, SR_POST_PASS_CAS);
}

static void test_restart_detection_and_reset(void) {
    SrGraphicsConfig cfg;
    SrSettingsOverlayState st;
    sr_graphics_config_defaults(&cfg);
    sr_overlay_state_init(&st, &cfg);

    check_u32("initial no restart", (uint32_t)sr_overlay_state_needs_restart(&st), 0);

    st.draft.aspect_mode = SR_GRAPHICS_ASPECT_16_9;
    st.draft.ui_scale = 1.5f;
    st.draft.ui_scale_mode = SR_GRAPHICS_UI_SCALE_INTEGER;
    st.draft.input_mode = SR_GRAPHICS_INPUT_MOUSE_KEYBOARD;
    st.draft.post_cas_sharpness = 0.8f;
    check_u32("live edits no restart", (uint32_t)sr_overlay_state_needs_restart(&st), 0);

    st.draft.internal_resolution = 4;
    check_u32("internal_res needs restart", (uint32_t)sr_overlay_state_needs_restart(&st), 1);

    sr_overlay_state_reset_defaults(&st);
    check_u32("reset clears restart", (uint32_t)st.restart_required, 0);
    check_u32("reset aspect native", (uint32_t)st.draft.aspect_mode, SR_GRAPHICS_ASPECT_NATIVE);
    check_u32("reset internal res 2", st.draft.internal_resolution, 2);

    st.draft.texture_scale = 3;
    check_u32("texture_scale needs restart", (uint32_t)sr_overlay_state_needs_restart(&st), 1);
    st.draft.texture_scale = st.startup.texture_scale;
    st.draft.renderer = SR_GRAPHICS_RENDERER_SOFTWARE;
    check_u32("renderer needs restart", (uint32_t)sr_overlay_state_needs_restart(&st), 1);
}

static void test_present_rect_aspect(void) {
    SrVkPresentRect rect;

    check_true("native 1920x1080", sr_vk_present_rect_aspect(1920, 1080, SR_GRAPHICS_ASPECT_NATIVE, &rect));
    check_u32("native w", rect.width, 1905);
    check_u32("native h", rect.height, 1080);

    check_true("16:9 1920x1080", sr_vk_present_rect_aspect(1920, 1080, SR_GRAPHICS_ASPECT_16_9, &rect));
    check_u32("16:9 x", rect.x, 0);
    check_u32("16:9 y", rect.y, 0);
    check_u32("16:9 w", rect.width, 1920);
    check_u32("16:9 h", rect.height, 1080);

    check_true("16:10 1920x1080", sr_vk_present_rect_aspect(1920, 1080, SR_GRAPHICS_ASPECT_16_10, &rect));
    check_u32("16:10 w", rect.width, 1728);
    check_u32("16:10 h", rect.height, 1080);
    check_u32("16:10 x", rect.x, 96);

    check_true("21:9 2560x1080", sr_vk_present_rect_aspect(2560, 1080, SR_GRAPHICS_ASPECT_21_9, &rect));
    check_u32("21:9 uw w", rect.width, 2520);
    check_u32("21:9 uw h", rect.height, 1080);
    check_u32("21:9 uw x", rect.x, 20);

    check_true("21:9 1920x1080", sr_vk_present_rect_aspect(1920, 1080, SR_GRAPHICS_ASPECT_21_9, &rect));
    check_u32("21:9 lb w", rect.width, 1920);
    check_u32("21:9 lb h", rect.height, 822);
    check_u32("21:9 lb y", rect.y, 129);

    check_true("4:3 1920x1080", sr_vk_present_rect_aspect(1920, 1080, SR_GRAPHICS_ASPECT_4_3, &rect));
    check_u32("4:3 w", rect.width, 1440);
    check_u32("4:3 h", rect.height, 1080);
    check_u32("4:3 x", rect.x, 240);

    check_true("stretch 2560x1080", sr_vk_present_rect_aspect(2560, 1080, SR_GRAPHICS_ASPECT_STRETCH, &rect));
    check_u32("stretch x", rect.x, 0);
    check_u32("stretch y", rect.y, 0);
    check_u32("stretch w", rect.width, 2560);
    check_u32("stretch h", rect.height, 1080);

    check_true("16:9 1280x1024", sr_vk_present_rect_aspect(1280, 1024, SR_GRAPHICS_ASPECT_16_9, &rect));
    check_u32("16:9 lb w", rect.width, 1280);
    check_u32("16:9 lb h", rect.height, 720);
    check_u32("16:9 lb y", rect.y, 152);

    check_true("reject zero width", !sr_vk_present_rect_aspect(0, 1080, SR_GRAPHICS_ASPECT_16_9, &rect));
    check_true("reject invalid aspect", !sr_vk_present_rect_aspect(1920, 1080, 99, &rect));
}

int main(void) {
    test_visibility_and_blocking();
    test_post_pass_sync_and_rebuild();
    test_restart_detection_and_reset();
    test_present_rect_aspect();

    if (failures) {
        fprintf(stderr, "settings overlay tests: %d failure(s)\n", failures);
        return 1;
    }
    printf("settings overlay tests passed\n");
    return 0;
}
