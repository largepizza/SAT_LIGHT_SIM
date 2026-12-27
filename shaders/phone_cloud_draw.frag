#version 450
// ── A phone's clouds over the background, in the screen's own pass (blend: colour + alpha x what is there) ──
// Right after taa_restore_colour.frag and under everything drawn in front: the sky's temporal resolve never sees them.
#include "dither.glsl"
layout(set = 0, binding = 0) uniform sampler2D cloudA;
layout(set = 0, binding = 1) uniform sampler2D cloudB;
layout(set = 1, binding = 0) uniform sampler2D skyDepth;   // the resolved background's depth (taa_restore_colour.frag)
layout(push_constant) uniform PC { vec2 texel; float scale; float pad; } pc;
layout(location = 0) out vec4 outColour;
const float kLog = 36.5412;                                // log2(1e9 / 0.01) (include/depth.glsl)
void main()
{
    vec2  uv = gl_FragCoord.xy * pc.texel, sz = vec2(textureSize(cloudA, 0));
    vec4  c  = textureLod(cloudA, uv, 0.0), s = textureGather(cloudB, uv, 2);
    float sMin = min(min(s.x, s.y), min(s.z, s.w));
    // Every pixel of the screen comes here: the ones without a cloud or a shadow, and those inside a cloud, go without the rest.
    if (c.a >= 0.999 && sMin >= 0.998 && max(c.r, max(c.g, c.b)) <= 5e-5) discard;   // (under half a step of the screen's)
    vec4  f  = textureGather(cloudB, uv, 1);
    bool  edge = min(min(f.x, f.y), min(f.z, f.w)) < 0.7 * max(max(f.x, f.y), max(f.z, f.w));
    float shade = 1.0;
    if (edge || sMin < 1.0) {
        // An edge of the ground between the texels: only those that end where this pixel does count.
        float dz = abs(texelFetch(skyDepth, min(ivec2(gl_FragCoord.xy * pc.scale), textureSize(skyDepth, 0) - 1), 0).r);
        float tG = dz > 0.9999 ? 60000.0 : 1e-5 * exp2(dz * kLog);  // km
        vec2  t  = fract(uv * sz - 0.5);
        vec4  w  = vec4((1.0 - t.x) * t.y, t.x * t.y, t.x * (1.0 - t.y), (1.0 - t.x) * (1.0 - t.y));
        shade = dot(s, w);
        if (edge) {
            vec4  k  = vec4(1.0) - smoothstep(vec4(0.12), vec4(0.5), abs(log2(max(f, vec4(1e-4)) / max(tG, 1e-4))) * 0.5);
            if (dot(k * w, vec4(1.0)) < 0.98) {
                vec4 a = textureGather(cloudA, uv, 3);
                vec4 r = textureGather(cloudA, uv, 0), g = textureGather(cloudA, uv, 1), b = textureGather(cloudA, uv, 2);
                vec4 q = w * k + 1e-4;
                q /= dot(q, vec4(1.0));
                c = vec4(dot(r, q), dot(g, q), dot(b, q), dot(a, q));
                shade = dot(s, q);
            }
        }
        if (tG > 50000.0) shade = 1.0;
    }
    vec3 grain = ditherSrgb8(c.rgb, gl_FragCoord.xy);
    if (c.a > 0.996) grain = c.rgb;
    outColour = vec4(grain, c.a * shade);
}
