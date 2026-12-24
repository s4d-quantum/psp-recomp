#include "speed_control.h"

#include "graphics_config.h"
#include "recomp.h"

static SrSpeedPolicy s_policy;
static uint32_t s_ignored;
static SrSpeedState s_state;

unsigned sr_speed_step(
    SrSpeedState *state, unsigned setting, int wanted, uint32_t buttons, uint32_t clicks,
    uint32_t ignored) {
    uint32_t pressed = buttons & ~state->buttons & ~ignored;
    int input = pressed != 0u || clicks != state->clicks;
    state->buttons = buttons;
    state->clicks = clicks;
    state->vblanks++;
    if (!wanted) {
        state->in_span = 0;
        state->canceled = 0;
        return 1u;
    }
    if (!state->in_span) {
        state->in_span = 1;
        state->spans++;
    }
    state->span_vblanks++;
    if (input && !state->canceled) {
        state->canceled = 1;
        state->cancels++;
    }
    if (state->canceled || setting <= 1u) return 1u;
    state->fast_vblanks++;
    return setting;
}

void sr_speed_set_policy(SrSpeedPolicy policy, uint32_t ignored_buttons) {
    s_policy = policy;
    s_ignored = ignored_buttons;
}

void sr_speed_vblank(uint32_t buttons, uint32_t clicks) {
    if (!s_policy) return;
    sched_set_rate(sr_speed_step(
        &s_state, sr_graphics_effective_turn_speed(), s_policy(), buttons, clicks, s_ignored));
}

const SrSpeedState *sr_speed_state(void) {
    return &s_state;
}
