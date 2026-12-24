/* Unit tests for the hash-keyed texture replacement / dump pipeline (src/rt/texrep*.c).
 * Synthetic data only: textures are generated in a private guest-RAM buffer. */

#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#include "recomp.h"
#include "texrep.h"
#include "texrep_loader.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <direct.h>
#include <io.h>
#include <process.h>
#define test_mkdir(p) _mkdir(p)
#else
#include <sys/stat.h>
#include <unistd.h>
#define test_mkdir(p) mkdir((p), 0755)
#endif

/* ---- Runtime stubs (texrep.c links against these in the real build) ---- */

#define TEST_RAM_BYTES 0x00200000u
uint8_t *g_mem;
uint8_t g_scratchpad[0x4000];
int g_sr_gpu_vram_read_watch;
int g_sr_gpu_vram_write_watch;
void sr_gpu_vram_read(uint32_t addr, uint32_t bytes) { (void)addr; (void)bytes; }
void sr_gpu_vram_dirty(uint32_t addr, uint32_t bytes) { (void)addr; (void)bytes; }
void sr_gpu_vram_prepare_write(uint32_t addr, uint32_t bytes) { (void)addr; (void)bytes; }
void sr_oor(uint32_t a, uint32_t v, int store) { (void)a; (void)v; (void)store; }

static GeState s_ge;
static unsigned s_decode_calls;

/* Dump path decodes the bound texture; a flat colour is enough to check the PNG plumbing. */
void ge_decode_tex_rgba(uint32_t *out) {
    s_decode_calls++;
    size_t n = (size_t)s_ge.tex_w * (size_t)s_ge.tex_h;
    for (size_t i = 0; i < n; i++) out[i] = 0x80402010u;
}

/* ---- Helpers ----------------------------------------------------------- */

static int s_failures;
#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            fprintf(stderr, "texrep_test:%d: CHECK(%s) failed\n", __LINE__, #cond); \
            s_failures++;                                                    \
        }                                                                    \
    } while (0)

#define TEX_ADDR 0x08100000u
#define CLUT_TEX_ADDR 0x08140000u

static uint8_t *guest(uint32_t addr) { return g_mem + (addr - SR_RAM_BASE); }

static void bind_rgba_texture(uint32_t w, uint32_t h, uint32_t bufw) {
    memset(&s_ge, 0, sizeof(s_ge));
    s_ge.tex_enable = 1;
    s_ge.tex_addr = TEX_ADDR;
    s_ge.tex_fmt = 3; /* 8888 */
    s_ge.tex_w = (int)w;
    s_ge.tex_h = (int)h;
    s_ge.tex_bufw = bufw;
}

static void fill_texture(uint32_t w, uint32_t h, uint32_t bufw, uint32_t seed) {
    uint32_t *px = (uint32_t *)guest(TEX_ADDR);
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < bufw; x++)
            px[y * bufw + x] = (x < w) ? (seed ^ (x * 2654435761u) ^ (y << 16)) : 0xDEADBEEFu;
}

static void join(char *out, size_t n, const char *dir, const char *name) {
    snprintf(out, n, "%s/%s", dir, name);
}

static int file_exists(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    fclose(f);
    return 1;
}

static int make_temp_dir(char *out, size_t n) {
#ifdef _WIN32
    const char *base = getenv("TEMP");
    if (!base) base = ".";
    for (int i = 0; i < 1000; i++) {
        snprintf(out, n, "%s\\texrep_test_%d_%d", base, (int)_getpid(), i);
        if (test_mkdir(out) == 0) return 1;
    }
    return 0;
#else
    const char *base = getenv("TMPDIR");
    if (!base || !base[0]) base = "/tmp";
    snprintf(out, n, "%s/texrep_test_XXXXXX", base);
    return mkdtemp(out) != NULL;
#endif
}

/* ---- Tests ------------------------------------------------------------- */

static void test_key_format(void) {
    SrTexRepKey k;
    memset(&k, 0, sizeof(k));
    k.tex_hash = 0x0123456789abcdefull;
    k.clut_hash = 0;
    k.fmt = 5;
    k.width = 256;
    k.height = 128;
    char buf[96];
    CHECK(sr_texrep_format_key(&k, buf, sizeof(buf)));
    CHECK(strcmp(buf, "0123456789abcdef_0000000000000000_t8_256x128") == 0);
    CHECK(strcmp(sr_texrep_fmt_name(0), "5650") == 0);
    CHECK(strcmp(sr_texrep_fmt_name(10), "dxt5") == 0);
    CHECK(!sr_texrep_format_key(&k, buf, 16));
}

static void test_compute_key(void) {
    SrTexRepKey a, b;
    bind_rgba_texture(16, 16, 32);
    fill_texture(16, 16, 32, 0x11111111u);
    CHECK(sr_texrep_compute_key(&s_ge, &a));
    CHECK(sr_texrep_compute_key(&s_ge, &b));
    CHECK(memcmp(&a, &b, sizeof(a)) == 0);
    CHECK(a.clut_hash == 0);
    CHECK(a.orig_has_alpha == 1);
    CHECK(a.width == 16 && a.height == 16 && a.fmt == 3);

    /* Bytes beyond the bound width (atlas neighbours) must not change the key. */
    ((uint32_t *)guest(TEX_ADDR))[5 * 32 + 20] = 0x12345678u;
    CHECK(sr_texrep_compute_key(&s_ge, &b));
    CHECK(a.tex_hash == b.tex_hash);

    /* A texel inside the rectangle must. */
    ((uint32_t *)guest(TEX_ADDR))[5 * 32 + 3] ^= 1u;
    CHECK(sr_texrep_compute_key(&s_ge, &b));
    CHECK(a.tex_hash != b.tex_hash);

    /* 565 has no alpha. */
    bind_rgba_texture(16, 16, 32);
    s_ge.tex_fmt = 0;
    CHECK(sr_texrep_compute_key(&s_ge, &b));
    CHECK(b.orig_has_alpha == 0);

    /* Swizzle flag is part of the key. */
    bind_rgba_texture(16, 16, 16);
    CHECK(sr_texrep_compute_key(&s_ge, &a));
    s_ge.tex_swizzle = 1;
    CHECK(sr_texrep_compute_key(&s_ge, &b));
    CHECK(a.tex_hash != b.tex_hash);
    CHECK(b.swizzle == 1);

    /* Out-of-range sizes are rejected. */
    bind_rgba_texture(1024, 16, 1024);
    CHECK(!sr_texrep_compute_key(&s_ge, &a));
}

static void test_clut_key(void) {
    SrTexRepKey a, b;
    memset(&s_ge, 0, sizeof(s_ge));
    s_ge.tex_enable = 1;
    s_ge.tex_addr = CLUT_TEX_ADDR;
    s_ge.tex_fmt = 5; /* T8 */
    s_ge.tex_w = 32;
    s_ge.tex_h = 32;
    s_ge.tex_bufw = 32;
    s_ge.clut_fmt = 3u | (0xFFu << 8); /* 8888 entries, mask 0xff */
    for (uint32_t i = 0; i < 32u * 32u; i++) guest(CLUT_TEX_ADDR)[i] = (uint8_t)(i * 7u);
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = 0xFF000000u | (i * 0x010101u);
        memcpy(&s_ge.clutram[i * 4u], &c, 4);
    }
    CHECK(sr_texrep_compute_key(&s_ge, &a));
    CHECK(a.clut_hash != 0);
    CHECK(a.fmt == 5);

    /* Palette swap: same texels, new CLUT hash. */
    s_ge.clutram[40] ^= 0xFFu;
    CHECK(sr_texrep_compute_key(&s_ge, &b));
    CHECK(a.tex_hash == b.tex_hash);
    CHECK(a.clut_hash != b.clut_hash);

    /* 5650 palette entries: no alpha. */
    s_ge.clut_fmt = 0u | (0xFFu << 8);
    CHECK(sr_texrep_compute_key(&s_ge, &b));
    CHECK(b.orig_has_alpha == 0);
}

static int write_flat_png(const char *path, uint32_t w, uint32_t h, uint32_t rgba) {
    uint32_t *px = (uint32_t *)malloc((size_t)w * h * 4u);
    if (!px) return 0;
    for (size_t i = 0; i < (size_t)w * h; i++) px[i] = rgba;
    int ok = sr_texrep_write_png(path, px, w, h);
    free(px);
    return ok;
}

static void test_pack_replacement(const char *root) {
    char pack[1024], path[1200], kstr[96];
    join(pack, sizeof(pack), root, "pack");
    CHECK(test_mkdir(pack) == 0);

    bind_rgba_texture(16, 16, 16);
    fill_texture(16, 16, 16, 0x2222u);
    SrTexRepKey key;
    CHECK(sr_texrep_compute_key(&s_ge, &key));
    CHECK(sr_texrep_format_key(&key, kstr, sizeof(kstr)));
    snprintf(path, sizeof(path), "%s/%s.png", pack, kstr);
    CHECK(write_flat_png(path, 32, 32, 0x80FF00FFu)); /* magenta, half alpha */

    /* An unrelated file must be ignored. */
    snprintf(path, sizeof(path), "%s/readme.txt", pack);
    FILE *f = fopen(path, "wb");
    if (f) { fputs("x", f); fclose(f); }

    CHECK(sr_texrep_configure_for_test(NULL, pack, 0));
    CHECK(g_sr_texrep_active);
    const SrTexRepImage *img = sr_texrep_resolve(&s_ge, 1);
    CHECK(img != NULL);
    if (img) {
        CHECK(img->width == 32 && img->height == 32);
        CHECK(img->rgba && img->rgba[0] == 0x80FF00FFu); /* 8888 keeps alpha */
        CHECK(img->rgba && img->rgba[32 * 32 - 1] == 0x80FF00FFu);
    }
    CHECK(texrep_lookup(&key) == img);

    /* Cache: same epoch is a fast hit, a new epoch revalidates by rehashing. */
    SrTexRepStats st0, st1;
    sr_texrep_get_stats(&st0);
    CHECK(sr_texrep_resolve(&s_ge, 2) == img);
    sr_texrep_get_stats(&st1);
    CHECK(st1.fast_hits == st0.fast_hits + 1);
    CHECK(st1.full_hashes == st0.full_hashes);

    sr_texrep_on_texflush();
    CHECK(sr_texrep_resolve(&s_ge, 3) == img);
    sr_texrep_get_stats(&st0);
    CHECK(st0.full_hashes == st1.full_hashes + 1);
    CHECK(st0.revalidated == st1.revalidated + 1);

    /* New contents after a flush: key changes, replacement no longer applies. */
    sr_texrep_on_texflush();
    ((uint32_t *)guest(TEX_ADDR))[0] ^= 0x01010101u;
    CHECK(sr_texrep_resolve(&s_ge, 4) == NULL);
    ((uint32_t *)guest(TEX_ADDR))[0] ^= 0x01010101u;

    /* Dirty range (DMA / block transfer) forces a rehash inside the same epoch. */
    CHECK(sr_texrep_resolve(&s_ge, 5) == NULL); /* stale slot still cached for this epoch */
    sr_texrep_invalidate_range(TEX_ADDR, 4);
    CHECK(sr_texrep_resolve(&s_ge, 6) == img);

    /* VRAM textures are skipped before hashing by default. */
    sr_texrep_get_stats(&st0);
    s_ge.tex_addr = 0x04100000u;
    CHECK(sr_texrep_resolve(&s_ge, 7) == NULL);
    sr_texrep_get_stats(&st1);
    CHECK(st1.vram_skipped == st0.vram_skipped + 1);
    CHECK(st1.full_hashes == st0.full_hashes);
    s_ge.tex_addr = TEX_ADDR;

    /* Disabled texturing never resolves. */
    s_ge.tex_enable = 0;
    CHECK(sr_texrep_resolve(&s_ge, 8) == NULL);
    s_ge.tex_enable = 1;

    sr_texrep_reset_for_test();
    CHECK(!g_sr_texrep_active);
    CHECK(sr_texrep_resolve(&s_ge, 9) == NULL);
}

static void test_wildcard_and_alpha(const char *root) {
    char pack[1024], path[1200];
    join(pack, sizeof(pack), root, "pack_wc");
    CHECK(test_mkdir(pack) == 0);

    memset(&s_ge, 0, sizeof(s_ge));
    s_ge.tex_enable = 1;
    s_ge.tex_addr = CLUT_TEX_ADDR;
    s_ge.tex_fmt = 4; /* T4 */
    s_ge.tex_w = 16;
    s_ge.tex_h = 16;
    s_ge.tex_bufw = 32;
    s_ge.clut_fmt = 0u | (0x0Fu << 8); /* 5650 palette: no alpha */
    for (uint32_t i = 0; i < 128; i++) guest(CLUT_TEX_ADDR)[i] = (uint8_t)(i * 13u);
    SrTexRepKey key;
    CHECK(sr_texrep_compute_key(&s_ge, &key));
    CHECK(key.clut_hash != 0 && key.orig_has_alpha == 0);

    /* "any CLUT" file: cluthash 0000... */
    SrTexRepKey wc = key;
    wc.clut_hash = 0;
    char kstr[96];
    CHECK(sr_texrep_format_key(&wc, kstr, sizeof(kstr)));
    snprintf(path, sizeof(path), "%s/%s.png", pack, kstr);
    CHECK(write_flat_png(path, 64, 64, 0x00FF00FFu)); /* alpha 0 in the file */

    CHECK(sr_texrep_configure_for_test(NULL, pack, 0));
    const SrTexRepImage *img = sr_texrep_resolve(&s_ge, 1);
    CHECK(img != NULL);
    if (img) {
        CHECK(img->width == 64);
        CHECK(img->rgba[0] == 0xFFFF00FFu); /* alpha forced opaque: original has none */
    }

    /* A different palette still matches the wildcard. */
    s_ge.clutram[2] ^= 0xFFu;
    s_ge.clut_gen++;
    CHECK(sr_texrep_resolve(&s_ge, 2) == img);
    sr_texrep_reset_for_test();
}

static void test_dump(const char *root) {
    char dump[1024], path[1200], kstr[96];
    join(dump, sizeof(dump), root, "dump/nested");
    CHECK(sr_texrep_configure_for_test(dump, NULL, 0));
    CHECK(g_sr_texrep_active);

    bind_rgba_texture(8, 8, 8);
    fill_texture(8, 8, 8, 0x3333u);
    SrTexRepKey key;
    CHECK(sr_texrep_compute_key(&s_ge, &key));
    CHECK(sr_texrep_format_key(&key, kstr, sizeof(kstr)));

    s_decode_calls = 0;
    CHECK(sr_texrep_resolve(&s_ge, 10) == NULL);
    CHECK(sr_texrep_resolve(&s_ge, 11) == NULL);
    sr_texrep_on_texflush();
    CHECK(sr_texrep_resolve(&s_ge, 12) == NULL);
    CHECK(s_decode_calls == 1); /* written once */

    snprintf(path, sizeof(path), "%s/%s.png", dump, kstr);
    CHECK(file_exists(path));
    SrTexRepDecoded dec;
    CHECK(sr_texrep_load_file(path, 0, 0, &dec));
    CHECK(dec.width == 8 && dec.height == 8);
    CHECK(dec.rgba && dec.rgba[0] == 0x80402010u);
    sr_texrep_decoded_free(&dec);

    sr_texrep_flush_index();
    snprintf(path, sizeof(path), "%s/index.tsv", dump);
    FILE *f = fopen(path, "rb");
    CHECK(f != NULL);
    if (f) {
        char line[256], expect[256];
        CHECK(fgets(line, sizeof(line), f) != NULL);
        CHECK(strcmp(line, "key\tfirst_present\tdraw_count\tlast_present\tsrc_size\taddr\n") == 0);
        CHECK(fgets(line, sizeof(line), f) != NULL);
        snprintf(expect, sizeof(expect), "%s\t10\t3\t12\t8x8\t%08x\n", kstr,
                 (unsigned)SR_PHYS(s_ge.tex_addr));
        CHECK(strcmp(line, expect) == 0);
        CHECK(fgets(line, sizeof(line), f) == NULL);
        fclose(f);
    }
    sr_texrep_reset_for_test();
}

static void test_bc_and_containers(const char *root) {
    /* BC1: c0 = red (0xF800), c1 = blue (0x001F), all indices 0 -> red; index 1 -> blue. */
    uint8_t bc1[8] = { 0x00, 0xF8, 0x1F, 0x00, 0x00, 0x00, 0x00, 0x00 };
    uint32_t px[16];
    CHECK(sr_texrep_decode_bc(SR_TEXREP_BC1, bc1, sizeof(bc1), 4, 4, px));
    CHECK(px[0] == 0xFF0000FFu && px[15] == 0xFF0000FFu);
    bc1[4] = 0x01; /* texel 0 -> index 1 */
    CHECK(sr_texrep_decode_bc(SR_TEXREP_BC1, bc1, sizeof(bc1), 4, 4, px));
    CHECK(px[0] == 0xFFFF0000u && px[1] == 0xFF0000FFu);
    CHECK(!sr_texrep_decode_bc(SR_TEXREP_BC1, bc1, 4, 4, 4, px)); /* short payload */

    /* BC3: alpha endpoints 255/0, all alpha indices 1 -> alpha 0; colour block as above. */
    uint8_t bc3[16] = { 0xFF, 0x00, 0x49, 0x92, 0x24, 0x49, 0x92, 0x24,
                        0x00, 0xF8, 0x1F, 0x00, 0x00, 0x00, 0x00, 0x00 };
    CHECK(sr_texrep_decode_bc(SR_TEXREP_BC3, bc3, sizeof(bc3), 4, 4, px));
    CHECK((px[0] & 0x00FFFFFFu) == 0x0000FFu && (px[0] >> 24) == 0x00u);

    /* BC7 mode 6 with both endpoints white (all bits 1 after the mode bit) -> opaque white. */
    uint8_t bc7[16];
    memset(bc7, 0xFF, sizeof(bc7));
    bc7[0] = 0x40 | 0x80; /* mode 6 = bit 6 set, bits 0..5 clear; bit 7 = first R bit */
    CHECK(sr_texrep_decode_bc(SR_TEXREP_BC7, bc7, sizeof(bc7), 4, 4, px));
    CHECK(px[0] == 0xFFFFFFFFu && px[15] == 0xFFFFFFFFu);

    /* BC7 mode 2 (three subsets, 6 partition bits): endpoint 0 of subset s is pure red,
     * green or blue and every index is 0, so each texel shows which subset it is in.
     * Partition 40's map was cross-checked against an independent BC7 decoder. */
    {
        uint8_t m2[16];
        memset(m2, 0, sizeof(m2));
        int pos = 0;
#define PUT_BITS(v, n)                                                       \
        do {                                                                 \
            for (int bi_ = 0; bi_ < (n); bi_++, pos++)                       \
                if (((uint32_t)(v) >> bi_) & 1u) m2[pos >> 3] |= (uint8_t)(1u << (pos & 7)); \
        } while (0)
        static const uint32_t ep_r[6] = { 31, 0, 0, 0, 0, 0 };
        static const uint32_t ep_g[6] = { 0, 0, 31, 0, 0, 0 };
        static const uint32_t ep_b[6] = { 0, 0, 0, 0, 31, 0 };
        PUT_BITS(4u, 3);  /* mode 2 */
        PUT_BITS(40u, 6); /* partition */
        for (int i = 0; i < 6; i++) PUT_BITS(ep_r[i], 5);
        for (int i = 0; i < 6; i++) PUT_BITS(ep_g[i], 5);
        for (int i = 0; i < 6; i++) PUT_BITS(ep_b[i], 5);
#undef PUT_BITS
        CHECK(sr_texrep_decode_bc(SR_TEXREP_BC7, m2, sizeof(m2), 4, 4, px));
        uint32_t map = 0;
        for (int i = 0; i < 16; i++) {
            uint32_t c = px[i];
            uint32_t subset = (c & 0xFFu) > 128u ? 0u : ((c >> 8) & 0xFFu) > 128u ? 1u : 2u;
            map |= subset << (2 * i);
        }
        CHECK(map == 0x500AA550u);
    }

    /* DDS (legacy DXT1 FourCC), 4x4. */
    char path[1200];
    join(path, sizeof(path), root, "t.dds");
    uint8_t dds[128 + 8];
    memset(dds, 0, sizeof(dds));
    memcpy(dds, "DDS ", 4);
    dds[4] = 124;
    dds[12] = 4; /* height */
    dds[16] = 4; /* width */
    dds[80] = 0x04; /* DDPF_FOURCC */
    memcpy(dds + 84, "DXT1", 4);
    memcpy(dds + 128, bc1, 8);
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    if (f) { fwrite(dds, 1, sizeof(dds), f); fclose(f); }
    SrTexRepDecoded dec;
    CHECK(sr_texrep_load_file(path, 1, 0, &dec));
    CHECK(dec.width == 4 && dec.height == 4);
    CHECK(dec.rgba && dec.rgba[0] == 0xFFFF0000u);
    CHECK(dec.bc_format == SR_TEXREP_BC1 && dec.bc_size == 8);
    sr_texrep_decoded_free(&dec);
    CHECK(sr_texrep_load_file(path, 1, 1, &dec)); /* strip alpha: no raw BC kept */
    CHECK(dec.bc_data == NULL);
    sr_texrep_decoded_free(&dec);

#ifndef SR_HAVE_LIBKTX
    /* KTX2, uncompressed R8G8B8A8_UNORM 2x2, one level. */
    static const uint8_t magic[12] = {
        0xAB, 0x4B, 0x54, 0x58, 0x20, 0x32, 0x30, 0xBB, 0x0D, 0x0A, 0x1A, 0x0A };
    uint8_t ktx[104 + 16];
    memset(ktx, 0, sizeof(ktx));
    memcpy(ktx, magic, 12);
    ktx[12] = 37;  /* vkFormat */
    ktx[16] = 1;   /* typeSize */
    ktx[20] = 2;   /* width */
    ktx[24] = 2;   /* height */
    ktx[36] = 1;   /* faceCount */
    ktx[40] = 1;   /* levelCount */
    ktx[80] = 104; /* level 0 byteOffset */
    ktx[88] = 16;  /* level 0 byteLength */
    ktx[96] = 16;  /* uncompressedByteLength */
    for (int i = 0; i < 16; i += 4) {
        ktx[104 + i] = 0x11; ktx[105 + i] = 0x22; ktx[106 + i] = 0x33; ktx[107 + i] = 0x44;
    }
    join(path, sizeof(path), root, "t.ktx2");
    f = fopen(path, "wb");
    CHECK(f != NULL);
    if (f) { fwrite(ktx, 1, sizeof(ktx), f); fclose(f); }
    CHECK(sr_texrep_load_file(path, 0, 0, &dec));
    CHECK(dec.width == 2 && dec.height == 2);
    CHECK(dec.rgba && dec.rgba[3] == 0x44332211u);
    sr_texrep_decoded_free(&dec);
#endif

    /* Garbage is rejected. */
    join(path, sizeof(path), root, "bad.png");
    f = fopen(path, "wb");
    if (f) { fputs("not a png", f); fclose(f); }
    CHECK(!sr_texrep_load_file(path, 0, 0, &dec));
}

static void test_priority_and_manifest(const char *root) {
    char pack[1024], path[1200], kstr[96];
    join(pack, sizeof(pack), root, "pack_prio");
    CHECK(test_mkdir(pack) == 0);
    bind_rgba_texture(4, 4, 4);
    fill_texture(4, 4, 4, 0x4444u);
    SrTexRepKey key;
    CHECK(sr_texrep_compute_key(&s_ge, &key));
    CHECK(sr_texrep_format_key(&key, kstr, sizeof(kstr)));

    /* PNG next to a DDS with the same key: the DDS wins (priority ktx2 > dds > png). */
    snprintf(path, sizeof(path), "%s/%s.png", pack, kstr);
    CHECK(write_flat_png(path, 4, 4, 0xFF00FF00u));
    uint8_t dds[128 + 8];
    memset(dds, 0, sizeof(dds));
    memcpy(dds, "DDS ", 4);
    dds[4] = 124; dds[12] = 4; dds[16] = 4; dds[80] = 0x04;
    memcpy(dds + 84, "DXT1", 4);
    dds[129] = 0xF8; /* red */
    snprintf(path, sizeof(path), "%s/%s.dds", pack, kstr);
    FILE *f = fopen(path, "wb");
    if (f) { fwrite(dds, 1, sizeof(dds), f); fclose(f); }
    CHECK(sr_texrep_configure_for_test(NULL, pack, 0));
    const SrTexRepImage *img = sr_texrep_resolve(&s_ge, 1);
    CHECK(img && img->rgba[0] == 0xFF0000FFu);
    sr_texrep_reset_for_test();

    /* pack.json "entries" maps a key to any relative path (built packs use subfolders). */
    char sub[1100];
    snprintf(sub, sizeof(sub), "%s/pack_manifest", root);
    CHECK(test_mkdir(sub) == 0);
    snprintf(path, sizeof(path), "%s/pack_manifest/tex", root);
    CHECK(test_mkdir(path) == 0);
    snprintf(path, sizeof(path), "%s/pack_manifest/tex/a.png", root);
    CHECK(write_flat_png(path, 8, 8, 0xFFFFFFFFu));
    snprintf(path, sizeof(path), "%s/pack_manifest/pack.json", root);
    f = fopen(path, "wb");
    if (f) {
        fprintf(f, "{\n  \"format\": \"mga-texpack-v1\",\n  \"entries\": {\"%s\": \"tex/a.png\"}\n}\n", kstr);
        fclose(f);
    }
    CHECK(sr_texrep_configure_for_test(NULL, sub, 0));
    img = sr_texrep_resolve(&s_ge, 1);
    CHECK(img && img->width == 8 && img->rgba[0] == 0xFFFFFFFFu);
    sr_texrep_reset_for_test();
}


/* ---- P1.2-T9: sampled-reach (UV-bounded) keys -------------------------- */

static void put_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

/* XXH3(le32 w, h, fmt, swizzle || bytes): the bounded-key formula offline tools reproduce. */
static uint64_t expected_tex_hash(uint32_t w, uint32_t h, uint32_t fmt, uint32_t swz,
                                  const uint8_t *bytes, size_t n) {
    uint8_t *buf = (uint8_t *)malloc(16u + n);
    if (!buf) return 0;
    put_le32(buf + 0, w);
    put_le32(buf + 4, h);
    put_le32(buf + 8, fmt);
    put_le32(buf + 12, swz);
    memcpy(buf + 16, bytes, n);
    uint64_t hsh = sr_texrep_xxh3_64(buf, 16u + n);
    free(buf);
    return hsh;
}

static void test_reach_keys(const char *root) {
    SrTexRepKey full0, a, b;
    sr_texrep_reset_for_test();

    /* No --texdump/--texpack: reach notes are ignored. */
    bind_rgba_texture(64, 64, 64);
    fill_texture(64, 64, 64, 0x5151u);
    sr_texrep_note_reach(&s_ge, 30, 20);
    CHECK(sr_texrep_compute_key(&s_ge, &a));
    CHECK(a.width == 64 && a.height == 64);

    char dump[1024];
    join(dump, sizeof(dump), root, "dump_reach_keys");
    CHECK(sr_texrep_configure_for_test(dump, NULL, 0));
    CHECK(sr_texrep_compute_key(&s_ge, &full0)); /* no reach recorded yet: full size */
    CHECK(full0.width == 64 && full0.height == 64);
    CHECK(full0.src_width == 64 && full0.src_height == 64);

    /* 30x20 is rounded up to whole 16-byte x 8-row blocks: 32bpp -> 4 texels, so 32x24. */
    uint32_t gen0 = sr_texrep_reach_generation();
    sr_texrep_note_reach(&s_ge, 30, 20);
    CHECK(sr_texrep_reach_generation() != gen0);
    CHECK(!sr_texrep_reach_is_full(&s_ge));
    CHECK(sr_texrep_compute_key(&s_ge, &a));
    CHECK(a.width == 32 && a.height == 24);
    CHECK(a.src_width == 64 && a.src_height == 64);
    char kstr[96];
    CHECK(sr_texrep_format_key(&a, kstr, sizeof(kstr)));
    CHECK(strstr(kstr, "_8888_32x24") != NULL);

    /* Texels outside the reach (the spare rows/columns of the texture) do not matter... */
    uint32_t *px = (uint32_t *)guest(TEX_ADDR);
    px[40 * 64 + 5] ^= 0xFFu;  /* row 40 */
    px[3 * 64 + 50] ^= 0xFFu;  /* column 50 */
    CHECK(sr_texrep_compute_key(&s_ge, &b));
    CHECK(b.tex_hash == a.tex_hash);
    SrTexRepKey full1;
    CHECK(sr_texrep_compute_full_key(&s_ge, &full1));
    CHECK(full1.tex_hash != full0.tex_hash); /* ...but they did for the full-size key */
    CHECK(full1.width == 64 && full1.height == 64);
    /* ...and texels inside do. */
    px[23 * 64 + 31] ^= 1u;
    CHECK(sr_texrep_compute_key(&s_ge, &b));
    CHECK(b.tex_hash != a.tex_hash);
    px[23 * 64 + 31] ^= 1u;

    /* Smaller draws never shrink the reach; larger ones grow it. */
    gen0 = sr_texrep_reach_generation();
    sr_texrep_note_reach(&s_ge, 8, 8);
    CHECK(sr_texrep_reach_generation() == gen0);
    SrTexRepStats st0, st1;
    sr_texrep_get_stats(&st0);
    sr_texrep_note_reach(&s_ge, 33, 8);
    sr_texrep_get_stats(&st1);
    CHECK(st1.reach_growths == st0.reach_growths + 1);
    CHECK(sr_texrep_reach_generation() != gen0);
    CHECK(sr_texrep_compute_key(&s_ge, &b));
    CHECK(b.width == 36 && b.height == 24);

    /* Reaching the declared size gives back exactly the pre-T9 key. */
    sr_texrep_note_reach(&s_ge, 64, 64);
    CHECK(sr_texrep_reach_is_full(&s_ge));
    CHECK(sr_texrep_compute_key(&s_ge, &b));
    CHECK(memcmp(&b, &full1, sizeof(b)) == 0);

    /* Reach is per texture identity: another buffer width is a fresh entry. A first note that
     * already covers the texture is not a reach change. */
    bind_rgba_texture(64, 64, 128);
    gen0 = sr_texrep_reach_generation();
    sr_texrep_note_reach(&s_ge, 64, 64);
    CHECK(sr_texrep_reach_generation() == gen0);
    CHECK(sr_texrep_compute_key(&s_ge, &b));
    CHECK(sr_texrep_compute_full_key(&s_ge, &full1));
    CHECK(memcmp(&b, &full1, sizeof(b)) == 0);

    /* Bounded keys follow the real layout: rows are tex_bufw apart, even when the declared
     * width is larger (pre-T9 keys widened the pitch to the declared width). 48 px wide image,
     * bufw 48, in a 64x64 texture, sampled over 48x16: the hash covers 48*16 contiguous texels. */
    bind_rgba_texture(64, 64, 48);
    for (uint32_t i = 0; i < 64u * 48u; i++) px[i] = 0xA5000000u ^ (i * 2246822519u);
    sr_texrep_note_reach(&s_ge, 48, 16);
    CHECK(sr_texrep_compute_key(&s_ge, &b));
    CHECK(b.width == 48 && b.height == 16);
    CHECK(b.tex_hash == expected_tex_hash(48, 16, 3, 0, guest(TEX_ADDR), 48u * 16u * 4u));

    /* Swizzled T8 card-art shape: 112x72 image, bufw 112, in a 128x128 texture, drawn with
     * UVs up to 112x72. Whole block rows (7 x 128 B = one row pitch) make the hashed bytes the
     * image's 112*72 bytes, in the order they are stored. */
    memset(&s_ge, 0, sizeof(s_ge));
    s_ge.tex_enable = 1;
    s_ge.tex_addr = CLUT_TEX_ADDR;
    s_ge.tex_fmt = 5;
    s_ge.tex_w = 128;
    s_ge.tex_h = 128;
    s_ge.tex_bufw = 112;
    s_ge.tex_swizzle = 1;
    s_ge.clut_fmt = 3u | (0xFFu << 8);
    for (uint32_t i = 0; i < 128u * 128u; i++) guest(CLUT_TEX_ADDR)[i] = (uint8_t)(i * 31u + 7u);
    sr_texrep_note_reach(&s_ge, 112, 72);
    CHECK(sr_texrep_compute_key(&s_ge, &b));
    CHECK(b.width == 112 && b.height == 72 && b.swizzle == 1);
    CHECK(b.tex_hash == expected_tex_hash(112, 72, 5, 1, guest(CLUT_TEX_ADDR), 112u * 72u));
    /* A swizzled reach ending inside a block row is rounded to the block (8 rows, 16 px). */
    s_ge.tex_bufw = 128;
    sr_texrep_note_reach(&s_ge, 100, 65);
    CHECK(sr_texrep_compute_key(&s_ge, &b));
    CHECK(b.width == 112 && b.height == 72);

    sr_texrep_reset_for_test();
}

static void test_reach_pack_and_dump(const char *root) {
    char pack[1024], dump[1024], path[1200], kstr[96];
    join(pack, sizeof(pack), root, "pack_reach");
    join(dump, sizeof(dump), root, "dump_reach");
    CHECK(test_mkdir(pack) == 0);

    /* Learn the bounded and full keys of a 64x64 texture sampled over 32x24. */
    CHECK(sr_texrep_configure_for_test(dump, NULL, 0));
    bind_rgba_texture(64, 64, 64);
    fill_texture(64, 64, 64, 0x7777u);
    SrTexRepKey bounded, full;
    CHECK(sr_texrep_compute_full_key(&s_ge, &full));
    sr_texrep_note_reach(&s_ge, 32, 24);
    CHECK(sr_texrep_compute_key(&s_ge, &bounded));
    CHECK(bounded.width == 32 && bounded.height == 24);

    /* Dump mode writes only the sampled rectangle. */
    s_decode_calls = 0;
    CHECK(sr_texrep_resolve(&s_ge, 1) == NULL);
    CHECK(s_decode_calls == 1);
    CHECK(sr_texrep_format_key(&bounded, kstr, sizeof(kstr)));
    snprintf(path, sizeof(path), "%s/%s.png", dump, kstr);
    SrTexRepDecoded dec;
    CHECK(sr_texrep_load_file(path, 0, 0, &dec));
    CHECK(dec.width == 32 && dec.height == 24);
    sr_texrep_decoded_free(&dec);

    /* The index gives the declared size and the address, equal for the key it grows to. */
    sr_texrep_note_reach(&s_ge, 64, 64);
    CHECK(sr_texrep_resolve(&s_ge, 5) == NULL);
    sr_texrep_flush_index();
    {
        char index[1200], line[256], expect[256], fstr[96];
        CHECK(sr_texrep_format_key(&full, fstr, sizeof(fstr)));
        snprintf(index, sizeof(index), "%s/index.tsv", dump);
        FILE *f = fopen(index, "rb");
        CHECK(f != NULL);
        if (f) {
            unsigned addr = (unsigned)SR_PHYS(s_ge.tex_addr);
            CHECK(fgets(line, sizeof(line), f) != NULL);
            CHECK(fgets(line, sizeof(line), f) != NULL);
            snprintf(expect, sizeof(expect), "%s\t1\t1\t1\t64x64\t%08x\n", kstr, addr);
            CHECK(strcmp(line, expect) == 0);
            CHECK(fgets(line, sizeof(line), f) != NULL);
            snprintf(expect, sizeof(expect), "%s\t5\t1\t5\t64x64\t%08x\n", fstr, addr);
            CHECK(strcmp(line, expect) == 0);
            CHECK(fgets(line, sizeof(line), f) == NULL);
            fclose(f);
        }
    }
    sr_texrep_reset_for_test();

    /* A pack naming the bounded key: the image covers 32x24 texels (2x scale here). */
    snprintf(path, sizeof(path), "%s/%s.png", pack, kstr);
    CHECK(write_flat_png(path, 64, 48, 0xFF00FF00u));
    CHECK(sr_texrep_configure_for_test(NULL, pack, 0));
    sr_texrep_note_reach(&s_ge, 32, 24);
    const SrTexRepImage *img = sr_texrep_resolve(&s_ge, 1);
    CHECK(img != NULL);
    if (img) CHECK(img->key_width == 32 && img->key_height == 24);
    sr_texrep_reset_for_test();

    /* A pre-T9 pack naming the full-size key still matches a bounded texture. */
    CHECK(remove(path) == 0);
    CHECK(sr_texrep_format_key(&full, kstr, sizeof(kstr)));
    snprintf(path, sizeof(path), "%s/%s.png", pack, kstr);
    CHECK(write_flat_png(path, 64, 64, 0xFF0000FFu));
    CHECK(sr_texrep_configure_for_test(NULL, pack, 0));
    sr_texrep_note_reach(&s_ge, 32, 24);
    img = sr_texrep_resolve(&s_ge, 1);
    CHECK(img != NULL);
    if (img) CHECK(img->key_width == 64 && img->key_height == 64);
    SrTexRepStats st;
    sr_texrep_get_stats(&st);
    CHECK(st.legacy_hits == 1);
    sr_texrep_reset_for_test();
}

static void write_u32_le(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void write_u64_le(uint8_t *p, uint64_t v) {
    write_u32_le(p, (uint32_t)v);
    write_u32_le(p + 4, (uint32_t)(v >> 32));
}

static int write_dds_bc_file(const char *path, SrTexRepBcFormat fmt, const uint8_t *blk, size_t bsz) {
    uint8_t hdr[148];
    memset(hdr, 0, sizeof(hdr));
    memcpy(hdr, "DDS ", 4);
    write_u32_le(hdr + 4, 124u);
    write_u32_le(hdr + 12, 4u); /* height */
    write_u32_le(hdr + 16, 4u); /* width */
    write_u32_le(hdr + 80, 4u); /* DDPF_FOURCC */
    size_t hdr_len = 128u;
    if (fmt == SR_TEXREP_BC1) {
        memcpy(hdr + 84, "DXT1", 4);
    } else if (fmt == SR_TEXREP_BC3) {
        memcpy(hdr + 84, "DXT5", 4);
    } else {
        memcpy(hdr + 84, "DX10", 4);
        write_u32_le(hdr + 128, 98u); /* DXGI_FORMAT_BC7_UNORM */
        write_u32_le(hdr + 132, 3u);  /* D3D10_RESOURCE_DIMENSION_TEXTURE2D */
        write_u32_le(hdr + 140, 1u);  /* arraySize */
        hdr_len = 148u;
    }
    FILE *f = fopen(path, "wb");
    if (!f) return 0;
    int ok = fwrite(hdr, 1, hdr_len, f) == hdr_len && fwrite(blk, 1, bsz, f) == bsz;
    fclose(f);
    return ok;
}

#ifndef SR_HAVE_LIBKTX
static int write_ktx2_bc_file(const char *path, SrTexRepBcFormat fmt, const uint8_t *blk, size_t bsz) {
    static const uint8_t magic[12] = {
        0xAB, 0x4B, 0x54, 0x58, 0x20, 0x32, 0x30, 0xBB, 0x0D, 0x0A, 0x1A, 0x0A };
    uint32_t vkfmt = (fmt == SR_TEXREP_BC1) ? 133u
                   : (fmt == SR_TEXREP_BC3) ? 137u
                   : 145u;
    uint8_t hdr[104];
    memset(hdr, 0, sizeof(hdr));
    memcpy(hdr, magic, 12);
    write_u32_le(hdr + 12, vkfmt);
    write_u32_le(hdr + 16, 1u);   /* typeSize */
    write_u32_le(hdr + 20, 4u);   /* width */
    write_u32_le(hdr + 24, 4u);   /* height */
    write_u32_le(hdr + 36, 1u);   /* faceCount */
    write_u32_le(hdr + 40, 1u);   /* levelCount */
    write_u64_le(hdr + 80, 104u); /* level 0 offset */
    write_u64_le(hdr + 88, bsz);  /* level 0 byteLength */
    write_u64_le(hdr + 96, bsz);  /* uncompressedByteLength */
    FILE *f = fopen(path, "wb");
    if (!f) return 0;
    int ok = fwrite(hdr, 1, sizeof(hdr), f) == sizeof(hdr) && fwrite(blk, 1, bsz, f) == bsz;
    fclose(f);
    return ok;
}
#endif

static void test_prefer_bc_and_stats(const char *root) {
    static const uint8_t bc1_blk[8] = { 0x1F, 0xF8, 0x1F, 0xF8, 0, 0, 0, 0 }; /* magenta */
    static const uint8_t bc3_blk[16] = {
        0xFF, 0xFF, 0, 0, 0, 0, 0, 0,
        0x1F, 0xF8, 0x1F, 0xF8, 0, 0, 0, 0
    };
    uint8_t bc7_blk[16];
    memset(bc7_blk, 0xFF, sizeof(bc7_blk));
    bc7_blk[0] = 0x40 | 0x80; /* mode 6 opaque white */

    const struct {
        SrTexRepBcFormat fmt;
        const uint8_t *blk;
        size_t bsz;
        const char *tag;
    } cases[3] = {
        { SR_TEXREP_BC1, bc1_blk, sizeof(bc1_blk), "bc1" },
        { SR_TEXREP_BC3, bc3_blk, sizeof(bc3_blk), "bc3" },
        { SR_TEXREP_BC7, bc7_blk, sizeof(bc7_blk), "bc7" },
    };

    for (int i = 0; i < 3; i++) {
        char pack[1100], path[1280], kstr[96];
        snprintf(pack, sizeof(pack), "%s/pack_dds_%s", root, cases[i].tag);
        CHECK(test_mkdir(pack) == 0);
        bind_rgba_texture(4, 4, 4);
        fill_texture(4, 4, 4, 0x7100u + (uint32_t)i);
        SrTexRepKey key;
        CHECK(sr_texrep_compute_key(&s_ge, &key));
        CHECK(sr_texrep_format_key(&key, kstr, sizeof(kstr)));
        snprintf(path, sizeof(path), "%s/%s.dds", pack, kstr);
        CHECK(write_dds_bc_file(path, cases[i].fmt, cases[i].blk, cases[i].bsz));

        sr_texrep_set_prefer_bc(1);
        CHECK(sr_texrep_configure_for_test(NULL, pack, 0));
        const SrTexRepImage *img = sr_texrep_resolve(&s_ge, 1);
        CHECK(img != NULL);
        if (img) {
            CHECK(img->bc_data != NULL);
            CHECK(img->bc_format == cases[i].fmt);
            CHECK(img->bc_size == cases[i].bsz);
        }
        SrTexRepStats st;
        sr_texrep_note_bc_upload();
        sr_texrep_get_stats(&st);
        CHECK(st.bc_uploads == 1);
        sr_texrep_reset_for_test();
        sr_texrep_get_stats(&st);
        CHECK(st.bc_uploads == 0);

        /* Non-alpha original format (5650): strip_alpha drops raw BC payload. */
        s_ge.tex_fmt = 0;
        CHECK(sr_texrep_compute_key(&s_ge, &key));
        CHECK(key.orig_has_alpha == 0);
        CHECK(sr_texrep_format_key(&key, kstr, sizeof(kstr)));
        snprintf(path, sizeof(path), "%s/%s.dds", pack, kstr);
        CHECK(write_dds_bc_file(path, cases[i].fmt, cases[i].blk, cases[i].bsz));
        sr_texrep_set_prefer_bc(1);
        CHECK(sr_texrep_configure_for_test(NULL, pack, 0));
        img = sr_texrep_resolve(&s_ge, 1);
        CHECK(img != NULL && img->bc_data == NULL && img->bc_format == SR_TEXREP_BC_NONE);
        sr_texrep_reset_for_test();

#ifndef SR_HAVE_LIBKTX
        snprintf(pack, sizeof(pack), "%s/pack_ktx2_%s", root, cases[i].tag);
        CHECK(test_mkdir(pack) == 0);
        bind_rgba_texture(4, 4, 4);
        fill_texture(4, 4, 4, 0x7200u + (uint32_t)i);
        CHECK(sr_texrep_compute_key(&s_ge, &key));
        CHECK(sr_texrep_format_key(&key, kstr, sizeof(kstr)));
        snprintf(path, sizeof(path), "%s/%s.ktx2", pack, kstr);
        CHECK(write_ktx2_bc_file(path, cases[i].fmt, cases[i].blk, cases[i].bsz));
        sr_texrep_set_prefer_bc(1);
        CHECK(sr_texrep_configure_for_test(NULL, pack, 0));
        img = sr_texrep_resolve(&s_ge, 1);
        CHECK(img != NULL);
        if (img) {
            CHECK(img->bc_data != NULL);
            CHECK(img->bc_format == cases[i].fmt);
            CHECK(img->bc_size == cases[i].bsz);
        }
        sr_texrep_reset_for_test();
#endif
    }
}

/* A pack can only replace textures of a format and size it has a picture of; the others are not
 * hashed. */
static void test_size_filter(const char *root) {
    char pack[1024], empty[1024], dump[1024], path[1200], kstr[96];
    join(pack, sizeof(pack), root, "pack_sizes");
    join(empty, sizeof(empty), root, "pack_empty");
    join(dump, sizeof(dump), root, "dump_sizes");
    CHECK(test_mkdir(pack) == 0 && test_mkdir(empty) == 0);
    SrTexRepStats st;
    SrTexRepKey key;

    bind_rgba_texture(64, 64, 64);
    fill_texture(64, 64, 64, 0x1234u);
    CHECK(sr_texrep_configure_for_test(NULL, empty, 0));
    CHECK(sr_texrep_resolve(&s_ge, 1) == NULL);
    sr_texrep_get_stats(&st);
    CHECK(st.lookups == 1 && st.full_hashes == 0 && st.size_skipped == 1);
    sr_texrep_note_reach(&s_ge, 32, 24);
    CHECK(sr_texrep_compute_key(&s_ge, &key));
    CHECK(sr_texrep_format_key(&key, kstr, sizeof(kstr)));
    sr_texrep_reset_for_test();

    /* The pack has a picture for 32x24 texels of 8888. */
    snprintf(path, sizeof(path), "%s/%s.png", pack, kstr);
    CHECK(write_flat_png(path, 64, 48, 0xFF00FF00u));
    CHECK(sr_texrep_configure_for_test(NULL, pack, 0));
    CHECK(sr_texrep_resolve(&s_ge, 1) == NULL);          /* 64x64 so far: not in the pack */
    sr_texrep_get_stats(&st);
    CHECK(st.full_hashes == 0 && st.size_skipped == 1);
    sr_texrep_note_reach(&s_ge, 32, 24);                 /* now it is, in the same epoch */
    CHECK(sr_texrep_resolve(&s_ge, 1) != NULL);
    sr_texrep_get_stats(&st);
    CHECK(st.full_hashes == 1 && st.size_skipped == 1);
    sr_texrep_note_reach(&s_ge, 64, 64);                 /* drawn whole: no longer */
    CHECK(sr_texrep_resolve(&s_ge, 1) == NULL);
    sr_texrep_get_stats(&st);
    CHECK(st.full_hashes == 1 && st.size_skipped == 2);
    s_ge.tex_fmt = 2;                                    /* 32x24, but another format */
    sr_texrep_note_reach(&s_ge, 32, 24);
    CHECK(sr_texrep_resolve(&s_ge, 1) == NULL);
    sr_texrep_get_stats(&st);
    CHECK(st.full_hashes == 1 && st.size_skipped == 3);
    sr_texrep_reset_for_test();

    /* A dump wants every texture, whatever the pack has. */
    bind_rgba_texture(64, 64, 64);
    CHECK(sr_texrep_configure_for_test(dump, empty, 0));
    CHECK(sr_texrep_resolve(&s_ge, 1) == NULL);
    sr_texrep_get_stats(&st);
    CHECK(st.full_hashes == 1 && st.size_skipped == 0 && st.dumped == 1);
    sr_texrep_reset_for_test();
}

int main(void) {
    g_mem = (uint8_t *)calloc(1, TEST_RAM_BYTES);
    if (!g_mem) return 2;
    char root[1024];
    if (!make_temp_dir(root, sizeof(root))) {
        fprintf(stderr, "texrep_test: cannot create temp dir\n");
        return 2;
    }

    test_key_format();
    test_compute_key();
    test_clut_key();
    test_pack_replacement(root);
    test_wildcard_and_alpha(root);
    test_dump(root);
    test_bc_and_containers(root);
    test_priority_and_manifest(root);
    test_reach_keys(root);
    test_reach_pack_and_dump(root);
    test_prefer_bc_and_stats(root);
    test_size_filter(root);

    free(g_mem);
    if (s_failures) {
        fprintf(stderr, "texrep_test: %d failure(s) (temp dir %s)\n", s_failures, root);
        return 1;
    }
    puts("texrep tests passed");
    return 0;
}
