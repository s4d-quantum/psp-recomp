#ifndef GE_SDL3VK_UV_LIMITS_H
#define GE_SDL3VK_UV_LIMITS_H

#include <math.h>

/* Texture coordinates a filtered 2D draw may sample, so that a target larger than the PSP's
 * reads no texel that the draw does not read at the PSP's own size.
 *
 * A 2D draw at 480x272 samples at pixel centres. A 1:1 quad with u from 0 to 224 samples at
 * 0.5 .. 223.5: every sample hits a texel's centre and the filter reads only that texel. With
 * a target twice as large the last sample is at 223.75 and a quarter of texel 224 is mixed in,
 * which the game never meant to show (in a texture 256 wide with rows of 224 texels, it is the
 * first texel of the next row). Limiting samples to the centres of the outermost PSP pixels
 * keeps them out and leaves everything between them alone. */

typedef struct GeVkUvLimits {
    float u0, v0, u1, v1;
} GeVkUvLimits;

/* step: texels per PSP pixel. texel: size of one stored texel in PSP texels, below 1 for a
 * replaced or upscaled texture, whose own edge texels reach further out. */
static inline void ge_vk_uv_limit_axis(
    float a, float b, float step, float texel, float *low, float *high) {
    float margin = 0.5f * fminf(fabsf(step), texel);
    float lo = fminf(a, b), hi = fmaxf(a, b);
    if (hi - lo < 2.0f * margin) {
        *low = *high = 0.5f * (lo + hi);
        return;
    }
    *low = lo + margin;
    *high = hi - margin;
}

/* du, dv: texels per PSP pixel along each axis of the rectangle. */
static inline GeVkUvLimits ge_vk_uv_limits_rect(
    float u0, float v0, float u1, float v1, float du, float dv,
    float texel_u, float texel_v) {
    GeVkUvLimits limits;
    ge_vk_uv_limit_axis(u0, u1, du, texel_u, &limits.u0, &limits.u1);
    ge_vk_uv_limit_axis(v0, v1, dv, texel_v, &limits.v0, &limits.v1);
    return limits;
}

/* x, y in PSP pixels; u, v in texels. The two triangles of a quad get the same limits. */
static inline GeVkUvLimits ge_vk_uv_limits_triangle(
    const float x[3], const float y[3], const float u[3], const float v[3],
    float texel_u, float texel_v) {
    float x1 = x[1] - x[0], y1 = y[1] - y[0];
    float x2 = x[2] - x[0], y2 = y[2] - y[0];
    float u1 = u[1] - u[0], v1 = v[1] - v[0];
    float u2 = u[2] - u[0], v2 = v[2] - v[0];
    float area = x1 * y2 - x2 * y1;
    float du = 0.0f, dv = 0.0f;
    if (area != 0.0f) {
        du = (fabsf(u1 * y2 - u2 * y1) + fabsf(u2 * x1 - u1 * x2)) / fabsf(area);
        dv = (fabsf(v1 * y2 - v2 * y1) + fabsf(v2 * x1 - v1 * x2)) / fabsf(area);
    }
    return ge_vk_uv_limits_rect(
        fminf(u[0], fminf(u[1], u[2])), fminf(v[0], fminf(v[1], v[2])),
        fmaxf(u[0], fmaxf(u[1], u[2])), fmaxf(v[0], fmaxf(v[1], v[2])),
        du, dv, texel_u, texel_v);
}

#endif
