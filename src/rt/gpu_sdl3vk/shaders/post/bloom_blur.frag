#version 450

layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 out_color;

layout(set = 0, binding = 0) uniform sampler2D uSource;

layout(push_constant) uniform PostParams {
    vec4 texel_size;   // (1/w, 1/h, w, h)
    vec4 source_size;  // (1/480, 1/272, 480, 272)
    vec4 params;       // xy = blur direction (1,0) or (0,1)
} uPost;

void main() {
    vec2 dir = uPost.params.xy * uPost.texel_size.xy;
    vec3 sum = texture(uSource, uv).rgb * 0.22702703;
    sum += texture(uSource, uv + dir * 1.38461538).rgb * 0.31621622;
    sum += texture(uSource, uv - dir * 1.38461538).rgb * 0.31621622;
    sum += texture(uSource, uv + dir * 3.23076923).rgb * 0.07027027;
    sum += texture(uSource, uv - dir * 3.23076923).rgb * 0.07027027;
    out_color = vec4(sum, 1.0);
}
