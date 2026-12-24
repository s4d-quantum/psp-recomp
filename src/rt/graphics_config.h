#ifndef PSP_RECOMP_GRAPHICS_CONFIG_H
#define PSP_RECOMP_GRAPHICS_CONFIG_H

#include <stddef.h>
#include <stdint.h>

#include "post_chain.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SR_GRAPHICS_SCALE_MIN 1u
#define SR_GRAPHICS_SCALE_MAX 8u
#define SR_TEXTURE_SCALE_MIN 1u
#define SR_TEXTURE_SCALE_MAX 5u
#define SR_GRAPHICS_UI_SCALE_MIN 0.50f
#define SR_GRAPHICS_UI_SCALE_MAX 4.00f
#define SR_GRAPHICS_TURN_SPEED_MAX 8u
#define SR_GRAPHICS_PACE_MAX 4u

/* Parts of an action that can be made shorter, each by its own factor (pace_* settings). */
enum SrPaceGroup {
    SR_PACE_MOVE,
    SR_PACE_CUTIN,
    SR_PACE_CAMERA,
    SR_PACE_WAIT,
    SR_PACE_COUNT,
};

enum SrGraphicsRenderer {
    SR_GRAPHICS_RENDERER_AUTO,
    SR_GRAPHICS_RENDERER_D3D12,
    SR_GRAPHICS_RENDERER_SOFTWARE,
    SR_GRAPHICS_RENDERER_VULKAN,
};

enum SrGraphicsAntiAliasing {
    SR_GRAPHICS_ANTI_ALIASING_OFF,
    SR_GRAPHICS_ANTI_ALIASING_SMAA,
};

enum SrGraphicsQualityMode {
    SR_GRAPHICS_QUALITY_AUTO,
    SR_GRAPHICS_QUALITY_MANUAL,
};

enum SrGraphicsAutoProfile {
    SR_GRAPHICS_AUTO_PROFILE_MANUAL,
    SR_GRAPHICS_AUTO_PROFILE_REFERENCE,
    SR_GRAPHICS_AUTO_PROFILE_SAFE,
    SR_GRAPHICS_AUTO_PROFILE_BALANCED,
    SR_GRAPHICS_AUTO_PROFILE_HIGH,
};

enum SrGraphicsAspectMode {
    SR_GRAPHICS_ASPECT_NATIVE,
    SR_GRAPHICS_ASPECT_16_9,
    SR_GRAPHICS_ASPECT_16_10,
    SR_GRAPHICS_ASPECT_21_9,
    SR_GRAPHICS_ASPECT_4_3,
    SR_GRAPHICS_ASPECT_STRETCH,
};

enum SrGraphicsUiScaleMode {
    SR_GRAPHICS_UI_SCALE_AUTO,
    SR_GRAPHICS_UI_SCALE_INTEGER,
    SR_GRAPHICS_UI_SCALE_SHARP_BILINEAR,
};

enum SrGraphicsInputMode {
    SR_GRAPHICS_INPUT_AUTO,
    SR_GRAPHICS_INPUT_GAMEPAD,
    SR_GRAPHICS_INPUT_KEYBOARD,
    SR_GRAPHICS_INPUT_MOUSE_KEYBOARD,
};

/* What the renderer and its window in use can do beyond the plain picture. */
enum SrGraphicsFeature {
    SR_GRAPHICS_FEATURE_ASPECT = 1u,
    SR_GRAPHICS_FEATURE_UI_SCALE = 2u,
    SR_GRAPHICS_FEATURE_UI_LAYER = 4u,
    SR_GRAPHICS_FEATURE_POST_CHAIN = 8u,
    SR_GRAPHICS_FEATURE_OVERLAY = 16u,
    SR_GRAPHICS_FEATURE_ALL = 31u,
};

typedef struct SrGraphicsConfig {
    int renderer;
    int quality_mode;
    uint32_t internal_resolution;
    uint32_t texture_scale;
    uint32_t d3d12_full_rate;
    int anti_aliasing;
    uint32_t skip_startup;
    char post_chain[SR_POST_CHAIN_MAX];
    float post_cas_sharpness;
    float post_bloom_threshold;
    float post_bloom_strength;
    float post_crt_strength;
    float post_lcd_strength;
    int aspect_mode;
    float ui_scale;
    int ui_scale_mode;
    int input_mode;
    uint32_t turn_speed;
    uint32_t pace[SR_PACE_COUNT]; /* 1 = as the game has it */
} SrGraphicsConfig;

typedef struct SrGraphicsAutoCaps {
    const char *device_name;
    uint32_t drawable_width;
    uint32_t drawable_height;
    uint32_t max_image_dimension_2d;
    int hardware_renderer;
    int smaa_supported;
} SrGraphicsAutoCaps;

typedef struct SrGraphicsAutoSelection {
    int profile;
    uint32_t internal_resolution;
    uint32_t texture_scale;
    int anti_aliasing;
    char reason[192];
} SrGraphicsAutoSelection;

void sr_graphics_config_defaults(SrGraphicsConfig *config);
int sr_graphics_auto_select(
    const SrGraphicsAutoCaps *caps,
    SrGraphicsAutoSelection *selection);
int sr_graphics_config_resolve_auto(
    const SrGraphicsAutoCaps *caps,
    SrGraphicsAutoSelection *selection,
    char *error, size_t error_size);
int sr_graphics_config_parse(
    SrGraphicsConfig *config, const char *text,
    char *error, size_t error_size);
int sr_graphics_config_init(void);
int sr_graphics_config_first_run(void);
const SrGraphicsConfig *sr_graphics_config_get(void);
const char *sr_graphics_config_path(void);
/* Call once the renderer is known. A setting it has no support for then has its neutral
 * effective value, and the log says so. Until then everything counts as supported. */
void sr_graphics_set_features(const char *renderer, unsigned features);
unsigned sr_graphics_features(void);
/* For a window without the F1 settings: says so in the log, the first time F1 is pressed. */
void sr_graphics_note_no_overlay(void);
const char *sr_graphics_renderer_name(int renderer);
const char *sr_graphics_quality_name(int quality_mode);
const char *sr_graphics_auto_profile_name(int profile);
const char *sr_graphics_anti_aliasing_name(int anti_aliasing);
const char *sr_graphics_aspect_name(int aspect_mode);
int sr_graphics_aspect_from_name(const char *name);
int sr_graphics_effective_aspect(void);
const char *sr_graphics_ui_scale_mode_name(int ui_scale_mode);
int sr_graphics_ui_scale_mode_from_name(const char *name);
float sr_graphics_effective_ui_scale(void);
int sr_graphics_effective_ui_scale_mode(void);
/* 1 to 8, or 0 when text is not one of them. */
unsigned sr_graphics_turn_speed_from_text(const char *text);
unsigned sr_graphics_effective_turn_speed(void);
/* "move", "cutin", "camera" or "wait". */
const char *sr_graphics_pace_name(int group);
/* Reads "3" (all groups) or "move=2,cutin=4" into pace; groups not named keep their value.
 * Returns 0 and changes nothing when text is not valid. */
int sr_graphics_pace_from_text(const char *text, uint32_t pace[SR_PACE_COUNT]);
unsigned sr_graphics_effective_pace(int group);
const char *sr_graphics_input_mode_name(int input_mode);
int sr_graphics_config_set_live(
    const SrGraphicsConfig *config, char *error, size_t error_size);
int sr_graphics_config_save(
    const SrGraphicsConfig *config, char *error, size_t error_size);
int sr_graphics_effective_scale(
    uint32_t *scale, char *error, size_t error_size);
int sr_graphics_post_plan_config(
    const SrGraphicsConfig *config, SrPostChainPlan *plan,
    char *error, size_t error_size);
int sr_graphics_post_plan(
    const SrGraphicsConfig *config, SrPostChainPlan *plan,
    char *error, size_t error_size);

#ifdef __cplusplus
}
#endif

#endif
