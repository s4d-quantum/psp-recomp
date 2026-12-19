#include "graphics_config.h"
#include "widescreen.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static int failures;

static void check_true(const char *name, int cond) {
    if (!cond) {
        fprintf(stderr, "FAIL: %s\n", name);
        failures++;
    }
}

static void check_int(const char *name, int got, int expected) {
    if (got != expected) {
        fprintf(stderr, "FAIL: %s: got %d, expected %d\n", name, got, expected);
        failures++;
    }
}

static void check_u64(const char *name, uint64_t got, uint64_t expected) {
    if (got != expected) {
        fprintf(stderr, "FAIL: %s: got %llu, expected %llu\n",
                name, (unsigned long long)got, (unsigned long long)expected);
        failures++;
    }
}

static void check_near(const char *name, float got, float expected, float eps) {
    if (fabsf(got - expected) > eps) {
        fprintf(stderr, "FAIL: %s: got %.6f, expected %.6f (eps %.6f)\n",
                name, (double)got, (double)expected, (double)eps);
        failures++;
    }
}

static void check_str(const char *name, const char *got, const char *expected) {
    if (strcmp(got, expected) != 0) {
        fprintf(stderr, "FAIL: %s: got '%s', expected '%s'\n", name, got, expected);
        failures++;
    }
}

static void test_hor_plus_math(void) {
    float sx = 0.0f;
    float ar = 0.0f;
    float focal = 2.0f;
    float native_sy = 480.0f / 272.0f;
    int active;

    sr_widescreen_reset_for_test();

    active = sr_widescreen_compute_proj_sx(SR_GRAPHICS_ASPECT_NATIVE, "st00", &sx, &ar);
    check_int("native inactive", active, 0);
    check_near("native sx", sx, 1.0f, 1e-5f);
    check_near("native ar", ar, native_sy, 1e-5f);

    active = sr_widescreen_compute_proj_sx(SR_GRAPHICS_ASPECT_16_9, "st00", &sx, &ar);
    check_int("16:9 active", active, 1);
    check_near("16:9 sx", sx, 0.992647f, 1e-4f);
    check_near("16:9 proj ratio", (focal * native_sy) / (focal * sx), 16.0f / 9.0f, 1e-4f);

    active = sr_widescreen_compute_proj_sx(SR_GRAPHICS_ASPECT_16_10, "st00", &sx, &ar);
    check_int("16:10 active", active, 1);
    check_near("16:10 sx", sx, 1.102941f, 1e-4f);
    check_near("16:10 proj ratio", (focal * native_sy) / (focal * sx), 16.0f / 10.0f, 1e-4f);

    active = sr_widescreen_compute_proj_sx(SR_GRAPHICS_ASPECT_21_9, "st00", &sx, &ar);
    check_int("21:9 active", active, 1);
    check_near("21:9 sx", sx, 0.756303f, 1e-4f);
    check_near("21:9 proj ratio", (focal * native_sy) / (focal * sx), 21.0f / 9.0f, 1e-4f);

    active = sr_widescreen_compute_proj_sx(SR_GRAPHICS_ASPECT_4_3, "st00", &sx, &ar);
    check_int("4:3 active", active, 1);
    check_near("4:3 sx", sx, 1.323529f, 1e-4f);
    check_near("4:3 proj ratio", (focal * native_sy) / (focal * sx), 4.0f / 3.0f, 1e-4f);

    sr_widescreen_set_output_extent(3440u, 1440u);
    active = sr_widescreen_compute_proj_sx(SR_GRAPHICS_ASPECT_STRETCH, "st00", &sx, &ar);
    check_int("stretch active", active, 1);
    check_near("stretch ar", ar, 3440.0f / 1440.0f, 1e-4f);
    check_near("stretch proj ratio", (focal * native_sy) / (focal * sx), 3440.0f / 1440.0f, 1e-4f);
}

static void test_stage_name_extraction(void) {
    char out[64];
    sr_widescreen_extract_stage_name("disc0:/PSP_GAME/USRDIR/stage/st00/", out, sizeof(out));
    check_str("stage_dir trailing slash", out, "st00");
    sr_widescreen_extract_stage_name("disc0:/PSP_GAME/USRDIR/stage/title", out, sizeof(out));
    check_str("stage_dir no trailing slash", out, "title");
    sr_widescreen_extract_stage_name("st09f1_demo///", out, sizeof(out));
    check_str("stage_dir multi slash", out, "st09f1_demo");
    sr_widescreen_extract_stage_name("", out, sizeof(out));
    check_str("stage_dir empty", out, "");
    sr_widescreen_extract_stage_name(NULL, out, sizeof(out));
    check_str("stage_dir null", out, "");
}

static void test_config_and_gating(void) {
    char err[256];
    int eff = 0;
    float ar = 0.0f;
    float sx = 0.0f;

    sr_widescreen_reset_for_test();
    check_int("builtin st00 allow", sr_widescreen_stage_policy("st00"), SR_WS_STAGE_ALLOW);
    check_int("builtin title native", sr_widescreen_stage_policy("title"), SR_WS_STAGE_NATIVE);
    check_int("builtin unknown native", sr_widescreen_stage_policy("unknown_xyz"), SR_WS_STAGE_NATIVE);

    check_int(
        "title blocks 21:9",
        sr_widescreen_compute_proj_sx(SR_GRAPHICS_ASPECT_21_9, "title", &sx, &ar),
        0);
    check_near("title sx stays 1.0", sx, 1.0f, 1e-5f);

    static const char *k_toml =
        "# Test widescreen config\n"
        "[patch]\n"
        "projection_hook = 0x0888c3d0\n"
        "\n"
        "[policy]\n"
        "default_mode = \"native\"\n"
        "\n"
        "[stages]\n"
        "st00 = \"allow\"\n"
        "st01 = \"16:10\" # cap wide displays\n"
        "st02a = \"16:9\"\n"
        "title = \"native\"\n";
    check_true("parse valid toml", sr_widescreen_load_config_text(k_toml, err, sizeof(err)));
    check_int("toml st00", sr_widescreen_stage_policy("st00"), SR_WS_STAGE_ALLOW);
    check_int("toml st01", sr_widescreen_stage_policy("st01"), SR_WS_STAGE_CAP_16_10);
    check_int("toml st02a", sr_widescreen_stage_policy("st02a"), SR_WS_STAGE_CAP_16_9);
    check_int("toml title", sr_widescreen_stage_policy("title"), SR_WS_STAGE_NATIVE);

    /* Cap 21:9 on st01 -> 16:10 */
    check_int(
        "st01 cap active",
        sr_widescreen_resolve_stage_aspect(
            SR_GRAPHICS_ASPECT_21_9, "st01", 2560u, 1080u, &eff, &ar),
        1);
    check_int("st01 cap eff", eff, SR_GRAPHICS_ASPECT_16_10);
    check_near("st01 cap ar", ar, 1.6f, 1e-4f);

    /* Cap 21:9 on st02a -> 16:9 */
    check_int(
        "st02a cap active",
        sr_widescreen_resolve_stage_aspect(
            SR_GRAPHICS_ASPECT_21_9, "st02a", 2560u, 1080u, &eff, &ar),
        1);
    check_int("st02a cap eff", eff, SR_GRAPHICS_ASPECT_16_9);
    check_near("st02a cap ar", ar, 16.0f / 9.0f, 1e-4f);

    /* Reject bad policy value */
    check_true(
        "reject bad policy",
        !sr_widescreen_load_config_text("[stages]\nst00 = \"ultrawide\"\n", err, sizeof(err)));
    check_true("bad policy error nonempty", err[0] != '\0');
}

static void test_present_fallback_and_telemetry(void) {
    SrWidescreenStats st;
    sr_widescreen_reset_for_test();

    /* On disallowed stage, present falls back to native */
    sr_widescreen_note_proj(
        SR_GRAPHICS_ASPECT_21_9, "title", 0, 1.0f, SR_WS_NATIVE_ASPECT, 2.0f, 3.529412f);
    check_int(
        "present fallback on title",
        sr_widescreen_effective_present_aspect(SR_GRAPHICS_ASPECT_21_9, 2560u, 1080u),
        SR_GRAPHICS_ASPECT_NATIVE);

    /* On allowed stage, present uses 21:9 */
    float sx = SR_WS_NATIVE_ASPECT / (21.0f / 9.0f);
    sr_widescreen_note_proj(
        SR_GRAPHICS_ASPECT_21_9, "st00", 1, sx, 21.0f / 9.0f,
        2.0f * sx, 2.0f * SR_WS_NATIVE_ASPECT);
    sr_widescreen_note_cull(0);
    sr_widescreen_note_cull(1);

    check_int(
        "present active on st00",
        sr_widescreen_effective_present_aspect(SR_GRAPHICS_ASPECT_21_9, 2560u, 1080u),
        SR_GRAPHICS_ASPECT_21_9);

    sr_widescreen_get_stats(&st);
    check_str("stats stage", st.stage, "st00");
    check_int("stats active", st.hor_plus_active, 1);
    check_u64("stats proj_calls", st.proj_calls, 2u);
    check_u64("stats proj_patched", st.proj_patched_calls, 1u);
    check_near("stats ratio", st.last_aspect_ratio, 21.0f / 9.0f, 1e-4f);
    check_u64("stats cull_calls", st.cull_aabb_calls, 2u);
    check_u64("stats cull_mismatch", st.cull_mismatched_proj, 1u);

    sr_widescreen_reset_for_test();
    sr_widescreen_get_stats(&st);
    check_u64("reset proj_calls", st.proj_calls, 0u);
    check_u64("reset cull_calls", st.cull_aabb_calls, 0u);
}

int main(void) {
    test_hor_plus_math();
    test_stage_name_extraction();
    test_config_and_gating();
    test_present_fallback_and_telemetry();

    if (failures) {
        fprintf(stderr, "widescreen tests: %d failure(s)\n", failures);
        return 1;
    }
    printf("widescreen tests passed\n");
    return 0;
}
