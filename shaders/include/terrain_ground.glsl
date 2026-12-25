#ifndef SATLIGHTSIM_TERRAIN_GROUND_GLSL
#define SATLIGHTSIM_TERRAIN_GROUND_GLSL
// Needs terrain.glsl, terrain_geom.glsl, terrain_clip.glsl (TD_STREAM).
// ── The streamed ground (terrain_clip.glsl's TD_STREAM note) ──
// The ground at q (m; below 0 in the sea) at the geometry LOD lodM: one lookup, the DEM's past the last level.
float tsGround(sampler2D elevTex, sampler2D specTex, vec3 q, vec3 enuX, vec3 enuY, vec3 enuZ, float lodM) {
    vec3  off = tdSphereOffset(q);
    vec2  d   = tcPlane(off.x * enuX + off.y * enuY + off.z * enuZ);
    float fade, h = 0.0;
    int   j = tcLevelAt(d, lodM, fade);
    if (j < kTcLevels) h = tcHeightAt(j, d);
    if (j + 1 < kTcLevels) {
        if (fade < 1.0) h = mix(tcHeightAt(j + 1, d), h, fade);
    } else if (j >= kTcLevels || fade < 1.0) {
        // (~600 km out, or a pixel of kilometres: the DEM itself and the water map's sea. tdDemAt's shores, coves, surge
        // and pads are far under a pixel there, and its code was written out here at each of this function's ~14 calls.)
        vec2  uv = tdUV(q, enuX, enuY, enuZ);
        vec2  wm = textureLod(specTex, uv, 0.0).rg;
        float hD = (wm.r > 0.5 && wm.g < 15.5 / 255.0) ? -1.0
                 : max(0.0, textureLod(elevTex, uv, 0.0).r * kElevRange - kElevOffset);
        h = j < kTcLevels ? mix(hD, h, fade) : hD;
    }
    return h;
}
// B at q, the slope turned to ECEF (tangent to the sphere there): xyz = the slope, w = the relief. share: streamed.
vec4 tsSlope(vec3 q, vec3 enuX, vec3 enuY, vec3 enuZ, float lodM, out float share) {
    vec3  off = tdSphereOffset(q);
    vec4  b   = tcSide(off.x * enuX + off.y * enuY + off.z * enuZ, lodM);
    vec3  up  = tdUpECEF(q, enuX, enuY, enuZ);
    float gU  = -(b.y * dot(tcAxE.xyz, up) + b.z * dot(tcAxN.xyz, up)) / max(dot(tcAxU.xyz, up), 0.5);
    share = b.w;
    return vec4(b.y * tcAxE.xyz + b.z * tcAxN.xyz + gU * tcAxU.xyz, b.x);
}
#endif
