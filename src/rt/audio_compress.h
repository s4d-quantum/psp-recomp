#ifndef PSP_RECOMP_AUDIO_COMPRESS_H
#define PSP_RECOMP_AUDIO_COMPRESS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Shortens a 16-bit stereo stream to 1/rate of its length without changing its pitch: keeps one
 * grain of every rate grains and crossfades from each to the next. */

enum { SR_COMPRESS_GRAIN = 2048, SR_COMPRESS_FADE = 512 };

typedef struct SrAudioCompress {
    unsigned rate;
    uint32_t position;   /* input frames since the current grain began */
    uint32_t tail_frames;
    int16_t tail[SR_COMPRESS_FADE * 2]; /* what followed the previous grain */
} SrAudioCompress;

/* Returns the number of frames written to out, at most frames. out may be in. rate 1 copies, after
 * a crossfade from the last grain. */
int sr_audio_compress(
    SrAudioCompress *state, const int16_t *in, int frames, unsigned rate, int16_t *out);

#ifdef __cplusplus
}
#endif

#endif
