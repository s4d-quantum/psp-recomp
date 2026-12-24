#include "button_icons.h"

#include "input_bind.h"
#include "recomp.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- glyphs ------------------------------------------------------------------------- */

/* Symbols have codes below space. */
enum {
    GLYPH_CROSS = 1, GLYPH_CIRCLE, GLYPH_SQUARE, GLYPH_TRIANGLE,
    GLYPH_UP, GLYPH_DOWN, GLYPH_LEFT, GLYPH_RIGHT,
    GLYPH_SPACE, GLYPH_ENTER, GLYPH_SHIFT,
    GLYPH_SYMBOLS,
};

/* Pen strokes on a grid 4 wide and 6 high: points are two digits (x, y from the top), '|' lifts
 * the pen. */
static const char *const s_symbols[GLYPH_SYMBOLS] = {
    [GLYPH_CROSS] = "01 45|05 41",
    [GLYPH_CIRCLE] = "",   /* drawn as a ring */
    [GLYPH_SQUARE] = "01 41 45 05 01",
    [GLYPH_TRIANGLE] = "20 45 05 20",
    [GLYPH_UP] = "26 20|02 20 42",
    [GLYPH_DOWN] = "20 26|04 26 44",
    [GLYPH_LEFT] = "43 03|21 03 25",
    [GLYPH_RIGHT] = "03 43|21 43 25",
    [GLYPH_SPACE] = "03 05 45 43",
    [GLYPH_ENTER] = "41 44 04|22 04 26",
    [GLYPH_SHIFT] = "20 03 13 16 36 33 43 20",
};
static const char *const s_letters[26] = {
    "06 20 46|14 34", "00 06 36 45 44 33 03|00 30 41 42 33", "41 30 10 01 05 16 36 45",
    "00 06 26 44 42 20 00", "40 00 06 46|03 33", "40 00 06|03 33",
    "41 30 10 01 05 16 36 45 43 23", "00 06|40 46|03 43", "20 26", "40 45 36 16 05",
    "00 06|40 03 46", "00 06 46", "06 00 23 40 46", "06 00 46 40",
    "10 01 05 16 36 45 41 30 10", "06 00 30 41 42 33 03",
    "10 01 05 16 36 45 41 30 10|24 46", "06 00 30 41 42 33 03|23 46",
    "41 30 10 01 02 13 33 44 45 36 16 05", "00 40|20 26", "00 05 16 36 45 40", "00 26 40",
    "00 16 22 36 40", "00 46|40 06", "00 23 40|23 26", "00 40 06 46",
};
static const char *const s_digits[10] = {
    "10 01 05 16 36 45 41 30 10|31 15", "11 20 26", "01 10 30 41 42 06 46",
    "01 10 30 41 42 33 44 45 36 16 05|13 33", "36 30 04 44", "40 00 02 32 43 45 36 16 05",
    "41 30 10 01 05 16 36 45 44 33 13 04", "00 40 16",
    "13 02 01 10 30 41 42 33 13 04 05 16 36 45 44 33", "05 16 36 45 41 30 10 01 02 13 33 42",
};

static const char *glyph_strokes(char glyph) {
    if (glyph > 0 && glyph < GLYPH_SYMBOLS) return s_symbols[(int)glyph];
    if (glyph >= 'A' && glyph <= 'Z') return s_letters[glyph - 'A'];
    if (glyph >= '0' && glyph <= '9') return s_digits[glyph - '0'];
    if (glyph == '+') return "21 25|03 43";
    if (glyph == '-') return "03 43";
    return NULL;
}

void sr_button_icons_text(const char *name, char text[4]) {
    static const struct {
        const char *name, *text;
    } names[] = {
        {"Cross", "\x01"}, {"Circle", "\x02"}, {"Square", "\x03"}, {"Triangle", "\x04"},
        {"D-Pad Up", "\x05"}, {"D-Pad Down", "\x06"},
        {"D-Pad Left", "\x07"}, {"D-Pad Right", "\x08"},
        {"Up", "\x05"}, {"Down", "\x06"}, {"Left", "\x07"}, {"Right", "\x08"},
        {"Space", "\x09"}, {"Enter", "\x0a"},
        {"Shift", "\x0b"}, {"Left Shift", "\x0b"}, {"Right Shift", "\x0b"},
        {"Ctrl", "CTL"}, {"Left Ctrl", "CTL"}, {"Right Ctrl", "CTL"},
        {"Left Alt", "ALT"}, {"Right Alt", "ALT"}, {"Escape", "ESC"}, {"Backspace", "BSP"},
        {"Left Stick Click", "LS"}, {"Right Stick Click", "RS"},
    };
    memset(text, 0, 4);
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (strcmp(name, names[i].name) != 0) continue;
        memcpy(text, names[i].text, strlen(names[i].text));
        return;
    }
    size_t length = strlen(name);
    if (!length || length > 3) return;
    for (size_t i = 0; i < length; i++) {
        char c = name[i];
        text[i] = c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c;
        if (!glyph_strokes(text[i])) {
            memset(text, 0, 4);
            return;
        }
    }
}

/* ---- drawing ------------------------------------------------------------------------ */

static float segment_distance(float x, float y, float ax, float ay, float bx, float by) {
    float dx = bx - ax, dy = by - ay, length = dx * dx + dy * dy;
    float t = length > 0.0f ? ((x - ax) * dx + (y - ay) * dy) / length : 0.0f;
    t = t < 0.0f ? 0.0f : t > 1.0f ? 1.0f : t;
    return hypotf(x - ax - t * dx, y - ay - t * dy);
}

/* Distance to a glyph whose grid starts at left, top and has steps of step_x, step_y. */
static float glyph_distance(
    char glyph, float x, float y, float left, float top, float step_x, float step_y) {
    if (glyph == GLYPH_CIRCLE)
        return fabsf(hypotf(x - left - 2.0f * step_x, y - top - 3.0f * step_y) - 2.4f * step_x);
    const char *s = glyph_strokes(glyph);
    float best = 1e9f, px = 0.0f, py = 0.0f;
    int down = 0;
    while (s && *s) {
        if (*s == ' ' || *s == '|') {
            if (*s++ == '|') down = 0;
            continue;
        }
        float qx = left + (float)(s[0] - '0') * step_x, qy = top + (float)(s[1] - '0') * step_y;
        if (down) {
            float d = segment_distance(x, y, px, py, qx, qy);
            if (d < best) best = d;
        }
        px = qx;
        py = qy;
        down = 1;
        s += 2;
    }
    return best;
}

static uint32_t blend(uint32_t under, uint32_t over, float cover) {
    if (cover <= 0.0f) return under;
    if (cover > 1.0f) cover = 1.0f;
    float oa = (float)(over >> 24) / 255.0f * cover, ua = (float)(under >> 24) / 255.0f;
    float alpha = oa + ua * (1.0f - oa);
    if (alpha <= 0.0f) return under & 0x00FFFFFFu;
    uint32_t out = (uint32_t)(alpha * 255.0f + 0.5f) << 24;
    for (int shift = 0; shift < 24; shift += 8) {
        float o = (float)((over >> shift) & 255u), u = (float)((under >> shift) & 255u);
        out |= (uint32_t)((o * oa + u * ua * (1.0f - oa)) / alpha + 0.5f) << shift;
    }
    return out;
}

void sr_button_icons_draw_spot(
    uint32_t *pixels, uint32_t stride, uint32_t rows, uint32_t scale,
    const SrButtonIconSpot *spot, const char *text) {
    int letters = (int)strlen(text);
    if (!letters || spot->x < 0 || spot->y < 0 ||
        (uint32_t)(spot->x + spot->w) > stride || (uint32_t)(spot->y + spot->h) > rows)
        return;
    int round = spot->fill != SR_BUTTON_ICON_CLEAR || spot->rim != SR_BUTTON_ICON_NO_RIM;
    float w = spot->w, h = spot->h, radius = (w < h ? w : h) * 0.5f;
    /* Everything is in texels from the spot's corner; a pixel is 1 / scale wide. */
    float pen = round ? radius * 0.18f : h * 0.18f;
    float box_h = round ? radius * 1.0f : h - pen - 1.0f;
    float box_w = round ? radius * 0.95f : w - pen - 1.0f;
    if (round && w < 15.0f) {   /* small ones need the room */
        box_h *= 1.15f;
        box_w *= 1.15f;
    }
    if (letters > 1 && round) box_w = radius * (spot->rim == SR_BUTTON_ICON_NO_RIM ? 1.25f : 1.1f);
    float gap = letters > 1 ? box_w * 0.14f : 0.0f;
    float letter_w = (box_w - gap * (float)(letters - 1)) / (float)letters;
    if (letters > 1) pen *= letters > 2 ? 0.65f : 0.8f;
    if (letters > 2) box_h *= 0.8f;
    if (letter_w > box_h * 0.72f && *text >= ' ') letter_w = box_h * 0.72f;
    if (*text < ' ') {   /* symbols are as wide as high */
        box_h *= 1.1f;
        letter_w = box_h * 0.8f;
    }
    float total = letter_w * (float)letters + gap * (float)(letters - 1);
    float left = (w - total) * 0.5f, top = (h - box_h) * 0.5f;
    if (pen * (float)scale < 1.3f) pen = 1.3f / (float)scale;

    uint32_t row = stride * scale;
    uint32_t *corner = pixels + (size_t)spot->y * scale * row + (size_t)spot->x * scale;
    uint32_t clear = *corner, fill = spot->fill != SR_BUTTON_ICON_CLEAR ? spot->fill : clear;
    for (uint32_t py = 0; py < (uint32_t)spot->h * scale; py++) {
        for (uint32_t px = 0; px < (uint32_t)spot->w * scale; px++) {
            float x = ((float)px + 0.5f) / (float)scale, y = ((float)py + 0.5f) / (float)scale;
            uint32_t *out = corner + (size_t)py * row + px;
            float from_centre = hypotf(x - w * 0.5f, y - h * 0.5f);
            if (spot->fill == SR_BUTTON_ICON_CLEAR) {
                *out = clear;
            } else {
                *out = blend(*out, fill, (radius - from_centre) * (float)scale + 0.5f);
            }
            float ink = 1e9f;
            for (int i = 0; i < letters; i++) {
                float d = glyph_distance(
                    text[i], x, y, left + (float)i * (letter_w + gap), top,
                    letter_w * 0.25f, box_h / 6.0f);
                if (d < ink) ink = d;
            }
            ink -= pen * 0.5f;
            if (spot->rim != SR_BUTTON_ICON_NO_RIM) {
                float thick = radius * 0.05f;
                if (thick * (float)scale < 0.5f) thick = 0.5f / (float)scale;
                float rim = fabsf(from_centre - (radius - (float)spot->rim - thick)) - thick;
                if (rim < ink) ink = rim;
            }
            if (spot->edge) *out = blend(*out, spot->edge, (1.0f - ink) * (float)scale + 0.5f);
            *out = blend(*out, spot->ink, 0.5f - ink * (float)scale);
        }
    }
}

/* ---- textures ----------------------------------------------------------------------- */

typedef struct Picture {
    SrTexRepImage image;
    uint64_t palette;
    uint32_t generation;
} Picture;

int g_sr_button_icons_active;
static const SrButtonIconTexture *s_textures;
static int s_texture_count;
static Picture *s_pictures;
static char s_text[SR_INPUT_ACTIONS][4];   /* empty: the game's own picture is right */
static uint32_t s_scale = 1;
static uint32_t s_generation;
static uint32_t s_next_id = 0x40000000u;   /* texrep.c counts from 1 */

void sr_button_icons_set_table(const SrButtonIconTexture *textures, int count) {
    for (int i = 0; s_pictures && i < s_texture_count; i++) free(s_pictures[i].image.rgba);
    free(s_pictures);
    s_pictures = count > 0 ? (Picture *)calloc((size_t)count, sizeof(*s_pictures)) : NULL;
    s_textures = textures;
    s_texture_count = s_pictures ? count : 0;
    s_generation++;
}

void sr_button_icons_set_scale(uint32_t scale) {
    if (scale < 1) scale = 1;
    if (scale > 8) scale = 8;
    if (scale != s_scale) s_generation++;
    s_scale = scale;
}

void sr_button_icons_update(int enabled) {
    char text[SR_INPUT_ACTIONS][4];
    int active = 0;
    memset(text, 0, sizeof(text));
    for (int action = 0; enabled && s_texture_count && action < SR_INPUT_ACTIONS; action++) {
        const char *name = sr_input_prompt(action);
        if (strcmp(name, sr_input_row_label(action)) == 0) continue;
        sr_button_icons_text(name, text[action]);
        active |= text[action][0] != 0;
    }
    if (memcmp(text, s_text, sizeof(text)) != 0) {
        memcpy(s_text, text, sizeof(text));
        s_generation++;
    }
    g_sr_button_icons_active = active;
}

uint32_t sr_button_icons_generation(void) {
    return s_generation;
}

static int spot_changes(const SrButtonIconSpot *spot) {
    const char *text = s_text[spot->action];
    return text[0] && strlen(text) <= (size_t)spot->letters;
}

static int make_picture(Picture *picture, const SrButtonIconTexture *texture, const GeState *ge) {
    uint32_t w = texture->width, h = texture->height;
    size_t whole = (size_t)ge->tex_w * (size_t)ge->tex_h;
    uint32_t *decoded = (uint32_t *)malloc(whole * sizeof(*decoded));
    uint32_t *pixels = (uint32_t *)malloc((size_t)w * h * s_scale * s_scale * sizeof(*pixels));
    if (!decoded || !pixels) {
        free(decoded);
        free(pixels);
        return 0;
    }
    ge_decode_tex_rgba(decoded);
    for (uint32_t y = 0; y < h * s_scale; y++)
        for (uint32_t x = 0; x < w * s_scale; x++)
            pixels[(size_t)y * w * s_scale + x] =
                decoded[(size_t)(y / s_scale) * (size_t)ge->tex_w + x / s_scale];
    free(decoded);
    for (int i = 0; i < texture->spot_count; i++) {
        const SrButtonIconSpot *spot = &texture->spots[i];
        if (spot_changes(spot))
            sr_button_icons_draw_spot(pixels, w, h, s_scale, spot, s_text[spot->action]);
    }
    free(picture->image.rgba);
    memset(&picture->image, 0, sizeof(picture->image));
    picture->image.id = s_next_id++;
    picture->image.width = w * s_scale;
    picture->image.height = h * s_scale;
    picture->image.key_width = w;
    picture->image.key_height = h;
    picture->image.rgba = pixels;
    return 1;
}

const SrTexRepImage *sr_button_icons_resolve(const GeState *ge) {
    if (!g_sr_button_icons_active || !ge->tex_enable || ge->clear || !ge->tex_swizzle) return NULL;
    uint32_t bits = ge->tex_fmt == 4 ? 4 : ge->tex_fmt == 5 ? 8 : 0;
    uint64_t hash = 0;
    uint32_t hashed = 0;
    if (!bits) return NULL;
    for (int i = 0; i < s_texture_count; i++) {
        const SrButtonIconTexture *texture = &s_textures[i];
        if (texture->bits != bits || texture->width != ge->tex_bufw ||
            texture->width > (uint32_t)ge->tex_w || texture->height > (uint32_t)ge->tex_h)
            continue;
        uint32_t bytes = (uint32_t)texture->width * texture->height * bits / 8u;
        if (!sr_inrange(ge->tex_addr) || !sr_inrange(ge->tex_addr + bytes - 1u)) return NULL;
        if (bytes != hashed) hash = sr_texrep_xxh3_64(SR_HOST(ge->tex_addr), bytes);
        hashed = bytes;
        if (hash != texture->hash) continue;

        int changes = 0;
        for (int s = 0; s < texture->spot_count; s++) changes |= spot_changes(&texture->spots[s]);
        if (!changes) return NULL;
        Picture *picture = &s_pictures[i];
        uint64_t palette = sr_texrep_xxh3_64(ge->clutram, bits == 4 ? 64 : 1024) ^ ge->clut_fmt;
        if (!picture->image.rgba || picture->generation != s_generation ||
            picture->palette != palette) {
            if (!make_picture(picture, texture, ge)) return NULL;
            picture->generation = s_generation;
            picture->palette = palette;
        }
        return &picture->image;
    }
    return NULL;
}
