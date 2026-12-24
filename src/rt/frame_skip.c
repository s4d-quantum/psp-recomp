#include "frame_skip.h"

enum { STALE_PERIODS = 15 };

SrFrameSkip g_sr_frame_skip;

/* Display lists and sceDisplaySetFrameBuf name the same VRAM through different mirrors. */
static uint32_t vram_offset(uint32_t address) {
    return address & 0x001fffffu;
}

static SrFrameBuffer *find(SrFrameSkip *skip, uint32_t offset) {
    for (int i = 0; i < skip->buffers; i++)
        if (skip->buffer[i].address == offset) return &skip->buffer[i];
    return 0;
}

static void rest(SrFrameSkip *skip, uint64_t now, uint64_t cost) {
    skip->next = now + (cost > skip->period ? cost : skip->period);
}

void sr_frame_skip_flip(SrFrameSkip *skip, uint32_t address, uint64_t now) {
    uint32_t offset = vram_offset(address);
    if (skip->open && skip->target == offset) {
        skip->open = 0;
        if (!skip->skipping) {
            skip->cost = now - skip->started;
            rest(skip, now, skip->cost);
        }
    }
    if (find(skip, offset)) return;
    if (skip->buffers == SR_FRAME_BUFFERS) {
        for (int i = 1; i < SR_FRAME_BUFFERS; i++) skip->buffer[i - 1] = skip->buffer[i];
        skip->buffers--;
    }
    skip->buffer[skip->buffers++] = (SrFrameBuffer){offset, 1, 0};
}

int sr_frame_skip_draw(SrFrameSkip *skip, uint32_t address, int active, uint64_t now) {
    uint32_t offset = vram_offset(address);
    SrFrameBuffer *buffer;
    if (skip->open && skip->target == offset) return skip->skipping;
    buffer = find(skip, offset);
    if (!buffer) return 0;
    skip->open = 1;
    skip->target = offset;
    skip->started = now;
    skip->skipping = active && now < skip->next;
    buffer->stale = skip->skipping;
    buffer->fresh = !skip->skipping;
    if (active) {
        if (skip->skipping) skip->skipped++;
        else skip->drawn++;
    }
    return skip->skipping;
}

int sr_frame_skip_drop(SrFrameSkip *skip, uint32_t address, int active, uint64_t now) {
    SrFrameBuffer *buffer = find(skip, vram_offset(address));
    int fresh;
    if (!buffer) return 0;
    if (buffer->stale) return active || now < skip->next + skip->period * STALE_PERIODS;
    fresh = buffer->fresh;
    buffer->fresh = 0;
    return active && !fresh;
}

void sr_frame_skip_presented(SrFrameSkip *skip, uint64_t start, uint64_t end) {
    rest(skip, end, skip->cost + (end - start));
}
