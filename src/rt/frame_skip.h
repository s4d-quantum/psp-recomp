#ifndef SR_FRAME_SKIP_H
#define SR_FRAME_SKIP_H

#include <stdint.h>

/* Leaves out whole frames while the guest runs faster than real time (speed_control.h), so that
 * drawing takes at most about half of the host's time. Only draws into display buffers are left
 * out; the display list is still walked, and other render targets are always drawn. */

enum { SR_FRAME_BUFFERS = 4 };

typedef struct SrFrameBuffer {
    uint32_t address;       /* VRAM offset, as given to sceDisplaySetFrameBuf */
    int fresh;              /* holds a drawn frame that was not presented yet */
    int stale;              /* its last frame was left out, so it holds an older one */
} SrFrameBuffer;

typedef struct SrFrameSkip {
    SrFrameBuffer buffer[SR_FRAME_BUFFERS];
    int buffers;
    uint64_t period;        /* host time between two refreshes of the screen */
    int open;               /* a frame is being drawn into target */
    uint32_t target;
    int skipping;           /* ... but its draws are left out */
    uint64_t started;       /* host time of its first draw */
    uint64_t cost;          /* host time the last drawn frame took until its flip */
    uint64_t next;          /* before this, no new frame is drawn */
    uint32_t drawn, skipped; /* frames, while active */
} SrFrameSkip;

/* The guest handed address to the display: the frame drawn there is complete. */
void sr_frame_skip_flip(SrFrameSkip *skip, uint32_t address, uint64_t now);

/* A draw into address starts. Returns 1 to leave it out. */
int sr_frame_skip_draw(SrFrameSkip *skip, uint32_t address, int active, uint64_t now);

/* address is about to be presented. Returns 1 when it holds a frame that was presented before, or
 * an older one than the screen shows. When not active, only an older one counts, and only until the
 * guest has had time to draw. */
int sr_frame_skip_drop(SrFrameSkip *skip, uint32_t address, int active, uint64_t now);

/* A present that was not dropped took this long. Backends that draw asynchronously wait for the
 * host GPU here, so it counts as drawing. */
void sr_frame_skip_presented(SrFrameSkip *skip, uint64_t start, uint64_t end);

/* The live instance, shared by the GE and the display. */
extern SrFrameSkip g_sr_frame_skip;

#endif
