#ifndef PSP_RECOMP_SPEED_CONTROL_H
#define PSP_RECOMP_SPEED_CONTROL_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Runs the guest at several times normal speed while nothing on screen waits for the player.
 *
 * A game-specific policy says when that is. The player's setting (turn_speed in graphics.ini,
 * SR_TURN_SPEED, --turn-speed) says how fast. The scheduler scales the guest's clock with it, so
 * the game itself still sees a 60 Hz machine and takes the same steps. A new button press returns
 * to normal speed until the policy next says no. */

/* Nonzero while the guest may run fast. Called once per vblank. */
typedef int (*SrSpeedPolicy)(void);

typedef struct SrSpeedState {
    uint32_t buttons;      /* of the previous vblank */
    uint32_t clicks;
    int canceled;          /* the player pressed something in this span */
    int in_span;
    /* telemetry */
    uint64_t vblanks;
    uint64_t span_vblanks; /* the policy said yes */
    uint64_t fast_vblanks; /* of those, at the player's setting */
    uint32_t spans;
    uint32_t cancels;
} SrSpeedState;

/* One vblank. Returns the speed factor to run at. ignored = buttons that do not cancel. */
unsigned sr_speed_step(
    SrSpeedState *state, unsigned setting, int wanted, uint32_t buttons, uint32_t clicks,
    uint32_t ignored);

void sr_speed_set_policy(SrSpeedPolicy policy, uint32_t ignored_buttons);
void sr_speed_vblank(uint32_t buttons, uint32_t clicks);
const SrSpeedState *sr_speed_state(void);

#ifdef __cplusplus
}
#endif

#endif
