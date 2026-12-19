/* External texture loader and PNG writer (PNG, DDS BC1/BC3/BC7, KTX2). */

#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#include "texrep_loader.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#pragma GCC diagnostic ignored "-Wsign-compare"
#endif

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#include "stb_image.h"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif

#ifdef SR_HAVE_LIBKTX
#include <ktx.h>
#endif

static uint16_t rd_le16(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t rd_le32(const uint8_t *p) {
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint64_t rd_le64(const uint8_t *p) {
    return (uint64_t)rd_le32(p) | ((uint64_t)rd_le32(p + 4) << 32);
}

static uint8_t *read_entire_file(const char *path, size_t *out_size) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }
    long len = ftell(f);
    if (len <= 0 || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return NULL;
    }
    uint8_t *buf = (uint8_t *)malloc((size_t)len);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    if (fread(buf, 1, (size_t)len, f) != (size_t)len) {
        free(buf);
        fclose(f);
        return NULL;
    }
    fclose(f);
    *out_size = (size_t)len;
    return buf;
}

static int has_ext_ci(const char *path, const char *ext) {
    size_t plen = strlen(path);
    size_t elen = strlen(ext);
    if (plen < elen) return 0;
    const char *s = path + (plen - elen);
    for (size_t i = 0; i < elen; i++) {
        unsigned char a = (unsigned char)s[i];
        unsigned char b = (unsigned char)ext[i];
        if (a >= 'A' && a <= 'Z') a = (unsigned char)(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = (unsigned char)(b - 'A' + 'a');
        if (a != b) return 0;
    }
    return 1;
}

void sr_texrep_strip_alpha(uint32_t *rgba, uint32_t width, uint32_t height) {
    if (!rgba) return;
    size_t n = (size_t)width * (size_t)height;
    for (size_t i = 0; i < n; i++) {
        rgba[i] |= 0xFF000000u;
    }
}

void sr_texrep_decoded_free(SrTexRepDecoded *img) {
    if (!img) return;
    free(img->rgba);
    free(img->bc_data);
    memset(img, 0, sizeof(*img));
}

int sr_texrep_write_png(
    const char *path,
    const uint32_t *rgba,
    uint32_t width,
    uint32_t height) {
    if (!path || !rgba || !width || !height) return 0;
    return stbi_write_png(
               path, (int)width, (int)height, 4,
               rgba, (int)(width * 4u)) != 0;
}

/* ---- BC1 / BC3 decoders ------------------------------------------------ */

static void unpack_rgb565(uint16_t c, uint8_t out[3]) {
    uint32_t r = (c >> 11) & 0x1Fu;
    uint32_t g = (c >> 5) & 0x3Fu;
    uint32_t b = c & 0x1Fu;
    out[0] = (uint8_t)((r << 3) | (r >> 2));
    out[1] = (uint8_t)((g << 2) | (g >> 4));
    out[2] = (uint8_t)((b << 3) | (b >> 2));
}

static void decode_bc1_color_block(
    const uint8_t *blk, int allow_3color, uint8_t out[16][4]) {
    uint16_t c0 = rd_le16(blk);
    uint16_t c1 = rd_le16(blk + 2);
    uint32_t idx = rd_le32(blk + 4);
    uint8_t pal[4][4];
    unpack_rgb565(c0, pal[0]); pal[0][3] = 255;
    unpack_rgb565(c1, pal[1]); pal[1][3] = 255;
    if (!allow_3color || c0 > c1) {
        for (int c = 0; c < 3; c++) {
            pal[2][c] = (uint8_t)((2 * pal[0][c] + pal[1][c]) / 3);
            pal[3][c] = (uint8_t)((pal[0][c] + 2 * pal[1][c]) / 3);
        }
        pal[2][3] = 255;
        pal[3][3] = 255;
    } else {
        for (int c = 0; c < 3; c++) {
            pal[2][c] = (uint8_t)((pal[0][c] + pal[1][c]) / 2);
            pal[3][c] = 0;
        }
        pal[2][3] = 255;
        pal[3][3] = 0;
    }
    for (int i = 0; i < 16; i++) {
        uint32_t k = (idx >> (i * 2)) & 3u;
        out[i][0] = pal[k][0];
        out[i][1] = pal[k][1];
        out[i][2] = pal[k][2];
        out[i][3] = pal[k][3];
    }
}

static void decode_bc3_block(const uint8_t *blk, uint8_t out[16][4]) {
    uint8_t a0 = blk[0];
    uint8_t a1 = blk[1];
    uint8_t apal[8];
    apal[0] = a0;
    apal[1] = a1;
    if (a0 > a1) {
        for (int i = 1; i <= 6; i++)
            apal[1 + i] = (uint8_t)(((7 - i) * a0 + i * a1) / 7);
    } else {
        for (int i = 1; i <= 4; i++)
            apal[1 + i] = (uint8_t)(((5 - i) * a0 + i * a1) / 5);
        apal[6] = 0;
        apal[7] = 255;
    }
    uint64_t abits = 0;
    for (int i = 0; i < 6; i++)
        abits |= (uint64_t)blk[2 + i] << (i * 8);
    decode_bc1_color_block(blk + 8, 0, out);
    for (int i = 0; i < 16; i++) {
        out[i][3] = apal[(abits >> (i * 3)) & 7u];
    }
}

/* ---- BC7 decoder (Khronos Data Format Spec, all 8 modes) --------------- */

typedef struct Bc7ModeInfo {
    uint8_t subsets;
    uint8_t part_bits;
    uint8_t rot_bits;
    uint8_t idx_sel_bit;
    uint8_t color_bits;
    uint8_t alpha_bits;
    uint8_t ep_pbit;
    uint8_t shared_pbit;
    uint8_t idx_bits;
    uint8_t idx2_bits;
} Bc7ModeInfo;

static const Bc7ModeInfo k_bc7_modes[8] = {
    { 3, 4, 0, 0, 4, 0, 1, 0, 3, 0 }, /* mode 0 */
    { 2, 6, 0, 0, 6, 0, 0, 1, 3, 0 }, /* mode 1 */
    { 3, 6, 0, 0, 5, 0, 0, 0, 2, 0 }, /* mode 2 */
    { 2, 6, 0, 0, 7, 0, 1, 0, 2, 0 }, /* mode 3 */
    { 1, 0, 2, 1, 5, 6, 0, 0, 2, 3 }, /* mode 4 */
    { 1, 0, 2, 0, 7, 8, 0, 0, 2, 2 }, /* mode 5 */
    { 1, 0, 0, 0, 7, 7, 1, 0, 4, 0 }, /* mode 6 */
    { 2, 6, 0, 0, 5, 5, 1, 0, 2, 0 }, /* mode 7 */
};

static const uint8_t k_bc7_weights2[4]  = { 0, 21, 43, 64 };
static const uint8_t k_bc7_weights3[8]  = { 0, 9, 18, 27, 37, 46, 55, 64 };
static const uint8_t k_bc7_weights4[16] = {
    0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64
};

/* 64 two-subset 4x4 partitions (1 bit per texel, row-major). */
static const uint16_t k_bc7_part2[64] = {
    0xCCCC, 0x8888, 0xEEEE, 0xECC8, 0xC880, 0xFEEC, 0xFEC8, 0xEC80,
    0xC800, 0xFFEC, 0xFE80, 0xE800, 0xFFE8, 0xFF00, 0xFFF0, 0xF000,
    0xF710, 0x008E, 0x7100, 0x08CE, 0x008C, 0x7310, 0x3100, 0x8CCE,
    0x088C, 0x3110, 0x6666, 0x366C, 0x17E8, 0x0FF0, 0x718E, 0x399C,
    0xAAAA, 0xF0F0, 0x5A5A, 0x33CC, 0x3C3C, 0x55AA, 0x9696, 0xA55A,
    0x73CE, 0x13C8, 0x324C, 0x3BDC, 0x6996, 0xC33C, 0x9966, 0x0660,
    0x0272, 0x04E4, 0x4E40, 0x2720, 0xC936, 0x936C, 0x39C6, 0x639C,
    0x9336, 0x9CC6, 0x817E, 0xE718, 0xCCF0, 0x0FCC, 0x7744, 0xEE22,
};

/* 64 three-subset 4x4 partitions (2 bits per texel, packed u32, texel 0 in bits 0-1).
 * Checked texel-for-texel against Pillow's BC7 decoder (all 64 partitions). */
static const uint32_t k_bc7_part3[64] = {
    0xAA685050u, 0x6A5A5040u, 0x5A5A4200u, 0x5450A0A8u,
    0xA5A50000u, 0xA0A05050u, 0x5555A0A0u, 0x5A5A5050u,
    0xAA550000u, 0xAA555500u, 0xAAAA5500u, 0x90909090u,
    0x94949494u, 0xA4A4A4A4u, 0xA9A59450u, 0x2A0A4250u,
    0xA5945040u, 0x0A425054u, 0xA5A5A500u, 0x55A0A0A0u,
    0xA8A85454u, 0x6A6A4040u, 0xA4A45000u, 0x1A1A0500u,
    0x0050A4A4u, 0xAAA59090u, 0x14696914u, 0x69691400u,
    0xA08585A0u, 0xAA821414u, 0x50A4A450u, 0x6A5A0200u,
    0xA9A58000u, 0x5090A0A8u, 0xA8A09050u, 0x24242424u,
    0x00AA5500u, 0x24924924u, 0x24499224u, 0x50A50A50u,
    0x500AA550u, 0xAAAA4444u, 0x66660000u, 0xA5A0A5A0u,
    0x50A050A0u, 0x69286928u, 0x44AAAA44u, 0x66666600u,
    0xAA444444u, 0x54A854A8u, 0x95809580u, 0x96969600u,
    0xA85454A8u, 0x80959580u, 0xAA141414u, 0x96960000u,
    0xAAAA1414u, 0xA05050A0u, 0xA0A5A5A0u, 0x96000000u,
    0x40804080u, 0xA9A8A9A8u, 0xAAAAAA44u, 0x2A4A5254u,
};

static const uint8_t k_bc7_anchor2[64] = {
    15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15,
    15,  2,  8,  2,  2,  8,  8, 15,  2,  8,  2,  2,  8,  8,  2,  2,
    15, 15,  6,  8,  2,  8, 15, 15,  2,  8,  2,  2,  2, 15, 15,  6,
     6,  2,  6,  8, 15, 15,  2,  2, 15, 15, 15, 15, 15,  2,  2, 15,
};

static const uint8_t k_bc7_anchor3_s1[64] = {
     3,  3, 15, 15,  8,  3, 15, 15,  8,  8,  6,  6,  6,  5,  3,  3,
     3,  3,  8, 15,  3,  3,  6, 10,  5,  8,  8,  6,  8,  5, 15, 15,
     8, 15,  3,  5,  6, 10,  8, 15, 15,  3, 15,  5, 15, 15, 15, 15,
     3, 15,  5,  5,  5,  8,  5, 10,  5, 10,  8, 13, 15, 12,  3,  3,
};

static const uint8_t k_bc7_anchor3_s2[64] = {
    15,  8,  8,  3, 15, 15,  3,  8, 15, 15, 15, 15, 15, 15, 15,  8,
    15,  8, 15,  3, 15,  8, 15,  8,  3, 15,  6, 10, 15, 15, 10,  8,
    15,  3, 15, 10, 10,  8,  9, 10,  6, 15,  8, 15,  3,  6,  6,  8,
    15,  3, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15,  3, 15, 15,  8,
};

typedef struct BitReader {
    const uint8_t *data;
    int pos;
} BitReader;

static uint32_t br_read(BitReader *br, int count) {
    uint32_t v = 0;
    for (int i = 0; i < count; i++) {
        int b = br->pos++;
        if (b < 128)
            v |= (uint32_t)((br->data[b >> 3] >> (b & 7)) & 1u) << i;
    }
    return v;
}

static uint8_t bc7_unquant(uint32_t val, int bits) {
    if (bits <= 0) return 255;
    uint32_t out = val << (8 - bits);
    return (uint8_t)(out | (out >> bits));
}

static uint8_t bc7_interp(uint8_t e0, uint8_t e1, uint32_t idx, int ibits) {
    uint32_t w = (ibits == 2) ? k_bc7_weights2[idx & 3u]
               : (ibits == 3) ? k_bc7_weights3[idx & 7u]
                              : k_bc7_weights4[idx & 15u];
    return (uint8_t)(((64u - w) * e0 + w * e1 + 32u) >> 6);
}

static void decode_bc7_block(const uint8_t *blk, uint8_t out[16][4]) {
    BitReader br = { blk, 0 };
    int mode = 0;
    while (mode < 8 && br_read(&br, 1) == 0) mode++;
    if (mode >= 8) {
        memset(out, 0, 16 * 4);
        return;
    }
    const Bc7ModeInfo *m = &k_bc7_modes[mode];
    uint32_t part = m->part_bits ? br_read(&br, m->part_bits) : 0;
    uint32_t rot = m->rot_bits ? br_read(&br, m->rot_bits) : 0;
    uint32_t idx_sel = m->idx_sel_bit ? br_read(&br, 1) : 0;
    int num_ep = m->subsets * 2;
    uint32_t r[6] = {0}, g[6] = {0}, b[6] = {0}, a[6] = {0};
    for (int i = 0; i < num_ep; i++) r[i] = br_read(&br, m->color_bits);
    for (int i = 0; i < num_ep; i++) g[i] = br_read(&br, m->color_bits);
    for (int i = 0; i < num_ep; i++) b[i] = br_read(&br, m->color_bits);
    if (m->alpha_bits) {
        for (int i = 0; i < num_ep; i++) a[i] = br_read(&br, m->alpha_bits);
    }
    uint32_t pbits[6] = {0};
    if (m->ep_pbit) {
        for (int i = 0; i < num_ep; i++) pbits[i] = br_read(&br, 1);
    } else if (m->shared_pbit) {
        for (int s = 0; s < m->subsets; s++) {
            uint32_t p = br_read(&br, 1);
            pbits[s * 2] = p;
            pbits[s * 2 + 1] = p;
        }
    }
    int cb = m->color_bits;
    int ab = m->alpha_bits;
    if (m->ep_pbit || m->shared_pbit) {
        cb++;
        if (ab) ab++;
        for (int i = 0; i < num_ep; i++) {
            r[i] = (r[i] << 1) | pbits[i];
            g[i] = (g[i] << 1) | pbits[i];
            b[i] = (b[i] << 1) | pbits[i];
            if (ab) a[i] = (a[i] << 1) | pbits[i];
        }
    }
    uint8_t er[6], eg[6], eb[6], ea[6];
    for (int i = 0; i < num_ep; i++) {
        er[i] = bc7_unquant(r[i], cb);
        eg[i] = bc7_unquant(g[i], cb);
        eb[i] = bc7_unquant(b[i], cb);
        ea[i] = ab ? bc7_unquant(a[i], ab) : 255u;
    }

    uint32_t idx1[16] = {0}, idx2[16] = {0};
    uint8_t subset[16];
    for (int i = 0; i < 16; i++) {
        if (m->subsets == 1) subset[i] = 0;
        else if (m->subsets == 2) subset[i] = (uint8_t)((k_bc7_part2[part & 63u] >> i) & 1u);
        else subset[i] = (uint8_t)((k_bc7_part3[part & 63u] >> (i * 2)) & 3u);
    }
    for (int i = 0; i < 16; i++) {
        int is_anchor = (i == 0);
        if (m->subsets == 2 && i == k_bc7_anchor2[part & 63u]) is_anchor = 1;
        if (m->subsets == 3 &&
            (i == k_bc7_anchor3_s1[part & 63u] || i == k_bc7_anchor3_s2[part & 63u]))
            is_anchor = 1;
        idx1[i] = br_read(&br, m->idx_bits - (is_anchor ? 1 : 0));
    }
    if (m->idx2_bits) {
        for (int i = 0; i < 16; i++) {
            idx2[i] = br_read(&br, m->idx2_bits - (i == 0 ? 1 : 0));
        }
    }

    for (int i = 0; i < 16; i++) {
        int s = subset[i] & 3;
        int e0 = s * 2;
        int e1 = s * 2 + 1;
        uint32_t ci, ai;
        int cb_i, ab_i;
        if (m->idx2_bits) {
            if (!idx_sel) {
                ci = idx1[i]; cb_i = m->idx_bits;
                ai = idx2[i]; ab_i = m->idx2_bits;
            } else {
                ci = idx2[i]; cb_i = m->idx2_bits;
                ai = idx1[i]; ab_i = m->idx_bits;
            }
        } else {
            ci = ai = idx1[i];
            cb_i = ab_i = m->idx_bits;
        }
        uint8_t cr = bc7_interp(er[e0], er[e1], ci, cb_i);
        uint8_t cg = bc7_interp(eg[e0], eg[e1], ci, cb_i);
        uint8_t cbv = bc7_interp(eb[e0], eb[e1], ci, cb_i);
        uint8_t ca = ab ? bc7_interp(ea[e0], ea[e1], ai, ab_i) : 255u;
        if (rot == 1) { uint8_t t = ca; ca = cr; cr = t; }
        else if (rot == 2) { uint8_t t = ca; ca = cg; cg = t; }
        else if (rot == 3) { uint8_t t = ca; ca = cbv; cbv = t; }
        out[i][0] = cr;
        out[i][1] = cg;
        out[i][2] = cbv;
        out[i][3] = ca;
    }
}

static size_t bc_expected_bytes(SrTexRepBcFormat fmt, uint32_t w, uint32_t h) {
    uint32_t bx = (w + 3u) / 4u;
    uint32_t by = (h + 3u) / 4u;
    size_t bsize = (fmt == SR_TEXREP_BC1) ? 8u : 16u;
    return (size_t)bx * (size_t)by * bsize;
}

int sr_texrep_decode_bc(
    SrTexRepBcFormat fmt,
    const uint8_t *src,
    size_t src_size,
    uint32_t width,
    uint32_t height,
    uint32_t *out_rgba) {
    if (!src || !out_rgba || !width || !height || fmt == SR_TEXREP_BC_NONE)
        return 0;
    size_t needed = bc_expected_bytes(fmt, width, height);
    if (src_size < needed) return 0;
    uint32_t bx = (width + 3u) / 4u;
    uint32_t by = (height + 3u) / 4u;
    size_t bsize = (fmt == SR_TEXREP_BC1) ? 8u : 16u;
    uint8_t blk_rgba[16][4];
    for (uint32_t ty = 0; ty < by; ty++) {
        for (uint32_t tx = 0; tx < bx; tx++) {
            const uint8_t *blk = src + ((size_t)ty * bx + tx) * bsize;
            if (fmt == SR_TEXREP_BC1) decode_bc1_color_block(blk, 1, blk_rgba);
            else if (fmt == SR_TEXREP_BC3) decode_bc3_block(blk, blk_rgba);
            else if (fmt == SR_TEXREP_BC7) decode_bc7_block(blk, blk_rgba);
            else return 0;
            for (uint32_t py = 0; py < 4u; py++) {
                uint32_t y = ty * 4u + py;
                if (y >= height) continue;
                for (uint32_t px = 0; px < 4u; px++) {
                    uint32_t x = tx * 4u + px;
                    if (x >= width) continue;
                    const uint8_t *c = blk_rgba[py * 4u + px];
                    out_rgba[(size_t)y * width + x] =
                        (uint32_t)c[0] |
                        ((uint32_t)c[1] << 8) |
                        ((uint32_t)c[2] << 16) |
                        ((uint32_t)c[3] << 24);
                }
            }
        }
    }
    return 1;
}

/* ---- DDS loader -------------------------------------------------------- */

#define FOURCC(a, b, c, d) \
    ((uint32_t)(a) | ((uint32_t)(b) << 8) | ((uint32_t)(c) << 16) | ((uint32_t)(d) << 24))

static int load_dds_memory(
    const uint8_t *buf, size_t len, int prefer_bc, int strip_alpha,
    SrTexRepDecoded *out) {
    if (len < 128 || rd_le32(buf) != FOURCC('D', 'D', 'S', ' ')) return 0;
    if (rd_le32(buf + 4) != 124u) return 0;
    uint32_t height = rd_le32(buf + 12);
    uint32_t width = rd_le32(buf + 16);
    if (!width || !height || width > 8192u || height > 8192u) return 0;

    uint32_t pf_flags = rd_le32(buf + 80);
    uint32_t fourcc = rd_le32(buf + 84);
    uint32_t rgb_bits = rd_le32(buf + 88);
    size_t data_off = 128;

    SrTexRepBcFormat bc_fmt = SR_TEXREP_BC_NONE;
    int is_rgba8 = 0;

    if ((pf_flags & 0x4u) != 0 && fourcc == FOURCC('D', 'X', '1', '0')) {
        if (len < 148) return 0;
        uint32_t dxgi = rd_le32(buf + 128);
        data_off = 148;
        switch (dxgi) {
            case 71: case 72: bc_fmt = SR_TEXREP_BC1; break; /* BC1_UNORM(_SRGB) */
            case 77: case 78: bc_fmt = SR_TEXREP_BC3; break; /* BC3_UNORM(_SRGB) */
            case 98: case 99: bc_fmt = SR_TEXREP_BC7; break; /* BC7_UNORM(_SRGB) */
            case 28: case 29: is_rgba8 = 1; break;            /* R8G8B8A8_UNORM(_SRGB) */
            default: return 0;
        }
    } else if ((pf_flags & 0x4u) != 0) {
        if (fourcc == FOURCC('D', 'X', 'T', '1')) bc_fmt = SR_TEXREP_BC1;
        else if (fourcc == FOURCC('D', 'X', 'T', '5')) bc_fmt = SR_TEXREP_BC3;
        else return 0;
    } else if ((pf_flags & 0x40u) != 0 && rgb_bits == 32u) {
        is_rgba8 = 1;
    } else {
        return 0;
    }

    size_t avail = len - data_off;
    const uint8_t *payload = buf + data_off;
    if (is_rgba8) {
        size_t need = (size_t)width * (size_t)height * 4u;
        if (avail < need) return 0;
        uint32_t *rgba = (uint32_t *)malloc(need);
        if (!rgba) return 0;
        memcpy(rgba, payload, need);
        if (strip_alpha) sr_texrep_strip_alpha(rgba, width, height);
        out->width = width;
        out->height = height;
        out->rgba = rgba;
        return 1;
    }

    size_t bc_bytes = bc_expected_bytes(bc_fmt, width, height);
    if (avail < bc_bytes) return 0;
    uint32_t *rgba = (uint32_t *)malloc((size_t)width * (size_t)height * 4u);
    if (!rgba) return 0;
    if (!sr_texrep_decode_bc(bc_fmt, payload, avail, width, height, rgba)) {
        free(rgba);
        return 0;
    }
    if (strip_alpha) sr_texrep_strip_alpha(rgba, width, height);
    out->width = width;
    out->height = height;
    out->rgba = rgba;
    if (prefer_bc && !strip_alpha && (width % 4u) == 0 && (height % 4u) == 0) {
        uint8_t *bc_copy = (uint8_t *)malloc(bc_bytes);
        if (bc_copy) {
            memcpy(bc_copy, payload, bc_bytes);
            out->bc_data = bc_copy;
            out->bc_size = bc_bytes;
            out->bc_format = bc_fmt;
        }
    }
    return 1;
}

/* ---- KTX2 v2.0 loader -------------------------------------------------- */

static const uint8_t k_ktx2_magic[12] = {
    0xAB, 0x4B, 0x54, 0x58, 0x20, 0x32, 0x30, 0xBB, 0x0D, 0x0A, 0x1A, 0x0A
};

static int load_ktx2_memory(
    const char *path, const uint8_t *buf, size_t len,
    int prefer_bc, int strip_alpha, SrTexRepDecoded *out) {
#ifdef SR_HAVE_LIBKTX
    (void)buf;
    (void)len;
    ktxTexture2 *ktx = NULL;
    if (ktxTexture2_CreateFromNamedFile(
            path, KTX_TEXTURE_CREATE_LOAD_IMAGE_DATA_BIT, &ktx) != KTX_SUCCESS) {
        return 0;
    }
    if (ktxTexture2_NeedsTranscoding(ktx)) {
        ktx_transcode_fmt_e tf = (prefer_bc && !strip_alpha &&
                                  (ktx->baseWidth % 4u) == 0 &&
                                  (ktx->baseHeight % 4u) == 0)
            ? KTX_TTF_BC7_RGBA : KTX_TTF_RGBA32;
        if (ktxTexture2_TranscodeBasis(ktx, tf, 0) != KTX_SUCCESS) {
            ktxTexture_Destroy(ktxTexture(ktx));
            return 0;
        }
    }
    uint32_t w = ktx->baseWidth;
    uint32_t h = ktx->baseHeight;
    ktx_size_t off = 0;
    if (ktxTexture_GetImageOffset(ktxTexture(ktx), 0, 0, 0, &off) != KTX_SUCCESS) {
        ktxTexture_Destroy(ktxTexture(ktx));
        return 0;
    }
    const uint8_t *level0 = ktxTexture_GetData(ktxTexture(ktx)) + off;
    size_t lsize = (size_t)ktxTexture_GetImageSize(ktxTexture(ktx), 0);
    SrTexRepBcFormat bc_fmt = SR_TEXREP_BC_NONE;
    if (ktx->vkFormat == 133u || ktx->vkFormat == 134u) bc_fmt = SR_TEXREP_BC1;
    else if (ktx->vkFormat == 137u || ktx->vkFormat == 138u) bc_fmt = SR_TEXREP_BC3;
    else if (ktx->vkFormat == 145u || ktx->vkFormat == 146u) bc_fmt = SR_TEXREP_BC7;

    int ok = 0;
    if (bc_fmt != SR_TEXREP_BC_NONE) {
        uint32_t *rgba = (uint32_t *)malloc((size_t)w * (size_t)h * 4u);
        if (rgba && sr_texrep_decode_bc(bc_fmt, level0, lsize, w, h, rgba)) {
            if (strip_alpha) sr_texrep_strip_alpha(rgba, w, h);
            out->width = w; out->height = h; out->rgba = rgba;
            if (prefer_bc && !strip_alpha && (w % 4u) == 0 && (h % 4u) == 0) {
                uint8_t *bc = (uint8_t *)malloc(lsize);
                if (bc) {
                    memcpy(bc, level0, lsize);
                    out->bc_data = bc; out->bc_size = lsize; out->bc_format = bc_fmt;
                }
            }
            ok = 1;
        } else {
            free(rgba);
        }
    } else if (ktx->vkFormat == 37u || ktx->vkFormat == 43u) {
        size_t need = (size_t)w * (size_t)h * 4u;
        if (lsize >= need) {
            uint32_t *rgba = (uint32_t *)malloc(need);
            if (rgba) {
                memcpy(rgba, level0, need);
                if (strip_alpha) sr_texrep_strip_alpha(rgba, w, h);
                out->width = w; out->height = h; out->rgba = rgba;
                ok = 1;
            }
        }
    }
    ktxTexture_Destroy(ktxTexture(ktx));
    return ok;
#else
    /* Built-in KTX2 v2.0 uncompressed loader (RGBA8, BC1, BC3, BC7). */
    if (len < 104 || memcmp(buf, k_ktx2_magic, 12) != 0) return 0;
    uint32_t vk_format = rd_le32(buf + 12);
    uint32_t width = rd_le32(buf + 20);
    uint32_t height = rd_le32(buf + 24);
    uint32_t level_count = rd_le32(buf + 40);
    uint32_t supercomp = rd_le32(buf + 44);
    if (!width || !height || width > 8192u || height > 8192u) return 0;
    if (level_count == 0) level_count = 1;
    if (supercomp != 0u) {
        static int s_warned_basisu = 0;
        if (!s_warned_basisu) {
            fprintf(stderr, "texrep: KTX2 supercompression (%u) requires libktx (%s)\n",
                    supercomp, path);
            s_warned_basisu = 1;
        }
        return 0;
    }
    /* Level 0 index entry starts at byte 80 (24 bytes: offset, length, uncompLength). */
    uint64_t l_off = rd_le64(buf + 80);
    uint64_t l_len = rd_le64(buf + 88);
    if (l_off > len || l_len > len - l_off) return 0;
    const uint8_t *payload = buf + l_off;
    size_t avail = (size_t)l_len;

    SrTexRepBcFormat bc_fmt = SR_TEXREP_BC_NONE;
    switch (vk_format) {
        case 37u: case 43u: { /* R8G8B8A8_UNORM / SRGB */
            size_t need = (size_t)width * (size_t)height * 4u;
            if (avail < need) return 0;
            uint32_t *rgba = (uint32_t *)malloc(need);
            if (!rgba) return 0;
            memcpy(rgba, payload, need);
            if (strip_alpha) sr_texrep_strip_alpha(rgba, width, height);
            out->width = width;
            out->height = height;
            out->rgba = rgba;
            return 1;
        }
        case 133u: case 134u: bc_fmt = SR_TEXREP_BC1; break;
        case 137u: case 138u: bc_fmt = SR_TEXREP_BC3; break;
        case 145u: case 146u: bc_fmt = SR_TEXREP_BC7; break;
        default: return 0;
    }

    size_t bc_bytes = bc_expected_bytes(bc_fmt, width, height);
    if (avail < bc_bytes) return 0;
    uint32_t *rgba = (uint32_t *)malloc((size_t)width * (size_t)height * 4u);
    if (!rgba) return 0;
    if (!sr_texrep_decode_bc(bc_fmt, payload, avail, width, height, rgba)) {
        free(rgba);
        return 0;
    }
    if (strip_alpha) sr_texrep_strip_alpha(rgba, width, height);
    out->width = width;
    out->height = height;
    out->rgba = rgba;
    if (prefer_bc && !strip_alpha && (width % 4u) == 0 && (height % 4u) == 0) {
        uint8_t *bc_copy = (uint8_t *)malloc(bc_bytes);
        if (bc_copy) {
            memcpy(bc_copy, payload, bc_bytes);
            out->bc_data = bc_copy;
            out->bc_size = bc_bytes;
            out->bc_format = bc_fmt;
        }
    }
    return 1;
#endif
}

/* ---- Entry point ------------------------------------------------------- */

int sr_texrep_load_file(
    const char *path,
    int prefer_bc,
    int strip_alpha,
    SrTexRepDecoded *out) {
    if (!path || !out) return 0;
    memset(out, 0, sizeof(*out));
    size_t len = 0;
    uint8_t *buf = read_entire_file(path, &len);
    if (!buf) return 0;

    int ok = 0;
    if (has_ext_ci(path, ".dds") || (len >= 4 && rd_le32(buf) == FOURCC('D', 'D', 'S', ' '))) {
        ok = load_dds_memory(buf, len, prefer_bc, strip_alpha, out);
    } else if (has_ext_ci(path, ".ktx2") ||
               (len >= 12 && memcmp(buf, k_ktx2_magic, 12) == 0)) {
        ok = load_ktx2_memory(path, buf, len, prefer_bc, strip_alpha, out);
    } else {
        int w = 0, h = 0, comp = 0;
        stbi_uc *px = stbi_load_from_memory(buf, (int)len, &w, &h, &comp, 4);
        if (px && w > 0 && h > 0) {
            size_t bytes = (size_t)w * (size_t)h * 4u;
            uint32_t *rgba = (uint32_t *)malloc(bytes);
            if (rgba) {
                memcpy(rgba, px, bytes);
                if (strip_alpha) sr_texrep_strip_alpha(rgba, (uint32_t)w, (uint32_t)h);
                out->width = (uint32_t)w;
                out->height = (uint32_t)h;
                out->rgba = rgba;
                ok = 1;
            }
        }
        if (px) stbi_image_free(px);
    }

    free(buf);
    return ok;
}
