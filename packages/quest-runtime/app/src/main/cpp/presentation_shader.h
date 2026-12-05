#pragma once
namespace quest {
inline constexpr const char* presentationVertex=R"(#version 300 es
precision highp float;
out vec2 localUV;
void main() {
    vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
    localUV = vec2(p.x, 1.0 - p.y);
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
})";
inline constexpr const char* presentationFragment=R"(#version 300 es
precision highp float;
in vec2 localUV;
uniform sampler2D frame;
uniform sampler2D regions;
uniform int eye;
uniform int format;
uniform bool preserveAlpha;
uniform bool decode;
uniform bool protectTimingGraph;
uniform vec4 crop;
uniform vec2 surroundSize;
uniform float focusSize;
uniform int region;
out vec4 color;
vec4 sampleRegion(vec2 point, vec2 size, float offset) {
    vec2 texel = clamp(point * size, vec2(0.5), size - 0.5);
    vec2 atlasSize = vec2(surroundSize.x + focusSize, max(surroundSize.y, focusSize));
    return texture(regions, (texel + vec2(offset, 0.0)) / atlasSize);
}
vec4 sampleFrame(vec2 point) {
    point.x = (point.x + float(eye)) * 0.5;
    vec4 result = texture(frame, point);
    if (format == 44 || format == 50) result.rgb = result.bgr;
    if (decode) {
        vec3 low = result.rgb / 12.92;
        vec3 high = pow((result.rgb + 0.055) / 1.055, vec3(2.4));
        result.rgb = mix(low, high, step(vec3(0.04045), result.rgb));
    }
    if (!preserveAlpha) result.a = 1.0;
    return result;
}
void main() {
    if (region == 2) {
        // SteamVR draws its in-HMD timing graph into the lower center of
        // the eye image. Keep the thin markers at source resolution.
        float graph = 0.0;
        if (protectTimingGraph) {
            float horizontal = smoothstep(0.08, 0.19, min(localUV.x, 1.0 - localUV.x));
            graph = horizontal * smoothstep(0.48, 0.57, localUV.y);
        }
        if (graph == 1.0) {
            color = sampleFrame(localUV);
            return;
        }
        vec2 point = (localUV - crop.xy) / (crop.zw - crop.xy);
        vec2 edge = min(point, 1.0 - point);
        float weight = smoothstep(0.0, 0.075, min(edge.x, edge.y));
        if (weight < 1.0)
            color = sampleRegion(vec2(localUV.x, 1.0 - localUV.y), surroundSize, 0.0);
        if (weight > 0.0) {
            vec4 detail = sampleRegion(vec2(point.x, 1.0 - point.y), vec2(focusSize), surroundSize.x);
            color = weight == 1.0 ? detail : mix(color, detail, weight);
        }
        if (graph > 0.0) color = mix(color, sampleFrame(localUV), graph);
        return;
    }
    color = sampleFrame(region == 1 ? mix(crop.xy, crop.zw, localUV) : localUV);
})";
}
