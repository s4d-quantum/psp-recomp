#include "audio_compress.h"

static void set_rate(SrAudioCompress *state, unsigned rate) {
    uint32_t kept = SR_COMPRESS_GRAIN;
    uint32_t cycle = rate * SR_COMPRESS_GRAIN;
    if (state->rate <= 1u) {
        /* The stream was continuous, so the first grain simply goes on. */
        if (state->position >= state->tail_frames) {
            state->tail_frames = 0;
            state->position = 0;
        }
    } else if (rate == 1u ? state->position >= kept : state->position >= cycle) {
        uint32_t recorded = state->position - kept;
        state->tail_frames = recorded < SR_COMPRESS_FADE ? recorded : SR_COMPRESS_FADE;
        state->position = 0;
    }
    state->rate = rate;
}

int sr_audio_compress(
    SrAudioCompress *state, const int16_t *in, int frames, unsigned rate, int16_t *out) {
    int written = 0;
    if (rate < 1u) rate = 1u;
    if (rate != state->rate) set_rate(state, rate);
    for (int i = 0; i < frames; i++) {
        int16_t left = in[i * 2], right = in[i * 2 + 1];
        uint32_t position = state->position;
        if (position < state->tail_frames) {
            int32_t length = (int32_t)state->tail_frames, at = (int32_t)position;
            const int16_t *old = &state->tail[position * 2u];
            left = (int16_t)((old[0] * (length - at) + left * at) / length);
            right = (int16_t)((old[1] * (length - at) + right * at) / length);
        }
        if (rate == 1u || position < SR_COMPRESS_GRAIN) {
            out[written * 2] = left;
            out[written * 2 + 1] = right;
            written++;
        } else if (position - SR_COMPRESS_GRAIN < SR_COMPRESS_FADE) {
            state->tail[(position - SR_COMPRESS_GRAIN) * 2u] = left;
            state->tail[(position - SR_COMPRESS_GRAIN) * 2u + 1u] = right;
        }
        if (rate > 1u) {
            if (++state->position == rate * SR_COMPRESS_GRAIN) {
                state->position = 0;
                state->tail_frames = SR_COMPRESS_FADE;
            }
        } else if (position < state->tail_frames) {
            state->position++;
        }
    }
    return written;
}
