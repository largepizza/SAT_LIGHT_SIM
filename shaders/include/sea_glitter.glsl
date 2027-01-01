#ifndef SATLIGHTSIM_SEA_GLITTER_GLSL
#define SATLIGHTSIM_SEA_GLITTER_GLSL
// ── The lights that water mirrors (2027-01-01, issues 20270101_142645, _143604): docs/subsystems/terrain.md "Lights on water" ──
// Every flare and beam goes into ONE map of the sky, once a frame (sea_glitter.comp adds them up, sea_map.comp makes the image and
// its mips); sea_lights.frag mirrors the view ray in the waves of each water pixel and reads the map there, as the eye would.
//   The map is the upper hemisphere in stereographic projection (conformal: a round blur is round everywhere), kSeaMapN texels a
// side, 0.11 deg a texel at the horizon and 0.22 at the zenith. x the Reflect-Orbital beams, per steradian for a unit of
// irradiance (how much of it there is at a point is bvGroundLight's); yzw the flares, absolute. All x kSeaMapScale.
//   cloud.seaCycB[1].z = 1 while the pass runs this frame, .w its share (night, the eye's height, the setting), cloud.seaCycB[0].z
// its brightness (1 = as computed).
const int   kSeaMapN     = 1024;        // == SatelliteSim.h kSeaMapSide
const float kSeaMapScale = 1.0 / 64.0;  // (half floats)
const uint  kGlitList    = 2048u;       // flares listed for the map (the tail of water_points.comp's buffer)
const float kGlitSatM    = 612000.0;    // the mirrors' height, for the parallax of a far sea point
const float kFluxUnit    = 1.0e7;       // the sums' steps: a flare's 1e-7 full Moons
const float kBeamUnit    = 4.0e8;       // ... a beam's 2.5e-9 Suns
vec2 seaMapUv(vec3 w) { return w.xy / (1.0 + max(w.z, 0.0)) * 0.5 + 0.5; }
float seaMapOmega(vec2 uv)              // a texel's solid angle
{
    vec2  q = uv * 2.0 - 1.0;
    float a = (2.0 / float(kSeaMapN)) * 2.0 / (1.0 + dot(q, q));
    return a * a;
}
// What a source of this magnitude counts: the faint ones light no water.
float glitBright(float mag) { return smoothstep(1.0, 2.0, -mag); }
#endif
