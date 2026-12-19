#ifndef PSP_RECOMP_SETTINGS_OVERLAY_STATE_H
#define PSP_RECOMP_SETTINGS_OVERLAY_STATE_H

#include "graphics_config.h"

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct SrSettingsOverlayState {
    int visible;                  /* MUST default to 0 (never covers gameplay by default) */
    int was_visible;              /* previous frame visibility for one-shot redraw on hide */
    SrGraphicsConfig startup;     /* captured at init for restart-required detection */
    SrGraphicsConfig applied;     /* currently active live config */
    SrGraphicsConfig draft;       /* currently edited draft in UI */
    int pass_smaa;
    int pass_cas;
    int pass_bloom;
    int pass_crt;
    int pass_lcd;
    char custom_passes[192];      /* comma-separated custom shader stems */
    int use_raw_post_chain;       /* 0 = checkboxes + custom; 1 = raw draft.post_chain edit */
    int restart_required;
    int dirty;                    /* draft != last saved config */
    int status_is_error;
    char status_message[256];
} SrSettingsOverlayState;

void sr_overlay_state_init(
    SrSettingsOverlayState *st, const SrGraphicsConfig *initial);
void sr_overlay_state_toggle(SrSettingsOverlayState *st);
void sr_overlay_state_set_visible(SrSettingsOverlayState *st, int visible);
void sr_overlay_state_sync_passes_from_config(SrSettingsOverlayState *st);
int sr_overlay_state_rebuild_post_chain(
    SrSettingsOverlayState *st, char *error, size_t error_size);
int sr_overlay_state_needs_restart(const SrSettingsOverlayState *st);
int sr_overlay_state_apply_live(
    SrSettingsOverlayState *st, SrPostChainPlan *out_plan,
    int *out_post_changed, char *error, size_t error_size);
void sr_overlay_state_reset_defaults(SrSettingsOverlayState *st);
void sr_overlay_state_set_status(
    SrSettingsOverlayState *st, int is_error, const char *message);
int sr_overlay_state_blocks_keyboard(
    const SrSettingsOverlayState *st, int imgui_want_keyboard);
int sr_overlay_state_blocks_mouse(
    const SrSettingsOverlayState *st, int imgui_want_mouse);

#ifdef __cplusplus
}
#endif

#endif
