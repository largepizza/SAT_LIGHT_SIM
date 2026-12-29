// sky_ap.glsl — Phase 4 hardware-filtered 3D RGBA16F aerial-perspective + orbital-limb LUT.
// Replaces the 97 MB raw uvec2 SSBO + 24-tap software trilinear loop with ONE compact 160x154x96
// RGBA16F 3D texture (18.05 MiB, -79 MiB VRAM):
//   X: 160  (Main AP: 0..159; Limb AP: 0..159 azimuth)
//   Y: 154  (Main AP: 0..89;  Limb AP: 90..153 sin(elevation), strictly clamped to avoid cross-bleed)
//   Z: 96   (Plane 0 [0..31]: A0=(accR.rgb, accM); Plane 1 [32..63]: A1=(shadow.rgb, city);
//            Plane 2 [64..95]: B=(odR, odM, airG, airS))
// Every plane and region clamps coordinates to [0.5, N-0.5] texel centers so hardware trilinear
// filtering has 0.0% bleed across plane or Main/Limb boundaries, while REPEAT on U gives seamless
// hardware 360-degree azimuth wrap for orbital nadir/zenith views (Main/non-wrap clamp U inside).
// Needs before it: cloud_lightning.glsl (cv2FroxJitter) and clouds v2 UBO (cv2.skyAp).

const int   kSkyApX = 160, kSkyApY = 90, kSkyApZ = 32;    // == SatelliteSim.h kSkyApX/Y/Z
const int   kSkyApLimbA = 160, kSkyApLimbE = 64;          // == SatelliteSim.h kSkyApLimbA/E
// The columns in use, from the left: the tiles', and the limb grid's unless it goes all the way round (then every column,
// for the texture's own wrap). The sky without the clouds asks how many: a phone has 80 across its narrow screen, a desktop all. == SatelliteSim::skyApCols
#ifndef SKY_AP_COLS
#ifdef SKY_NO_CLOUDS
#define SKY_AP_COLS int(cv2.ciHu2.x)
#else
#define SKY_AP_COLS kSkyApX
#endif
#endif
const int   kSkyApH = kSkyApY + kSkyApLimbE;              // 154
const int   kSkyApD = 3 * kSkyApZ;                        // 96
const float kSkyApScale   = 1e-4;
const float kSkyApShScale = 1e4;
const float kSkyApBandTiles = 6.0;                        // same angular cap as 12 tiles at 180

#ifndef SKY_AP_SET
#define SKY_AP_SET 1
#endif
#ifndef SKY_AP_BINDING
#define SKY_AP_BINDING 4
#endif

#ifdef SKY_AP_WRITE
layout(set = SKY_AP_SET, binding = SKY_AP_BINDING, rgba16f) uniform writeonly image3D skyApImg;
#elif defined(SKY_AP_TEX)
layout(set = SKY_AP_SET, binding = SKY_AP_BINDING) uniform sampler3D skyApTex;
#endif

// The band's sin(elevation) half-width and inner edge for this view (sat_sky.frag's apW uses the same two;
// SatelliteSimCloudsV2.cpp's limb-dispatch cull mirrors it). Measured in TILES as the screen draws them: a tile's
// height at the view's centre, 2 tan(fovY / 2) / kSkyApY (fovY / kSkyApY is the mean, 1.65x too small at a 120-deg
// field). The tile volume is read with the sky TAA's per-frame sub-tile jitter (cv2FroxJitter, a ~3-frame cycle in
// y), and within ~2.5 tiles of the limb its bilinear read across the twilight band's steep profile changes with that
// phase: the band pulsed at ~10 Hz (issue_20261216_224002, 27.7 km at dawn, 120 deg: the inner edge was 0.9 tile).
// So the unjittered limb volume alone out to 2.5 tiles, cross-faded to the tile volume over one more tile.
vec2 skyApBand(float fovY)
{
    float tile  = 2.0 * tan(0.5 * min(fovY, 3.0)) / float(kSkyApY);
    float inner = 2.5 * tile;
    return vec2(inner, max(min(cv2.skyAp.z, kSkyApBandTiles * tile), inner + tile));
}

// sin(elevation) of the sphere of radius rS's limb from radius obsR, as raySphere decides hit or miss.
float skyApLimbZ(float obsR, float rS)
{
    float h = obsR - rS;
    return (h > 0.0) ? -sqrt(h * (obsR + rS)) / obsR : 0.0;
}

// The limb grid's frame: x centre azimuth, y half range (PI = full circle), z first row sin(el), w rows' span.
vec4 skyApLimbFrame(mat3 camToENU, float fovY, float aspect, float obsR)
{
    vec3  fwd  = normalize(camToENU * vec3(0.0, 0.0, -1.0));
    float th   = tan(0.5 * fovY);
    float cone = atan(th * sqrt(1.0 + aspect * aspect));
    float ce   = sqrt(max(1.0 - fwd.z * fwd.z, 0.0));
    float sc   = sin(cone);
    float azH  = (sc >= 0.97 * ce) ? PI : min(asin(sc / ce) * 1.04 + 0.02, PI);
    float limbZ   = skyApLimbZ(obsR, R_EARTH);
    float limbAtm = (obsR > R_ATMOS) ? skyApLimbZ(obsR, R_ATMOS) : limbZ;
    float band = skyApBand(fovY).y;
    float z0 = limbZ - band, z1 = max(limbZ, limbAtm) + band;
    // Clamp the limb grid's sin(el) span to the camera's visible elevation range (+6% margin >= 3.5 rows)
    // so narrow-FOV telephoto views don't spend 85% of the 64 rows off-screen above/below the frustum
    // (2026-12-01, issue_20261201_202332 shot 3: 0.50 deg FOV was 97 px/row -> ~10 px/row).
    if (sc < 0.97 * ce) {
        vec3 rgt = camToENU * vec3(th * aspect, 0.0, 0.0);
        vec3 upv = camToENU * vec3(0.0, th, 0.0);
        vec3 bck = camToENU * vec3(0.0, 0.0, -1.0);
        float vMin =  1.0, vMax = -1.0;
        for (int iy = -1; iy <= 1; ++iy) {
            for (int ix = -1; ix <= 1; ++ix) {
                float dz = normalize(bck + float(ix) * rgt + float(iy) * upv).z;
                vMin = min(vMin, dz);
                vMax = max(vMax, dz);
            }
        }
        float pad = max((vMax - vMin) * 0.06, 1e-4);
        if (vMax + pad > z0 && vMin - pad < z1) {
            float nz0 = max(z0, vMin - pad);
            float nz1 = min(z1, vMax + pad);
            if (nz1 > nz0 + 1e-5) {
                z0 = nz0;
                z1 = nz1;
            }
        }
    }
    return vec4(atan(fwd.x, fwd.y), azH, z0, z1 - z0);
}

// Slice coordinate (0..Z-1) of distance t on a ray entering the atmosphere at tStart with length L.
// Ground/Earth-hitting rays use bilateral log (dense air at the eye and/or Earth surface: u=0, u=1).
// Orbital limb-grazing sky rays (limbChord: observer above R_ATMOS and ray misses R_EARTH) enter and
// exit at 100 km vacuum while nearly all air mass, elevated terrain and limb clouds sit near the
// tangent point u = 0.5; bilateral log puts slices 15..16 ~700-900 km apart right across u = 0.5
// (+39% blue error on grazing terrain/cloud hits, issue_20261201_202332 shots 3 & 4). Those rays
// use asinh centered at u = 0.5 (max error 40% -> 0.4%). Both maps agree exactly at u = 0 and u = 1.
const float kSkyApLimbB    = 0.10;
const float kSkyApLimbInvB = 10.0;
const float kSkyApLimbAs   = 2.99822295;   // asinh(10.0)

float skyApSliceU(float u, float a)
{
    float fm = log(1.0 + 1.0 / a);
    return (log((a + u) / (a + 1.0 - u)) + fm) / (2.0 * fm) * float(kSkyApZ - 1);
}
float skyApSlice(float t, float tStart, float L, bool limbChord)
{
    L = max(L, 1.0);
    float u = clamp((t - tStart) / L, 0.0, 1.0);
    if (limbChord) {
        float v = 2.0 * u - 1.0;
        return 0.5 * (1.0 + asinh(v * kSkyApLimbInvB) / kSkyApLimbAs) * float(kSkyApZ - 1);
    }
    return skyApSliceU(u, cv2.skyAp.y / L);
}
float skyApSliceInvU(float s, float a, bool limbChord)
{
    if (limbChord) {
        float sn = 2.0 * s / float(kSkyApZ - 1) - 1.0;
        return 0.5 + 0.5 * kSkyApLimbB * sinh(sn * kSkyApLimbAs);
    }
    float e = exp((2.0 * s / float(kSkyApZ - 1) - 1.0) * log(1.0 + 1.0 / a));
    return (e * (a + 1.0) - a) / (1.0 + e);
}

// Short-segment air column by Simpson's rule (avoids Chapman cancellation over metres near sea level).
float skyApColumnShort(float h0, float cz, float k2, float t, float H)
{
    float s = 0.0;
    for (int i = 0; i <= 4; ++i) {
        float si = t * 0.25 * float(i);
        float wi = (i == 0 || i == 4) ? 1.0 : ((i & 1) != 0 ? 4.0 : 2.0);
        s += wi * exp(-(h0 + cz * si + k2 * si * si) / H);
    }
    return s * t / (12.0 * H);
}
vec2 skyApNorm(vec3 o, vec3 d, float t)
{
    float tt = max(t, 1.0);
    float r0 = length(o), cz = dot(o, d) / r0;
    float h0 = r0 - ATM_R, k2 = (1.0 - cz * cz) / (2.0 * r0);
    float lim = 0.5 / max(abs(cz), 0.05);
    float cR = (tt < lim * H_R) ? skyApColumnShort(h0, cz, k2, tt, H_R) : atmColumn(o, d, tt, H_R);
    float cM = (tt < lim * H_M) ? skyApColumnShort(h0, cz, k2, tt, H_M) : atmColumn(o, d, tt, H_M);
    return max(vec2(cR, cM), vec2(1e-7));
}

struct SkyApSum {
    vec3  accR;
    float accM;
    vec3  shadow;
    float city;
    float odR;
    float odM;
    float airG;
    float airS;
};

// Limb grid fractional coordinates (false: outside). Strictly stays on the pixel's own side of the
// horizon/limb row fH so hardware linear filtering never blends across the Earth's limb.
bool skyApLimbCoord(vec3 dir, vec4 fr, float limbZ, bool ground, out vec3 fc, out bool wrap)
{
    fc = vec3(0.0);
    wrap = fr.y >= PI - 1e-4;
    float fe = (dir.z - fr.z) / fr.w * float(kSkyApLimbE - 1);
#ifdef SKY_AP_ONLY
    fe = clamp(fe, 0.0, float(kSkyApLimbE - 1));
#else
    if (fe < 0.0 || fe > float(kSkyApLimbE - 1)) return false;
#endif
    float fH  = (limbZ - fr.z) / fr.w * float(kSkyApLimbE - 1);
    int   kG  = int(floor(fH));
    int   kS  = kG + 1;
    float eps = max(1e-5, abs(limbZ) * 2e-5);
    float e0, ef;
    if (kG >= 1 && kS <= kSkyApLimbE - 2 && eps < 0.4 * fr.w / float(kSkyApLimbE - 1)) {
        if (ground) {
            float fm = float(kG - 1);
            if (fe >= fm) {
                e0 = fm;
                ef = clamp((fe - fm) / max(fH - fm, 1e-4), 0.0, 1.0);
            } else {
                e0 = clamp(floor(fe), 0.0, max(fm - 1.0, 0.0));
                ef = clamp(fe - e0, 0.0, 1.0);
            }
        } else {
            float fs = float(kS);
            if (fe <= fs + 1.0) {
                e0 = fs;
                ef = clamp((fe - fH) / max(fs + 1.0 - fH, 1e-4), 0.0, 1.0);
            } else {
                e0 = clamp(floor(fe), fs + 1.0, float(kSkyApLimbE - 2));
                ef = clamp(fe - e0, 0.0, 1.0);
            }
        }
    } else {
        if (ground) fe = min(fe, ceil(fH) - 1.0);
        e0 = min(floor(fe), float(kSkyApLimbE - 2));
        e0 = ground ? min(e0, ceil(fH) - 2.0) : max(e0, floor(fH) + 1.0);
        e0 = clamp(e0, 0.0, float(kSkyApLimbE - 2));
        ef = clamp(fe - e0, 0.0, 1.0);
    }
    float da = atan(dir.x, dir.y) - fr.x;
    da -= 2.0 * PI * floor(da / (2.0 * PI) + 0.5);
    float fa = wrap ? (da / (2.0 * PI) + 0.5) * float(kSkyApLimbA) : (da / fr.y * 0.5 + 0.5) * float(SKY_AP_COLS - 1);
#ifdef SKY_AP_ONLY
    if (!wrap) fa = clamp(fa, 0.0, float(SKY_AP_COLS - 1));
#else
    if (!wrap && (fa < 0.0 || fa > float(SKY_AP_COLS - 1))) return false;
#endif
    fc = vec3(fa, e0, ef);
    return true;
}

#if !defined(SKY_AP_WRITE) && defined(SKY_AP_TEX)
vec2 skyApMainUV(vec2 uv)
{
    vec2 f = clamp(uv * vec2(SKY_AP_COLS, kSkyApY) - cv2FroxJitter().xy,
                   vec2(0.0), vec2(SKY_AP_COLS - 1, kSkyApY - 1));
    return vec2((f.x + 0.5) / float(kSkyApX), (f.y + 0.5) / float(kSkyApH));
}
vec2 skyApLimbUV(vec3 fc, bool wrap)
{
    float fx = wrap ? fc.x : clamp(fc.x, 0.0, float(SKY_AP_COLS - 1));
    float fy = clamp(fc.y + fc.z, 0.0, float(kSkyApLimbE - 1));
    return vec2((fx + 0.5) / float(kSkyApLimbA), (float(kSkyApY) + fy + 0.5) / float(kSkyApH));
}

SkyApSum skyApSampleUV(vec2 texUV, float s, bool onlyA)
{
    float sz = clamp(s, 0.0, float(kSkyApZ - 1));
    const float invD   = 1.0 / float(kSkyApD);
    const float invK   = 1.0 / kSkyApScale;
    const float invShK = 1.0 / kSkyApShScale;
    vec4 a0 = texture(skyApTex, vec3(texUV, (sz + 0.5) * invD));
    vec4 a1 = texture(skyApTex, vec3(texUV, (float(kSkyApZ) + sz + 0.5) * invD));
    vec4 b  = onlyA ? vec4(0.0) : texture(skyApTex, vec3(texUV, (float(2 * kSkyApZ) + sz + 0.5) * invD));
    SkyApSum r;
    r.accR   = a0.rgb * invK;
    r.accM   = a0.a   * invK;
    r.shadow = a1.rgb * invShK;
    r.city   = a1.a   * invK;
    r.odR    = b.x    * invK;
    r.odM    = b.y    * invK;
    r.airG   = b.z    * invK;
    r.airS   = b.w    * invK;
    return r;
}

float skyApSampleCityUV(vec2 texUV, float s)
{
    float sz = clamp(s, 0.0, float(kSkyApZ - 1));
    return texture(skyApTex, vec3(texUV, (float(kSkyApZ) + sz + 0.5) * (1.0 / float(kSkyApD)))).a * (1.0 / kSkyApScale);
}

SkyApSum skyApReadBoth(vec2 uv, float s, bool onlyA, bool limb, vec3 fc, bool wrap, float wTile)
{
    if (!limb) return skyApSampleUV(skyApMainUV(uv), s, onlyA);
    SkyApSum l = skyApSampleUV(skyApLimbUV(fc, wrap), s, onlyA);
    if (wTile <= 0.0) return l;
    SkyApSum t = skyApSampleUV(skyApMainUV(uv), s, onlyA);
    l.accR   = mix(l.accR,   t.accR,   wTile);
    l.accM   = mix(l.accM,   t.accM,   wTile);
    l.shadow = mix(l.shadow, t.shadow, wTile);
    l.city   = mix(l.city,   t.city,   wTile);
    if (!onlyA) {
        l.odR  = mix(l.odR,  t.odR,  wTile);
        l.odM  = mix(l.odM,  t.odM,  wTile);
        l.airG = mix(l.airG, t.airG, wTile);
        l.airS = mix(l.airS, t.airS, wTile);
    }
    return l;
}

float skyApReadCityBoth(vec2 uv, float s, bool limb, vec3 fc, bool wrap, float wTile)
{
    if (!limb) return skyApSampleCityUV(skyApMainUV(uv), s);
    float l = skyApSampleCityUV(skyApLimbUV(fc, wrap), s);
    if (wTile <= 0.0) return l;
    return mix(l, skyApSampleCityUV(skyApMainUV(uv), s), wTile);
}
#endif
