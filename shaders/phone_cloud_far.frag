#version 450
// ── A phone's flat clouds from high up over the background (phone_cloud_far.comp's picture; blend: colour + alpha x what is there, in phone_cloud_draw.frag's place) ──
// The picture has a texel to 2 x 2 pixels: read with a sharp filter (Catmull-Rom in five reads). While the march and this take over from each other (pc.k) one draw
// holds both: two would show the ground through.
#include "common.glsl"
#include "dither.glsl"
#include "potato_sky.glsl"
layout(set = 0, binding = 0) uniform sampler2D cloudA;       // the march's picture
layout(set = 0, binding = 1) uniform sampler2D cloudB;
layout(set = 0, binding = 2) uniform sampler2D farTex;
layout(set = 0, binding = 3) uniform sampler2D potatoTex;
layout(set = 0, binding = 4) uniform sampler2D glowTex;      // the aurora in the background (sat_sky_phone.frag)
#define CV2_PARAMS_BINDING 8
#define CV2_PARAMS_ONLY
#include "clouds_v2.glsl"
#include "sky_agx.glsl"
layout(push_constant) uniform PC { vec2 texel; float k; float pix; float night; } pc;   // k this layer's share (1: the march is not asked), pix a pixel (rad: phone_storm_far.*)
layout(location = 0) out vec4 outColour;

vec4 sharp(vec2 uv)
{
    vec2 sz = vec2(textureSize(farTex, 0)), p = uv * sz, c = floor(p - 0.5) + 0.5, f = p - c;
    vec2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f)), w1 = 1.0 + f * f * (-2.5 + 1.5 * f), w2 = f * (0.5 + f * (2.0 - 1.5 * f)), w3 = f * f * (-0.5 + 0.5 * f), w = w1 + w2;
    vec2 a = (c - 1.0) / sz, b = (c + w2 / w) / sz, d = (c + 2.0) / sz;
    vec4 r = textureLod(farTex, vec2(b.x, a.y), 0.0) * (w.x * w0.y) + textureLod(farTex, vec2(a.x, b.y), 0.0) * (w0.x * w.y) + textureLod(farTex, b, 0.0) * (w.x * w.y)
           + textureLod(farTex, vec2(d.x, b.y), 0.0) * (w3.x * w.y) + textureLod(farTex, vec2(b.x, d.y), 0.0) * (w.x * w3.y);
    return clamp(r / (w.x * w0.y + w0.x * w.y + w.x * w.y + w3.x * w.y + w.x * w3.y), vec4(0.0), vec4(4.0, 4.0, 4.0, 1.0));
}
void main()
{
    vec2 uv = gl_FragCoord.xy * pc.texel;
    vec4 c  = textureLod(farTex, uv, 0.0);
    // Every pixel of the screen comes here: one without a cloud goes without the rest.
    if (pc.k >= 1.0 && c.a > 0.998 && max(c.r, max(c.g, c.b)) < 5e-5) discard;
    if (c.a < 0.998) c = sharp(uv);
    // The aurora is in the background these clouds are laid over, and stands before them.
    if (pc.night > 0.5 && c.a < 0.99) {
        vec3 g = textureLod(glowTex, uv, 0.0).rgb;
        if (max(g.r, max(g.g, g.b)) > 1e-7)
            c.rgb += max(skyAgX(g * texelFetch(potatoTex, ivec2(kPotatoHdrExpo, kPotatoRowH), 0).x) - skyAgX(vec3(0.0)), vec3(0.0)) * (1.0 - c.a);
    }
    if (pc.k < 1.0) {
        vec4 a = textureLod(cloudA, uv, 0.0);
        c = mix(vec4(a.rgb, a.a * textureLod(cloudB, uv, 0.0).z), c, pc.k);
    }
    outColour = vec4(c.a > 0.996 ? c.rgb : ditherSrgb8(c.rgb, gl_FragCoord.xy), c.a);
}
