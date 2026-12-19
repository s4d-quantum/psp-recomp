#version 450

layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 out_color;

layout(set = 0, binding = 0) uniform sampler2D uSource;

layout(push_constant) uniform PostParams {
    vec4 texel_size;   // (1/w, 1/h, w, h)
    vec4 source_size;  // (1/480, 1/272, 480, 272)
    vec4 params;       // x = strength [0..1]
} uPost;

void main() {
    vec3 c = texture(uSource, uv).rgb;
    float s = clamp(uPost.params.x, 0.0, 1.0);
    if (s <= 0.0) {
        out_color = vec4(c, 1.0);
        return;
    }

    // PSP LCD pixel grid synced to 480x272 logical cells.
    vec2 cell = fract(uv * uPost.source_size.zw);
    float bx = smoothstep(0.0, 0.12, cell.x) * smoothstep(1.0, 0.88, cell.x);
    float by = smoothstep(0.0, 0.12, cell.y) * smoothstep(1.0, 0.88, cell.y);
    float grid = 0.72 + 0.28 * (bx * by);

    // Subtle RGB horizontal subpixel tint inside each PSP cell.
    vec3 sub = (cell.x < 0.333333) ? vec3(1.05, 0.96, 0.96)
             : (cell.x < 0.666667) ? vec3(0.96, 1.05, 0.96)
                                   : vec3(0.96, 0.96, 1.05);

    vec3 lcd = c * grid * sub * (1.0 + 0.10 * s);
    out_color = vec4(clamp(mix(c, lcd, s), 0.0, 1.0), 1.0);
}
