#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#include "settings_overlay_state.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

static void set_error(char *error, size_t error_size, const char *message) {
    if (!error || !error_size) return;
    snprintf(error, error_size, "%s", message ? message : "error");
}

static int append_token(char *dst, size_t dst_size, const char *token) {
    size_t cur = strlen(dst);
    size_t tok = strlen(token);
    size_t need = cur > 0 ? cur + 1u + tok + 1u : tok + 1u;
    if (need > dst_size) return 0;
    if (cur > 0) dst[cur++] = ',';
    memcpy(dst + cur, token, tok + 1u);
    return 1;
}

static int post_plans_equal(
    const SrGraphicsConfig *a, const SrGraphicsConfig *b) {
    if (a->anti_aliasing != b->anti_aliasing) return 0;
    if (strcmp(a->post_chain, b->post_chain) != 0) return 0;
    if (a->post_cas_sharpness != b->post_cas_sharpness) return 0;
    if (a->post_bloom_threshold != b->post_bloom_threshold) return 0;
    if (a->post_bloom_strength != b->post_bloom_strength) return 0;
    if (a->post_crt_strength != b->post_crt_strength) return 0;
    if (a->post_lcd_strength != b->post_lcd_strength) return 0;
    return 1;
}

void sr_overlay_state_init(
    SrSettingsOverlayState *st, const SrGraphicsConfig *initial) {
    if (!st) return;
    memset(st, 0, sizeof(*st));
    if (initial)
        st->startup = *initial;
    else
        sr_graphics_config_defaults(&st->startup);
    st->applied = st->startup;
    st->draft = st->startup;
    st->visible = 0;
    st->was_visible = 0;
    sr_overlay_state_sync_passes_from_config(st);
    st->restart_required = sr_overlay_state_needs_restart(st);
    st->dirty = 0;
}

void sr_overlay_state_toggle(SrSettingsOverlayState *st) {
    if (!st) return;
    st->visible = !st->visible;
}

void sr_overlay_state_set_visible(SrSettingsOverlayState *st, int visible) {
    if (!st) return;
    st->visible = visible != 0;
}

void sr_overlay_state_sync_passes_from_config(SrSettingsOverlayState *st) {
    SrPostChainPlan plan;
    char error[128];
    if (!st) return;
    st->pass_smaa = 0;
    st->pass_cas = 0;
    st->pass_bloom = 0;
    st->pass_crt = 0;
    st->pass_lcd = 0;
    st->custom_passes[0] = '\0';

    if (!sr_post_parse_chain(
            st->draft.post_chain,
            st->draft.anti_aliasing == SR_GRAPHICS_ANTI_ALIASING_SMAA,
            &plan, error, sizeof(error))) {
        return;
    }

    for (size_t i = 0; i < plan.count; i++) {
        switch (plan.passes[i].kind) {
        case SR_POST_PASS_SMAA: st->pass_smaa = 1; break;
        case SR_POST_PASS_CAS: st->pass_cas = 1; break;
        case SR_POST_PASS_BLOOM: st->pass_bloom = 1; break;
        case SR_POST_PASS_CRT: st->pass_crt = 1; break;
        case SR_POST_PASS_LCD: st->pass_lcd = 1; break;
        case SR_POST_PASS_CUSTOM:
            (void)append_token(
                st->custom_passes, sizeof(st->custom_passes),
                plan.passes[i].name);
            break;
        default:
            break;
        }
    }
}

int sr_overlay_state_rebuild_post_chain(
    SrSettingsOverlayState *st, char *error, size_t error_size) {
    if (error && error_size) error[0] = '\0';
    if (!st) {
        set_error(error, error_size, "invalid overlay state");
        return 0;
    }

    if (st->use_raw_post_chain) {
        SrPostChainPlan plan;
        if (!sr_post_validate_chain_text(
                st->draft.post_chain, error, error_size)) {
            return 0;
        }
        if (!sr_post_parse_chain(
                st->draft.post_chain, 0, &plan, error, error_size)) {
            return 0;
        }
        if (strcmp(st->draft.post_chain, "off") == 0 ||
            strcmp(st->draft.post_chain, "none") == 0) {
            st->draft.post_chain[0] = '\0';
        }
        st->draft.anti_aliasing = plan.uses_smaa
            ? SR_GRAPHICS_ANTI_ALIASING_SMAA
            : SR_GRAPHICS_ANTI_ALIASING_OFF;
        sr_overlay_state_sync_passes_from_config(st);
        return 1;
    }

    char built[SR_POST_CHAIN_MAX];
    built[0] = '\0';

    int has_other = st->pass_bloom || st->pass_cas || st->pass_crt || st->pass_lcd;
    const char *cursor = st->custom_passes;
    while (*cursor) {
        while (*cursor && (isspace((unsigned char)*cursor) || *cursor == ','))
            cursor++;
        if (!*cursor) break;
        has_other = 1;
        break;
    }

    st->draft.anti_aliasing = st->pass_smaa
        ? SR_GRAPHICS_ANTI_ALIASING_SMAA
        : SR_GRAPHICS_ANTI_ALIASING_OFF;

    /* When SMAA is the only active pass, keep post_chain empty so the
     * runtime preserves its zero-extra-target SMAA-only fast path. */
    if (st->pass_smaa && has_other) {
        if (!append_token(built, sizeof(built), "smaa")) {
            set_error(error, error_size, "post_chain is too long");
            return 0;
        }
    }
    if (st->pass_bloom && !append_token(built, sizeof(built), "bloom")) {
        set_error(error, error_size, "post_chain is too long");
        return 0;
    }
    if (st->pass_cas && !append_token(built, sizeof(built), "cas")) {
        set_error(error, error_size, "post_chain is too long");
        return 0;
    }
    if (st->pass_crt && !append_token(built, sizeof(built), "crt")) {
        set_error(error, error_size, "post_chain is too long");
        return 0;
    }
    if (st->pass_lcd && !append_token(built, sizeof(built), "lcd")) {
        set_error(error, error_size, "post_chain is too long");
        return 0;
    }

    cursor = st->custom_passes;
    while (*cursor) {
        char token[SR_POST_NAME_MAX];
        size_t len = 0;
        while (*cursor && (isspace((unsigned char)*cursor) || *cursor == ','))
            cursor++;
        if (!*cursor) break;
        while (*cursor && *cursor != ',') {
            if (len + 1u >= sizeof(token)) {
                set_error(error, error_size, "custom shader name is too long");
                return 0;
            }
            token[len++] = *cursor++;
        }
        while (len > 0 && isspace((unsigned char)token[len - 1u]))
            len--;
        token[len] = '\0';
        if (len == 0) continue;
        if (!append_token(built, sizeof(built), token)) {
            set_error(error, error_size, "post_chain is too long");
            return 0;
        }
    }

    if (!sr_post_validate_chain_text(built, error, error_size))
        return 0;
    snprintf(st->draft.post_chain, sizeof(st->draft.post_chain), "%s", built);
    return 1;
}

int sr_overlay_state_needs_restart(const SrSettingsOverlayState *st) {
    if (!st) return 0;
    if (st->draft.renderer != st->startup.renderer) return 1;
    if (st->draft.quality_mode != st->startup.quality_mode) return 1;
    if (st->draft.internal_resolution != st->startup.internal_resolution) return 1;
    if (st->draft.texture_scale != st->startup.texture_scale) return 1;
    if (st->draft.skip_startup != st->startup.skip_startup) return 1;
    if (st->draft.d3d12_full_rate != st->startup.d3d12_full_rate) return 1;
    return 0;
}

int sr_overlay_state_apply_live(
    SrSettingsOverlayState *st, SrPostChainPlan *out_plan,
    int *out_post_changed, char *error, size_t error_size) {
    SrPostChainPlan plan;
    int post_changed;
    if (error && error_size) error[0] = '\0';
    if (out_post_changed) *out_post_changed = 0;
    if (!st) {
        set_error(error, error_size, "invalid overlay state");
        return 0;
    }

    if (!sr_overlay_state_rebuild_post_chain(st, error, error_size))
        return 0;

    if (!sr_graphics_post_plan_config(&st->draft, &plan, error, error_size))
        return 0;

    post_changed = !post_plans_equal(&st->applied, &st->draft);
    if (out_plan) *out_plan = plan;
    if (out_post_changed) *out_post_changed = post_changed;

    st->applied = st->draft;
    st->restart_required = sr_overlay_state_needs_restart(st);
    st->dirty = 1;
    return 1;
}

void sr_overlay_state_reset_defaults(SrSettingsOverlayState *st) {
    if (!st) return;
    sr_graphics_config_defaults(&st->draft);
    st->use_raw_post_chain = 0;
    sr_overlay_state_sync_passes_from_config(st);
    st->restart_required = sr_overlay_state_needs_restart(st);
    st->dirty = 1;
}

void sr_overlay_state_set_status(
    SrSettingsOverlayState *st, int is_error, const char *message) {
    if (!st) return;
    st->status_is_error = is_error != 0;
    snprintf(
        st->status_message, sizeof(st->status_message), "%s",
        message ? message : "");
}

int sr_overlay_state_blocks_keyboard(
    const SrSettingsOverlayState *st, int imgui_want_keyboard) {
    (void)imgui_want_keyboard;
    return st && st->visible != 0;
}

int sr_overlay_state_blocks_mouse(
    const SrSettingsOverlayState *st, int imgui_want_mouse) {
    (void)imgui_want_mouse;
    return st && st->visible != 0;
}
