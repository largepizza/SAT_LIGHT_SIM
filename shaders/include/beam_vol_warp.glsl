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
// The eye's display mapping of a site's beam light (2026-12-16, issue_20261215_194909; replaces the 2026-12-06 knee
// E + 0.65 E / (E + 0.0010), which put 5 mirrors above noon after the night exposure and flattened past ~17).
// A power law through the eye's own Moon: a beam of the full Moon's irradiance (2.5e-6 Suns) is drawn at the eye's
// moonlight (0.013 display Suns, the default "Moonlight" gain) and each 10x of physical light is 10^0.25 = 1.78x on
// the display, + the physical term so the mapping never falls under the light itself:
//   D(E) = E + 0.013 (E / 2.5e-6)^0.25 = E + 0.3269 E^0.25      (display Suns at "Beam light on cloud" = 280)
//   one 55 m mirror overhead (5.7e-5 Suns, ~23 Moons)   0.028   2.2 x the Moon's light
//   5 mirrors (2.7e-4)                                  0.042   3.2 x
//   16 mirrors (7.4e-4)                                 0.055   4.2 x
//   84 mirrors (1.7e-3, ~200 lux)                       0.068   5.2 x; after the night exposure (x 20) 0.76 x noon (1.8)
// Monotonic in the site's light at every count. ONLY the eye's frames carry it: the sensor's physical render bakes the
// volume without it (cloud_v2_beamvol.comp, cloud.sensorSkyTint[0].w > 1.5) and Live View divides it out again
// (sat_sky.frag: cv2BvHdr[s * 4 + 1].w for the ground, GroundBeam.dispK for the cloud targets).
// IMPORTANT: apply `bvSiteScale(E_site)` to the site's UNSHADOWED irradiance (`bvSites[s].az.w`), never to
// post-shadow / post-disk cell irradiance, so cloud shadows `exp(-od)` and `bvDisk` edges stay strictly linear.
// Below 1 full Moon (kBvEyeKnee = 2.5e-6 Suns) the mapping rolls off linearly to 0 instead of clamping at 1e-7
// (which gave dying/faint beams a 58,000x boost so fading ghosts glowed at half-moonlight, issue_20261216_181409):
//   D(E) = E + 0.3269 * E * (E + 2.5e-6)^-0.75
// At 1..84 mirrors this stays within 0.1-3.2% of the pure power law and keeps strict monotonicity; at 0 it reaches 0
// with a finite scale (capped at the full-Moon boost 5200x).
// == SatelliteSim.h bvSiteScaleCpu (the ground spots of sites beyond the boxes, the rain's beam light): keep in step.
const float kBvEyeKnee = 2.5e-6;
float bvDisplayE(float E, float gain)
{
    float Ep = max(E, 0.0);
    return (gain * (1.0 / 280.0)) * (Ep + 0.3269 * Ep * pow(Ep + kBvEyeKnee, -0.75));
}
// Ratio bvDisplayE(E_site, 280) / (E_site * 280): multiplies physical irradiance (Suns) in the beam volume
// and upper shafts so every consumer multiplies linearly by `cv2.beam.z`.
float bvSiteScale(float Esite)
{
    return (1.0 + 0.3269 * pow(max(Esite, 0.0) + kBvEyeKnee, -0.75)) * (1.0 / 280.0);
}
float bvDisplayScale(float E) { return bvSiteScale(E); }
#endif
