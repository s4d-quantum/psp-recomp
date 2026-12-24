#ifndef PSP_RECOMP_UI_LAYOUT_H
#define PSP_RECOMP_UI_LAYOUT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SR_UI_NATIVE_WIDTH 480.0f
#define SR_UI_NATIVE_HEIGHT 272.0f
#define SR_UI_MAX_RULES 128
#define SR_UI_MAX_SAMPLES 256
#define SR_UI_MAX_REGION_HITS 128
#define SR_UI_MAX_WIDGET_SPANS 512
#define SR_UI_MAX_WIDGET_PARTS 128
#define SR_UI_WIDGET_NAME_SIZE 24

enum SrUiAnchor {
    SR_UI_ANCHOR_LT = 0,
    SR_UI_ANCHOR_CT,
    SR_UI_ANCHOR_RT,
    SR_UI_ANCHOR_LM,
    SR_UI_ANCHOR_CM,
    SR_UI_ANCHOR_RM,
    SR_UI_ANCHOR_LB,
    SR_UI_ANCHOR_CB,
    SR_UI_ANCHOR_RB,
};

enum SrUiLayerClass {
    SR_UI_LAYER_UI = 0,
    SR_UI_LAYER_WORLD_OVERLAY,
    SR_UI_LAYER_FULLSCREEN_FX,
    SR_UI_LAYER_UNCLASSIFIED,
};

enum SrUiScaleMode {
    SR_UI_SCALE_AUTO = 0,
    SR_UI_SCALE_INTEGER,
    SR_UI_SCALE_SHARP_BILINEAR,
    SR_UI_SCALE_STRETCH,
    SR_UI_SCALE_WORLD_OVERLAY,
    SR_UI_SCALE_WORLD_ANCHOR, /* HUD scale, pinned to the widget's projected world point */
    SR_UI_SCALE_SCENE,        /* the 3D's own scale, whatever the ui scale: 2D behind a 3D model */
};

enum SrUiMatchMode {
    SR_UI_MATCH_CENTER = 0,
    SR_UI_MATCH_CONTAINS,
    SR_UI_MATCH_INTERSECTS,
    SR_UI_MATCH_FULLSCREEN,
    SR_UI_MATCH_ANY,
};

enum SrUiFilterMode {
    SR_UI_FILTER_DEFAULT = 0,
    SR_UI_FILTER_INTEGER,
    SR_UI_FILTER_SHARP_BILINEAR,
};

enum SrUiLayerPolicy {
    SR_UI_POLICY_AUTO = 0,
    SR_UI_POLICY_ON,
    SR_UI_POLICY_OFF,
};

/* What the game was drawing when it emitted a run of the display list. */
typedef struct SrUiWidget {
    char name[SR_UI_WIDGET_NAME_SIZE];
    int has_anchor;
    float anchor_x; /* the world point it follows, projected to 480x272 */
    float anchor_y;
} SrUiWidget;

typedef struct SrUiRegionRule {
    char id[48];
    char screen_id[96];
    float rect[4]; /* x0, y0, x1, y1 in 480x272 space */
    int anchor;
    int scale_mode;
    int layer;
    int match_mode;
    uint32_t list_addr_min;
    uint32_t list_addr_max;
    char tex_key[64];
    int textured_filter; /* -1 any, 0 untextured, 1 textured */
    float min_w;
    float max_w;
    float min_h;
    float max_h;
    char widget[96]; /* comma-separated widget names, "" = any draw */
} SrUiRegionRule;

typedef struct SrUiClassification {
    int classified;
    int rule_index;
    char id[48];
    char screen_id[48];
    int anchor;
    int scale_mode;
    int layer;
    SrUiWidget widget; /* name is "" when the draw belongs to no known widget */
} SrUiClassification;

typedef struct SrUiTransform {
    float scale_x;
    float scale_y;
    float offset_x;
    float offset_y;
    int filter_mode;
    int snap_integer;
} SrUiTransform;

typedef struct SrUiDrawSample {
    char screen[32];
    char region_id[48];
    int anchor;
    int layer;
    int classified;
    uint32_t list_addr;
    int prim_type;
    int textured;
    uint32_t tex_fmt;
    char tex_key[48];
    char widget[SR_UI_WIDGET_NAME_SIZE];
    float min_x;
    float min_y;
    float max_x;
    float max_y;
    uint64_t count;
} SrUiDrawSample;

typedef struct SrUiRegionHit {
    char id[48];
    uint64_t count;
} SrUiRegionHit;

typedef struct SrUiStats {
    int enabled;
    int split_active;
    int layer_policy;
    char stage[64];
    char screen[48];
    float ui_scale;
    int ui_scale_mode;
    uint32_t output_w;
    uint32_t output_h;
    uint64_t total_through_draws;
    uint64_t classified_draws;
    uint64_t unclassified_draws;
    uint64_t world_overlay_draws;
    uint64_t fullscreen_fx_draws;
    uint64_t ui_pass_draws;
    uint64_t split_frames;
    uint64_t split_lost; /* composites dropped before they were presented (their UI is not seen) */
    size_t region_hit_count;
    SrUiRegionHit region_hits[SR_UI_MAX_REGION_HITS];
    size_t sample_count;
    SrUiDrawSample samples[SR_UI_MAX_SAMPLES];
} SrUiStats;

const char *sr_ui_anchor_name(int anchor);
int sr_ui_anchor_from_name(const char *name);
void sr_ui_anchor_xy(int anchor, float *ax, float *ay);

const char *sr_ui_layer_name(int layer);
int sr_ui_layer_from_name(const char *name);

const char *sr_ui_scale_mode_name(int scale_mode);
int sr_ui_scale_mode_from_name(const char *name);

const char *sr_ui_match_mode_name(int match_mode);
int sr_ui_match_mode_from_name(const char *name);

const char *sr_ui_policy_name(int policy);
int sr_ui_layout_policy_from_name(const char *name);

void sr_ui_layout_init(void);
void sr_ui_layout_reset_for_test(void);

int sr_ui_layout_load_config_text(
    const char *text, char *error, size_t error_size);
int sr_ui_layout_load_config_file(
    const char *path, char *error, size_t error_size);
size_t sr_ui_layout_rule_count(void);

void sr_ui_layout_set_stage(const char *stage);
const char *sr_ui_layout_stage(void);

int sr_ui_layout_effective_policy(void);
int sr_ui_layout_split_active(
    int hor_plus_active, float ui_scale, int ui_scale_mode);

/* The game's 2D nodes, tagged by the host while the guest builds the display list: every draw
 * whose PRIM command lies between begin and end belongs to that widget. list identifies the
 * display list buffer; restarting it drops the tags of its previous contents. */
void sr_ui_widget_begin(uint32_t list, uint32_t address, const SrUiWidget *widget);
/* Between them: draws centred in box {x0, y0, x1, y1} belong to this other widget instead. */
void sr_ui_widget_part(const float box[4], const SrUiWidget *widget);
void sr_ui_widget_end(uint32_t address);
/* The widget of the PRIM command at address, whose vertices are centred on x, y. NULL = untagged. */
const SrUiWidget *sr_ui_widget_at(uint32_t address, float x, float y);
const SrUiWidget *sr_ui_widget_named(const char *name);  /* the one drawn last, or NULL */

/* Whether a rule for this draw compares its texture's key: only then does classify need one.
 * widget may be NULL. */
int sr_ui_layout_wants_tex_key(const char *stage, const SrUiWidget *widget);

/* widget may be NULL. tex_key: of the whole declared texture (sr_texrep_compute_full_key), so
 * that rules match with and without a texture pack; "" when no rule wants one. */
int sr_ui_layout_classify(
    const char *stage, uint32_t list_addr, const SrUiWidget *widget, const char *tex_key,
    int textured, int prim_type, uint32_t tex_fmt,
    float min_x, float min_y, float max_x, float max_y,
    SrUiClassification *out);

void sr_ui_layout_compute_transform(
    const SrUiClassification *cls, uint32_t out_w, uint32_t out_h,
    float ui_scale, int ui_scale_mode, SrUiTransform *out);

void sr_ui_layout_map_point(
    const SrUiTransform *tx, float x, float y, float *ox, float *oy);

void sr_ui_layout_map_scissor(
    const SrUiTransform *tx, int sx1, int sy1, int sx2, int sy2,
    uint32_t out_w, uint32_t out_h,
    int *ox, int *oy, int *ow, int *oh);

void sr_ui_layout_set_current_draw(const SrUiClassification *cls);
const SrUiClassification *sr_ui_layout_current_draw(void);

void sr_ui_layout_set_telemetry_active(int active);
int sr_ui_layout_telemetry_active(void);

void sr_ui_layout_record_draw(
    const SrUiClassification *cls, uint32_t list_addr, const char *tex_key,
    int textured, int prim_type, uint32_t tex_fmt,
    float min_x, float min_y, float max_x, float max_y, int ui_pass);

void sr_ui_layout_note_runtime_config(
    int split_active, int layer_policy, float ui_scale, int ui_scale_mode);
void sr_ui_layout_note_split_frame(uint32_t out_w, uint32_t out_h);
void sr_ui_layout_note_split_lost(void);
void sr_ui_layout_get_stats(SrUiStats *out);

#ifdef __cplusplus
}
#endif

#endif
