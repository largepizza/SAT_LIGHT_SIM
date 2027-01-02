#ifndef SATLIGHTSIM_BEAM_VOL_GLSL
#define SATLIGHTSIM_BEAM_VOL_GLSL
// ── The beam light volume (2026-11-24, cloud_v2_beamvol.comp) ────────────────────────────────────────────────────────
// The Reflect-Orbital beams' light around each busy site, baked once a frame so every consumer reads one texel instead of
// looping over the beams: per box cell, the irradiance of every beam whose disk covers it, each beam attenuated by the
// cloud along ITS OWN path toward its satellite (a ray map per beam, marched through the box's density bake), and the
// irradiance-weighted direction toward the satellites. A box per site (up to kBvSites), fixed in the site's frame
// (east / north / up at the target, origin at its ground point), stacked along z in one 3D texture, its x asinh-warped
// (beam_vol_warp.glsl: +-200 km, 0.58-km columns at the site).
// The texture is two PLANES side by side in x (128 columns each; a lookup is clamped inside its plane):
//   plane 0  x the irradiance past kBvNearM (the clouds'), y all of it (the air's, the ground's), zw the direction
//   plane 1  x the air's Mie in-scatter toward the eye (sum over the beams of their irradiance x phaseM at their own angle
//            to the eye's line), y the clouds' (the far irradiance x the march's two HG lobes, each beam at its own
//            angle), z the cloud's extinction x 1000 (/km: the density bake, kMode 0), w spare.
// Needs beam_cloud_lights.glsl (the sites and beams).
#include "beam_vol_warp.glsl"
const int   kBvNX = 128, kBvNY = 128, kBvNZ = 64;     // == SatelliteSim.h kBvNX / kBvNY / kBvNZ
const float kBvZ0 = -2500.0, kBvZ1 = 15500.0;         // its height range above the site's ground (m)
const float kBvCellZ = (kBvZ1 - kBvZ0) / float(kBvNZ); // 281.25 m
const float kBvScale = 1024.0;                        // the stored irradiance's scale (Suns x kBvScale: half-float range)
const int   kBvRays = 20;                             // a beam's ray map: kBvRays x kBvRays across its disk (1.15 R)
const float kBvDiskCut = 1.15;                        // == kBeamDiskCut

// The shafts' volume (kMode 3): kBvShX x kBvShY screen tiles x kBvShZ log-spaced depths from bvShT0() to bvShT1(), each
// texel the beams' light scattered toward the eye by the air between the eye and its slice's FAR end (integrated, the air's
// extinction included), rgb x kBvScale, before the shafts' gains; a the centroid of the slice's own light as a fraction of
// its length (cloud_v2_march.comp bvShaftAt rebuilds the integral inside a slice from it). The depth range is the boxes' (the CPU: bvSites[0].md.w
// / [1].md.w): 50 m .. ~200 km past the farthest box near the sites, only their range from orbit (it was a fixed 50 m -
// 3000 km: 80-km slices at a site 460 km away, the beams' streak smeared into the deck behind it).
const int   kBvShX = 320, kBvShY = 180, kBvShZ = 64;   // == SatelliteSim.h (2x finer XY: eliminates 12-px stepping on distant columns)
float bvShT0() { return max(bvSites[0].md.w, 50.0); }
float bvShT1() { return max(bvSites[1].md.w, 4.0 * bvShT0()); }
float bvShC()  { return log(bvShT1() / bvShT0()) / float(kBvShZ); }
float bvShaftU(float t) { return clamp(log(max(t, bvShT0()) / bvShT0()) / bvShC(), 0.0, float(kBvShZ)) / float(kBvShZ); }

// A box-frame point -> the site's texel coordinates in the stacked texture (normalised) in plane 0 or 1, clamped inside
// the site's slab and the plane (a bilinear read never mixes two planes or two sites).
vec3 bvUVWp(uint s, vec3 L, int plane)
{
    float zc = clamp((L.z - kBvZ0) / kBvCellZ, 0.5, float(kBvNZ) - 0.5) + float(s) * float(kBvNZ);
    vec2  c  = clamp(bvColF(L.xy), vec2(0.5), vec2(float(kBvNX) - 0.5));
    return vec3((c.x + float(plane * kBvNX)) / float(2 * kBvNX), c.y / float(kBvNY), zc / float(kBvNZ * int(kBvSites)));
}
vec3 bvUVW(uint s, vec3 L) { return bvUVWp(s, L, 0); }

// Inside a box: a column short of its walls (the light ends there; past it the shafts' per-beam integral, kMode 3).
const float kBvInner = 188800.0;   // bvUnwarp(1 - 1 / 128)
// Whether slot s's box holds this observer-relative point (pR = world - eye), and the point in its frame.
// Empty slots (o.w == 0, axes == 0) can precede occupied ones because slots keep their index; without the o.w
// check L evaluates to (0,0,0) and matches every point on Earth against the vacated slot's stale center texel
// on odd bvFrames (kMode 2 clears half the z-blocks per frame), flashing the sky and dividing by |dS| == 0.
bool bvInBox(uint s, vec3 pR, out vec3 L)
{
    L = vec3(0.0);
    if (bvSites[s].o.w < 0.5) return false;
    vec3 v = pR - bvSites[s].o.xyz;
    L = vec3(dot(v, bvSites[s].ax.xyz), dot(v, bvSites[s].ay.xyz), dot(v, bvSites[s].az.xyz));
    return abs(L.x) < kBvInner && abs(L.y) < kBvInner && L.z > kBvZ0 && L.z < kBvZ1;
}
// The first site whose box holds the point, and the point in its frame; -1 = none. Only for "is it in a box at all":
// the boxes are +-200 km and overlap where sites are close (the Mojave's are 10-200 km apart), and each holds only ITS
// site's beams, so a point's light is the SUM over every box holding it (beamGather, bvGroundLight), never the first's.
// The box about the eye (o.w = 2: the single mirrors passing it, SatelliteSim.cpp kBvPassing) is no site's: a site without
// a box of its own inside it keeps its merged lights.
int bvSiteAt(vec3 pR, out vec3 L)
{
    L = vec3(0.0);
    for (uint s = 0u; s < min(bvSiteCount, kBvSites); ++s)
        if (bvSites[s].o.w < 1.5 && bvInBox(s, pR, L)) return int(s);
    L = vec3(0.0);
    return -1;
}

// The beam disk's profile (== cloud_v2_march.comp beamDisk; 2026-12-06 audit): limb-darkened solar disk
// softened over 0.68..1.12 R for residual mirror slope error & forward scatter, unit-mean over radius R (K = 1.3996).
float bvDisk(float d2, float R)
{
    float u = sqrt(d2) / R;
    return (1.0 - 0.30 * min(u * u, 1.0)) * (1.0 - smoothstep(0.68, 1.12, u)) * 1.3996;
}

// The light volume's texel: x the site-scaled irradiance with each beam attenuated only by cloud more than kBvNearM
// up ITS path (the clouds' read: the march's three jittered reads up the beams take the near cloud), y the same with
// all the cloud (the air's, the ground's, and the fallback for faint/deep cloud samples), zw the shadowed
// irradiance-weighted direction toward the satellites, box frame, upper-hemisphere octahedral (z > 0).
// 600 m (~2 z-cells) keeps sub-cell lobe self-shadowing in the march while letting each beam's own ray map shadow
// anything thicker than a single puff (1950 m jumped completely above 1 km cumulus decks, lighting cloud bases).
const float kBvNearM = 600.0;    // == lightAmbOD's three jittered beam reads (100 + 200 + 300 m)
vec2 bvOctEnc(vec3 d) { d.z = max(d.z, 0.0); return d.xy / max(abs(d.x) + abs(d.y) + d.z, 1e-6); }
vec3 bvOctDec(vec2 e) { return normalize(vec3(e, max(1.0 - abs(e.x) - abs(e.y), 0.0) + 1e-4)); }

// A beam's ray-map basis: two unit vectors across the beam (box frame).
void bvBasis(vec3 d, out vec3 e1, out vec3 e2)
{
    e1 = normalize(abs(d.z) < 0.999 ? cross(d, vec3(0.0, 0.0, 1.0)) : cross(d, vec3(1.0, 0.0, 0.0)));
    e2 = cross(d, e1);
}
#endif
