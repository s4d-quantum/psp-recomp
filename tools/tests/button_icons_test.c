/* The player's buttons in the game's prompts (src/rt/button_icons.c). Synthetic textures only. */
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#include "button_icons.h"
#include "input_bind.h"
#include "recomp.h"

#define XXH_INLINE_ALL
#include "xxhash.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* What button_icons.c takes from the rest of the runtime. */
uint8_t *g_mem;
uint8_t g_scratchpad[0x4000];
int g_sr_gpu_vram_read_watch;
int g_sr_gpu_vram_write_watch;
void sr_gpu_vram_read(uint32_t addr, uint32_t bytes) { (void)addr; (void)bytes; }
void sr_gpu_vram_dirty(uint32_t addr, uint32_t bytes) { (void)addr; (void)bytes; }
void sr_gpu_vram_prepare_write(uint32_t addr, uint32_t bytes) { (void)addr; (void)bytes; }
void sr_oor(uint32_t a, uint32_t v, int store) { (void)a; (void)v; (void)store; }
uint64_t sr_texrep_xxh3_64(const void *data, size_t len) { return XXH3_64bits(data, len); }

static GeState s_ge;
static int s_decodes;
void ge_decode_tex_rgba(uint32_t *out) {
    s_decodes++;
    for (int i = 0; i < s_ge.tex_w * s_ge.tex_h; i++) out[i] = 0xFF000000u + (uint32_t)i;
}

static int s_failures;
#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            fprintf(stderr, "button_icons_test:%d: CHECK(%s) failed\n", __LINE__, #cond); \
            s_failures++;                                                                 \
        }                                                                                 \
    } while (0)

static int is_text(const char *name, const char *expected) {
    char text[4];
    sr_button_icons_text(name, text);
    return strcmp(text, expected) == 0;
}

static void test_names(void) {
    CHECK(is_text("A", "A"));
    CHECK(is_text("f1", "F1"));
    CHECK(is_text("LB", "LB"));
    CHECK(is_text("Cross", "\x01"));
    CHECK(is_text("Space", "\x09"));
    CHECK(is_text("Left Shift", "\x0b"));
    CHECK(is_text("+", "+"));
    CHECK(is_text("Menu", ""));    /* no room */
    CHECK(is_text("#", ""));       /* no glyph */
    CHECK(is_text("", ""));
}

/* Every glyph leaves ink inside its spot and nothing outside. */
static void test_drawing(void) {
    enum { SIZE = 24, SCALE = 3, SIDE = SIZE * SCALE };
    static uint32_t pixels[SIDE * SIDE];
    static const char all[] = "\x01\x02\x03\x04\x05\x06\x07\x08\x09\x0a\x0b"
                              "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789+-";
    SrButtonIconSpot round = {4, 5, 14, 14, 0, SR_BUTTON_ICON_NO_RIM, 3,
                              0xFF000000u, 0xFFFFFFFFu, 0};
    SrButtonIconSpot letter = {4, 5, 14, 14, 0, SR_BUTTON_ICON_NO_RIM, 1,
                               SR_BUTTON_ICON_CLEAR, 0xFFFFFFFFu, 0};
    for (size_t glyph = 0; glyph < sizeof(all) - 1; glyph++) {
        char text[2] = {all[glyph], 0};
        for (int kind = 0; kind < 2; kind++) {
            const SrButtonIconSpot *spot = kind ? &letter : &round;
            int ink = 0, outside = 0;
            for (int i = 0; i < SIDE * SIDE; i++) pixels[i] = 0xFF336699u;
            sr_button_icons_draw_spot(pixels, SIZE, SIZE, SCALE, spot, text);
            for (int y = 0; y < SIDE; y++)
                for (int x = 0; x < SIDE; x++) {
                    uint32_t p = pixels[y * SIDE + x];
                    int in = x >= 4 * SCALE && x < 18 * SCALE && y >= 5 * SCALE && y < 19 * SCALE;
                    if (in) ink += (p & 0xFFu) > 0xF0u && (p >> 8 & 0xFFu) > 0xF0u;
                    else outside += p != 0xFF336699u;
                }
            CHECK(outside == 0);
            CHECK(ink > 20);
            CHECK(ink < 14 * 14 * SCALE * SCALE / 2);
        }
    }
    /* A spot that does not fit is left alone. */
    round.x = 20;
    for (int i = 0; i < SIDE * SIDE; i++) pixels[i] = 1u;
    sr_button_icons_draw_spot(pixels, SIZE, SIZE, SCALE, &round, "A");
    int changed = 0;
    for (int i = 0; i < SIDE * SIDE; i++) changed += pixels[i] != 1u;
    CHECK(changed == 0);
}

static void test_textures(void) {
    enum { ADDRESS = 0x08100000, WIDTH = 32, HEIGHT = 24, BYTES = WIDTH * HEIGHT / 2 };
    static const SrButtonIconSpot spots[] = {
        {0, 0, 16, 16, SR_INPUT_CIRCLE, SR_BUTTON_ICON_NO_RIM, 1, 0xFF000000u, 0xFFFFFFFFu, 0},
        {16, 0, 16, 16, SR_INPUT_L, SR_BUTTON_ICON_NO_RIM, 1, 0xFF000000u, 0xFFFFFFFFu, 0},
    };
    static SrButtonIconTexture table[2];
    uint8_t *texels = (uint8_t *)SR_HOST(ADDRESS);
    for (int i = 0; i < BYTES; i++) texels[i] = (uint8_t)(i * 7);
    table[0] = (SrButtonIconTexture){1u, 64, 64, 8, 1, spots};
    table[1] = (SrButtonIconTexture){sr_texrep_xxh3_64(texels, BYTES), WIDTH, HEIGHT, 4, 2, spots};
    sr_button_icons_set_table(table, 2);
    memset(&s_ge, 0, sizeof(s_ge));
    s_ge.tex_enable = 1;
    s_ge.tex_addr = ADDRESS;
    s_ge.tex_fmt = 4;
    s_ge.tex_bufw = WIDTH;
    s_ge.tex_w = 32;
    s_ge.tex_h = 32;
    s_ge.tex_swizzle = 1;

    sr_button_icons_update(0);
    CHECK(!g_sr_button_icons_active);
    CHECK(!sr_button_icons_resolve(&s_ge));

    sr_input_prompt_set_device(SR_INPUT_KEYBOARD);
    sr_button_icons_set_scale(2);
    sr_button_icons_update(1);
    CHECK(g_sr_button_icons_active);
    const SrTexRepImage *image = sr_button_icons_resolve(&s_ge);
    CHECK(image != NULL);
    if (!image) return;
    CHECK(image->width == 64 && image->height == 48);
    CHECK(image->key_width == 32 && image->key_height == 24);
    CHECK(image->rgba[(20 * 2) * 64 + 5 * 2] == 0xFF000000u + 20 * 32 + 5);   /* outside: copied */
    CHECK(image->rgba[16 * 64 + 2] != 0xFF000000u + 8 * 32 + 1);
    uint32_t id = image->id;
    CHECK(sr_button_icons_resolve(&s_ge) == image && image->id == id && s_decodes == 1);

    /* Another palette is another picture. */
    s_ge.clutram[3] = 5;
    image = sr_button_icons_resolve(&s_ge);
    CHECK(image && image->id != id && s_decodes == 2);

    /* A PlayStation controller has the game's own symbols, but no L: "L1" has no room here. */
    uint32_t generation = sr_button_icons_generation();
    sr_input_prompt_set_device(SR_INPUT_GAMEPAD);
    sr_input_prompt_set_detected_style(SR_INPUT_STYLE_PLAYSTATION);
    sr_button_icons_update(1);
    CHECK(sr_button_icons_generation() != generation);
    CHECK(!sr_button_icons_resolve(&s_ge));
    sr_input_prompt_set_detected_style(SR_INPUT_STYLE_XBOX);
    sr_button_icons_update(1);
    CHECK(sr_button_icons_resolve(&s_ge) != NULL);

    /* Other contents, another layout or no texture: nothing to replace. */
    texels[10] ^= 1u;
    CHECK(!sr_button_icons_resolve(&s_ge));
    texels[10] ^= 1u;
    s_ge.tex_bufw = 64;
    CHECK(!sr_button_icons_resolve(&s_ge));
    s_ge.tex_bufw = WIDTH;
    s_ge.tex_addr = 0x0BFFFFF0u;
    CHECK(!sr_button_icons_resolve(&s_ge));
    sr_button_icons_set_table(NULL, 0);
    s_ge.tex_addr = ADDRESS;
    CHECK(!sr_button_icons_resolve(&s_ge));
}

int main(void) {
    uint8_t *ram = (uint8_t *)calloc(1, 0x04000000u);
    if (!ram) return 1;
    g_mem = ram;
    if (SR_HOST(0x08000000u) != ram) g_mem = ram - ((uint8_t *)SR_HOST(0x08000000u) - ram);
#ifdef _WIN32
    _putenv_s("SR_INPUT_CONFIG", "0");
#else
    setenv("SR_INPUT_CONFIG", "0", 1);
#endif
    CHECK(sr_input_init());
    test_names();
    test_drawing();
    test_textures();
    free(ram);
    if (s_failures) return 1;
    puts("button_icons_test: ok");
    return 0;
}
