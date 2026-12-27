#version 450
// ── A phone's lightning: the light of a flash inside a storm on the clouds round it (blend: a screen, over phone_cloud_draw.frag's) ──
// Drawn by itself and only while something flashes: in the march it would go through the joined frames and come late and in squares.
#include "dither.glsl"
#define PCL_SET 0
#define PCL_B0 2
#define PCL_NO_UP
#define PCL_UBO_ONLY
#include "phone_cloud_map.glsl"
#define PST_SET 0
#define PST_B0 3
#include "phone_storms.glsl"
layout(set = 0, binding = 0) uniform sampler2D cloudA;
layout(set = 0, binding = 1) uniform sampler2D cloudB;
layout(push_constant) uniform PC { vec2 texel; } pc;
layout(location = 0) out vec4 outColour;
void main()
{
    vec2  uv = gl_FragCoord.xy * pc.texel, ndc = uv * 2.0 - 1.0;
    float cover = 1.0 - textureLod(cloudA, uv, 0.0).a;
    vec2  o = 1.5 / vec2(textureSize(cloudB, 0));
    float t = 250.0 * (textureLod(cloudB, uv + vec2(-o.x, -o.y), 0.0).x + textureLod(cloudB, uv + vec2(o.x, -o.y), 0.0).x + textureLod(cloudB, uv + vec2(-o.x, o.y), 0.0).x + textureLod(cloudB, uv + vec2(o.x, o.y), 0.0).x);   // (one distance a ray of the march: squares)
    if (cover < 0.02 || t < 1.0) discard;
    vec3  p = normalize(ndc.x * pcl.camX.xyz - ndc.y * pcl.camY.xyz + pcl.camZ.xyz) * t + vec3(0.0, 0.0, pcl.eye.x);
    float f = pstFlash(p) * pst.light.x * exp(-t * (1.0 / 160000.0));
    if (f < 2e-4) discard;   // (the screen's steps are fine in the dark)
    outColour = vec4(ditherSrgb8((vec3(1.0) - exp(-f * vec3(0.78, 0.88, 1.0))) * cover, gl_FragCoord.xy), 1.0);
}
