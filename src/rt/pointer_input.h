#ifndef PSP_RECOMP_POINTER_INPUT_H
#define PSP_RECOMP_POINTER_INPUT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Host pointer (mouse) events for games that translate them into pad input.
 *
 * The window backend, or a deterministic mouse script, feeds events in. A game-specific handler
 * is called once per controller sample (one per vblank) and returns the pad buttons to report.
 * Without a handler, or before the first pointer event, sampling returns the buttons unchanged. */

enum {
    SR_POINTER_LEFT = 1u << 0,
    SR_POINTER_RIGHT = 1u << 1,
};

typedef struct SrPointerState {
    int inside;          /* the pointer is over the presented frame */
    float u, v;          /* position in the presented frame, 0..1 */
    uint32_t frame_w;    /* presented frame in output pixels; 0 when unknown (headless) */
    uint32_t frame_h;
    int moved;           /* moved since the previous sample */
    uint32_t presses;    /* SR_POINTER_* pressed since the previous sample */
    int wheel;           /* whole notches since the previous sample, positive = away from user */
    uint32_t pad_reads;  /* times the game has read the pad so far */
} SrPointerState;

typedef uint32_t (*SrPointerHandler)(const SrPointerState *state, uint32_t buttons);

void sr_pointer_set_handler(SrPointerHandler handler);
/* -1 = follow input.ini (pointer.enabled), 0 = off, 1 = on. SR_POINTER overrides both. */
void sr_pointer_set_enabled(int enabled);
/* True when a handler is installed and enabled, so it owns the left and right mouse buttons. */
int sr_pointer_active(void);
/* True once the player has pressed a button or turned the wheel. */
int sr_pointer_used(void);
/* Button presses so far, whether or not a handler took them. */
uint32_t sr_pointer_press_count(void);
/* The game consumed the latched pad samples. */
void sr_pointer_note_pad_read(void);

void sr_pointer_host_motion(
    int inside, float u, float v, uint32_t frame_w, uint32_t frame_h);
void sr_pointer_host_press(uint32_t button);
void sr_pointer_host_wheel(float notches);
/* Drop pending edges and wheel motion (focus loss, settings overlay open). */
void sr_pointer_host_clear(void);

/* Script text: a "# psp-recomp mouse script v1" header, then ordered lines of
 *   <present> move <x> <y>     position in 480x272 frame units
 *   <present> left | right     button press at the current position
 *   <present> wheel <n>        n notches */
int sr_pointer_script_parse(const char *text, char *error, size_t error_size);
int sr_pointer_script_load(const char *path, char *error, size_t error_size);

uint32_t sr_pointer_sample(uint32_t present, uint32_t buttons);
void sr_pointer_reset_for_test(void);

#ifdef __cplusplus
}
#endif

#endif
