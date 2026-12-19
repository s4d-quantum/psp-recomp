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
} SrTexRepKey;

typedef struct SrTexRepImage {
    uint32_t id;
    uint32_t width;
    uint32_t height;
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
} SrTexRepStats;

/* Zero when neither --texdump nor --texpack is configured (zero hot-path cost). */
extern int g_sr_texrep_active;

void sr_texrep_init(void);
void sr_texrep_shutdown(void);
void sr_texrep_flush_index(void);

/* Enable/disable preferring raw BC blocks on load (set by Vulkan backend). */
void sr_texrep_set_prefer_bc(int prefer_bc);

/* Format name helper matching canonical key naming ("5650", "t4", "t8", ...). */
const char *sr_texrep_fmt_name(uint32_t fmt);

/* Format canonical key string: "<texhash16>_<cluthash16>_<fmt>_<w>x<h>". */
int sr_texrep_format_key(const SrTexRepKey *key, char *buf, size_t buf_size);

/* Compute the XXH3_64 texture + CLUT key for the current GE texture state.
 * Returns 1 on success, 0 if invalid/skipped (e.g. VRAM excluded). */
int sr_texrep_compute_key(const GeState *ge, SrTexRepKey *out);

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
