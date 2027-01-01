#ifndef SATLIGHTSIM_BEAM_GROUND_GLSL
#define SATLIGHTSIM_BEAM_GROUND_GLSL
// (Needs cv2BvGround and cv2BvHdr: include/cloud_lightning.glsl, or a block of these two by offset. sat_sky.frag, sea_lights.frag.)
// The Reflect-Orbital beams' light on the ground (2026-11-24): the beam light volume (cloud_v2_beamvol.comp) at the terrain's
// height, per busy site's box (cv2BvGround / cv2BvHdr, kMode 4), bilinear: the irradiance (Suns) with every beam's own
// cloud shadow, and the direction toward the satellites (observer ENU). rel = the point - the eye. Box: 128 x 128
// asinh-warped columns (beam_vol_warp.glsl: +-200 km, 0.58 km at the site).
#include "beam_vol_warp.glsl"
// E is the volume's value as baked: display Suns in the eye's frames (each site x its bvSiteScale), physical Suns in the
// sensor's physical render. Ep is the PHYSICAL irradiance in either (2026-12-16, issue_20261215_194909): each box's light
// over the display scale its header names (cv2BvHdr[s * 4 + 1].w, cloud_v2_beamvol.comp kMode 4; 1 in the physical
// render). Live View draws in the eye's frames and lights the ground with Ep.
bool bvGroundLight(vec3 rel, out float E, out float Ep, out vec3 L)
{
    E = 0.0; Ep = 0.0; L = vec3(0.0, 0.0, 1.0);
#ifdef SKY_NO_CLOUDS   // (the beams' light volume belongs to the clouds' march)
    return false;
#else
    // Every box holding the point, summed: each holds only its own site's beams, and close sites' +-200 km boxes overlap
    // (the first box alone lit a site's ground with a neighbour's light: issue_20261203_192945, the Mojave's sites).
    vec3 dS = vec3(0.0);
    for (int s = 0; s < 4; ++s) {
        vec4 o = cv2BvHdr[s * 4];
        if (o.w < 0.5) continue;
        vec3 v = rel - o.xyz;
        vec2 f = bvColF(vec2(dot(v, cv2BvHdr[s * 4 + 1].xyz), dot(v, cv2BvHdr[s * 4 + 2].xyz))) - 0.5;
        if (any(lessThan(f, vec2(0.0))) || any(greaterThan(f, vec2(126.99)))) continue;
        ivec2 i0 = ivec2(floor(f));
        vec2  w  = f - vec2(i0);
        int   b  = s * 16384 + i0.y * 128 + i0.x;
        uvec2 g00 = cv2BvGround[b], g10 = cv2BvGround[b + 1], g01 = cv2BvGround[b + 128], g11 = cv2BvGround[b + 129];
        vec2  a00 = unpackHalf2x16(g00.x), a10 = unpackHalf2x16(g10.x), a01 = unpackHalf2x16(g01.x), a11 = unpackHalf2x16(g11.x);
        float y00 = unpackHalf2x16(g00.y).x, y10 = unpackHalf2x16(g10.y).x, y01 = unpackHalf2x16(g01.y).x, y11 = unpackHalf2x16(g11.y).x;
        vec2  ex = mix(mix(a00, a10, w.x), mix(a01, a11, w.x), w.y);       // (E, oct x)
        float oy = mix(mix(y00, y10, w.x), mix(y01, y11, w.x), w.y);
        float e  = ex.x * (1.0 / 1024.0);
        if (e <= 0.0) continue;
        vec3 dB = normalize(vec3(ex.y, oy, max(1.0 - abs(ex.y) - abs(oy), 0.0) + 1e-4));
        dS += e * (cv2BvHdr[s * 4 + 1].xyz * dB.x + cv2BvHdr[s * 4 + 2].xyz * dB.y + cv2BvHdr[s * 4 + 3].xyz * dB.z);
        E += e;
        float kS = cv2BvHdr[s * 4 + 1].w;
        Ep += (kS > 0.0) ? e / kS : e;
    }
    if (E <= 0.0) return false;
    L = normalize(dS);
    return true;
#endif
}
#endif
