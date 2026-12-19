#version 450

layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 out_color;

layout(set = 0, binding = 0) uniform sampler2D uSource;
layout(set = 0, binding = 1) uniform sampler2D uAux;

layout(push_constant) uniform PostParams {
    vec4 texel_size;   // (1/w, 1/h, w, h)
    vec4 source_size;  // (1/480, 1/272, 480, 272)
    vec4 params;       // x = bloom strength
} uPost;

void main() {
    vec3 scene = texture(uSource, uv).rgb;
    vec3 bloom = texture(uAux, uv).rgb;
    float strength = max(uPost.params.x, 0.0);
    out_color = vec4(clamp(scene + bloom * strength, 0.0, 1.0), 1.0);
}
