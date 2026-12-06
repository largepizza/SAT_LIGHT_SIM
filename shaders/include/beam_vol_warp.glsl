#ifndef SATLIGHTSIM_BEAM_VOL_WARP_GLSL
#define SATLIGHTSIM_BEAM_VOL_WARP_GLSL
// The beam light volume's horizontal cell spacing (2026-11-24, round 2; beam_vol.glsl, sat_sky.frag's ground lookup).
// A box's x and y are asinh-warped: u = 0.5 + 0.5 asinh(x / a) / asinh(H / a), so the 128 columns are ~0.58 km at the
// site, ~1.3 km 20 km out and ~10 km at the walls, +-200 km (H). The beams converge on the site, and a low one (5 deg)
// is 177 km out at 15.5 km: with uniform 625-m cells and +-40 km the box's walls cut the beams' light off, a visible
// rectangle in the air and on the cloud deck (issue_20261124_085028, _085151).
const float kBvHalf  = 200000.0;   // the box's half width (m)
const float kBvWarpA = 10000.0;    // the warp's linear core (m)
const float kBvWarpK = 3.6895038;  // asinh(kBvHalf / kBvWarpA)
const int   kBvNXY   = 128;        // == kBvNX == kBvNY

float bvWarpU(float x) { float q = x / kBvWarpA; return 0.5 + 0.5 * log(q + sqrt(q * q + 1.0)) / kBvWarpK; }
float bvUnwarp(float u) { float e = exp((2.0 * u - 1.0) * kBvWarpK); return kBvWarpA * 0.5 * (e - 1.0 / e); }
// The column index (continuous: cell i spans [i, i + 1)) of a box coordinate, and a column's centre.
vec2  bvColF(vec2 xy) { return vec2(bvWarpU(xy.x), bvWarpU(xy.y)) * float(kBvNXY); }
vec2  bvColCentre(vec2 ij) { return vec2(bvUnwarp((ij.x + 0.5) / float(kBvNXY)), bvUnwarp((ij.y + 0.5) / float(kBvNXY))); }
// The cell's width (m) at a box coordinate.
float bvCellW(float x) { return 2.0 * kBvWarpK * sqrt(kBvWarpA * kBvWarpA + x * x) / float(kBvNXY); }

// Incoming clear-air beam extinction & reddening (2026-12-06 Reflect Orbital audit).
// Rozenberg spherical-Earth airmass (<1% error down to 5 deg) and optical depths matching common.glsl:
//   BETA_R_BASE * H_R = (0.04637, 0.10792, 0.26460) -> luminance 0.10615; BETA_M_BASE * 1.1 * H_M = 0.02772.
float bvAirmass(float sinEl)
{
    float s = max(sinEl, 0.05);
    return 1.0 / (s + 0.025 * exp(-11.0 * s));
}
float bvAirTransmit(float sinEl, float h, float rGain, float mGain)
{
    float hh = max(h, 0.0);
    float tau = (0.10615 * rGain * exp(-hh * (1.0 / 7994.0))
               + 0.02772 * mGain * exp(-hh * (1.0 / 1200.0))) * bvAirmass(sinEl);
    return exp(-tau);
}
// Luminance-normalized spectral reddening for excess airmass above zenith (am - 1):
// zenith = (1, 1, 1); low elevations shift warm/amber as Rayleigh strips blue/green without double-counting luminance.
vec3 bvAirTint(float sinEl, float h, float rGain)
{
    float ex = max(bvAirmass(sinEl) - 1.0, 0.0) * rGain * exp(-max(h, 0.0) * (1.0 / 7994.0));
    vec3  t  = exp(-vec3(0.04637, 0.10792, 0.26460) * ex);
    return t / max(dot(t, vec3(0.2126, 0.7152, 0.0722)), 1e-4);
}
// Non-linear night-to-day beam brightness compression (2026-12-06 audit): lifts single-mirror spots (~6e-5 Suns,
// ~32x full Moon) to read clearly above moonGain (0.013) while softly compressing 100-600+ converged mirrors below
// noon daylight (1.0) instead of blowing out linearly. Scales smoothly with `gain` (cv2.beam.z, default 280).
float bvDisplayE(float E, float gain)
{
    return (gain * (1.0 / 280.0)) * (E + 0.90 * E / (E + 0.0012));
}
// Ratio bvDisplayE(E, 280) / (E * 280) for scaling pre-weighted shaft/phase sums without dividing by E.
float bvDisplayScale(float E)
{
    return (1.0 + 0.90 / (E + 0.0012)) * (1.0 / 280.0);
}
#endif
