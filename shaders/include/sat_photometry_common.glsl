// ── Shared satellite photometry & part-occlusion primitives (Tier 1–3) ─────────────────────────
// Included by sat_orbit.comp, sat_occlusion_heavy.comp, and sat_occlusion_light.comp so the
// lobe BRDF, earthshine SH lookup, attitude frame helpers, quaternion packing, and analytic
// occluder ray tests stay bit-identical across every pass.
#ifndef SAT_PHOTOMETRY_COMMON_GLSL
#define SAT_PHOTOMETRY_COMMON_GLSL

const float PI            = 3.14159265358979;
const float TWO_PI        = 6.28318530717959;
const float R_EARTH       = 6371000.0;
const float K_FLUX        = 9.979e10;

// The Sun's disc as a source (2026-10-21; SatModel.h kSunAlpha / kSunW_* / kSunK_*).
const float SUN_ALPHA     = 0.00208;
const float SUN_W_GGX     = 1.125;
const float SUN_K_GGX     = 4.0;
const float SUN_W_BECK    = 0.5625;
const float SUN_K_BECK    = 3.0;
const float SUN_ANGULAR_R = 0.004654; // SatModel.h kSunAngularRadiusRad (0.2666 deg)
const float MIRROR_SUN_DISC_MAX_A2 = 2.5e-6; // SatModel.h kMirrorSunDiscMaxA2 (alpha ~ 0.00158)

const uint  ATT_NO_PARENT = 0xFFFFFFFFu;

// High bit of SatType::occluderCount flags heavy models (stations, >8 occluders or >48 lobes)
// that dispatch to sat_occlusion_heavy.comp (1 workgroup per satellite).
const uint  SAT_OCC_HEAVY_BIT    = 0x80000000u;
const uint  SAT_OCC_STARMIND_BIT = 0x40000000u;
const uint  SAT_OCC_COUNT_MASK   = 0xFFFFu;

const uint  SAT_OCC_JOB_SELECTED_BIT    = 1u;
const uint  SAT_OCC_JOB_REST_JOINTS_BIT = 2u;

const uint  SAT_OCC_MASK_UNBAKED        = 0xFFFFFFFFu;
const uint  SAT_OCC_MASK_RIGID_CLEAR    = 0xFFFFFFFEu;

// Earthshine table axes — must equal satphot::kEarthLut* (SatPhotometry.h).
const int   EARTH_LUT_L        = 64;
const int   EARTH_LUT_C        = 128;
const float EARTH_LUT_LAM_MIN  = 10.0;
const float EARTH_LUT_LAM_MAX  = 85.0;
const float EARTH_LUT_LN_FLOOR = -60.0;

// Must match GpuAttGroup / GpuSatType in SatelliteSim.h.
struct AttGroup {
    uint  law;
    uint  primaryTarget;
    uint  secondaryTarget;
    uint  jointMode;
    vec3  jointAxisT;
    uint  jointTarget;
    vec3  jointVectorT;
    float jointLimitRad;
    float jointAngleRad;
    uint  parent;
    float jointLimitLimb; // 1 = jointLimitRad is added to the limb dip acos(R_EARTH / R_sat) ("limit_ref": "limb")
    float rootTurnRad;    // roots: the frame turned about its second axis after the law (GpuAttGroup::rootTurnRad)
};

struct SatType {
    float baseColorR, baseColorG, baseColorB;
    float crossSection;
    float specExp0, specExp1, w1, diffuse;
    float mirrorFrac;
    uint  groupCount;
    uint  firstLobe;
    uint  lobeCount;

    vec3  surfNormalT0;
    uint  surfGroup0;
    vec3  surfNormalT1;
    uint  surfGroup1;

    AttGroup groups[4];

    vec4  originT[4];
    uint  firstOccluder;
    uint  occluderCount; // low 16 bits = count, bit 31 = SAT_OCC_HEAVY_BIT
    float meshRadius;
    float meshFill;
};

// Baked facet lobe (GpuSatLobe, 64 bytes std430).
struct SatLobe {
    vec3  normalT;
    uint  group;
    float area;
    float diffArea;
    float albedoD;
    float f0;
    float alpha2Mat;
    uint  sampleFirst;
    uint  sampleCount;
    uint  occluderMask;
    uint  distribution;
    float transmission;
    uint  occluderMaskHi;
    uint  stowPack;
};

// Analytic occluder primitive (GpuSatOccluder, 80 bytes std430).
struct SatOccluder {
    vec3  centerT;
    uint  kind;               // 0 plane, 1 box, 2 cylinder, 3 cone (larger r), 4 sphere, 5 frustum
    vec3  halfExt;
    uint  group;
    vec3  axisXT;
    float pivotXT;
    vec3  axisYT;
    float pivotYT;
    vec3  axisZT;
    float pivotZT;
};

// Lobe occlusion sample point (GpuSatLobeSample, 32 bytes std430).
struct SatLobeSample {
    vec3  pT;
    float weight;
    uint  comp;
    uint  smpPad0, smpPad1, smpPad2;
};

// Compact pre-photometry visible satellite record (GpuSatVisible, 32 bytes std430).
struct SatVisible {
    vec3  skyDir;
    float flareIntensity;
    uint  color;
    float angularSize;
    float rangeM;
    float meshPx;
};

// Queued occlusion work item (GpuSatOccJob, 128 bytes std430).
struct SatOccJob {
    vec4  q0, q1, q2, q3;     // posed SO(3) group frames F0..F3 as unit quaternions
    vec3  satToObs;
    float litFactor;
    vec3  satNadir;
    float rOverD;
    uint  visSlot;
    uint  typeIdx;
    float unoccTotal;
    float fluxScale;
    float unfoldP;
    float estAppMag;
    uint  flags;
    uint  satIdx;             // which satellite (sat_occlusion_light.comp -DOCC_KEEP)
};

const uint SAT_OCC_MAX_HEAVY = 4096u;
const uint SAT_OCC_MAX_JOBS  = 262144u;

// Right-handed orthonormal mat3 (columns m[0], m[1], m[2]) -> unit quaternion (x, y, z, w).
vec4 satMat3ToQuat(mat3 m)
{
    float tr = m[0][0] + m[1][1] + m[2][2];
    vec4 q;
    if (tr > 0.0) {
        float s = sqrt(tr + 1.0) * 2.0;
        q = vec4((m[1][2] - m[2][1]) / s, (m[2][0] - m[0][2]) / s, (m[0][1] - m[1][0]) / s, 0.25 * s);
    } else if (m[0][0] > m[1][1] && m[0][0] > m[2][2]) {
        float s = sqrt(1.0 + m[0][0] - m[1][1] - m[2][2]) * 2.0;
        q = vec4(0.25 * s, (m[1][0] + m[0][1]) / s, (m[2][0] + m[0][2]) / s, (m[1][2] - m[2][1]) / s);
    } else if (m[1][1] > m[2][2]) {
        float s = sqrt(1.0 + m[1][1] - m[0][0] - m[2][2]) * 2.0;
        q = vec4((m[1][0] + m[0][1]) / s, 0.25 * s, (m[2][1] + m[1][2]) / s, (m[2][0] - m[0][2]) / s);
    } else {
        float s = sqrt(1.0 + m[2][2] - m[0][0] - m[1][1]) * 2.0;
        q = vec4((m[2][0] + m[0][2]) / s, (m[2][1] + m[1][2]) / s, 0.25 * s, (m[0][1] - m[1][0]) / s);
    }
    return normalize(q);
}

mat3 satQuatToMat3(vec4 q)
{
    float x = q.x, y = q.y, z = q.z, w = q.w;
    float x2 = x + x, y2 = y + y, z2 = z + z;
    float xx = x * x2, xy = x * y2, xz = x * z2;
    float yy = y * y2, yz = y * z2, zz = z * z2;
    float wx = w * x2, wy = w * y2, wz = w * z2;
    return mat3(
        vec3(1.0 - (yy + zz), xy + wz, xz - wy),
        vec3(xy - wz, 1.0 - (xx + zz), yz + wx),
        vec3(xz + wy, yz - wx, 1.0 - (xx + yy))
    );
}

mat3 pickFrame(uint i, mat3 F0, mat3 F1, mat3 F2, mat3 F3)
{
    return (i == 0u) ? F0 : (i == 1u) ? F1 : (i == 2u) ? F2 : F3;
}

vec3 pickOffset(uint i, vec3 t0, vec3 t1, vec3 t2, vec3 t3)
{
    return (i == 0u) ? t0 : (i == 1u) ? t1 : (i == 2u) ? t2 : t3;
}

// ── Geometry-model lobe reflectance ──────────────────────────────────────────
void sunA2(float a2Mat, bool beck, float c, out float a2p, out float a2q)
{
    const float S = SUN_ALPHA * SUN_ALPHA;
    float v = beck ? SUN_W_BECK : SUN_W_GGX, k = beck ? SUN_K_BECK : SUN_K_GGX;
    float Sq = S / max(c * c, 0.0025);
    a2p = a2Mat + S * (v + (1.0 - v) / (1.0 + k * a2Mat / S));
    a2q = a2Mat + Sq * (v + (1.0 - v) / (1.0 + k * a2Mat / Sq));
}

// What a specular reflection needs of a source at s seen from o, the same for every lobe of a satellite.
struct SpecSrc {
    vec3  s;
    vec3  h;                       // the half vector
    float sh;                      // dot(s, h)
    float pw5;                     // Schlick's (1 - sh)^5
    vec3  q;                       // the normal of the plane of incidence, and its length squared
    float ql2;
};

SpecSrc specSrc(vec3 s, vec3 o)
{
    SpecSrc k;
    k.s   = s;
    k.h   = normalize(s + o);
    k.sh  = clamp(dot(s, k.h), 0.0, 1.0);
    k.pw5 = pow(1.0 - k.sh, 5.0);
    k.q   = cross(s, o);
    k.ql2 = dot(k.q, k.q);
    return k;
}

float lobeSpecular(vec3 n, SatLobe L, SpecSrc src, vec3 o, float srcA2, bool sunDisc)
{
    if (L.f0 <= 0.0) return 0.0;   // no specular
    vec3  s  = src.s, h = src.h;
    float sh = src.sh;
    float ns = dot(n, s), no = dot(n, o);
    float nh   = dot(n, h);
    vec3  nxh  = cross(n, h);
    float sin2 = dot(nxh, nxh);
    float a2   = L.alpha2Mat + srcA2;
    float F    = L.f0 + (1.0 - L.f0) * src.pw5;
    bool  beck = (L.distribution & 1u) != 0u;
    // Ultra-sharp Beckmann mirrors lit by the Sun (2026-12-07; mirrors SatModel.cpp lobeIntensity / sat_mesh.frag):
    // limb-darkened solar disc convolved with narrow Gaussian mirror slope blur (w = 2 alpha).
    if (sunDisc && beck && L.alpha2Mat < MIRROR_SUN_DISC_MAX_A2) {
        if (F <= 0.0) return 0.0;
        vec3  r     = 2.0 * ns * n - s;
        float theta = atan(length(cross(r, o)), clamp(dot(r, o), -1.0, 1.0));
        float w     = max(2.0 * sqrt(max(L.alpha2Mat, 0.0)), 1e-5);
        float x     = (theta - SUN_ANGULAR_R) / w;
        if (x > 8.5) return 0.0;
        float ax    = abs(x);
        float t     = 1.0 / (1.0 + 0.3275911 * ax);
        float poly  = t * (0.254829592 + t * (-0.284496736 + t * (1.421413741 + t * (-1.453152027 + t * 1.061405429))));
        float erfcA = poly * exp(-min(ax * ax, 80.0));
        float gate  = 0.5 * (x >= 0.0 ? erfcA : 2.0 - erfcA);
        float wr2   = (w / SUN_ANGULAR_R) * (w / SUN_ANGULAR_R);
        float u2    = min((theta / SUN_ANGULAR_R) * (theta / SUN_ANGULAR_R), 1.0);
        float mu    = sqrt((1.0 - u2) + 0.5 * wr2) / sqrt(1.0 + 0.5 * wr2);
        float ld    = 1.0 - 0.6 * (1.0 - mu);
        float pSun  = ld * gate / (0.8 * PI * SUN_ANGULAR_R * SUN_ANGULAR_R * (1.0 + 0.32 * wr2));
        return L.area * min(ns, no) * F * pSun;
    }
    float a2q = a2, nq2 = 0.0;
    if (sunDisc) {
        sunA2(L.alpha2Mat, beck, sh, a2, a2q);
        if (src.ql2 > 1e-12) { float nq = dot(n, src.q); nq2 = min(sin2, nq * nq / src.ql2); }
    }
    float eps = sin2 / a2 - nq2 * (a2q - a2) / (a2 * a2q);
    float aa  = sunDisc ? sqrt(a2 * a2q) : a2;
    if (beck) {
        if (nh <= 0.0) return 0.0;
        float nh2   = nh * nh;
        float D     = sunDisc ? exp(-eps / nh2) / (PI * aa * nh2 * nh2) : exp(-sin2 / (nh2 * a2)) / (PI * a2 * nh2 * nh2);
        float alpha = sqrt(a2);
        float cs = ns / (alpha * sqrt(max(1e-12, 1.0 - ns * ns)));
        float co = no / (alpha * sqrt(max(1e-12, 1.0 - no * no)));
        float G1s = cs >= 1.6 ? 1.0 : (3.535 * cs + 2.181 * cs * cs) / (1.0 + 2.276 * cs + 2.577 * cs * cs);
        float G1o = co >= 1.6 ? 1.0 : (3.535 * co + 2.181 * co * co) / (1.0 + 2.276 * co + 2.577 * co * co);
        return L.area * D * F * G1s * G1o * 0.25;
    }
    float D;
    if (sunDisc) {
        float kap = eps + nh * nh;
        D = 1.0 / (PI * aa * kap * kap);
    } else {
        float den = nh * nh * a2 + sin2;
        D = a2 / (PI * den * den);
    }
    float G1s  = 2.0 * ns / (ns + sqrt(a2 + (1.0 - a2) * ns * ns));
    float G1o  = 2.0 * no / (no + sqrt(a2 + (1.0 - a2) * no * no));
    return L.area * D * F * G1s * G1o * 0.25;
}

float lobeBuiltAt(uint dist, float bDays)
{
    uint code = dist >> 8;
    return (code == 0u || float(code) - 30001.0 <= bDays) ? 1.0 : 0.0;
}

float lobeStowAt(uint pk, float unfoldP)
{
    if (pk == 0u || unfoldP >= 1.0) return 1.0;
    float k = float(pk & 0xFFFFu) * (1.0 / 65535.0);
    float p0 = float((pk >> 16) & 0xFFu) * (1.0 / 255.0), p1 = float(pk >> 24) * (1.0 / 255.0);
    return 1.0 - k * (1.0 - smoothstep(p0, p1, unfoldP));
}

float lobeMinnaert(uint dist) { return 1.0 - float((dist >> 1) & 127u) * (1.0 / 127.0); }

float lobeDiffuse(float ns, float no, float k)
{
    return k >= 0.9999 ? ns * no * (1.0 / PI) : (k + 1.0) * (0.5 / PI) * pow(ns * no, k);
}

float lobeIntensityAt(vec3 n, SatLobe L, SpecSrc src, vec3 o, float bDays, float unfoldP)
{
    float ns = dot(n, src.s), no = dot(n, o);
    if (no <= 0.0) return 0.0;
    if (ns <= 0.0) return L.transmission * (1.0 / PI) * L.diffArea * (-ns) * no * lobeStowAt(L.stowPack, unfoldP) * lobeBuiltAt(L.distribution, bDays);
    return (L.albedoD * L.diffArea * lobeDiffuse(ns, no, lobeMinnaert(L.distribution)) + lobeSpecular(n, L, src, o, 0.0, true)) *
           lobeStowAt(L.stowPack, unfoldP) * lobeBuiltAt(L.distribution, bDays);
}

struct EarthLight {
    float E;
    vec3  dir;
    vec3  ez;
    vec3  ex;
    vec4  shA;
    vec4  shB;
    vec4  shC;
    float a2;
};

float earthDiffuse(EarthLight e, vec3 ey, vec3 n)   // ey = cross(e.ez, e.ex)
{
    float x = dot(n, e.ex), y = dot(n, ey), z = dot(n, e.ez);
    float x2 = x * x, y2 = y * y, z2 = z * z;
    float s = e.shA.x + e.shA.y * z + e.shA.z * x + e.shA.w * (3.0 * z2 - 1.0) + e.shB.x * x * z
            + e.shB.y * (x2 - y2) + e.shB.z * (35.0 * z2 * z2 - 30.0 * z2 + 3.0) + e.shB.w * x * z * (7.0 * z2 - 3.0)
            + e.shC.x * (x2 - y2) * (7.0 * z2 - 1.0) + e.shC.y * x * z * (x2 - 3.0 * y2)
            + e.shC.z * (x2 * x2 - 6.0 * x2 * y2 + y2 * y2);
    return max(max(s, 0.0), e.E * max(dot(n, e.dir), 0.0));
}

float lobeEarthIntensityAt(vec3 n, SatLobe L, EarthLight e, vec3 ey, SpecSrc src, vec3 o, float bDays, float unfoldP)   // src = specSrc(e.dir, o)
{
    float no = dot(n, o);
    if (no <= 0.0 || e.E <= 0.0) return 0.0;
    float En = earthDiffuse(e, ey, n), k = lobeMinnaert(L.distribution);
    float dif = En * (1.0 / PI);
    if (k < 0.9999 && En > 0.0) dif = En * (k + 1.0) * (0.5 / PI) * pow(clamp(En / e.E, 1e-4, 1.0) * no, k - 1.0);
    float thru = L.transmission > 0.0 ? L.transmission * earthDiffuse(e, ey, -n) * (1.0 / PI) : 0.0;   // (opaque: most lobes)
    float I = (L.albedoD * dif + thru) * L.diffArea * no;
    if (dot(n, e.dir) > 0.0) I += e.E * lobeSpecular(n, L, src, o, e.a2, false);
    return I * lobeStowAt(L.stowPack, unfoldP) * lobeBuiltAt(L.distribution, bDays);
}

// ── Analytic occluder ray intersection (mirror of SatModel.cpp rayHitsOccluder) ──
float occluderBoundR2(uint kind, vec3 hf)
{
    if (kind == 0u) return hf.x * hf.x + hf.y * hf.y;
    if (kind == 1u) return dot(hf, hf);
    if (kind == 4u) return hf.x * hf.x;
    if (kind == 5u) { float rm = max(hf.x, hf.y); return rm * rm + hf.z * hf.z; }
    return hf.x * hf.x + hf.z * hf.z;
}

bool rayHitsOccluderFast(uint kind, vec3 hf, float boundR2, vec3 org, vec3 dir)
{
    // Cheap local-space bounding-sphere reject (origin is occluder center, dir is unit).
    float cSph = dot(org, org) - boundR2;
    if (cSph > 0.0) {
        float bSph = dot(org, dir);
        if (bSph > 0.0 || bSph * bSph < cSph) return false;
    }
    const float tMin = 1e-5;
    if (kind == 0u) { // plane: local XY, |x| <= hf.x, |y| <= hf.y
        if (abs(dir.z) < 1e-9) return false;
        float t = -org.z / dir.z;
        if (t <= tMin) return false;
        vec2 p = org.xy + t * dir.xy;
        return abs(p.x) <= hf.x && abs(p.y) <= hf.y;
    }
    if (kind == 1u) { // box: slabs
        float tNear = -1e30, tFar = 1e30;
        for (int a = 0; a < 3; ++a) {
            if (abs(dir[a]) < 1e-12) {
                if (abs(org[a]) > hf[a]) return false;
                continue;
            }
            float t0 = (-hf[a] - org[a]) / dir[a];
            float t1 = ( hf[a] - org[a]) / dir[a];
            tNear = max(tNear, min(t0, t1));
            tFar  = min(tFar,  max(t0, t1));
        }
        return tNear <= tFar && tFar > tMin;
    }
    if (kind == 5u) { // exact cone frustum (Profile): radius hf.x at z=-hf.z, hf.y at +hf.z
        float hh = hf.z, rm = 0.5 * (hf.x + hf.y), k = (hf.y - hf.x) / (2.0 * max(hh, 1e-9));
        float q = rm + k * org.z, kd = k * dir.z;
        float a = dot(dir.xy, dir.xy) - kd * kd;
        float b = 2.0 * (dot(org.xy, dir.xy) - q * kd);
        float c = dot(org.xy, org.xy) - q * q;
        float ts[2] = float[2](-1.0, -1.0);
        if (abs(a) > 1e-12) {
            float disc = b * b - 4.0 * a * c;
            if (disc >= 0.0) {
                float sq = sqrt(disc);
                ts[0] = (-b - sq) / (2.0 * a);
                ts[1] = (-b + sq) / (2.0 * a);
            }
        } else if (abs(b) > 1e-12) {
            ts[0] = -c / b;
        }
        for (int i = 0; i < 2; ++i) {
            float z = org.z + ts[i] * dir.z;
            if (ts[i] > tMin && abs(z) <= hh && rm + k * z >= 0.0) return true;
        }
        if (abs(dir.z) > 1e-12) {
            for (int e = 0; e < 2; ++e) {
                float rc = e == 0 ? hf.x : hf.y;
                float t = ((e == 0 ? -hh : hh) - org.z) / dir.z;
                if (t > tMin) {
                    vec2 p = org.xy + t * dir.xy;
                    if (dot(p, p) <= rc * rc) return true;
                }
            }
        }
        return false;
    }
    if (kind == 4u) { // sphere
        float b = dot(org, dir);
        float disc = b * b - cSph;
        return disc >= 0.0 && (-b + sqrt(disc)) > tMin;
    }
    // Capped cylinder (cone uses larger radius).
    float r = hf.x, hh = hf.z;
    float a = dot(dir.xy, dir.xy);
    if (a > 1e-12) {
        float b = 2.0 * dot(org.xy, dir.xy);
        float c = dot(org.xy, org.xy) - r * r;
        float disc = b * b - 4.0 * a * c;
        if (disc >= 0.0) {
            float sq = sqrt(disc);
            float t1 = (-b - sq) / (2.0 * a), t2 = (-b + sq) / (2.0 * a);
            if (t1 > tMin && abs(org.z + t1 * dir.z) <= hh) return true;
            if (t2 > tMin && abs(org.z + t2 * dir.z) <= hh) return true;
        }
    }
    if (abs(dir.z) > 1e-12) {
        for (int k = 0; k < 2; ++k) {
            float t = ((k == 0 ? -hh : hh) - org.z) / dir.z;
            if (t > tMin) {
                vec2 p = org.xy + t * dir.xy;
                if (dot(p, p) <= r * r) return true;
            }
        }
    }
    return false;
}

// ── Tier 3 deterministic tangent basis & octahedral codecs (mirror of SatModel.cpp) ──
void satLobeBasis(vec3 n, out vec3 t, out vec3 b)
{
    float s = (n.z >= 0.0) ? 1.0 : -1.0;
    float a = -1.0 / (s + n.z);
    float c = n.x * n.y * a;
    t = vec3(1.0 + s * n.x * n.x * a, s * c, -s * n.x);
    b = vec3(c, s + n.y * n.y * a, -n.y);
}

vec2 satHemiOctEncode(vec3 v)
{
    v.z = max(v.z, 0.0);
    float l1 = abs(v.x) + abs(v.y) + v.z;
    vec2 p = v.xy / max(l1, 1e-8);
    return vec2(p.x + p.y, p.x - p.y) * 0.5 + 0.5;
}

vec2 satFullOctEncode(vec3 v)
{
    float l1 = abs(v.x) + abs(v.y) + abs(v.z);
    vec2 p = v.xy / max(l1, 1e-8);
    if (v.z < 0.0)
        p = vec2((1.0 - abs(p.y)) * (p.x >= 0.0 ? 1.0 : -1.0),
                 (1.0 - abs(p.x)) * (p.y >= 0.0 ? 1.0 : -1.0));
    return p * 0.5 + 0.5;
}

uvec2 satFullSampleBits(uint nS)
{
    if (nS >= 64u) return uvec2(0xFFFFFFFFu, 0xFFFFFFFFu);
    if (nS >= 32u) return uvec2(0xFFFFFFFFu, (1u << (nS - 32u)) - 1u);
    return uvec2((1u << nS) - 1u, 0u);
}

#endif // SAT_PHOTOMETRY_COMMON_GLSL
