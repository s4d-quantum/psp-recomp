#include "graphics_config.h"
#include "test_platform.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

static void check_true(const char *name, int value) {
    if (!value) {
        fprintf(stderr, "FAIL: %s\n", name);
        failures++;
    }
}

static void check_u32(const char *name, uint32_t got, uint32_t expected) {
    if (got != expected) {
        fprintf(
            stderr, "FAIL: %s: got %u, expected %u\n",
            name, got, expected);
        failures++;
    }
}

static void check_auto(
    const char *name, const char *device_name,
    uint32_t width, uint32_t height, uint32_t max_image,
    int hardware, int smaa, uint32_t expected_scale,
    int expected_aa, int expected_profile) {
    SrGraphicsAutoCaps caps = {
        device_name, width, height, max_image, hardware, smaa
    };
    SrGraphicsAutoSelection selection;
    if (!sr_graphics_auto_select(&caps, &selection)) {
        check_true(name, 0);
        return;
    }
    char field[128];
    snprintf(field, sizeof(field), "%s scale", name);
    check_u32(field, selection.internal_resolution, expected_scale);
    snprintf(field, sizeof(field), "%s texture scale", name);
    check_u32(field, selection.texture_scale, 1);
    snprintf(field, sizeof(field), "%s anti-aliasing", name);
    check_u32(field, (uint32_t)selection.anti_aliasing, (uint32_t)expected_aa);
    snprintf(field, sizeof(field), "%s profile", name);
    check_u32(field, (uint32_t)selection.profile, (uint32_t)expected_profile);
}

static void test_auto_quality(void) {
    check_auto(
        "M1 safe", "Apple M1", 1920, 1088, 16384, 1, 1,
        2, SR_GRAPHICS_ANTI_ALIASING_OFF,
        SR_GRAPHICS_AUTO_PROFILE_SAFE);
    check_auto(
        "M1 Max balanced", "Apple M1 Max", 1920, 1088, 16384, 1, 1,
        3, SR_GRAPHICS_ANTI_ALIASING_OFF,
        SR_GRAPHICS_AUTO_PROFILE_BALANCED);
    check_auto(
        "M3 balanced", "Apple M3", 1920, 1088, 16384, 1, 1,
        3, SR_GRAPHICS_ANTI_ALIASING_OFF,
        SR_GRAPHICS_AUTO_PROFILE_BALANCED);
    check_auto(
        "M4 Max high", "Apple M4 Max", 1920, 1088, 16384, 1, 1,
        4, SR_GRAPHICS_ANTI_ALIASING_OFF,
        SR_GRAPHICS_AUTO_PROFILE_HIGH);
    check_auto(
        "M5 measured SMAA", "Apple M5", 1920, 1088, 16384, 1, 1,
        4, SR_GRAPHICS_ANTI_ALIASING_SMAA,
        SR_GRAPHICS_AUTO_PROFILE_HIGH);
    check_auto(
        "M5 no SMAA capability", "Apple M5", 1920, 1088, 16384, 1, 0,
        4, SR_GRAPHICS_ANTI_ALIASING_OFF,
        SR_GRAPHICS_AUTO_PROFILE_HIGH);
    check_auto(
        "unknown future safe", "Apple M6", 1920, 1088, 16384, 1, 1,
        2, SR_GRAPHICS_ANTI_ALIASING_OFF,
        SR_GRAPHICS_AUTO_PROFILE_SAFE);
    check_auto(
        "display limited", "Apple M5", 960, 544, 16384, 1, 1,
        2, SR_GRAPHICS_ANTI_ALIASING_SMAA,
        SR_GRAPHICS_AUTO_PROFILE_SAFE);
    check_auto(
        "image limited", "Apple M5", 1920, 1088, 1024, 1, 1,
        2, SR_GRAPHICS_ANTI_ALIASING_SMAA,
        SR_GRAPHICS_AUTO_PROFILE_SAFE);
    check_auto(
        "software reference", "Apple M5", 1920, 1088, 16384, 0, 1,
        1, SR_GRAPHICS_ANTI_ALIASING_OFF,
        SR_GRAPHICS_AUTO_PROFILE_REFERENCE);
}

/* What saving makes of a file that says `before`. */
static int saves_as(const char *path, const char *before, const char *after) {
    char text[4096], error[256];
    SrGraphicsConfig config;
    FILE *file = fopen(path, "wb");
    if (!file || fputs(before, file) < 0 || fclose(file) != 0) return 0;
    sr_graphics_config_defaults(&config);
    config.renderer = SR_GRAPHICS_RENDERER_VULKAN;
    config.turn_speed = 3;
    if (!sr_graphics_config_save(&config, error, sizeof(error))) return 0;
    file = fopen(path, "rb");
    if (!file) return 0;
    text[fread(text, 1, sizeof(text) - 1u, file)] = 0;
    fclose(file);
    if (!sr_graphics_config_parse(&config, text, error, sizeof(error)) ||
        config.renderer != SR_GRAPHICS_RENDERER_VULKAN || config.turn_speed != 3) {
        fprintf(stderr, "%s\n", error);
        return 0;
    }
    if (strncmp(text, after, strlen(after)) == 0) return 1;
    fprintf(stderr, "saved as:\n%s\n", text);
    return 0;
}

static void test_save_keeps_comments(const char *path) {
    check_true("comments and order stay", saves_as(
        path,
        "# PSP recomp graphics config v1\n\n# mine\nTurn_Speed=2\n\n  ; two\nrenderer = d3d12",
        "# PSP recomp graphics config v8\n\n# mine\nturn_speed = 3\n\n  ; two\nrenderer = vk\n"
        "quality = "));
    check_true("line ends and the byte order mark stay", saves_as(
        path, "\xef\xbb\xbf# mine\r\nturn_speed = 2\r\n",
        "\xef\xbb\xbf# mine\r\nturn_speed = 3\r\nrenderer = vk\r\nquality = "));
    check_true("a file that is not valid is replaced", saves_as(
        path, "# mine\nbroken\n", "# PSP recomp graphics config v8\nrenderer = vk\nquality = "));
    check_true("an empty file", saves_as(path, "", "renderer = vk\nquality = "));
}

static void test_features(void) {
    SrGraphicsConfig config;
    char error[256];
    sr_graphics_config_defaults(&config);
    config.aspect_mode = SR_GRAPHICS_ASPECT_16_9;
    config.ui_scale = 1.5f;
    config.ui_scale_mode = SR_GRAPHICS_UI_SCALE_INTEGER;
    config.turn_speed = 4;
    check_true("set_live", sr_graphics_config_set_live(&config, error, sizeof(error)));
    check_u32("all by default", sr_graphics_features(), SR_GRAPHICS_FEATURE_ALL);
    sr_graphics_set_features("test", 0u);
    check_u32("no wide picture", (uint32_t)sr_graphics_effective_aspect(),
              SR_GRAPHICS_ASPECT_NATIVE);
    check_true("no UI scale", sr_graphics_effective_ui_scale() == 1.0f &&
               sr_graphics_effective_ui_scale_mode() == SR_GRAPHICS_UI_SCALE_AUTO);
    check_u32("speed is not the renderer's", sr_graphics_effective_turn_speed(), 4);
    check_u32("the setting itself stays", (uint32_t)sr_graphics_config_get()->aspect_mode,
              SR_GRAPHICS_ASPECT_16_9);
    sr_graphics_set_features("test", SR_GRAPHICS_FEATURE_ASPECT);
    check_u32("wide picture", (uint32_t)sr_graphics_effective_aspect(), SR_GRAPHICS_ASPECT_16_9);
    sr_graphics_set_features("test", SR_GRAPHICS_FEATURE_ALL);
}

int main(void) {
    SrGraphicsConfig config;
    char error[256];
    char config_path[SR_TEST_PATH_MAX];

    sr_graphics_config_defaults(&config);
    check_u32(
        "default renderer", (uint32_t)config.renderer,
#ifdef _WIN32
        SR_GRAPHICS_RENDERER_D3D12);
#else
        SR_GRAPHICS_RENDERER_VULKAN);
#endif
    check_u32(
        "default quality", (uint32_t)config.quality_mode,
#ifdef __APPLE__
        SR_GRAPHICS_QUALITY_AUTO);
#else
        SR_GRAPHICS_QUALITY_MANUAL);
#endif
#ifdef __APPLE__
    check_u32("default internal resolution", config.internal_resolution, 1);
#else
    check_u32("default internal resolution", config.internal_resolution, 2);
#endif
    check_u32("default texture scale", config.texture_scale, 1);
    check_u32("default D3D12 full-rate", config.d3d12_full_rate, 0);
    check_u32(
        "default anti-aliasing", (uint32_t)config.anti_aliasing,
        SR_GRAPHICS_ANTI_ALIASING_OFF);
    check_u32("default startup skip", config.skip_startup, 0);
    check_true("default post_chain empty", config.post_chain[0] == '\0');
    check_true("default post_cas_sharpness", config.post_cas_sharpness == 0.50f);
    check_true("default post_bloom_threshold", config.post_bloom_threshold == 0.75f);
    check_true("default post_bloom_strength", config.post_bloom_strength == 0.35f);
    check_true("default post_crt_strength", config.post_crt_strength == 0.50f);
    check_true("default post_lcd_strength", config.post_lcd_strength == 0.50f);

    check_true(
        "parse graphics config",
        sr_graphics_config_parse(
            &config,
            "quality = auto\n"
            "renderer = software\n"
            "internal_resolution = 8\n"
            "texture_scale = 4\n"
            "d3d12_full_rate = 1\n"
            "anti_aliasing = smaa\n"
            "skip_startup = on\n"
            "post_chain = bloom,cas,my_shader\n"
            "post_cas_sharpness = 0.80\n"
            "post_bloom_threshold = 0.60\n"
            "post_bloom_strength = 0.45\n"
            "post_crt_strength = 0.30\n"
            "post_lcd_strength = 0.20\n",
            error, sizeof(error)));
    check_u32(
        "parsed quality", (uint32_t)config.quality_mode,
        SR_GRAPHICS_QUALITY_AUTO);
    check_u32(
        "parsed renderer", (uint32_t)config.renderer,
        SR_GRAPHICS_RENDERER_SOFTWARE);
    check_u32("parsed internal resolution", config.internal_resolution, 8);
    check_u32("parsed texture scale", config.texture_scale, 4);
    check_u32("parsed D3D12 full-rate", config.d3d12_full_rate, 1);
    check_u32(
        "parsed anti-aliasing", (uint32_t)config.anti_aliasing,
        SR_GRAPHICS_ANTI_ALIASING_SMAA);
    check_u32("parsed startup skip", config.skip_startup, 1);
    check_true(
        "parsed post_chain",
        strcmp(config.post_chain, "bloom,cas,my_shader") == 0);
    check_true("parsed post_cas_sharpness", config.post_cas_sharpness > 0.79f && config.post_cas_sharpness < 0.81f);
    check_true("parsed post_bloom_threshold", config.post_bloom_threshold > 0.59f && config.post_bloom_threshold < 0.61f);
    check_true("parsed post_bloom_strength", config.post_bloom_strength > 0.44f && config.post_bloom_strength < 0.46f);
    check_true("parsed post_crt_strength", config.post_crt_strength > 0.29f && config.post_crt_strength < 0.31f);
    check_true("parsed post_lcd_strength", config.post_lcd_strength > 0.19f && config.post_lcd_strength < 0.21f);

    sr_graphics_config_defaults(&config);
    check_true(
        "parse v1 graphics config",
        sr_graphics_config_parse(
            &config,
            "renderer = vk\n"
            "internal_resolution = 3\n",
            error, sizeof(error)));
    check_u32("v1 texture scale default", config.texture_scale, 1);
    check_u32(
        "v1 quality migrates to manual",
        (uint32_t)config.quality_mode,
        SR_GRAPHICS_QUALITY_MANUAL);
    check_u32("v1 D3D12 full-rate default", config.d3d12_full_rate, 0);
    check_u32(
        "v1 anti-aliasing default", (uint32_t)config.anti_aliasing,
        SR_GRAPHICS_ANTI_ALIASING_OFF);
    check_u32("v1 startup skip default", config.skip_startup, 0);

    sr_graphics_config_defaults(&config);
    check_true(
        "reject invalid quality",
        !sr_graphics_config_parse(
            &config, "quality=adaptive\n",
            error, sizeof(error)));
    sr_graphics_config_defaults(&config);
    check_true(
        "reject duplicate renderer",
        !sr_graphics_config_parse(
            &config,
            "renderer=d3d12\nrenderer=sw\n",
            error, sizeof(error)));
    check_true(
        "duplicate diagnostic",
        strstr(error, "duplicate setting") != NULL);
    sr_graphics_config_defaults(&config);
    check_true(
        "reject invalid scale",
        !sr_graphics_config_parse(
            &config, "internal_resolution=9\n",
            error, sizeof(error)));
    sr_graphics_config_defaults(&config);
    check_true(
        "reject invalid texture scale",
        !sr_graphics_config_parse(
            &config, "texture_scale=6\n",
            error, sizeof(error)));
    sr_graphics_config_defaults(&config);
    check_true(
        "reject invalid D3D12 full-rate",
        !sr_graphics_config_parse(
            &config, "d3d12_full_rate=2\n",
            error, sizeof(error)));
    sr_graphics_config_defaults(&config);
    check_true(
        "reject invalid anti-aliasing",
        !sr_graphics_config_parse(
            &config, "anti_aliasing=msaa\n",
            error, sizeof(error)));
    sr_graphics_config_defaults(&config);
    check_true(
        "reject invalid startup skip",
        !sr_graphics_config_parse(
            &config, "skip_startup=sometimes\n",
            error, sizeof(error)));
    sr_graphics_config_defaults(&config);
    check_true(
        "reject unknown setting",
        !sr_graphics_config_parse(
            &config, "anisotropic_filtering=16\n",
            error, sizeof(error)));
    sr_graphics_config_defaults(&config);
    check_true(
        "reject invalid post_chain",
        !sr_graphics_config_parse(
            &config, "post_chain=../evil\n",
            error, sizeof(error)));
    sr_graphics_config_defaults(&config);
    check_true(
        "reject invalid post_cas_sharpness",
        !sr_graphics_config_parse(
            &config, "post_cas_sharpness=1.5\n",
            error, sizeof(error)));
    sr_graphics_config_defaults(&config);
    check_true(
        "reject invalid post_bloom_threshold",
        !sr_graphics_config_parse(
            &config, "post_bloom_threshold=2.5\n",
            error, sizeof(error)));
    sr_graphics_config_defaults(&config);
    check_true(
        "reject invalid post_bloom_strength",
        !sr_graphics_config_parse(
            &config, "post_bloom_strength=-0.1\n",
            error, sizeof(error)));
    sr_graphics_config_defaults(&config);
    check_true(
        "reject invalid post_crt_strength",
        !sr_graphics_config_parse(
            &config, "post_crt_strength=nan\n",
            error, sizeof(error)));
    sr_graphics_config_defaults(&config);
    check_true(
        "reject invalid post_lcd_strength",
        !sr_graphics_config_parse(
            &config, "post_lcd_strength=1.1\n",
            error, sizeof(error)));

    check_true(
        "temporary config path",
        sr_test_temp_path(
            config_path, sizeof(config_path), "kzl-graphics", ".ini"));
    remove(config_path);
    check_true(
        "set graphics config path",
        sr_test_set_env("SR_GRAPHICS_CONFIG", config_path));
    check_true("initialize missing graphics config", sr_graphics_config_init());
    check_true("first run detected", sr_graphics_config_first_run());
    check_true(
        "graphics config path",
        strcmp(sr_graphics_config_path(), config_path) == 0);

    config = *sr_graphics_config_get();
    config.renderer = SR_GRAPHICS_RENDERER_SOFTWARE;
    config.quality_mode = SR_GRAPHICS_QUALITY_MANUAL;
    config.internal_resolution = 6;
    config.texture_scale = 3;
    config.d3d12_full_rate = 1;
    config.anti_aliasing = SR_GRAPHICS_ANTI_ALIASING_SMAA;
    config.skip_startup = 1;
    strcpy(config.post_chain, "bloom,crt");
    config.post_cas_sharpness = 0.65f;
    config.post_bloom_threshold = 0.80f;
    config.post_bloom_strength = 0.40f;
    config.post_crt_strength = 0.55f;
    config.post_lcd_strength = 0.25f;
    config.aspect_mode = SR_GRAPHICS_ASPECT_16_9;
    config.ui_scale = 1.75f;
    config.ui_scale_mode = SR_GRAPHICS_UI_SCALE_SHARP_BILINEAR;
    config.input_mode = SR_GRAPHICS_INPUT_MOUSE_KEYBOARD;
    config.turn_speed = 4;
    config.pace[SR_PACE_CUTIN] = 3;
    config.pace[SR_PACE_WAIT] = 2;
    check_true(
        "save graphics config",
        sr_graphics_config_save(&config, error, sizeof(error)));
    check_true("first run cleared", !sr_graphics_config_first_run());
    check_u32(
        "saved quality",
        (uint32_t)sr_graphics_config_get()->quality_mode,
        SR_GRAPHICS_QUALITY_MANUAL);
    check_u32(
        "saved renderer",
        (uint32_t)sr_graphics_config_get()->renderer,
        SR_GRAPHICS_RENDERER_SOFTWARE);
    check_u32(
        "saved internal resolution",
        sr_graphics_config_get()->internal_resolution, 6);
    check_u32(
        "saved texture scale",
        sr_graphics_config_get()->texture_scale, 3);
    check_u32(
        "saved D3D12 full-rate",
        sr_graphics_config_get()->d3d12_full_rate, 1);
    check_u32(
        "saved anti-aliasing",
        (uint32_t)sr_graphics_config_get()->anti_aliasing,
        SR_GRAPHICS_ANTI_ALIASING_SMAA);
    check_u32(
        "saved startup skip",
        sr_graphics_config_get()->skip_startup, 1);
    {
        FILE *file = fopen(config_path, "rb");
        char text[1024] = {0};
        check_true("open saved graphics config", file != NULL);
        if (file) {
            size_t length = fread(text, 1, sizeof(text) - 1u, file);
            text[length] = 0;
            check_true("close graphics config", fclose(file) == 0);
            check_true(
                "saved quality text",
                strstr(text, "quality = manual") != NULL);
            check_true(
                "saved renderer text",
                strstr(text, "renderer = sw") != NULL);
            check_true(
                "saved scale text",
                strstr(text, "internal_resolution = 6") != NULL);
            check_true(
                "saved texture scale text",
                strstr(text, "texture_scale = 3") != NULL);
            check_true(
                "saved D3D12 full-rate text",
                strstr(text, "d3d12_full_rate = 1") != NULL);
            check_true(
                "saved anti-aliasing text",
                strstr(text, "anti_aliasing = smaa") != NULL);
            check_true(
                "saved startup skip text",
                strstr(text, "skip_startup = on") != NULL);
            check_true(
                "saved post_chain text",
                strstr(text, "post_chain = bloom,crt") != NULL);
            check_true(
                "saved post_cas_sharpness text",
                strstr(text, "post_cas_sharpness = 0.65") != NULL);
            check_true(
                "saved post_bloom_threshold text",
                strstr(text, "post_bloom_threshold = 0.80") != NULL);
            check_true(
                "saved post_bloom_strength text",
                strstr(text, "post_bloom_strength = 0.40") != NULL);
            check_true(
                "saved post_crt_strength text",
                strstr(text, "post_crt_strength = 0.55") != NULL);
            check_true(
                "saved post_lcd_strength text",
                strstr(text, "post_lcd_strength = 0.25") != NULL);
            check_true(
                "saved v7 header text",
                strstr(text, "# PSP recomp graphics config v8") != NULL);
            check_true(
                "saved aspect_mode text",
                strstr(text, "aspect_mode = 16:9") != NULL);
            check_true(
                "saved ui_scale text",
                strstr(text, "ui_scale = 1.75") != NULL);
            check_true(
                "saved ui_scale_mode text",
                strstr(text, "ui_scale_mode = sharp_bilinear") != NULL);
            check_true(
                "saved input_mode text",
                strstr(text, "input_mode = mouse_keyboard") != NULL);
            {
                SrGraphicsConfig roundtrip;
                sr_graphics_config_defaults(&roundtrip);
                check_true(
                    "roundtrip parse saved config",
                    sr_graphics_config_parse(
                        &roundtrip, text, error, sizeof(error)));
                check_true(
                    "roundtrip post_chain",
                    strcmp(roundtrip.post_chain, "bloom,crt") == 0);
                check_u32(
                    "roundtrip aspect_mode",
                    (uint32_t)roundtrip.aspect_mode,
                    SR_GRAPHICS_ASPECT_16_9);
                check_true(
                    "roundtrip ui_scale",
                    roundtrip.ui_scale > 1.74f && roundtrip.ui_scale < 1.76f);
                check_u32(
                    "roundtrip ui_scale_mode",
                    (uint32_t)roundtrip.ui_scale_mode,
                    SR_GRAPHICS_UI_SCALE_SHARP_BILINEAR);
                check_u32("roundtrip turn_speed", roundtrip.turn_speed, 4);
                check_u32("roundtrip pace_move", roundtrip.pace[SR_PACE_MOVE], 1);
                check_u32("roundtrip pace_cutin", roundtrip.pace[SR_PACE_CUTIN], 3);
                check_u32("roundtrip pace_camera", roundtrip.pace[SR_PACE_CAMERA], 1);
                check_u32("roundtrip pace_wait", roundtrip.pace[SR_PACE_WAIT], 2);
                check_u32(
                    "roundtrip input_mode",
                    (uint32_t)roundtrip.input_mode,
                    SR_GRAPHICS_INPUT_MOUSE_KEYBOARD);
            }
        }
    }
    {
        SrPostChainPlan plan;
        check_true(
            "post plan from config",
            sr_graphics_post_plan(&config, &plan, error, sizeof(error)));
        check_u32("post plan count with auto smaa", (uint32_t)plan.count, 3);
        check_u32("post plan prepends smaa", (uint32_t)plan.passes[0].kind, SR_POST_PASS_SMAA);
        check_true("post plan env override", sr_test_set_env("SR_POST_CHAIN", "lcd"));
        check_true(
            "post plan with env override",
            sr_graphics_post_plan(&config, &plan, error, sizeof(error)));
        check_u32("post plan override count", (uint32_t)plan.count, 2);
        check_u32("post plan override pass 1", (uint32_t)plan.passes[1].kind, SR_POST_PASS_LCD);
        check_true(
            "post plan config ignores env override",
            sr_graphics_post_plan_config(&config, &plan, error, sizeof(error)));
        check_u32("post plan config count", (uint32_t)plan.count, 3);
        check_u32("post plan config pass 1", (uint32_t)plan.passes[1].kind, SR_POST_PASS_BLOOM);
        check_true("clear post chain override", sr_test_set_env("SR_POST_CHAIN", NULL));
    }
    {
        SrGraphicsConfig v5;
        sr_graphics_config_defaults(&v5);
        check_true(
            "v5 config backwards compat",
            sr_graphics_config_parse(
                &v5,
                "# PSP recomp graphics config v5\n"
                "renderer = vk\n"
                "post_chain = cas\n",
                error, sizeof(error)));
        check_u32("v5 default aspect_mode", (uint32_t)v5.aspect_mode, SR_GRAPHICS_ASPECT_NATIVE);
        check_true("v5 default ui_scale", v5.ui_scale > 0.99f && v5.ui_scale < 1.01f);
        check_u32("v5 default ui_scale_mode", (uint32_t)v5.ui_scale_mode, SR_GRAPHICS_UI_SCALE_AUTO);
        check_u32("v5 default input_mode", (uint32_t)v5.input_mode, SR_GRAPHICS_INPUT_AUTO);
        check_u32("v5 default turn_speed", v5.turn_speed, 1);
        for (int i = 0; i < SR_PACE_COUNT; i++)
            check_u32("v5 default pace", v5.pace[i], 1);

        SrGraphicsConfig parsed;
        sr_graphics_config_defaults(&parsed);
        check_true(
            "parse valid new overlay fields",
            sr_graphics_config_parse(
                &parsed,
                "aspect_mode = 16:10\n"
                "ui_scale = 2.0\n"
                "ui_scale_mode = integer\n"
                "input_mode = gamepad\n",
                error, sizeof(error)));
        check_u32("parsed aspect 16:10", (uint32_t)parsed.aspect_mode, SR_GRAPHICS_ASPECT_16_10);
        check_true("parsed ui_scale 2.0", parsed.ui_scale > 1.99f && parsed.ui_scale < 2.01f);
        check_u32("parsed ui_scale_mode integer", (uint32_t)parsed.ui_scale_mode, SR_GRAPHICS_UI_SCALE_INTEGER);
        check_u32("parsed input_mode gamepad", (uint32_t)parsed.input_mode, SR_GRAPHICS_INPUT_GAMEPAD);

        sr_graphics_config_defaults(&parsed);
        check_true(
            "parse valid 21:9 aspect_mode",
            sr_graphics_config_parse(&parsed, "aspect_mode = 21:9\n", error, sizeof(error)));
        check_u32("parsed aspect 21:9", (uint32_t)parsed.aspect_mode, SR_GRAPHICS_ASPECT_21_9);
        check_u32(
            "aspect_from_name 21:9",
            (uint32_t)sr_graphics_aspect_from_name("21:9"),
            SR_GRAPHICS_ASPECT_21_9);
        check_true(
            "reject invalid aspect_mode",
            !sr_graphics_config_parse(&parsed, "aspect_mode = 32:9\n", error, sizeof(error)));
        check_true(
            "reject low ui_scale",
            !sr_graphics_config_parse(&parsed, "ui_scale = 0.25\n", error, sizeof(error)));
        check_true(
            "reject high ui_scale",
            !sr_graphics_config_parse(&parsed, "ui_scale = 5.0\n", error, sizeof(error)));
        check_true(
            "reject invalid input_mode",
            !sr_graphics_config_parse(&parsed, "input_mode = touch\n", error, sizeof(error)));
        static const char *const bad_speed[] = {
            "turn_speed = 0\n", "turn_speed = 9\n", "turn_speed = 2.5\n", "turn_speed = 16\n",
            "turn_speed = fast\n", "turn_speed = 2\nturn_speed = 3\n",
            "pace_move = 0\n", "pace_move = 5\n", "pace_wait = 2x\n", "pace_wait = move=2\n",
            "pace_other = 2\n", "pace_cutin = 2\npace_cutin = 3\n"};
        for (size_t i = 0; i < sizeof(bad_speed) / sizeof(bad_speed[0]); i++)
            check_true(
                bad_speed[i],
                !sr_graphics_config_parse(&parsed, bad_speed[i], error, sizeof(error)));
        {
            uint32_t pace[SR_PACE_COUNT] = {1, 1, 1, 1};
            static const char *const bad_pace[] = {
                "", "0", "5", "22", "move", "move=", "move=5", "move=2,", "speed=2", "move=2;wait=2"};
            for (size_t i = 0; i < sizeof(bad_pace) / sizeof(bad_pace[0]); i++)
                check_true(bad_pace[i], !sr_graphics_pace_from_text(bad_pace[i], pace));
            check_true("bad text changes nothing", pace[0] == 1 && pace[3] == 1);
            check_true("some groups", sr_graphics_pace_from_text("wait=4,move=2", pace) &&
                       pace[SR_PACE_MOVE] == 2 && pace[SR_PACE_CUTIN] == 1 &&
                       pace[SR_PACE_CAMERA] == 1 && pace[SR_PACE_WAIT] == 4);
            check_true("all groups", sr_graphics_pace_from_text("3", pace) &&
                       pace[SR_PACE_MOVE] == 3 && pace[SR_PACE_WAIT] == 3);
        }
        check_true(
            "reject duplicate aspect_mode",
            !sr_graphics_config_parse(
                &parsed, "aspect_mode = 4:3\naspect_mode = stretch\n", error, sizeof(error)));

        sr_graphics_config_defaults(&parsed);
        parsed.aspect_mode = SR_GRAPHICS_ASPECT_4_3;
        parsed.ui_scale = 1.75f;
        parsed.ui_scale_mode = SR_GRAPHICS_UI_SCALE_SHARP_BILINEAR;
        check_true(
            "set_live valid config",
            sr_graphics_config_set_live(&parsed, error, sizeof(error)));
        check_u32(
            "set_live reflected",
            (uint32_t)sr_graphics_config_get()->aspect_mode,
            SR_GRAPHICS_ASPECT_4_3);
        parsed.aspect_mode = 999;
        check_true(
            "set_live rejects invalid config",
            !sr_graphics_config_set_live(&parsed, error, sizeof(error)));
        check_true(
            "set SR_ASPECT_MODE env",
            sr_test_set_env("SR_ASPECT_MODE", "21:9"));
        check_u32(
            "live override beats SR_ASPECT_MODE",
            (uint32_t)sr_graphics_effective_aspect(),
            SR_GRAPHICS_ASPECT_4_3);
        check_true(
            "clear SR_ASPECT_MODE env",
            sr_test_set_env("SR_ASPECT_MODE", NULL));
        check_u32(
            "ui_scale_mode_from_name auto",
            (uint32_t)sr_graphics_ui_scale_mode_from_name("auto"),
            SR_GRAPHICS_UI_SCALE_AUTO);
        check_u32(
            "ui_scale_mode_from_name integer",
            (uint32_t)sr_graphics_ui_scale_mode_from_name("integer"),
            SR_GRAPHICS_UI_SCALE_INTEGER);
        check_u32(
            "ui_scale_mode_from_name sharp_bilinear",
            (uint32_t)sr_graphics_ui_scale_mode_from_name("sharp_bilinear"),
            SR_GRAPHICS_UI_SCALE_SHARP_BILINEAR);
        check_true(
            "ui_scale_mode_from_name invalid",
            sr_graphics_ui_scale_mode_from_name("bogus") < 0);
        check_true(
            "effective_ui_scale live override",
            sr_graphics_effective_ui_scale() > 1.74f &&
            sr_graphics_effective_ui_scale() < 1.76f);
        check_u32(
            "effective_ui_scale_mode live override",
            (uint32_t)sr_graphics_effective_ui_scale_mode(),
            SR_GRAPHICS_UI_SCALE_SHARP_BILINEAR);
    }
    check_true(
        "set scale override",
        sr_test_set_env("SR_D3D12_SCALE", "7"));
    {
        uint32_t scale = 0;
        check_true(
            "effective scale override",
            sr_graphics_effective_scale(&scale, error, sizeof(error)));
        check_u32("overridden scale", scale, 7);
    }
    check_true(
        "set invalid scale override",
        sr_test_set_env("SR_D3D12_SCALE", "0"));
    {
        uint32_t scale = 0;
        check_true(
            "reject scale override",
            !sr_graphics_effective_scale(&scale, error, sizeof(error)));
    }
    check_true(
        "clear scale override",
        sr_test_set_env("SR_D3D12_SCALE", NULL));
    test_save_keeps_comments(config_path);
    test_features();
    remove(config_path);
    test_auto_quality();

    if (failures) {
        fprintf(stderr, "graphics config tests: %d failure(s)\n", failures);
        return 1;
    }
    printf("graphics config tests passed\n");
    return 0;
}
