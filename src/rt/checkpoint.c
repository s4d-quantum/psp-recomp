/* Headless CI checkpoint JSON, telemetry, and stage-warp state. */

#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#include "checkpoint.h"
#include "frame_skip.h"
#include "graphics_config.h"
#include "platform.h"
#include "recomp.h"
#include "speed_control.h"
#include "texrep.h"
#include "ui_layout.h"
#include "widescreen.h"

#include "../../third_party/ppsspp_savedata/SHA1.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define CKPT_MAX_PRESENTS 64
#define CKPT_MAX_MODULES 256
#define CKPT_MAX_NIDS 1024
#define CKPT_FB_W 480
#define CKPT_FB_H 272
#define CKPT_COLOR_BITS_BYTES (16777216u / 8u) /* 2 MiB 24-bit RGB bitset */
/* Magenta probe grid (texture-replacement probe packs paint ff00ff): 16x16-pixel cells. */
#define CKPT_PROBE_CELL 16
#define CKPT_PROBE_GW (CKPT_FB_W / CKPT_PROBE_CELL)
#define CKPT_PROBE_GH ((CKPT_FB_H + CKPT_PROBE_CELL - 1) / CKPT_PROBE_CELL)
/* Vertical edge strips for Hor+ pop-in / void telemetry (4 left, 4 right). */
#define CKPT_EDGE_STRIP_W 12
#define CKPT_EDGE_STRIP_COUNT 4
#define CKPT_EDGE_STRIP_PIXELS (CKPT_EDGE_STRIP_W * CKPT_FB_H)
#define CKPT_EDGE_CENTER_PIXELS ((CKPT_FB_W - 2 * CKPT_EDGE_STRIP_W * CKPT_EDGE_STRIP_COUNT) * CKPT_FB_H)

typedef struct StateRamSpec {
    uint32_t addr;
    uint32_t size;
} StateRamSpec;

static const StateRamSpec s_state_ram_specs[] = {
    { 0x08942ee0u, 4u },  /* rng1_state */
    { 0x0893eda8u, 4u },  /* rng2_state */
    { 0x089a91d0u, 4u },  /* rng2_count */
    { 0x08945cc0u, 64u }, /* stage_dir */
    { 0x08945d10u, 4u },  /* overlay_uid */
    { 0x089c9388u, 4u },  /* overlay_text_base */
    { 0x089c93e8u, 4u },  /* overlay_data_base */
};
#define CKPT_STATE_RAM_COUNT \
    (sizeof(s_state_ram_specs) / sizeof(s_state_ram_specs[0]))

typedef struct CkptFrameEntry {
    uint32_t present;
    uint32_t vblank;
    char framebuffer_sha1[41];
    char framebuffer_sha256[65];
    uint32_t nonblack_pixels;
    uint32_t bright_pixels;
    uint32_t unique_colors;
    uint32_t selector_new;
    uint32_t selector_load;
    uint32_t magenta_pixels;
    int magenta_bbox[4]; /* x0, y0, x1, y1 (exclusive); valid when magenta_pixels > 0 */
    uint16_t magenta_grid[CKPT_PROBE_GW * CKPT_PROBE_GH];
    uint32_t strip_nonblack[CKPT_EDGE_STRIP_COUNT * 2];
    uint64_t strip_luma_sum[CKPT_EDGE_STRIP_COUNT * 2];
    uint32_t center_nonblack;
    uint64_t center_luma_sum;
    int state_ram_valid[CKPT_STATE_RAM_COUNT];
    uint8_t state_ram_bytes[CKPT_STATE_RAM_COUNT][64];
} CkptFrameEntry;

typedef struct CkptModuleEntry {
    char name[32];
    char path[256];
    char dispatch_table[64];
    uint32_t uid;
    uint32_t base;
    uint32_t size;
    uint32_t entry;
    uint32_t gp;
    int native;
    int hle_replaced;
} CkptModuleEntry;

typedef struct CkptNidEntry {
    char library[64];
    char name[96];
    uint32_t nid;
    int implemented;
    uint64_t count;
} CkptNidEntry;

typedef struct CkptModuleFallback {
    char module[64];
    uint64_t targets;
    uint64_t calls;
    uint64_t instructions;
    uint64_t failures;
} CkptModuleFallback;

/* Self-contained SHA-256 (FIPS 180-4) for matching upstream PPM hashes. */
typedef struct SrSha256Ctx {
    uint32_t state[8];
    uint64_t bitlen;
    uint8_t data[64];
    size_t datalen;
} SrSha256Ctx;

static const uint32_t s_sha256_k[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
    0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
    0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
    0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
    0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
    0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
    0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
    0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
};

static inline uint32_t sha256_rotr(uint32_t x, uint32_t n) {
    return (x >> n) | (x << (32u - n));
}

static void sha256_transform(SrSha256Ctx *ctx, const uint8_t data[64]) {
    uint32_t m[64];
    for (int i = 0; i < 16; i++) {
        m[i] = ((uint32_t)data[i * 4] << 24) |
               ((uint32_t)data[i * 4 + 1] << 16) |
               ((uint32_t)data[i * 4 + 2] << 8) |
               ((uint32_t)data[i * 4 + 3]);
    }
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = sha256_rotr(m[i - 15], 7) ^
                      sha256_rotr(m[i - 15], 18) ^ (m[i - 15] >> 3);
        uint32_t s1 = sha256_rotr(m[i - 2], 17) ^
                      sha256_rotr(m[i - 2], 19) ^ (m[i - 2] >> 10);
        m[i] = m[i - 16] + s0 + m[i - 7] + s1;
    }
    uint32_t a = ctx->state[0];
    uint32_t b = ctx->state[1];
    uint32_t c = ctx->state[2];
    uint32_t d = ctx->state[3];
    uint32_t e = ctx->state[4];
    uint32_t f = ctx->state[5];
    uint32_t g = ctx->state[6];
    uint32_t h = ctx->state[7];
    for (int i = 0; i < 64; i++) {
        uint32_t S1 = sha256_rotr(e, 6) ^ sha256_rotr(e, 11) ^ sha256_rotr(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = h + S1 + ch + s_sha256_k[i] + m[i];
        uint32_t S0 = sha256_rotr(a, 2) ^ sha256_rotr(a, 13) ^ sha256_rotr(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = S0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    ctx->state[0] += a; ctx->state[1] += b;
    ctx->state[2] += c; ctx->state[3] += d;
    ctx->state[4] += e; ctx->state[5] += f;
    ctx->state[6] += g; ctx->state[7] += h;
}

static void sha256_init(SrSha256Ctx *ctx) {
    ctx->datalen = 0;
    ctx->bitlen = 0;
    ctx->state[0] = 0x6a09e667u;
    ctx->state[1] = 0xbb67ae85u;
    ctx->state[2] = 0x3c6ef372u;
    ctx->state[3] = 0xa54ff53au;
    ctx->state[4] = 0x510e527fu;
    ctx->state[5] = 0x9b05688cu;
    ctx->state[6] = 0x1f83d9abu;
    ctx->state[7] = 0x5be0cd19u;
}

static void sha256_update(SrSha256Ctx *ctx, const uint8_t *data, size_t len) {
    for (size_t i = 0; i < len; i++) {
        ctx->data[ctx->datalen++] = data[i];
        if (ctx->datalen == 64) {
            sha256_transform(ctx, ctx->data);
            ctx->bitlen += 512;
            ctx->datalen = 0;
        }
    }
}

static void sha256_final(SrSha256Ctx *ctx, uint8_t hash[32]) {
    size_t i = ctx->datalen;
    if (ctx->datalen < 56) {
        ctx->data[i++] = 0x80u;
        while (i < 56) ctx->data[i++] = 0x00u;
    } else {
        ctx->data[i++] = 0x80u;
        while (i < 64) ctx->data[i++] = 0x00u;
        sha256_transform(ctx, ctx->data);
        memset(ctx->data, 0, 56);
    }
    ctx->bitlen += (uint64_t)ctx->datalen * 8u;
    for (int j = 0; j < 8; j++)
        ctx->data[63 - j] = (uint8_t)(ctx->bitlen >> (j * 8));
    sha256_transform(ctx, ctx->data);
    for (int j = 0; j < 4; j++) {
        for (int k = 0; k < 8; k++) {
            hash[j + k * 4] = (uint8_t)((ctx->state[k] >> (24 - j * 8)) & 0xffu);
        }
    }
}

static void bytes_to_hex(const uint8_t *in, size_t len, char *out) {
    static const char digits[] = "0123456789abcdef";
    for (size_t i = 0; i < len; i++) {
        out[i * 2] = digits[in[i] >> 4];
        out[i * 2 + 1] = digits[in[i] & 0x0fu];
    }
    out[len * 2] = '\0';
}

static int s_initialized;
static int s_active;
static int s_written;
static char s_json_path[1024];
static char s_renderer[32] = "software";
static char s_warp_stage[64];
static int s_warp_applied;
static uint64_t s_seed;
static uint32_t s_present_limit;
static uint32_t s_target_presents[CKPT_MAX_PRESENTS];
static size_t s_target_count;
static uint32_t s_last_captured_present;

static CkptFrameEntry s_frames[CKPT_MAX_PRESENTS];
static size_t s_frame_count;
static CkptModuleEntry s_modules[CKPT_MAX_MODULES];
static size_t s_module_count;
static CkptNidEntry s_nids[CKPT_MAX_NIDS];
static size_t s_nid_count;

static uint64_t s_fail_unimplemented_hle;
static uint64_t s_fail_host_crashes;
static uint64_t s_fail_watchdogs;
static uint64_t s_fail_interpreter_stops;
static uint64_t s_fail_permissive_fallbacks;

static uint8_t *s_color_bits;
static uint64_t s_wall_start;
static clock_t s_cpu_start;

static void parse_presents_csv(const char *csv) {
    s_target_count = 0;
    if (!csv || !csv[0]) return;
    const char *p = csv;
    while (*p && s_target_count < CKPT_MAX_PRESENTS) {
        while (*p == ' ' || *p == '\t' || *p == ',') p++;
        if (!*p) break;
        if (!isdigit((unsigned char)*p)) {
            while (*p && *p != ',') p++;
            continue;
        }
        char *end = NULL;
        unsigned long val = strtoul(p, &end, 10);
        if (end != p && val <= UINT32_MAX) {
            s_target_presents[s_target_count++] = (uint32_t)val;
        }
        p = end ? end : p + 1;
    }
}

void sr_checkpoint_init(void) {
    if (s_initialized) return;
    s_initialized = 1;
    s_wall_start = sr_time_now();
    s_cpu_start = clock();

    const char *json_path = getenv("SR_CHECKPOINT_JSON");
    if (json_path && json_path[0]) {
        snprintf(s_json_path, sizeof(s_json_path), "%s", json_path);
        s_active = 1;
        sr_widescreen_set_telemetry_active(1);
        sr_ui_layout_set_telemetry_active(1);
    }

    const char *gpu = getenv("SR_GPU");
    if (gpu && gpu[0]) {
        if (strcmp(gpu, "vk") == 0 || strcmp(gpu, "vulkan") == 0)
            snprintf(s_renderer, sizeof(s_renderer), "vulkan");
        else if (strcmp(gpu, "d3d12") == 0)
            snprintf(s_renderer, sizeof(s_renderer), "d3d12");
        else
            snprintf(s_renderer, sizeof(s_renderer), "software");
    } else {
        snprintf(s_renderer, sizeof(s_renderer), "software");
    }

    const char *warp = getenv("SR_WARP_STAGE");
    if (warp && warp[0]) {
        snprintf(s_warp_stage, sizeof(s_warp_stage), "%s", warp);
    }

    const char *seed = getenv("SR_SEED");
    if (seed && seed[0]) {
        s_seed = strtoull(seed, NULL, 0);
    }

    const char *limit = getenv("SR_EXIT_AFTER_PRESENT");
    if (limit && limit[0]) {
        unsigned long parsed = strtoul(limit, NULL, 10);
        if (parsed <= UINT32_MAX) s_present_limit = (uint32_t)parsed;
    }

    parse_presents_csv(getenv("SR_CHECKPOINT_PRESENTS"));
}

int sr_checkpoint_active(void) {
    if (!s_initialized) {
        const char *json_path = getenv("SR_CHECKPOINT_JSON");
        if (json_path && json_path[0]) sr_checkpoint_init();
    }
    return s_active;
}

int sr_warp_active(void) {
    if (!s_initialized) {
        const char *warp = getenv("SR_WARP_STAGE");
        if (warp && warp[0]) sr_checkpoint_init();
    }
    return s_warp_stage[0] != '\0';
}

const char *sr_warp_stage(void) {
    if (!s_initialized) {
        const char *warp = getenv("SR_WARP_STAGE");
        if (warp && warp[0]) sr_checkpoint_init();
    }
    return s_warp_stage[0] ? s_warp_stage : NULL;
}

void sr_warp_mark_applied(void) {
    s_warp_applied = 1;
}

static int should_capture_present(uint32_t present) {
    if (s_target_count > 0) {
        for (size_t i = 0; i < s_target_count; i++) {
            if (s_target_presents[i] == present) return 1;
        }
        return 0;
    }
    return s_present_limit > 0 && present == s_present_limit;
}

void sr_checkpoint_on_present(
    uint32_t present, uint32_t vblank,
    uint32_t fbaddr, int fmt, uint32_t stride) {
    if (!sr_checkpoint_active()) return;
    if (!fbaddr || s_frame_count >= CKPT_MAX_PRESENTS) return;
    if (present == s_last_captured_present) return;
    if (!should_capture_present(present)) return;

    s_last_captured_present = present;
    if (!stride) stride = 512u;

    CkptFrameEntry *entry = &s_frames[s_frame_count++];
    memset(entry, 0, sizeof(*entry));
    entry->present = present;
    entry->vblank = vblank;

    if (!s_color_bits) {
        s_color_bits = (uint8_t *)calloc(CKPT_COLOR_BITS_BYTES, 1);
    } else {
        memset(s_color_bits, 0, CKPT_COLOR_BITS_BYTES);
    }

    static const char ppm_header[] = "P6\n480 272\n255\n";
    SHA_CTX sha1_ctx;
    SrSha256Ctx sha256_ctx;
    uint8_t row_buf[CKPT_FB_W * 3];
    uint32_t unique_colors = 0;
    uint32_t nonblack = 0;
    uint32_t bright = 0;
    uint32_t sel_new = 0;
    uint32_t sel_load = 0;
    uint32_t magenta = 0;
    int mx0 = CKPT_FB_W, my0 = CKPT_FB_H, mx1 = 0, my1 = 0;

    SHAInit(&sha1_ctx);
    SHAUpdate(&sha1_ctx, (const BYTE *)ppm_header, (int)(sizeof(ppm_header) - 1u));
    sha256_init(&sha256_ctx);
    sha256_update(&sha256_ctx, (const uint8_t *)ppm_header, sizeof(ppm_header) - 1u);

    /* SR_FRAME_SNAP_DIR: keep the checkpointed frame, exactly as hashed. */
    FILE *snap = NULL;
    const char *frame_dir = getenv("SR_FRAME_SNAP_DIR");
    if (frame_dir && frame_dir[0]) {
        char frame_path[1024];
        int len = snprintf(frame_path, sizeof(frame_path), "%s/frame_%u.ppm", frame_dir, present);
        if (len > 0 && (size_t)len < sizeof(frame_path)) snap = fopen(frame_path, "wb");
        if (snap) fwrite(ppm_header, 1, sizeof(ppm_header) - 1u, snap);
        else fprintf(stderr, "checkpoint: cannot write a frame to %s\n", frame_dir);
    }

    for (int y = 0; y < CKPT_FB_H; y++) {
        for (int x = 0; x < CKPT_FB_W; x++) {
            uint32_t r = 0, g = 0, b = 0;
            uint32_t idx = (uint32_t)(y * (int)stride + x);
            if (fmt == 3) {
                uint32_t addr = fbaddr + idx * 4u;
                if (sr_inrange(addr)) {
                    uint32_t p = sr_r32(addr);
                    r = p & 0xffu;
                    g = (p >> 8) & 0xffu;
                    b = (p >> 16) & 0xffu;
                }
            } else {
                uint32_t addr = fbaddr + idx * 2u;
                if (sr_inrange(addr)) {
                    uint16_t p = sr_r16(addr);
                    if (fmt == 1) {
                        r = ((p) & 0x1fu) * 255u / 31u;
                        g = ((p >> 5) & 0x1fu) * 255u / 31u;
                        b = ((p >> 10) & 0x1fu) * 255u / 31u;
                    } else if (fmt == 2) {
                        r = ((p) & 0x0fu) * 17u;
                        g = ((p >> 4) & 0x0fu) * 17u;
                        b = ((p >> 8) & 0x0fu) * 17u;
                    } else {
                        r = ((p) & 0x1fu) * 255u / 31u;
                        g = ((p >> 5) & 0x3fu) * 255u / 63u;
                        b = ((p >> 11) & 0x1fu) * 255u / 31u;
                    }
                }
            }
            row_buf[x * 3 + 0] = (uint8_t)r;
            row_buf[x * 3 + 1] = (uint8_t)g;
            row_buf[x * 3 + 2] = (uint8_t)b;

            uint32_t max_c = r > g ? r : g;
            if (b > max_c) max_c = b;
            int is_nonblack = (max_c > 8u);
            if (is_nonblack) nonblack++;

            {
                /* ITU-R BT.601 integer luma approximation: (77*R + 150*G + 29*B) >> 8 */
                uint32_t luma = (77u * r + 150u * g + 29u * b) >> 8;
                if (x < CKPT_EDGE_STRIP_W * CKPT_EDGE_STRIP_COUNT) {
                    int sidx = x / CKPT_EDGE_STRIP_W;
                    if (is_nonblack) entry->strip_nonblack[sidx]++;
                    entry->strip_luma_sum[sidx] += luma;
                } else if (x >= CKPT_FB_W - CKPT_EDGE_STRIP_W * CKPT_EDGE_STRIP_COUNT) {
                    int sidx = CKPT_EDGE_STRIP_COUNT +
                        (x - (CKPT_FB_W - CKPT_EDGE_STRIP_W * CKPT_EDGE_STRIP_COUNT)) / CKPT_EDGE_STRIP_W;
                    if (is_nonblack) entry->strip_nonblack[sidx]++;
                    entry->strip_luma_sum[sidx] += luma;
                } else {
                    if (is_nonblack) entry->center_nonblack++;
                    entry->center_luma_sum += luma;
                }
            }

            /* Magenta-dominant (survives white modulation and mild blending). */
            {
                uint32_t rb_min = r < b ? r : b;
                uint32_t rb_diff = r > b ? r - b : b - r;
                if (rb_min >= 128u && g * 4u <= rb_min && rb_diff <= 64u) {
                    magenta++;
                    if (x < mx0) mx0 = x;
                    if (y < my0) my0 = y;
                    if (x + 1 > mx1) mx1 = x + 1;
                    if (y + 1 > my1) my1 = y + 1;
                    uint16_t *cell = &entry->magenta_grid[
                        (y / CKPT_PROBE_CELL) * CKPT_PROBE_GW + x / CKPT_PROBE_CELL];
                    if (*cell < UINT16_MAX) (*cell)++;
                }
            }

            uint32_t min_c = r < g ? r : g;
            if (b < min_c) min_c = b;
            if (min_c >= 180u) {
                bright++;
                if (x >= 0 && x < 22) {
                    if (y >= 186 && y < 196) sel_new++;
                    else if (y >= 196 && y < 206) sel_load++;
                }
            }

            if (s_color_bits) {
                uint32_t color = (r << 16) | (g << 8) | b;
                uint32_t byte_idx = color >> 3;
                uint8_t bit_mask = (uint8_t)(1u << (color & 7u));
                if (!(s_color_bits[byte_idx] & bit_mask)) {
                    s_color_bits[byte_idx] |= bit_mask;
                    unique_colors++;
                }
            }
        }
        SHAUpdate(&sha1_ctx, row_buf, (int)sizeof(row_buf));
        if (snap) fwrite(row_buf, 1, sizeof(row_buf), snap);
        sha256_update(&sha256_ctx, row_buf, sizeof(row_buf));
    }

    if (snap) fclose(snap);

    uint8_t digest1[20];
    uint8_t digest256[32];
    SHAFinal(digest1, &sha1_ctx);
    sha256_final(&sha256_ctx, digest256);
    bytes_to_hex(digest1, sizeof(digest1), entry->framebuffer_sha1);
    bytes_to_hex(digest256, sizeof(digest256), entry->framebuffer_sha256);
    entry->nonblack_pixels = nonblack;
    entry->bright_pixels = bright;
    entry->unique_colors = unique_colors;
    entry->selector_new = sel_new;
    entry->selector_load = sel_load;
    entry->magenta_pixels = magenta;
    if (magenta) {
        entry->magenta_bbox[0] = mx0;
        entry->magenta_bbox[1] = my0;
        entry->magenta_bbox[2] = mx1;
        entry->magenta_bbox[3] = my1;
    }

    for (size_t i = 0; i < CKPT_STATE_RAM_COUNT; i++) {
        uint32_t addr = s_state_ram_specs[i].addr;
        uint32_t size = s_state_ram_specs[i].size;
        int ok = 1;
        for (uint32_t b = 0; b < size; b++) {
            if (!sr_inrange(addr + b)) {
                ok = 0;
                break;
            }
            entry->state_ram_bytes[i][b] = sr_r8(addr + b);
        }
        entry->state_ram_valid[i] = ok;
    }

    /* SR_RAM_SNAP_DIR: dump guest user RAM at each checkpoint for offline RE diffs. */
    const char *snap_dir = getenv("SR_RAM_SNAP_DIR");
    if (snap_dir && snap_dir[0]) {
        const size_t snap_size = 0x01800000u;
        char snap_path[1024];
        int len = snprintf(snap_path, sizeof(snap_path), "%s/ram_%u.bin", snap_dir, present);
        FILE *snap = NULL;
        if (len > 0 && (size_t)len < sizeof(snap_path)) snap = fopen(snap_path, "wb");
        size_t written = snap ? fwrite(SR_HOST(0x08800000u), 1, snap_size, snap) : 0u;
        int closed = snap ? fclose(snap) == 0 : 0;
        if (written == snap_size && closed)
            fprintf(stderr, "checkpoint: wrote RAM snapshot %s\n", snap_path);
        else
            fprintf(stderr, "checkpoint: RAM snapshot failed for %s\n", snap_path);
    }
}

void sr_checkpoint_note_module(
    const char *name, const char *path,
    uint32_t uid, uint32_t base, uint32_t size,
    uint32_t entry, uint32_t gp,
    int native, int hle_replaced,
    const char *dispatch_table) {
    if (!sr_checkpoint_active()) return;
    if (s_module_count >= CKPT_MAX_MODULES) return;
    CkptModuleEntry *m = &s_modules[s_module_count++];
    memset(m, 0, sizeof(*m));
    snprintf(m->name, sizeof(m->name), "%s", name ? name : "");
    snprintf(m->path, sizeof(m->path), "%s", path ? path : "");
    snprintf(m->dispatch_table, sizeof(m->dispatch_table), "%s",
             dispatch_table ? dispatch_table : "");
    m->uid = uid;
    m->base = base;
    m->size = size;
    m->entry = entry;
    m->gp = gp;
    m->native = native ? 1 : 0;
    m->hle_replaced = hle_replaced ? 1 : 0;
}

void sr_checkpoint_note_nid(
    const char *library, uint32_t nid,
    const char *name, int implemented) {
    if (!sr_checkpoint_active()) return;
    const char *lib = library ? library : "";
    for (size_t i = 0; i < s_nid_count; i++) {
        if (s_nids[i].nid == nid && strcmp(s_nids[i].library, lib) == 0) {
            s_nids[i].count++;
            if (implemented) s_nids[i].implemented = 1;
            return;
        }
    }
    if (s_nid_count >= CKPT_MAX_NIDS) return;
    CkptNidEntry *n = &s_nids[s_nid_count++];
    memset(n, 0, sizeof(*n));
    snprintf(n->library, sizeof(n->library), "%s", lib);
    snprintf(n->name, sizeof(n->name), "%s", name ? name : "");
    n->nid = nid;
    n->implemented = implemented ? 1 : 0;
    n->count = 1;
}

void sr_checkpoint_note_failure(const char *kind) {
    if (!kind) return;
    if (strcmp(kind, "unimplemented_hle") == 0)
        s_fail_unimplemented_hle++;
    else if (strcmp(kind, "host_crashes") == 0)
        s_fail_host_crashes++;
    else if (strcmp(kind, "watchdogs") == 0)
        s_fail_watchdogs++;
    else if (strcmp(kind, "interpreter_stops") == 0)
        s_fail_interpreter_stops++;
    else if (strcmp(kind, "permissive_fallbacks") == 0)
        s_fail_permissive_fallbacks++;
}

static void write_json_str(FILE *f, const char *s) {
    fputc('"', f);
    for (const unsigned char *p = (const unsigned char *)(s ? s : ""); *p; p++) {
        switch (*p) {
            case '"':  fputs("\\\"", f); break;
            case '\\': fputs("\\\\", f); break;
            case '\b': fputs("\\b", f); break;
            case '\f': fputs("\\f", f); break;
            case '\n': fputs("\\n", f); break;
            case '\r': fputs("\\r", f); break;
            case '\t': fputs("\\t", f); break;
            default:
                if (*p < 0x20u) fprintf(f, "\\u%04x", (unsigned)*p);
                else fputc((int)*p, f);
                break;
        }
    }
    fputc('"', f);
}

int sr_checkpoint_write(uint32_t reached_present, int exit_code) {
    if (!sr_checkpoint_active()) return 1;
    if (s_written) return 1;
    s_written = 1;

    FILE *f = fopen(s_json_path, "wb");
    if (!f) {
        fprintf(stderr, "checkpoint: cannot write %s\n", s_json_path);
        return 0;
    }

    fputs("{\n", f);
    fputs("  \"schema\": \"mga-checkpoint-v1\",\n", f);
    fputs("  \"renderer\": ", f);
    write_json_str(f, s_renderer);
    fputs(",\n", f);
    fputs("  \"warp_stage\": ", f);
    if (s_warp_stage[0]) write_json_str(f, s_warp_stage);
    else fputs("null", f);
    fputs(",\n", f);
    fprintf(f, "  \"warp_applied\": %s,\n", s_warp_applied ? "true" : "false");
    fprintf(f, "  \"seed\": %llu,\n", (unsigned long long)s_seed);
    fprintf(f, "  \"present_limit\": %u,\n", s_present_limit);
    fprintf(f, "  \"reached_present\": %u,\n", reached_present);
    fprintf(f, "  \"exit_code\": %d,\n", exit_code);

    /* perf: host cost of the run (tools/perf/compare.py) and texture-replacement counters */
    {
        uint64_t freq = sr_time_frequency();
        double wall_ms = freq
            ? (double)(sr_time_now() - s_wall_start) * 1000.0 / (double)freq : 0.0;
        double cpu_ms =
            (double)(clock() - s_cpu_start) * 1000.0 / (double)CLOCKS_PER_SEC;
        SrTexRepStats ts;
        sr_texrep_get_stats(&ts);
        fputs("  \"perf\": {\n", f);
        fprintf(f, "    \"wall_ms\": %.3f,\n", wall_ms);
        fprintf(f, "    \"cpu_ms\": %.3f,\n", cpu_ms);
        fprintf(f, "    \"presents\": %u,\n", reached_present);
        fprintf(f, "    \"wall_ms_per_present\": %.6f,\n",
                reached_present ? wall_ms / reached_present : 0.0);
        fprintf(f, "    \"cpu_ms_per_present\": %.6f,\n",
                reached_present ? cpu_ms / reached_present : 0.0);
        fprintf(f, "    \"texrep\": {\"active\": %s, \"lookups\": %llu, "
                   "\"fast_hits\": %llu, \"revalidated\": %llu, "
                   "\"full_hashes\": %llu, \"replacements\": %llu, "
                   "\"dumped\": %llu, \"vram_skipped\": %llu, "
                   "\"reach_growths\": %llu, \"legacy_hits\": %llu, "
                   "\"size_skipped\": %llu, \"bc_uploads\": %llu}\n",
                g_sr_texrep_active ? "true" : "false",
                (unsigned long long)ts.lookups, (unsigned long long)ts.fast_hits,
                (unsigned long long)ts.revalidated, (unsigned long long)ts.full_hashes,
                (unsigned long long)ts.replacements, (unsigned long long)ts.dumped,
                (unsigned long long)ts.vram_skipped, (unsigned long long)ts.reach_growths,
                (unsigned long long)ts.legacy_hits, (unsigned long long)ts.size_skipped,
                (unsigned long long)ts.bc_uploads);
        fputs("  },\n", f);
    }

    /* checkpoints */
    fputs("  \"checkpoints\": [\n", f);
    for (size_t i = 0; i < s_frame_count; i++) {
        const CkptFrameEntry *e = &s_frames[i];
        fprintf(f, "    {\n");
        fprintf(f, "      \"present_index\": %u,\n", e->present);
        fprintf(f, "      \"vblank\": %u,\n", e->vblank);
        fprintf(f, "      \"framebuffer_sha1\": \"%s\",\n", e->framebuffer_sha1);
        fprintf(f, "      \"framebuffer_sha256\": \"%s\",\n", e->framebuffer_sha256);
        fprintf(f, "      \"width\": %d,\n", CKPT_FB_W);
        fprintf(f, "      \"height\": %d,\n", CKPT_FB_H);
        fprintf(f, "      \"nonblack_pixels\": %u,\n", e->nonblack_pixels);
        fprintf(f, "      \"bright_pixels\": %u,\n", e->bright_pixels);
        fprintf(f, "      \"unique_colors\": %u,\n", e->unique_colors);
        fprintf(f, "      \"selector_new\": %u,\n", e->selector_new);
        fprintf(f, "      \"selector_load\": %u,\n", e->selector_load);
        fprintf(f, "      \"magenta_pixels\": %u,\n", e->magenta_pixels);
        if (e->magenta_pixels) {
            fprintf(f, "      \"magenta_bbox\": [%d, %d, %d, %d],\n",
                    e->magenta_bbox[0], e->magenta_bbox[1],
                    e->magenta_bbox[2], e->magenta_bbox[3]);
        } else {
            fputs("      \"magenta_bbox\": null,\n", f);
        }
        fprintf(f, "      \"magenta_grid_cell\": %d,\n", CKPT_PROBE_CELL);
        fputs("      \"magenta_grid\": [", f);
        {
            int first = 1;
            for (int gi = 0; gi < CKPT_PROBE_GW * CKPT_PROBE_GH; gi++) {
                if (!e->magenta_grid[gi]) continue;
                fprintf(f, "%s[%d, %d, %u]", first ? "" : ", ",
                        gi % CKPT_PROBE_GW, gi / CKPT_PROBE_GW,
                        (unsigned)e->magenta_grid[gi]);
                first = 0;
            }
        }
        fputs("],\n", f);
        fputs("      \"edge_strips\": {\n", f);
        fprintf(f, "        \"strip_width\": %d,\n", CKPT_EDGE_STRIP_W);
        fprintf(f, "        \"strip_pixels\": %d,\n", CKPT_EDGE_STRIP_PIXELS);
        fputs("        \"left\": [", f);
        for (int s = 0; s < CKPT_EDGE_STRIP_COUNT; s++) {
            double ml = (double)e->strip_luma_sum[s] / (double)CKPT_EDGE_STRIP_PIXELS;
            fprintf(f, "%s{\"nonblack\": %u, \"mean_luma\": %.3f}",
                    s ? ", " : "", e->strip_nonblack[s], ml);
        }
        fputs("],\n", f);
        fputs("        \"right\": [", f);
        for (int s = 0; s < CKPT_EDGE_STRIP_COUNT; s++) {
            int idx = CKPT_EDGE_STRIP_COUNT + s;
            double ml = (double)e->strip_luma_sum[idx] / (double)CKPT_EDGE_STRIP_PIXELS;
            fprintf(f, "%s{\"nonblack\": %u, \"mean_luma\": %.3f}",
                    s ? ", " : "", e->strip_nonblack[idx], ml);
        }
        fputs("],\n", f);
        fprintf(f, "        \"center_nonblack\": %u,\n", e->center_nonblack);
        fprintf(f, "        \"center_mean_luma\": %.3f\n",
                (double)e->center_luma_sum / (double)CKPT_EDGE_CENTER_PIXELS);
        fputs("      },\n", f);
        fputs("      \"state_ram\": {\n", f);
        int wrote_ram = 0;
        for (size_t j = 0; j < CKPT_STATE_RAM_COUNT; j++) {
            if (!e->state_ram_valid[j]) continue;
            if (wrote_ram) fputs(",\n", f);
            char hex[129];
            bytes_to_hex(e->state_ram_bytes[j], s_state_ram_specs[j].size, hex);
            fprintf(f, "        \"0x%08x\": \"%s\"", s_state_ram_specs[j].addr, hex);
            wrote_ram = 1;
        }
        if (wrote_ram) fputc('\n', f);
        fputs("      }\n", f);
        fprintf(f, "    }%s\n", (i + 1 < s_frame_count) ? "," : "");
    }
    fputs("  ],\n", f);

    /* module_trace */
    fputs("  \"module_trace\": [\n", f);
    for (size_t i = 0; i < s_module_count; i++) {
        const CkptModuleEntry *m = &s_modules[i];
        fputs("    {\n", f);
        fputs("      \"name\": ", f); write_json_str(f, m->name); fputs(",\n", f);
        fputs("      \"path\": ", f); write_json_str(f, m->path); fputs(",\n", f);
        fprintf(f, "      \"uid\": \"0x%x\",\n", m->uid);
        fprintf(f, "      \"base\": \"0x%08x\",\n", m->base);
        fprintf(f, "      \"size\": \"0x%x\",\n", m->size);
        fprintf(f, "      \"entry\": \"0x%08x\",\n", m->entry);
        fprintf(f, "      \"gp\": \"0x%08x\",\n", m->gp);
        fprintf(f, "      \"native\": %s,\n", m->native ? "true" : "false");
        fprintf(f, "      \"hle_replaced\": %s,\n", m->hle_replaced ? "true" : "false");
        fputs("      \"dispatch_table\": ", f);
        if (m->dispatch_table[0]) write_json_str(f, m->dispatch_table);
        else fputs("null", f);
        fputc('\n', f);
        fprintf(f, "    }%s\n", (i + 1 < s_module_count) ? "," : "");
    }
    fputs("  ],\n", f);

    /* nid_trace */
    fputs("  \"nid_trace\": [\n", f);
    for (size_t i = 0; i < s_nid_count; i++) {
        const CkptNidEntry *n = &s_nids[i];
        fputs("    {\n", f);
        fputs("      \"library\": ", f); write_json_str(f, n->library); fputs(",\n", f);
        fprintf(f, "      \"nid\": \"0x%08X\",\n", n->nid);
        fputs("      \"name\": ", f); write_json_str(f, n->name); fputs(",\n", f);
        fprintf(f, "      \"implemented\": %s,\n", n->implemented ? "true" : "false");
        fprintf(f, "      \"count\": %llu\n", (unsigned long long)n->count);
        fprintf(f, "    }%s\n", (i + 1 < s_nid_count) ? "," : "");
    }
    fputs("  ],\n", f);

    /* fallback_functions + fallback_by_module */
    size_t prof_n = sr_interp_profile_count();
    CkptModuleFallback mod_fb[CKPT_MAX_MODULES];
    size_t mod_fb_count = 0;

    fputs("  \"fallback_functions\": [\n", f);
    size_t emitted_fb = 0;
    for (size_t i = 0; i < prof_n; i++) {
        SrInterpProfileSummary p;
        if (!sr_interp_profile_get(i, &p)) continue;
        const char *mod_name = p.module && p.module[0] ? p.module : "unknown";
        if (emitted_fb > 0) fputs(",\n", f);
        fputs("    {\n", f);
        fputs("      \"module\": ", f); write_json_str(f, mod_name); fputs(",\n", f);
        fprintf(f, "      \"target\": \"0x%08x\",\n", p.target);
        fprintf(f, "      \"calls\": %llu,\n", (unsigned long long)p.calls);
        fprintf(f, "      \"instructions\": %llu,\n", (unsigned long long)p.instructions);
        fprintf(f, "      \"syscalls\": %llu,\n", (unsigned long long)p.syscalls);
        fprintf(f, "      \"native_handoffs\": %llu,\n", (unsigned long long)p.native_handoffs);
        fprintf(f, "      \"step_limits\": %llu,\n", (unsigned long long)p.step_limits);
        fprintf(f, "      \"returns\": %llu,\n", (unsigned long long)p.returns);
        fprintf(f, "      \"failures\": %llu\n", (unsigned long long)p.failures);
        fputs("    }", f);
        emitted_fb++;

        size_t found = CKPT_MAX_MODULES;
        for (size_t j = 0; j < mod_fb_count; j++) {
            if (strcmp(mod_fb[j].module, mod_name) == 0) {
                found = j;
                break;
            }
        }
        if (found == CKPT_MAX_MODULES && mod_fb_count < CKPT_MAX_MODULES) {
            found = mod_fb_count++;
            memset(&mod_fb[found], 0, sizeof(mod_fb[found]));
            snprintf(mod_fb[found].module, sizeof(mod_fb[found].module), "%s", mod_name);
        }
        if (found < CKPT_MAX_MODULES) {
            mod_fb[found].targets++;
            mod_fb[found].calls += p.calls;
            mod_fb[found].instructions += p.instructions;
            mod_fb[found].failures += p.failures;
        }
    }
    if (emitted_fb > 0) fputc('\n', f);
    fputs("  ],\n", f);

    fputs("  \"fallback_by_module\": {\n", f);
    for (size_t i = 0; i < mod_fb_count; i++) {
        fputs("    ", f);
        write_json_str(f, mod_fb[i].module);
        fprintf(
            f,
            ": {\"targets\": %llu, \"calls\": %llu, \"instructions\": %llu, \"failures\": %llu}%s\n",
            (unsigned long long)mod_fb[i].targets,
            (unsigned long long)mod_fb[i].calls,
            (unsigned long long)mod_fb[i].instructions,
            (unsigned long long)mod_fb[i].failures,
            (i + 1 < mod_fb_count) ? "," : "");
    }
    fputs("  },\n", f);

    /* widescreen */
    {
        SrWidescreenStats ws;
        sr_widescreen_get_stats(&ws);
        fputs("  \"widescreen\": {\n", f);
        fputs("    \"requested_aspect\": ", f);
        write_json_str(f, sr_widescreen_aspect_name(ws.requested_aspect));
        fputs(",\n", f);
        fputs("    \"effective_aspect\": ", f);
        write_json_str(f, sr_widescreen_aspect_name(ws.effective_aspect));
        fputs(",\n", f);
        fprintf(f, "    \"hor_plus_active\": %s,\n", ws.hor_plus_active ? "true" : "false");
        fputs("    \"stage\": ", f);
        if (ws.stage[0]) write_json_str(f, ws.stage);
        else fputs("null", f);
        fputs(",\n", f);
        fputs("    \"stage_policy\": ", f);
        write_json_str(f, sr_widescreen_policy_name(ws.stage_policy));
        fputs(",\n", f);
        fprintf(f, "    \"target_aspect\": %.6f,\n", (double)ws.target_aspect);
        fprintf(f, "    \"hor_plus_sx\": %.6f,\n", (double)ws.hor_plus_sx);
        fprintf(f, "    \"proj_calls\": %llu,\n", (unsigned long long)ws.proj_calls);
        fprintf(f, "    \"proj_patched_calls\": %llu,\n", (unsigned long long)ws.proj_patched_calls);
        fprintf(f, "    \"last_proj_m00\": %.6f,\n", (double)ws.last_proj_m00);
        fprintf(f, "    \"last_proj_m11\": %.6f,\n", (double)ws.last_proj_m11);
        fprintf(f, "    \"last_aspect_ratio\": %.6f,\n", (double)ws.last_aspect_ratio);
        fprintf(f, "    \"cull_aabb_calls\": %llu,\n", (unsigned long long)ws.cull_aabb_calls);
        fprintf(f, "    \"cull_mismatched_proj\": %llu\n", (unsigned long long)ws.cull_mismatched_proj);
        fputs("  },\n", f);
    }

    {
        const SrSpeedState *speed = sr_speed_state();
        fputs("  \"turn_speed\": {\n", f);
        fprintf(f, "    \"setting\": %u,\n", sr_graphics_effective_turn_speed());
        fprintf(f, "    \"vblanks\": %llu,\n", (unsigned long long)speed->vblanks);
        fprintf(f, "    \"span_vblanks\": %llu,\n", (unsigned long long)speed->span_vblanks);
        fprintf(f, "    \"fast_vblanks\": %llu,\n", (unsigned long long)speed->fast_vblanks);
        fprintf(f, "    \"spans\": %u,\n", speed->spans);
        fprintf(f, "    \"cancels\": %u,\n", speed->cancels);
        fprintf(f, "    \"frames_drawn\": %u,\n", g_sr_frame_skip.drawn);
        fprintf(f, "    \"frames_skipped\": %u\n", g_sr_frame_skip.skipped);
        fputs("  },\n  \"pace\": {", f);
        for (int i = 0; i < SR_PACE_COUNT; i++)
            fprintf(f, "%s\"%s\": %u", i ? ", " : "", sr_graphics_pace_name(i),
                    sr_graphics_effective_pace(i));
        fputs("},\n", f);
    }

    /* ui_layout */
    {
        static SrUiStats ui;
        sr_ui_layout_get_stats(&ui);
        double cov = ui.total_through_draws
            ? (double)ui.classified_draws / (double)ui.total_through_draws
            : 1.0;
        const char *mode_name = ui.ui_scale_mode == 1
            ? "integer"
            : (ui.ui_scale_mode == 2 ? "sharp_bilinear" : "auto");
        fputs("  \"ui_layout\": {\n", f);
        fputs("    \"stage\": ", f);
        if (ui.stage[0]) write_json_str(f, ui.stage);
        else fputs("null", f);
        fputs(",\n", f);
        fputs("    \"layer_policy\": ", f);
        write_json_str(f, sr_ui_policy_name(ui.layer_policy));
        fputs(",\n", f);
        fprintf(f, "    \"split_active\": %s,\n", ui.split_active ? "true" : "false");
        fprintf(f, "    \"ui_scale\": %.4f,\n", (double)ui.ui_scale);
        fputs("    \"ui_scale_mode\": ", f);
        write_json_str(f, mode_name ? mode_name : "auto");
        fputs(",\n", f);
        fprintf(f, "    \"output_width\": %u,\n", ui.output_w);
        fprintf(f, "    \"output_height\": %u,\n", ui.output_h);
        fprintf(f, "    \"split_frames\": %llu,\n", (unsigned long long)ui.split_frames);
        fprintf(f, "    \"split_lost\": %llu,\n", (unsigned long long)ui.split_lost);
        fprintf(f, "    \"total_through_draws\": %llu,\n", (unsigned long long)ui.total_through_draws);
        fprintf(f, "    \"classified_draws\": %llu,\n", (unsigned long long)ui.classified_draws);
        fprintf(f, "    \"unclassified_draws\": %llu,\n", (unsigned long long)ui.unclassified_draws);
        fprintf(f, "    \"world_overlay_draws\": %llu,\n", (unsigned long long)ui.world_overlay_draws);
        fprintf(f, "    \"fullscreen_fx_draws\": %llu,\n", (unsigned long long)ui.fullscreen_fx_draws);
        fprintf(f, "    \"ui_pass_draws\": %llu,\n", (unsigned long long)ui.ui_pass_draws);
        fprintf(f, "    \"coverage\": %.6f,\n", cov);
        fputs("    \"regions\": {", f);
        for (size_t i = 0; i < ui.region_hit_count; i++) {
            if (i > 0) fputs(", ", f);
            write_json_str(f, ui.region_hits[i].id);
            fprintf(f, ": %llu", (unsigned long long)ui.region_hits[i].count);
        }
        fputs("},\n", f);
        fputs("    \"draw_samples\": [\n", f);
        for (size_t i = 0; i < ui.sample_count; i++) {
            const SrUiDrawSample *ds = &ui.samples[i];
            fputs("      {\"screen\": ", f);
            write_json_str(f, ds->screen);
            fputs(", \"region_id\": ", f);
            write_json_str(f, ds->region_id);
            fputs(", \"anchor\": ", f);
            write_json_str(f, sr_ui_anchor_name(ds->anchor));
            fputs(", \"layer\": ", f);
            write_json_str(f, sr_ui_layer_name(ds->layer));
            fprintf(f, ", \"classified\": %s", ds->classified ? "true" : "false");
            fprintf(f, ", \"list_addr\": \"0x%08x\"", ds->list_addr);
            fprintf(f, ", \"prim_type\": %d", ds->prim_type);
            fprintf(f, ", \"textured\": %s", ds->textured ? "true" : "false");
            fprintf(f, ", \"tex_fmt\": %u", ds->tex_fmt);
            fputs(", \"tex_key\": ", f);
            write_json_str(f, ds->tex_key);
            fputs(", \"widget\": ", f);
            write_json_str(f, ds->widget);
            fprintf(f, ", \"bbox\": [%.1f, %.1f, %.1f, %.1f]",
                    (double)ds->min_x, (double)ds->min_y,
                    (double)ds->max_x, (double)ds->max_y);
            fprintf(f, ", \"count\": %llu}%s\n",
                    (unsigned long long)ds->count,
                    (i + 1 < ui.sample_count) ? "," : "");
        }
        fputs("    ]\n", f);
        fputs("  },\n", f);
    }

    /* failures */
    fputs("  \"failures\": {\n", f);
    fprintf(f, "    \"unimplemented_hle\": %llu,\n", (unsigned long long)s_fail_unimplemented_hle);
    fprintf(f, "    \"host_crashes\": %llu,\n", (unsigned long long)s_fail_host_crashes);
    fprintf(f, "    \"watchdogs\": %llu,\n", (unsigned long long)s_fail_watchdogs);
    fprintf(f, "    \"interpreter_stops\": %llu,\n", (unsigned long long)s_fail_interpreter_stops);
    fprintf(f, "    \"permissive_fallbacks\": %llu\n", (unsigned long long)s_fail_permissive_fallbacks);
    fputs("  }\n", f);
    fputs("}\n", f);

    if (fclose(f) != 0) {
        fprintf(stderr, "checkpoint: close failed for %s\n", s_json_path);
        return 0;
    }
    fprintf(stderr, "checkpoint: wrote %s (presents=%zu modules=%zu nids=%zu fallbacks=%zu)\n",
            s_json_path, s_frame_count, s_module_count, s_nid_count, emitted_fb);
    return 1;
}
