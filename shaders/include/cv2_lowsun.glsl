#ifndef SATLIGHTSIM_CV2_LOWSUN_GLSL
#define SATLIGHTSIM_CV2_LOWSUN_GLSL
// ── The cloud shadow of a LOW SUN (2026-12-29, issue_20261228_181758; cloud_v2_lowsun.comp bakes it) ────────────────────
// The Sun volume (cloud_lightning.glsl cv2StvT) has knots by HEIGHT, ~340 m apart, so the key light reads it half a knot up:
// a point 170 m higher on the sample's ray to the Sun, 170 m / sin(elevation) along it, 10-45 km for a Sun under 1 degree. The
// cloud on that stretch cast no shadow (orange patches on decks and flanks the brute-force march has dark). This table holds the
// transmittance of that stretch ALONE, for a grid of places: kCv2LsL levels of 64 x 64 cells (400 m x 4^level: reach 12 / 50 /
// 200 km) x 128 heights of 160 m, on the density clipmap's plane and in its buffer, after its sums (cv2_cdc.glsl; not allocated
// where the clipmap is not). A cell depends on its own place and the Sun, on nothing at the window's edge: an eye that moves only
// brings new cells in. cv2.storms2.z: 0 = off, else 1 + epoch (0-15) + 16 x this frame's slice (0-31); .w = the least weight
// of a new bake (< 1) + 0 one slice of 32 a frame / 1 four, while the table fills / 2 all of them (HQ photo and export).
// A cell: 16 bits transmittance | 6 bits age (visits, 0 = none) | 3 + 3 bits window wrap | 4 bits epoch. And a second word, kCv2LsL *
// kCv2LsLevelCells on: the transmittance from the point itself, the light march's own 2 x cv2.light.x included, for the samples too
// faint for a light march (CV2_FAINT_OD). Without it the thin veil in front of a thick cloud was lit through that cloud.
const int   kCv2LsN = 64, kCv2LsNZ = 128, kCv2LsL = 3;
const float kCv2LsDZ = 160.0, kCv2LsCell0 = 400.0;
const int   kCv2LsLevelCells = kCv2LsN * kCv2LsN * kCv2LsNZ;   // x kCv2LsL == SatelliteSim::kCv2LowSunCells
const float kCv2LsGapM = 60000.0;   // the longest stretch looked along
float cv2LsCell(int lv) { return kCv2LsCell0 * float(1 << (2 * lv)); }
int   cv2LsIndex(ivec3 c, int lv)
{
    return 3 * kCv2CdcTotal + lv * kCv2LsLevelCells + (c.z * kCv2LsN + (c.y & (kCv2LsN - 1))) * kCv2LsN + (c.x & (kCv2LsN - 1));
}
uint  cv2LsStamp(ivec3 c)
{
    return ((uint((c.x + kCv2CdcOff) >> 6) & 7u) | ((uint((c.y + kCv2CdcOff) >> 6) & 7u) << 3u) | (((uint(cv2.storms2.z) - 1u) & 15u) << 6u)) << 22u;
}
// The stretch's length (m) at a point r from the Earth's centre, the Sun's direction's cosine to its vertical mu.
float cv2LsGap(float mu, float r)
{
    float lift = 0.5 * (cv2.stvH.y - cv2.stvH.x) / float(kCv2StvK - 1);
    return min((sqrt(mu * mu + 2.0 * lift / r) - mu) * r, kCv2LsGapM);
}
// The stretch's transmittance at a point (rel from the eye, observer ENU). One of the 8 cells round it, picked by chance (u) with its
// trilinear weight, so the history averages to the interpolation, of the values AND of the cells' ages: places no level has a value for
// give 1, the shadow as it is without the table, and one baked a few times comes in with its age, so a table that fills after a
// jump of the clock shows no cell's faces. u.x dithers the levels' borders as well.
float cv2LowSunT(vec3 rel, float eyeR, vec3 u, bool own)   // own: from the point itself (no light march there)
{
    vec3  d  = vec3(rel.xy, rel.z + eyeR);
    float dA = dot(d, cv2.layA.xyz), h = length(d) - kCv2CdcR;
    if (dA <= 0.0 || h < 0.0 || h >= float(kCv2LsNZ) * kCv2LsDZ) return 1.0;
    vec2  uv = vec2(dot(d, cv2.layE.xyz), dot(d, cv2.layN.xyz)) * (kCv2CdcR / dA);
    vec2  du = abs(uv - cv2.cdcA.xy);
    int   lv = int(ceil(0.5 * log2(max(max(du.x, du.y) / (kCv2LsCell0 * float(kCv2LsN / 2 - 2)) * (1.0 + 0.6 * u.x), 1.0))));
    // (A cell without a value asks the next level out: those entering the window at the edge while the eye flies.)
    float T = 1.0, rem = 1.0;
    [[dont_unroll]] for (; lv < kCv2LsL && rem > 0.0; ++lv) {
        ivec3 c  = ivec3(floor(vec3(uv / cv2LsCell(lv), h / kCv2LsDZ) + u - 0.5));
        c.z      = clamp(c.z, 0, kCv2LsNZ - 1);
        int   ci = cv2LsIndex(c, lv);
        uint  v  = cv2CdcData[ci];
        if ((v & 0xFFC00000u) != cv2LsStamp(c)) continue;
        float w  = rem * min(float((v >> 16u) & 63u) * 0.25, 1.0);
        if (own) v = cv2CdcData[ci + kCv2LsL * kCv2LsLevelCells];
        T   += w * (float(v & 0xFFFFu) / 65535.0 - 1.0);
        rem -= w;
    }
    return T;
}
#endif
