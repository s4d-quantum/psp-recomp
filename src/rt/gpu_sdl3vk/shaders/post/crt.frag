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

    // Scanlines locked to the logical PSP vertical line count (272).
    float line_phase = uv.y * uPost.source_size.w * 3.14159265;
    float scan = 0.72 + 0.28 * cos(line_phase * 2.0);

    // Subtle 3-pixel RGB aperture grille mask on physical output columns.
    int col = int(floor(gl_FragCoord.x)) % 3;
    vec3 mask = (col == 0) ? vec3(1.06, 0.94, 0.94)
              : (col == 1) ? vec3(0.94, 1.06, 0.94)
                           : vec3(0.94, 0.94, 1.06);

    // Subtle corner vignette.
    vec2 centered = uv * 2.0 - 1.0;
    float vig = 1.0 - 0.22 * dot(centered * vec2(0.85, 0.95), centered * vec2(0.85, 0.95));
    vig = clamp(vig, 0.65, 1.0);

    vec3 crt = c * scan * mask * vig * (1.0 + 0.12 * s);
    out_color = vec4(clamp(mix(c, crt, s), 0.0, 1.0), 1.0);
}
