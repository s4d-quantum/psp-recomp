/* Hash-keyed external texture, UI, and card-art replacement & dump pipeline. */
#ifndef PSP_RECOMP_TEXREP_H
#define PSP_RECOMP_TEXREP_H

#include "ge_shared.h"
#include "texrep_loader.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct SrTexRepKey {
    uint64_t tex_hash;
    uint64_t clut_hash;
    uint32_t width;
    uint32_t height;
    uint32_t fmt;
    uint32_t swizzle;
    uint32_t orig_has_alpha;
    /* Declared GE texture size. width/height above are the hashed (sampled-reach) size, which is
     * smaller when every draw so far stayed inside the top-left width x height texels. */
    uint32_t src_width;
    uint32_t src_height;
} SrTexRepKey;

typedef struct SrTexRepImage {
    uint32_t id;
    uint32_t width;
    uint32_t height;
    /* Texel rectangle (from the top-left of the GE texture) this image replaces: the matched
     * key's width x height. Renderers normalise UVs by it instead of the declared size. */
    uint32_t key_width;
    uint32_t key_height;
    uint32_t *rgba;
    uint8_t *bc_data;
    size_t bc_size;
    SrTexRepBcFormat bc_format;
} SrTexRepImage;

typedef struct SrTexRepStats {
    uint64_t lookups;
    uint64_t fast_hits;
    uint64_t revalidated;   /* new-epoch rehash found unchanged contents */
    uint64_t full_hashes;
    uint64_t replacements;
    uint64_t dumped;
    uint64_t vram_skipped;
    uint64_t reach_growths;  /* a draw sampled beyond the known reach of its texture */
    uint64_t legacy_hits;    /* replacement found only under the full-size (pre-T9) key */
    uint64_t size_skipped;   /* not hashed: the pack has nothing of this format and size */
    uint64_t bc_uploads;     /* replacements uploaded directly as BC1/BC3/BC7 blocks */
} SrTexRepStats;

/* Zero when neither --texdump nor --texpack is configured (zero hot-path cost). */
extern int g_sr_texrep_active;

void sr_texrep_init(void);
void sr_texrep_shutdown(void);
void sr_texrep_flush_index(void);

/* Enable/disable preferring raw BC blocks on load (set by GPU backends). */
void sr_texrep_set_prefer_bc(int prefer_bc);

/* Record a direct compressed BC1/BC3/BC7 GPU upload for telemetry. */
void sr_texrep_note_bc_upload(void);

/* Format name helper matching canonical key naming ("5650", "t4", "t8", ...). */
const char *sr_texrep_fmt_name(uint32_t fmt);

/* Format canonical key string: "<texhash16>_<cluthash16>_<fmt>_<w>x<h>". */
int sr_texrep_format_key(const SrTexRepKey *key, char *buf, size_t buf_size);

/* Compute the XXH3_64 texture + CLUT key for the current GE texture state. Only the texels
 * inside the recorded sampled reach (sr_texrep_note_reach) are hashed, and the key's
 * width/height are that reach; with no reach recorded the whole declared texture is hashed.
 * Returns 1 on success, 0 if invalid/skipped (e.g. VRAM excluded). */
int sr_texrep_compute_key(const GeState *ge, SrTexRepKey *out);

/* Same, ignoring any recorded reach (the full declared size, i.e. the pre-T9 key). */
int sr_texrep_compute_full_key(const GeState *ge, SrTexRepKey *out);

/* Record that the next primitive samples only texels [0,reach_u) x [0,reach_v) of the bound
 * texture (level-0 units; pass the declared size when the reach cannot be bounded). Must be
 * called before the primitive resolves its texture. Reach per texture only grows, until the
 * texture's contents change. */
void sr_texrep_note_reach(const GeState *ge, uint32_t reach_u, uint32_t reach_v);

/* Nonzero when the bound texture is already known to be sampled over its full size, or is not
 * tracked at all (texrep off, VRAM not opted in), so callers can skip computing UV bounds. */
int sr_texrep_reach_is_full(const GeState *ge);

/* Bumped whenever a recorded reach changes; batching backends include it in their state key
 * so a primitive whose texture key changed re-resolves its texture. */
uint32_t sr_texrep_reach_generation(void);

/* Lookup replacement image for a precomputed key. Returns NULL if absent. */
const SrTexRepImage *texrep_lookup(const SrTexRepKey *key);

/* Fast cached resolve for the active GE texture (handles dump & replacement). */
const SrTexRepImage *sr_texrep_resolve(const GeState *ge, uint32_t present);

/* Cache invalidation hooks. */
void sr_texrep_on_texflush(void);
void sr_texrep_invalidate_range(uint32_t addr, uint32_t bytes);

/* Telemetry counters for checkpoint JSON perf block. */
void sr_texrep_get_stats(SrTexRepStats *out);

/* Test helpers (used by tools/tests/texrep_test.c). */
uint64_t sr_texrep_xxh3_64(const void *data, size_t len);
int sr_texrep_register_file_for_test(const SrTexRepKey *key, const char *path);
void sr_texrep_reset_for_test(void);
int sr_texrep_configure_for_test(const char *dump_dir, const char *pack_dir, int allow_vram);

#ifdef __cplusplus
}
#endif

#endif
