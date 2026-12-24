/* Shows the player's own buttons in the game's prompts.
 *
 * A game paints its prompts into textures. A table (one per game) says which textures have a
 * PSP button in them and where. When such a texture is drawn, the renderer gets a copy of it
 * with the button the player really has to press (input_bind.h) drawn over each spot. The game's
 * memory is not touched. */
#ifndef PSP_RECOMP_BUTTON_ICONS_H
#define PSP_RECOMP_BUTTON_ICONS_H

#include "ge_shared.h"
#include "texrep.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Colours are 0xAABBGGRR. */
#define SR_BUTTON_ICON_CLEAR 0u   /* fill: with the colour of the spot's top left texel */
#define SR_BUTTON_ICON_NO_RIM (-1)

typedef struct SrButtonIconSpot {
    int16_t x, y, w, h;       /* in texels; round when there is a rim or a fill colour */
    int8_t action;            /* SR_INPUT_* */
    int8_t rim;               /* a ring this many texels inside the spot, or NO_RIM */
    int8_t letters;           /* longest text there is room for */
    uint32_t fill;            /* covers the game's symbol */
    uint32_t ink;
    uint32_t edge;            /* outline of the ink, 0 for none */
} SrButtonIconSpot;

typedef struct SrButtonIconTexture {
    uint64_t hash;            /* XXH3-64 of the stored texels, all rows */
    uint16_t width, height;   /* of the stored image; its width is the GE buffer width */
    uint8_t bits;             /* per texel: 4 or 8, both with a palette */
    uint8_t spot_count;
    const SrButtonIconSpot *spots;
} SrButtonIconTexture;

/* The table must stay valid. */
void sr_button_icons_set_table(const SrButtonIconTexture *textures, int count);

/* Pixels per texel that the renderer draws the game at (1 to 8). */
void sr_button_icons_set_scale(uint32_t scale);
/* Call once per frame: takes over the buttons to show. Not enabled, the game's own pictures
 * are drawn. */
void sr_button_icons_update(int enabled);

/* Nonzero while some prompt differs from the game's own picture. */
extern int g_sr_button_icons_active;
/* Changes whenever the pictures do. */
uint32_t sr_button_icons_generation(void);

/* The picture to draw instead of the GE's texture, or NULL. Valid until the next update. */
const SrTexRepImage *sr_button_icons_resolve(const GeState *ge);

/* The text or symbol for a button's name (sr_input_prompt) in glyphs of draw_spot; empty when
 * there is none short enough. */
void sr_button_icons_text(const char *name, char text[4]);
/* Draws one spot into a picture of stride * scale pixels per row. */
void sr_button_icons_draw_spot(
    uint32_t *pixels, uint32_t stride, uint32_t rows, uint32_t scale,
    const SrButtonIconSpot *spot, const char *text);

#ifdef __cplusplus
}
#endif

#endif
