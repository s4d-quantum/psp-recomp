#version 450

layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 out_color;

layout(set = 0, binding = 0) uniform sampler2D uSource;

layout(push_constant) uniform PostParams {
    vec4 texel_size;   // (1/w, 1/h, w, h) of bloom target
    vec4 source_size;  // (1/480, 1/272, 480, 272)
    vec4 params;       // x = strength, y = threshold
} uPost;

void main() {
    vec2 o = uPost.texel_size.xy * 0.25;
    vec3 c = texture(uSource, uv + vec2(-o.x, -o.y)).rgb;
    c += texture(uSource, uv + vec2( o.x, -o.y)).rgb;
    c += texture(uSource, uv + vec2(-o.x,  o.y)).rgb;
    c += texture(uSource, uv + vec2( o.x,  o.y)).rgb;
    c *= 0.25;

    float luma = dot(c, vec3(0.2126, 0.7152, 0.0722));
    float threshold = max(uPost.params.y, 0.0);
    float knee = 0.25;
    float soft = clamp(luma - threshold + knee, 0.0, 2.0 * knee);
    soft = (soft * soft) / (4.0 * knee + 1e-5);
    float contrib = max(soft, luma - threshold) / max(luma, 1e-5);

    out_color = vec4(c * max(contrib, 0.0), 1.0);
}
