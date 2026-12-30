// ── Atmospheric extinction along a line of sight (2026-09-23) ──────────────────────────────────
// The air a ray actually crosses, for an observer anywhere — sea level, a mountain, an aircraft,
// orbit, or a limb-grazing sightline — in one formula. Two exponential components: molecular
// (Rayleigh, ozone folded in; 8 km scale height) and aerosol haze (1.2 km), sharing the sea-level
// zenith extinction k in the fixed ratio ATM_F_RAY. Replaces the sea-level Kasten & Young airmass
// times exp(-tangentAlt / 80 km) — a 10x too slow thinning that left a 4 km mountain with 95% of
// sea-level extinction (here ~35%) and an aircraft at 10 km with 88% (here ~15%).
//
// Columns come from the Chapman function Ch(x, chi) ~ sqrt(pi x / 2) * erfcx(sqrt(x / 2) cos chi),
// x = r / H (asymptotic in x; x >= 800 here), with the tangent-point form for rays that dip before
// climbing out. CPU mirror: atmColumn() / atmExtinctionMag() in SatPhotometry.cpp — keep in step.
// Positions are Earth-centred metres, directions unit vectors, in any one frame.
#ifndef ATMOSPHERE_GLSL
#define ATMOSPHERE_GLSL
#include "ozone.glsl"   // atmOzoneBeta: the bands

const float ATM_R     = 6371000.0;
const float ATM_H_RAY = 8000.0;   // molecular scale height, m
const float ATM_H_AER = 1200.0;   // aerosol scale height, m
const float ATM_F_RAY = 0.6;      // molecular share of the sea-level zenith extinction

// exp(y^2) erfc(y) for y >= 0: 1 / (sqrt(pi) ((1-a) y + a sqrt(y^2 + b))), a = 0.3436,
// b = 1/(pi a^2) (exact at 0 and infinity) — max relative error 0.33%.
float atmErfcx(float y)
{
    return 1.0 / (1.7724539 * (0.6564 * y + 0.3436 * sqrt(y * y + 2.6961)));
}

// Column from radius r to infinity along a ray at zenith angle chi, in sea-level vertical columns.
float atmColumnInf(float r, float cosChi, float H)
{
    float x = r / H;
    float up = exp(-(r - ATM_R) / H) * sqrt(1.5707963 * x) * atmErfcx(sqrt(0.5 * x) * abs(cosChi));
    if (cosChi >= 0.0)
        return up;
    // Descending: the whole line through the tangent point minus the part behind the start.
    float rt = max(r * sqrt(max(0.0, 1.0 - cosChi * cosChi)), ATM_R); // tangent radius, >= ground
    return 2.0 * exp(-(rt - ATM_R) / H) * sqrt(1.5707963 * rt / H) - up;
}

// Column along the segment p -> p + L d (L <= 0: to infinity).
float atmColumn(vec3 p, vec3 d, float L, float H)
{
    float r = length(p);
    float cosP = dot(p, d) / r;
    if (L <= 0.0)
        return atmColumnInf(r, cosP, H);
    vec3 q = p + d * L;
    float rq = length(q);
    float cosQ = dot(q, d) / rq;
    float c = (cosP >= 0.0 || cosQ > 0.0)
        ? atmColumnInf(r, cosP, H) - atmColumnInf(rq, cosQ, H)     // climbing, or through the tangent
        : atmColumnInf(rq, -cosQ, H) - atmColumnInf(r, -cosP, H);  // descending: evaluate it backwards
    return max(c, 0.0);
}

// The white balance's divisor (sat_sky.frag, cloud_v2_lightning.comp), its channels kept within 0.4 .. 2.5 ALONG the
// reference sunlight's own colour (2026-11-10, issue_20261109_185137 "why do clouds and lighting get green"): every channel's
// log scaled by one factor. Clamped per channel, a Sun 2-3 deg up (wb ~ 1.9, 0.83, 0.10) lost only its blue correction while
// red and green kept theirs: R / 1.9 against G / 0.83 tinted every light that is not the sunlight itself (the sky's ambient,
// the multiply-scattered light in a cloud) green-yellow.
vec3 cv2WbLimit(vec3 wb)
{
    vec3  lw = log(max(wb, vec3(1e-4)));
    float e  = max(max(abs(lw.x), abs(lw.y)), abs(lw.z));
    return exp(lw * min(1.0, 0.9162907 / max(e, 1e-6)));   // ln 2.5
}

// Extinction in magnitudes; k = sea-level zenith extinction (the "Extinction" slider).
float atmExtinctionMag(vec3 p, vec3 d, float L, float k)
{
    return k * (ATM_F_RAY * atmColumn(p, d, L, ATM_H_RAY) + (1.0 - ATM_F_RAY) * atmColumn(p, d, L, ATM_H_AER));
}

// Peak-normalized Rayleigh reddening along a line of sight (2026-12-07): excess molecular column above
// 1 sea-level zenith airmass (0 at zenith / above atmosphere; climbs toward the horizon and through
// Earth's limb from orbit), using common.glsl's BETA_R_BASE * H_R = (0.04637, 0.10792, 0.26460) divided
// by red so every channel stays in (0, 1] (safe for packUnorm4x8 without clipping R). Scaled by k / 0.25
// (default extinctionCoeff = 0.25 mag/airmass -> 1.0; k = 0 disables reddening).
vec3 atmRayleighTint(float colRay, float k)
{
    float ex = max(colRay - 1.0, 0.0) * max(k * 4.0, 0.0);
    return vec3(1.0, exp(-0.06155 * ex), exp(-0.21823 * ex));
}

// Ozone (the Chappuis band) along a ray from p along d (2026-10-26): a uniform layer from 15 to 35 km holding the
// vertical optical depth of ozone.glsl atmOzoneBand (~300 DU), crossed for the ray's exact length in
// it (the difference of two forward chords, cancellation-free as raySphere). It was a thin shell at 25 km x the secant
// of the crossing, clamped at 30: infinite at the tangent, so for points above 25 km (the sky's samples) the ozone
// jumped from 0 to ~1.6 optical depths where their Sun ray grazed the shell: a hard-edged ghost in the twilight sky.
float atmForwardChord(vec3 p, vec3 d, float rS)
{
    float lp = length(p), b = dot(p, d);
    float disc = b * b - (lp - rS) * (lp + rS);
    if (disc <= 0.0) return 0.0;
    float q = sqrt(disc);
    return max(-b + q, 0.0) - max(-b - q, 0.0);
}
float atmOzonePath(vec3 p, vec3 d)   // in vertical columns
{
    float L = atmForwardChord(p, d, R_EARTH + 35000.0) - atmForwardChord(p, d, R_EARTH + 15000.0);
    return max(L, 0.0) / 20000.0;
}
vec3 atmOzoneTau(vec3 p, vec3 d) { return atmOzoneBeta() * atmOzonePath(p, d); }   // (the bands: common.glsl)
#endif
