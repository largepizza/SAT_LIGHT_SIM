#ifndef SATLIGHTSIM_SEA_GLITTER_GLSL
#define SATLIGHTSIM_SEA_GLITTER_GLSL
// ── The satellites' glitter on rough water (2026-12-30, issue_20261229_201906): docs/subsystems/terrain.md "The satellites'
// glitter" ──
// sea_glitter.comp puts every source into one square map of the sky, once a frame; sat_sky.frag turns each sea pixel's
// drawn wave normal by a few facet slopes and reads the map along each mirrored ray. The map lies in the free top-right
// corner of the far cloud layer's image (right of cloud_v2_searefl.comp's two regions, above water_land.comp's grid).
//   Texel: x the Reflect-Orbital beams, radiance for a unit of irradiance (how much there is of it at a point is
// bvGroundLight's); yzw every other flare and the planets, absolute (x pi = this renderer's units).
//   The corner texel (0, 0), outside the disc: x > 0 = there are beams, y > 0 = there are flares.
//   cloud.seaCycB[0].z the glitter's brightness (1 = as computed), .w the Sun's path from the lost waves,
// cloud.seaCycB[1].z the map's side N this frame (0 = none: today's points and lobe), .w
// its share against them (the setting, night, the eye's height).
const float kGlitBlur = 0.05;            // each source's width in the map, rad: a Gaussian of this sigma, taken out of the facets' slopes
const uint  kGlitList = 512u;            // sources of each kind (the tail of water_points.comp's buffer: flares, then beams)
const float kGlitSatM = 612000.0;        // the mirrors' height, for the parallax of a far sea point
// An equal-area disc of the upper hemisphere: ENU direction (z > 0) <-> -1 .. 1.
vec2 glitDisc(vec3 w) { return w.xy / sqrt(1.0 + w.z); }
vec3 glitDir(vec2 q)
{
    float r2 = dot(q, q), z = clamp(1.0 - r2, 0.0, 1.0);
    return vec3(q * sqrt(max(1.0 - z * z, 0.0) / max(r2, 1e-9)), z);
}
// How much of the light is glitter on water of slope variance s2 (both axes): none on a mirror, all from ~4 deg of slope.
float glitRough(float s2) { return smoothstep(1.5, 4.0, degrees(atan(sqrt(0.5 * s2)))); }
// ... and for a source of this magnitude: the faint ones stay points.
float glitBright(float mag) { return smoothstep(4.0, 5.0, -mag); }
ivec2 glitOrg(ivec2 full, int N) { return ivec2(full.x - N, 0); }
#endif
