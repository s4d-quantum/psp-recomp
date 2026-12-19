#version 450

layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 out_color;

layout(set = 0, binding = 0) uniform sampler2D uSource;

layout(push_constant) uniform PostParams {
    vec4 texel_size;   // (1/w, 1/h, w, h)
    vec4 source_size;  // (1/480, 1/272, 480, 272)
    vec4 params;       // x = sharpness [0..1]
} uPost;

void main() {
    vec3 c = texture(uSource, uv).rgb;
    float sharpness = clamp(uPost.params.x, 0.0, 1.0);
    if (sharpness <= 0.0) {
        out_color = vec4(c, 1.0);
        return;
    }

    vec2 dx = vec2(uPost.texel_size.x, 0.0);
    vec2 dy = vec2(0.0, uPost.texel_size.y);
    vec3 n = texture(uSource, uv - dy).rgb;
    vec3 s = texture(uSource, uv + dy).rgb;
    vec3 w = texture(uSource, uv - dx).rgb;
    vec3 e = texture(uSource, uv + dx).rgb;

    vec3 mn = min(min(min(n, s), min(w, e)), c);
    vec3 mx = max(max(max(n, s), max(w, e)), c);

    vec3 inv_mx = 1.0 / max(mx, vec3(1e-5));
    vec3 amp = clamp(min(mn, 1.0 - mx) * inv_mx, 0.0, 1.0);
    amp = sqrt(amp);

    float peak = -1.0 / mix(8.0, 5.0, sharpness);
    vec3 weight = amp * peak;
    vec3 rcp_norm = 1.0 / (1.0 + 4.0 * weight);
    vec3 sharpened = ((n + s + w + e) * weight + c) * rcp_norm;

    out_color = vec4(clamp(sharpened, 0.0, 1.0), 1.0);
}
