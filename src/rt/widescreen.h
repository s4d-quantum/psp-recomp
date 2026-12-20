#ifndef PSP_RECOMP_WIDESCREEN_H
#define PSP_RECOMP_WIDESCREEN_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SR_WS_NATIVE_WIDTH 480.0f
#define SR_WS_NATIVE_HEIGHT 272.0f
#define SR_WS_NATIVE_ASPECT (SR_WS_NATIVE_WIDTH / SR_WS_NATIVE_HEIGHT)

enum SrWidescreenStagePolicy {
    SR_WS_STAGE_NATIVE = 0,
    SR_WS_STAGE_ALLOW = 1,
    SR_WS_STAGE_CAP_16_10 = 2,
    SR_WS_STAGE_CAP_16_9 = 3,
};

typedef struct SrWidescreenStats {
    int requested_aspect;
    int effective_aspect;
    int hor_plus_active;
    char stage[64];
    int stage_policy;
    float target_aspect;
    float hor_plus_sx;
    uint64_t proj_calls;
    uint64_t proj_patched_calls;
    float last_proj_m00;
    float last_proj_m11;
    float last_aspect_ratio;
    uint64_t cull_aabb_calls;
    uint64_t cull_mismatched_proj;
} SrWidescreenStats;

const char *sr_widescreen_aspect_name(int aspect_mode);
const char *sr_widescreen_policy_name(int policy);

void sr_widescreen_init(void);
void sr_widescreen_reset_for_test(void);

int sr_widescreen_load_config_text(
    const char *text, char *error, size_t error_size);
int sr_widescreen_load_config_file(
    const char *path, char *error, size_t error_size);

void sr_widescreen_extract_stage_name(
    const char *stage_dir, char *out, size_t out_size);

void sr_widescreen_set_stage(const char *stage);
const char *sr_widescreen_current_stage(void);

float sr_widescreen_aspect_value(
    int aspect_mode, uint32_t out_w, uint32_t out_h);

int sr_widescreen_stage_policy(const char *stage);

int sr_widescreen_resolve_stage_aspect(
    int requested_aspect, const char *stage,
    uint32_t out_w, uint32_t out_h,
    int *out_effective_mode, float *out_target_ar);

void sr_widescreen_set_output_extent(uint32_t w, uint32_t h);

int sr_widescreen_compute_proj_sx(
    int requested_aspect, const char *stage,
    float *out_sx, float *out_target_ar);

int sr_widescreen_effective_present_aspect(
    int requested_aspect, uint32_t out_w, uint32_t out_h);

void sr_widescreen_set_telemetry_active(int active);
int sr_widescreen_telemetry_active(void);

void sr_widescreen_note_proj(
    int requested_aspect, const char *stage,
    int hor_plus_active, float sx_scale, float target_ar,
    float m00, float m11);

void sr_widescreen_note_cull(int mismatched);

void sr_widescreen_get_stats(SrWidescreenStats *out);

#ifdef __cplusplus
}
#endif

#endif
