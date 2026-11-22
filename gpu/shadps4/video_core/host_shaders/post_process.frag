// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#version 450

layout (location = 0) in vec2 uv;
layout (location = 0) out vec4 color;

layout (binding = 0) uniform sampler2D texSampler;

layout (push_constant) uniform settings {
    float gamma;
    bool hdr;
    bool srgb_input;
    float video_half;
} pp;

const float cutoff = 0.0031308, a = 1.055, b = 0.055, d = 12.92;
vec3 gamma(vec3 rgb) {
    return mix(
        a * pow(rgb, vec3(1.0 / (2.4 + 1.0 - pp.gamma))) - b,
        d * rgb / pp.gamma,
        lessThan(rgb, vec3(cutoff))
    );
}

// Exact inverse of gamma() at unit gamma, for buffers that are sRGB encoded but must be sampled
// through a UNORM view because Vulkan has no sRGB variant of the 10-bit format.
vec3 degamma(vec3 rgb) {
    return mix(
        pow(max(rgb + b, 0.0) / a, vec3(2.4)),
        rgb / d,
        lessThan(rgb, vec3(d * cutoff))
    );
}

// Video side fill. Beside a centred 16:9 video, pixels that are still black take the colour of the video's own edge,
// which then fades, with distance from the video, into a dim blur of the whole picture. At the video's edge the fill is
// the video's own edge pixel, so there is no seam. Pixels that are not black (a backdrop, text) are never replaced.
const float fill_dim = 0.5;

vec3 blurred_video(float edge, float y) {
    vec3 sum = vec3(0.0);
    float weight = 0.0;
    for (int i = -6; i <= 6; ++i) {
        for (int j = -2; j <= 2; ++j) {
            float w = (1.0 - abs(float(i)) / 7.0) * (1.0 - abs(float(j)) / 3.0);
            vec2 p = vec2(mix(edge, 1.0 - edge, 0.5 + float(i) / 13.0), clamp(y + float(j) * 0.06, 0.0, 1.0));
            sum += textureLod(texSampler, p, 0.0).rgb * w;
            weight += w;
        }
    }
    return sum / weight;
}

vec4 side_fill(vec4 pixel) {
    float edge = 0.5 - pp.video_half;
    float t = clamp((abs(uv.x - 0.5) - pp.video_half) / edge, 0.0, 1.0);
    float black = 1.0 - smoothstep(0.02, 0.08, max(pixel.r, max(pixel.g, pixel.b)));
    if (black <= 0.0) {
        return pixel;
    }
    float inner = uv.x < 0.5 ? edge + 1.0 / float(textureSize(texSampler, 0).x) : 1.0 - edge - 1.0 / float(textureSize(texSampler, 0).x);
    vec3 edge_color = textureLod(texSampler, vec2(inner, uv.y), 0.0).rgb;
    vec3 ambient = blurred_video(edge, uv.y) * fill_dim;
    vec3 fill = mix(edge_color, ambient, smoothstep(0.0, 1.0, t));
    return vec4(mix(pixel.rgb, fill, black), pixel.a);
}

void main() {
    vec4 color_linear = texture(texSampler, uv);
    if (pp.video_half > 0.0 && abs(uv.x - 0.5) > pp.video_half) {
        color_linear = side_fill(color_linear);
    }
    if (pp.hdr) {
        color = color_linear;
    } else {
        if (pp.srgb_input) color_linear.rgb = degamma(color_linear.rgb);
        color = vec4(gamma(color_linear.rgb), color_linear.a);
    }
}
