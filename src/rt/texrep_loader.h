/* External texture loader and PNG writer (PNG, DDS BC1/BC3/BC7, KTX2). */
#ifndef PSP_RECOMP_TEXREP_LOADER_H
#define PSP_RECOMP_TEXREP_LOADER_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum SrTexRepBcFormat {
    SR_TEXREP_BC_NONE = 0,
    SR_TEXREP_BC1 = 1, /* BC1_RGBA_UNORM (DXT1) */
    SR_TEXREP_BC3 = 2, /* BC3_UNORM (DXT5) */
    SR_TEXREP_BC7 = 3, /* BC7_UNORM */
} SrTexRepBcFormat;

typedef struct SrTexRepDecoded {
    uint32_t width;
    uint32_t height;
    /* Tightly packed RGBA8888 (r | g<<8 | b<<16 | a<<24). */
    uint32_t *rgba;
    /* Optional raw level-0 block-compressed payload for direct GPU upload. */
    uint8_t *bc_data;
    size_t bc_size;
    SrTexRepBcFormat bc_format;
} SrTexRepDecoded;

/* Load PNG, DDS (BC1/BC3/BC7/RGBA8), or KTX2 (RGBA8/BC1/BC3/BC7, or BasisU
 * when SR_HAVE_LIBKTX is enabled). Returns 1 on success, 0 on failure. */
int sr_texrep_load_file(
    const char *path,
    int prefer_bc,
    int strip_alpha,
    SrTexRepDecoded *out);

/* Free buffers owned by SrTexRepDecoded. */
void sr_texrep_decoded_free(SrTexRepDecoded *img);

/* Force alpha byte to 0xFF when the original PSP texture format has no alpha. */
void sr_texrep_strip_alpha(uint32_t *rgba, uint32_t width, uint32_t height);

/* Decode level-0 BC blocks to RGBA8888. Returns 1 on success, 0 on failure. */
int sr_texrep_decode_bc(
    SrTexRepBcFormat fmt,
    const uint8_t *src,
    size_t src_size,
    uint32_t width,
    uint32_t height,
    uint32_t *out_rgba);

/* Write tightly packed RGBA8888 pixels as a PNG file. Returns 1 on success. */
int sr_texrep_write_png(
    const char *path,
    const uint32_t *rgba,
    uint32_t width,
    uint32_t height);

#ifdef __cplusplus
}
#endif

#endif
