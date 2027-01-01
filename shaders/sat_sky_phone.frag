#version 450

// ── The sky and the ground of Planetarium on a phone (2026-12-24, SatelliteSim::phoneSkyOn) ─────────────────────────────
// sat_sky.frag draws them everywhere else: 570 KB as WGSL without the clouds, 80-96 ms a frame on a Galaxy S22 at a
// quarter of its resolution whatever was switched off in it, and no land at all there. This one is built up from Potato's
// (sat_sky_minimal.frag, the same table of the full sky's own colours: potato_sky.comp, include/potato_sky.glsl) and marches
// nothing:
//   * the sky, the air in front of the ground, the light on the ground and the sea are reads of the table
//   * the ground's shape is the raster's distance along this pixel's ray (terrain_raster), past its range the smooth Earth's,
//     lifted to the ground's height; its slope and its coast are the clipmap's (streamed heights, include/terrain_ground.glsl)
//   * its colour is the streamed pictures' over the day map (include/ground_imagery.glsl), at night the streets' light
//     (include/ground_streets.glsl) over the night map's; the far lights are the sprites'
// Drawn into the sky TAA's target like the variant it replaces: its alpha and depth conventions are sat_sky.frag's.
// For the Galaxy S22's compiler (2026-12-24): plain if / else on vectors, never `flag ? a : b` (it broke sky_ap.comp), and
// every texture read with a level of our own (an automatic one inside a branch is undefined, and read 0 there).
// -DPHONE_REFL (sat_sky_phone_refl.frag.spv; without the terrain's textures): what a mirror shows, as sat_sky.frag's SKY_REFL,
// from the same table: the reflected rays of the models' reflection G-buffer, radiance out. SatelliteSim::recordDeferredReflections.
// -DTD_CLIPMAP -DTD_STREAM: with the terrain's textures (CMakeLists.txt); without them a smooth Earth in the maps' colours.

#include "common.glsl"
#define SHELTER_LOD (log2(float(textureSize(specTex, 0).x)) - 10.5)   // 2.5 on the full map
#include "terrain.glsl"
#include "terrain_geom.glsl"
#include "depth.glsl"
#include "potato_sky.glsl"

// The fields of the frame's CloudParams this shader reads, at their offsets (static_assert'ed in SatelliteSim.h), as in
// sat_sky_minimal.frag: the whole header would be a tenth of this shader.
layout(set = 0, binding = 9, std140) uniform CloudParamsPhone {
    layout(offset = 68)    float skyLodScreenH; // the resolved picture's rows (skyScreenH: the rows drawn)
    layout(offset = 112)   vec4  mwBasisRow0;   // ENU to galactic; w = the panorama's gain
    layout(offset = 128)   vec4  mwBasisRow1;
    layout(offset = 144)   vec4  mwBasisRow2;
    layout(offset = 488)   uint  dbgDisableMask;
    layout(offset = 524)   float skyScreenW;
    layout(offset = 528)   float skyScreenH;
    layout(offset = 640)   float terrainShadowStrength;
    layout(offset = 696)   float cityLightsStrength;
    layout(offset = 708)   float exposureScale;
    layout(offset = 736)   vec4  oceanState;    // xy = the eye in the waves' field (m, wrapped), z = the sea state
    layout(offset = 768)   vec4  taaJitter;     // xy = the jitter (pixels), z = the orbit's grade, w = the Sun's true angular radius
    layout(offset = 784)   vec4  moonCenter;    // xyz = the Moon from the Earth's centre (ENU, km), w = its drawn angular radius
    layout(offset = 800)   vec4  moonMisc;      // z > 0.5 = a lunar eclipse is possible, w = its distance (km)
    layout(offset = 816)   vec4  cityLod;       // w = the ground footprint (m a pixel) the night map's texels need
    layout(offset = 832)   vec4  cityLod2;      // x = the streets' share of the light close up
    layout(offset = 11168) vec4  surgeInfo;     // z = the sea's glitter in the Sun, w = the Sun's drawn angular radius (rad)
    layout(offset = 12224) vec4  moonPole;      // its north pole (ENU), w = the relief's strength
    layout(offset = 12240) vec4  moonPrime;     // its longitude 0 on the equator
    layout(offset = 12256) vec4  mwLook;        // the band's gain on the ground / above the air, its contrast there
    layout(offset = 12272) vec4  mwLook2;       // y = night vision's share
    layout(offset = 12528) vec4  cityLampTint;  // w = "City lamp colour" (city_lamps.glsl)
} cloud;
#include "city_lamps.glsl"
layout(set = 0, binding = 31, std140) uniform CloudsV2Tone { layout(offset = 1776) vec4 tone; } cv2;
#include "sky_agx.glsl"

layout(set = 0, binding = 1)  uniform sampler2D noiseTex;
layout(set = 0, binding = 2)  uniform sampler2D moonTex;
layout(set = 0, binding = 3)  uniform sampler2D earthDayTex;
layout(set = 0, binding = 4)  uniform sampler2D earthNightTex;
layout(set = 0, binding = 5)  uniform sampler2D earthElevTex;
layout(set = 0, binding = 6)  uniform sampler2D earthSpecTex;
layout(set = 0, binding = 10) uniform sampler2D cloudTargetA;   // rgb = the aurora, the airglow's patches, the beams (cloud_march.comp)
layout(set = 0, binding = 13) uniform sampler2D milkyWayTex;
#ifndef PHONE_REFL
layout(set = 0, binding = 14) uniform sampler2D seaTileTex;     // one octave of the waves (phone_sea.glsl)
#endif
layout(set = 0, binding = 15) uniform sampler2D potatoTex;      // potato_sky.comp's table
layout(set = 0, binding = 19) uniform sampler2D sceneDepthTex;  // half size: x = the distance, y = the Sun's shadow
layout(set = 0, binding = 26, std430) readonly buffer TerrainFrame { vec4 terrainFrame; };   // x = the ground under the eye
// The Reflect Orbital sites (GpuGroundBeams: the solar parks near the eye, and what this shader alone reads, the mirrors' light on
// the ground gathered by site: SatelliteSim::fillPhonePools). Everything from the sea level under the eye, as q below.
struct SolarSite { vec4 centerQ, across, along, normal, params; };                            // (sat_sky.frag's)
struct LightPool {
    vec4 c;       // xyz where it lands, w = its reach squared
    vec4 m0, m1;  // xyz the diagonal and xy, xz, yz of the form whose value is (the distance from the beams' axis / their radius)^2
    vec4 dir;     // xyz toward the mirrors, w = 1 / the sine of their height
    vec4 light;   // rgb on level ground, x its albedo, before the exposure; w = the brightest mirror's glint in glass
    vec4 gdir;    // xyz toward that mirror, w = 0 one beam .. 1 many
};
layout(set = 0, binding = 21, std430) readonly buffer SitesBuf {
    uvec4     siteHead;         // y = the parks
    vec4      beamsNotHere[640];
    SolarSite solarSites[8];
    vec4      refrNotHere[1099];
    uvec4     poolHead;         // x = the pools
    LightPool pools[36];
};

#ifdef PHONE_REFL
layout(set = 0, binding = 25, rgba32ui) uniform readonly uimage2D reflGbuf;     // SatMeshRenderer
#define STAR_ENV_COUNT 8404 // sat_sky.frag's
layout(std430, set = 0, binding = 24) readonly buffer StarEnvBuf { vec4 starHdr0, starHdr1; vec4 starRec[STAR_ENV_COUNT * 2]; uint starCells[]; };
#endif
#ifdef TD_CLIPMAP
#define TD_CLIP_SET 1
#include "terrain_clip.glsl"
#include "terrain_ground.glsl"
layout(set = TD_CLIP_SET, binding = 3, r32f) uniform readonly image2D tdRasterT;
#include "ground_imagery.glsl"
#include "ground_streets.glsl"
#endif

layout(push_constant) uniform PC {
    mat4  skyView;
    float fovYRad, aspect, gmst, pad;
    vec4  sunDirENU;   // xyz dir in ENU, w = sin(elevation)
    vec4  moonDirENU;  // xyz dir in ENU, w = illuminated fraction
    vec4  obsECEFDir;  // xyz = observer ECEF up-direction, w = height offset
} pc;

layout(location = 0) in vec3 enuDir;
layout(location = 1) in flat vec4 sunDirENU;
layout(location = 2) in flat vec4 moonDirENU;
layout(location = 0) out vec4 outColor;
#ifdef PHONE_REFL
float outDepthCopy;
#else
layout(location = 1) out float outDepthCopy;
#endif

#define POTATO_LOD
#include "potato_draw.glsl"

const vec3  kLum   = vec3(0.2126, 0.7152, 0.0722);
const float kWaveCell   = 1.0;    // the finest waves' cell (m)
const float kWaveSlope  = 0.2;    // their slopes (rms) up to 2^kWaveFull m, and how fast they fall with the size from there
const float kWaveFull   = 1.585;
const float kWaveFade   = 0.6;
const float kMoonSlope  = 1.2;    // the Moon's path: x those slopes
const float kHazeH = 5000.0;   // the air's scale height for the haze in front of high ground (between the molecules' and the dust's)

// sat_sky.frag's sunlight on a face (sunLit).
float faceLit(float c) { return clamp(c * 1.5, 0.0, 1.0) + 0.05 * (1.0 - smoothstep(0.0, 0.2, c * 1.5)); }

// The air's mean density between the eye's height and hT, over that down to the sea.
float airShare(float h, float hT)
{
    float a = max(abs(h - hT) / kHazeH, 1e-3), b = max(h / kHazeH, 1e-3);
    return exp(-min(h, hT) / kHazeH) * (1.0 - exp(-a)) * b / (a * (1.0 - exp(-b)));
}

// A number's bits stirred: three in 0 .. 1 (pcg).
vec3 rand3(ivec2 c)
{
    uvec3 v = uvec3(c, 91) * 1664525u + 1013904223u;
    v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;
    v ^= v >> 16u;
    v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;
    return vec3(v >> 8u) * (1.0 / 16777216.0);
}

// (terrain_detail.glsl's, for the parks' plots)
vec3 tdRand3(ivec3 c)
{
    uvec3 v = uvec3(c);
    uint  h = v.x * 0x8da6b343u ^ v.y * 0xd8163841u ^ v.z * 0xcb1ab31fu;
    h ^= h >> 16; h *= 0x7feb352du;
    h ^= h >> 15; h *= 0x846ca68bu;
    h ^= h >> 16;
    return vec3(float(h >> 21) * (2.0 / 2047.0), float((h >> 10) & 0x7FFu) * (2.0 / 2047.0), float(h & 0x3FFu) * (2.0 / 1023.0)) - 1.0;
}
float cityBoxCover(float x, float w, float F)
{
    F = max(F, 1e-4);
    return max(0.0, min(x + 0.5 * F, 0.5 * w) - max(x - 0.5 * F, -0.5 * w)) / F;
}
#include "solar_parks.glsl"
#include "phone_beam_cloud.glsl"

// A lamp's colour by its number: four in five are LEDs.
vec3 lampOf(float r) { float s = cityOldShare(0.2); return mix(kLampAmber, mix(kLampLedW, kLampLedC, 0.5), smoothstep(s - 0.03, s + 0.03, r)); }

#ifdef TD_CLIPMAP
// A city's light in points at w (m on the ground), one in each cell of 4 to 8 footprints and few of them bright: x its colour,
// 1 on the average.
vec3 cityPoints(vec2 w, float foot, int l)
{
    float cell = exp2(float(l) + 2.0), sg = 0.55 * foot;
    vec2  p = w / cell, i = floor(p);
    vec3  r = rand3(ivec2(i) + ivec2(l * 7919, 0));
    vec2  d = (p - i - 0.2 - 0.6 * r.xy) * cell;
    return lampOf(fract(r.x * 61.0)) * (pow(r.z, 7.0) * 8.0 * min(cell * cell / (6.2832 * sg * sg), 12.0) * exp(-0.5 * dot(d, d) / (sg * sg)));
}

// The same over the night map (no streets there), on a grid of the Earth's own: rows of latitude, each with its own width.
vec3 cityGlint(vec2 uv, float fp)
{
    float lf = log2(max(fp, 1.0)), l0 = floor(lf), f = smoothstep(0.6, 1.0, lf - l0), y = (0.5 - uv.y) * PI * R_EARTH;
    vec3  c  = vec3(0.0);
    for (int k = 0; k < 2; ++k) {
        float cell = exp2(l0 + float(k) + 2.0);
        float x = (uv.x - 0.5) * 2.0 * PI * R_EARTH * cos((floor(y / cell) + 0.5) * cell / R_EARTH);
        c += cityPoints(vec2(x, y), fp, int(l0) + k) * (k == 0 ? 1.0 - f : f);
    }
    return c;
}

const float kRowShare = 0.45;     // of a street's light in its lamps close up when they alone stand for it
// sat_sky.frag's cityLightStreets in short: close up the lamps stand beside their streets, one read a pixel; from a few metres a
// pixel on, a share of the light lies along the streets and the rest stands in points on them. st = stLight there; the points are
// at least upS footprints wide (a drawn pixel).
// The lamps in rows (stPar.y): close up a street's light is its lamps' and their pools', one colour for a block between main roads, and on
// the lots along it a window here and there; nothing at random on the street.
vec3 cityOf(GiMap m, vec4 st, vec2 w, float foot, float upS, vec3 mean)
{
    float art = mix(cloud.cityLod2.x, 0.25, smoothstep(8.0, 120.0, foot));
    float fp = foot * upS, lf = log2(max(fp, 1.0)), l0 = floor(lf);
    vec3  pts = mix(cityPoints(w, fp, int(l0)), cityPoints(w, fp, int(l0) + 1), smoothstep(0.6, 1.0, lf - l0))
              * 0.7;
    vec3  eS = st.x * mean;
    float wN;
    vec2  pN = stNearAt(m, wN);
    float la = length(m.ga), lb = length(m.gb), lA = max(max(la, lb), 1e-3), lX = min(la, lb);
    wN *= (1.0 - smoothstep(6.0, 14.0, lX)) * (1.0 - smoothstep(40.0, 120.0, lA));
    if (wN > 0.0 && stPar.y > 0.5) {
        float mT = m.cosR / (2.0 * giPx[0].z), E = 100.0 * st.z * kStLampM * 0.15915494 * kRowShare;
        vec2  nA = (la > lb ? m.ga : m.gb) / lA, s2 = 0.25 * upS * upS * vec2(lA * lA, lX * lX) + 1.44, last = vec2(-1e6);
        float po = 0.0, wP = (1.0 - smoothstep(0.3, 1.5, lX)) * (1.0 - smoothstep(30.0, 80.0, lA));
        int   n  = lA > 12.0 ? 1 : 0;                              // (a long pixel sees the lamps before and behind too)
        vec3  hd = vec3(0.0), zone = stLampNear(pN);
        float own = 1.0 - 0.75 * smoothstep(1.0, 5.0, lX);         // (from afar the city is of the colour its points have there)
        for (int i = -n; i <= n; ++i) {
            vec2 P = pN + nA * (float(i) * 0.4 * lA / mT), T = floor(P);
            po += stPool(P);
            vec2 s = floor(texelFetch(stNearTex, ivec2(T) & 2047, 0).xy * 255.0 + 0.5);
            if (s.x < 0.5) continue;
            vec2 at = T + 0.5 + (s - 128.0) / 16.0, d = (at - pN) * mT;
            if (dot(at - last, at - last) < 0.01) continue;
            last = at;
            float a = dot(d, nA), b = dot(d, vec2(-nA.y, nA.x));
            hd += mix(mean, stLampAt(at), own) * (stPool(at) * exp(-0.5 * (a * a / s2.x + b * b / s2.y)));
        }
        // Under them the street's own glow, so that it stays a line from any height, and close up their pools in it.
        vec3 near = hd * (E * kStHeadShare / sqrt(s2.x * s2.y)) + st.x * mix(mean, zone, 0.5 * own) * mix(0.12, 0.06, wP)
                  + zone * (po / float(2 * n + 1) * E / (kStPoolM * kStPoolM) * 0.22 * wP);
        vec2 c = floor(pN / 4.0);
        near += E * stWindows(pN, c, rand3((ivec2(c) & 511) + 4001), mT, nA, lA, lX, 0.25 * upS * upS, st.y);
        vec3 far = eS * art + st.x * pts * (1.0 - art);
        return mix(far, near, wN) * mix(0.12, 1.0, smoothstep(0.1 * cloud.cityLod.w, 0.875 * cloud.cityLod.w, foot));
    }
    if (wN > 0.0) {
        float mT = m.cosR / (2.0 * giPx[0].z), E = 100.0 * st.z * kStLampM * 0.15915494;   // (m a texel; a lamp's light)
        vec2  T  = floor(pN), s = floor(texelFetch(stNearTex, ivec2(T) & 2047, 0).xy * 255.0 + 0.5);
        vec3  hd = eS * (1.0 - kStHeadShare);
        if (s.x > 0.5) {
            vec2  at = T + 0.5 + (s - 128.0) / 16.0, d = (at - pN) * mT;
            vec2  nA = m.gb / lA, s2 = 0.25 * upS * upS * vec2(lA * lA, lX * lX) + 1.44;          // (along the footprint and across)
            if (la > lb) nA = m.ga / lA;
            float a = dot(d, nA), b = dot(d, vec2(-nA.y, nA.x));
            hd += lampOf(rand3(ivec2(floor(at * 4.0 + 0.5)) & 8191).x) * (stPool(at) * E * kStHeadShare / sqrt(s2.x * s2.y) * exp(-0.5 * (a * a / s2.x + b * b / s2.y)));
        }
        eS = mix(eS, hd, wN);
    }
    return (eS * art + st.x * pts * (1.0 - art)) * mix(0.12, 1.0, smoothstep(0.1 * cloud.cityLod.w, 0.875 * cloud.cityLod.w, foot));
}
#endif

// The light that the display curve turns into d (a colour of the table's sky): d scaled until the curve gives its luminance. The mirror is lit as
// light and goes through the curve with the rest of the model; the Moon's light joins the sky's before the curve.
vec3 unAgX(vec3 d)
{
    float want = dot(d, kLum);
    if (want < 1e-4) return d;
    want = min(want, 0.95);
    float s = 1.0;
    for (int i = 0; i < 4; ++i)
        s = clamp(s * pow(want / max(dot(skyAgX(d * s), kLum), 1e-4), 1.25), 0.02, 50.0);
    return d * s;
}

// ── The Moon ──────────────────────────────────────────────────────────────────────────────────────────────────────────────
// sat_sky.frag's body (the same map, IAU frame, Lommel-Seeliger light at Allen's phase law, relief, lunar eclipse) without its cast
// shadows and the bent rays' colours. It was Potato's face-on photo's code reading this map: all 360 degrees of it pressed into the disc,
// turned by the celestial pole, and an edge 17% of the radius wide.
const float kMoonRkm = 1737.4;
vec2 moonMapUV(vec3 b) { return vec2(atan(b.y, b.x) * (0.5 / PI) + 0.5, 0.5 - asin(clamp(b.z, -1.0, 1.0)) * (1.0 / PI)); }

// The part of a disc of radius a that one of radius b covers, their centres d apart (sat_sky.frag's).
float moonOverlap(float a, float b, float d)
{
    if (d >= a + b) return 0.0;
    if (d <= abs(b - a)) return min((b * b) / (a * a), 1.0);
    float c1 = clamp((d * d + a * a - b * b) / (2.0 * d * a), -1.0, 1.0), c2 = clamp((d * d + b * b - a * a) / (2.0 * d * b), -1.0, 1.0);
    float k  = max((a + b - d) * (d + a - b) * (d - a + b) * (d + a + b), 0.0);
    return (a * a * acos(c1) + b * b * acos(c2) - 0.5 * sqrt(k)) / (PI * a * a);
}

// The light (rgb, before the exposure) of the Moon along dir and how much of the pixel (pix rad wide) it covers (a).
vec4 phoneMoon(vec3 dir, vec3 moonN, vec3 sunN, vec3 light, float h, float pix)
{
    float R = max(cloud.moonCenter.w, 1e-5);
    if (dot(dir, moonN) < cos(R + pix + 0.012)) return vec4(0.0);
    // The air lifts it and flattens it near the horizon: the ray outside the air points lower by Bennett's angle.
    float el = degrees(asin(clamp(dir.z, -1.0, 1.0)));
    if (el > -1.0 && el < 89.0) {
        float r = radians(1.0 / 60.0) / tan(radians(el + 7.31 / (el + 4.4))) * exp(-h / 8000.0);
        dir = normalize(dir + (dir * dir.z - vec3(0.0, 0.0, 1.0)) * (max(r, 0.0) / max(length(dir.xy), 1e-3)));
    }
    // The place on the disc from the offset beside its axis: 1 - cos^2 would have lost it in a float's rounding.
    vec3  u   = (dir - moonN * dot(dir, moonN)) / R;
    float ul  = length(u), cov = clamp((1.0 - ul) * R / pix + 0.5, 0.0, 1.0);
    if (cov <= 0.0) return vec4(0.0);
    u *= min(0.999 / max(ul, 1e-6), 1.0);
    vec3  n   = u - moonN * sqrt(max(1.0 - dot(u, u), 0.0));
    vec3  mP  = cloud.moonPole.xyz, mX = cloud.moonPrime.xyz, mY = cross(mP, mX);
    vec3  b   = vec3(dot(n, mX), dot(n, mY), dot(n, mP));
    vec2  uv  = moonMapUV(b);
    float mu  = max(dot(n, -moonN), 0.0), H = float(textureSize(moonTex, 0).y);
    float lod = max(log2(pix / R / max(mu, 0.08) * H / PI), 0.0);
    vec3  alb = textureLod(moonTex, uv, lod).rgb, nS = n;
    float relief = cloud.moonPole.w * smoothstep(8.0, 30.0, R / pix);
    if (relief > 0.0) {
        float tl = exp2(lod), cLat = sqrt(max(1.0 - b.z * b.z, 0.0)), lon = atan(b.y, b.x);
        vec2  d  = vec2(0.5, 1.0) * (tl / H);
        float hE = textureLod(moonTex, uv + vec2(d.x, 0.0), lod).a, hW = textureLod(moonTex, uv - vec2(d.x, 0.0), lod).a;
        float hN = textureLod(moonTex, uv - vec2(0.0, d.y), lod).a, hS = textureLod(moonTex, uv + vec2(0.0, d.y), lod).a;
        float k  = relief * H / (2.0 * kMoonRkm * PI * tl);
        vec3  tE = cos(lon) * mY - sin(lon) * mX, tN = cLat * mP - b.z * (cos(lon) * mX + sin(lon) * mY);
        n  = normalize(n - tE * ((hE - hW) * k / max(cLat, 0.05)) - tN * ((hN - hS) * k));
        mu = max(dot(n, -moonN), 0.0);
    }
    float mu0  = max(dot(n, sunN), 0.0), ph = min(acos(clamp(-dot(sunN, moonN), -1.0, 1.0)), 3.0), phD = degrees(ph);
    float phi  = max(1.0 - sin(0.5 * ph) * tan(0.5 * ph) * log(1.0 / tan(max(0.25 * ph, 1e-4))), 0.02);
    float law  = exp2(-1.3288 * (0.026 * phD + 4.0e-9 * phD * phD * phD * phD));
    float lit  = 2.0 * mu0 / max(mu0 + mu, 1e-4) * clamp(law / phi, 0.0, 1.5);
    float full = clamp(law / phi, 0.0, 1.5);                         // (the lit face's level at this phase: what the cap below looks at)
    vec3  L    = vec3(lit);
    if (cloud.moonMisc.z > 0.5) {
        // The Earth in front of the Sun, seen from this place, and the red light its air bends into the umbra.
        vec3  pM = cloud.moonCenter.xyz + nS * kMoonRkm;
        float dE = length(pM), sR = cloud.taaJitter.w, aE = asin(min(6446.0 / dE, 1.0));
        float th = acos(clamp(dot(-pM / dE, normalize(sunN * 1.496e8 - pM)), -1.0, 1.0));
        float see = 1.0 - moonOverlap(sR, aE, th);
        vec3  p0 = cloud.moonCenter.xyz;
        full *= 1.0 - moonOverlap(sR, aE, acos(clamp(dot(-p0 / length(p0), normalize(sunN * 1.496e8 - p0)), -1.0, 1.0)));
        L = vec3(lit * see) + vec3(1.0, 0.33, 0.12) * (0.025 * (1.0 - see) * mix(1.0, 0.45, smoothstep(aE - sR, 0.3 * aE, th)) * max(dot(n, sunN) + 0.3, 0.0));
    }
    L += 0.0004 * mu * (1.0 + dot(sunN, moonN));                     // the Earth's light, most at the new Moon
    light *= 0.605 * 0.54;
#ifndef PHONE_REFL
    // The night's exposure burns a high full Moon to an even white disc. One factor for the whole disc brings its middle grey (0.62 on the
    // map) down to 1.1 before the display's curve: the seas stay readable. No change at the quarter, by day, or in the umbra.
    float lvl = full * 0.62 * dot(light, kLum) / 1.1;
    light *= pow(1.0 + lvl * lvl * lvl * lvl, -0.25);
#endif
    return vec4(alb * L * light, cov);
}

#ifdef PHONE_REFL
// sat_sky.frag's envStars (the catalogue by the cell of its direction), at the screen's own pixel.
vec3 starsAt(vec3 e)
{
    float ct = cos(pc.gmst), st = sin(pc.gmst);
    vec3  d = vec3(ct * e.x - st * e.y, st * e.x + ct * e.y, e.z), a = abs(d), acc = vec3(0.0);
    uint  G = uint(starHdr1.z + 0.5), face;
    vec2  c;
    if (a.x >= a.y && a.x >= a.z) { face = 0u; c = d.yz / a.x; if (d.x <= 0.0) face = 1u; }
    else if (a.y >= a.z)          { face = 2u; c = d.xz / a.y; if (d.y <= 0.0) face = 3u; }
    else                          { face = 4u; c = d.xy / a.z; if (d.z <= 0.0) face = 5u; }
    uvec2 ij = uvec2(clamp(ivec2((c * 0.5 + 0.5) * float(G)), ivec2(0), ivec2(int(G) - 1)));
    uint  cell = (face * G + ij.y) * G + ij.x;
    const float k = 1.3287712;     // 0.4 log2(10)
    float dl = exp2(-k * starHdr0.y * (starHdr0.z - starHdr0.x)), sP = starHdr0.w * starHdr1.x;
    uint  n1 = starCells[cell + 1u];
    for (uint n = starCells[cell]; n < n1; ++n) {
        uint  i  = starCells[n];
        vec4  r0 = starRec[2u * i];
        vec3  x  = d - r0.xyz;
        float D  = max(exp2(-k * starHdr0.y * (r0.w - starHdr0.x)) - dl, 0.0);
        float sg = clamp(starHdr0.w * sqrt(max(D, 1.0)), starHdr0.w, starHdr1.y) * starHdr1.x, q2 = dot(x, x) / (sg * sg);
        if (D > 0.0 && q2 < 9.0) acc += starRec[2u * i + 1u].rgb * (D * sP * sP / (sg * sg) * exp(-0.5 * q2));
    }
    return acc;
}
#endif

#ifndef PHONE_REFL
#include "phone_sea.glsl"
#endif

// The mirrors' light in the water, and their path on it (sat_sky.frag: the lobe of its waves).
vec3 poolOnWater(vec3 pool, vec3 poolE, vec3 n, vec3 dir, vec3 toMirror)
{
    return pool * vec3(0.05, 0.08, 0.13) + poolE * min(solarGlint(n, -dir, toMirror, 0.045), 25.0);
}

void main()
{
#ifdef PHONE_REFL
    vec3 enuX, enuY, enuZ;
    enuBasis(pc.obsECEFDir.xyz, enuX, enuY, enuZ);
    uvec4 rg = imageLoad(reflGbuf, ivec2(gl_FragCoord.xy));
    if (rg.w == 0u || rg.w != uint(pc.aspect + 0.5)) discard;              // (this instance's pixels: its slot + 1)
    vec2  ro = unpackUnorm2x16(rg.x) * 2.0 - 1.0;
    vec3  re = vec3(ro, 1.0 - abs(ro.x) - abs(ro.y));
    if (re.z < 0.0) re.xy = (vec2(1.0) - abs(re.yx)) * (step(vec2(0.0), re.xy) * 2.0 - 1.0);
    re = normalize(re);
    vec3  dir = vec3(dot(re, enuX), dot(re, enuY), dot(re, enuZ));
#else
    vec3 dir = normalize(enuDir + dFdx(enuDir) * cloud.taaJitter.x + dFdy(enuDir) * cloud.taaJitter.y);
    vec3 enuX, enuY, enuZ;
    enuBasis(pc.obsECEFDir.xyz, enuX, enuY, enuZ);
#endif
    vec3  sunN = normalize(sunDirENU.xyz);
    // The pixel (rad): the resolved picture's for what is drawn sharp (the temporal resolve gathers it over the jitter's phases);
    // x upS = the one drawn here, for what must not fall between two of them (lights, waves).
    float pixA = pc.fovYRad / max(cloud.skyLodScreenH, 1.0), upS = max(cloud.skyLodScreenH / max(cloud.skyScreenH, 1.0), 1.0);

#ifdef PHONE_REFL
    float h    = max(pc.obsECEFDir.w, 0.0) + 2.0, obsR = R_EARTH + h;
#else
    float h    = max(terrainFrame.x, max(pc.obsECEFDir.w, 0.0)) + 2.0, obsR = R_EARTH + h;
#endif
    vec3  eye  = vec3(0.0, 0.0, h);                                        // from the sea level under the eye (terrain_geom.glsl's q)

    // The smooth Earth along the ray, without the cancellation of a near root: |obs|^2 - R^2 = h (2 R + h).
    float b    = obsR * dir.z, c2 = h * (2.0 * R_EARTH + h), disc = b * b - c2;
    float tSea = -1.0;
    if (b < 0.0 && disc >= 0.0) tSea = c2 / (-b + sqrt(disc));
    float tHor  = sqrt(c2);
    float limbZ = -tHor / obsR;

    vec2  sH = potatoSunAz(sunN);
    float u  = potatoUOfAz(vec2(dot(dir.xy, sH), sH.x * dir.y - sH.y * dir.x));   // the table's column

    // ── What the ray meets ─────────────────────────────────────────────────
    float t = tSea, hT = 0.0;
    float landK = 0.0;                   // 1 = land (a number, compared where it is used: the S22's compiler loses a flag set far above)
    vec3  nrm = vec3(0.0, 0.0, 1.0);     // the face's normal (ENU)
#ifdef TD_CLIPMAP
    bool relief = (cloud.dbgDisableMask & 1u) == 0u;
    if (relief) {
        if (tcAxE.w > 0.5) {
            float tR = imageLoad(tdRasterT, ivec2(gl_FragCoord.xy)).r;
            if (tR < 0.5 * kNoSurfaceT) t = tR;
        } else if (h < 60000.0) {
            ivec2 ds = textureSize(sceneDepthTex, 0);
            float tR = texelFetch(sceneDepthTex, clamp(ivec2(gl_FragCoord.xy / vec2(cloud.skyScreenW, cloud.skyScreenH) * vec2(ds)), ivec2(0), ds - 1), 0).r;
            if (tR < 0.5 * kNoSurfaceT) t = tR;
        }
    }
#endif
    vec3 q = eye + t * dir;
    vec2 uv = vec2(0.0);
    float spec = 0.0, waterG = 0.0;
    if (t > 0.0) {
        uv = tdUV(q, enuX, enuY, enuZ);
        vec2 wm = textureLod(earthSpecTex, uv, 0.0).rg;
        spec = wm.r;
        waterG = wm.g;
        bool  water = spec > 0.5;
        if (!water) landK = 1.0;
#ifdef TD_CLIPMAP
        if (relief) {
            float lod = max(2.0 * pixA * t, 0.012 * t);                    // tdGeomLodM
            hT = tsGround(earthElevTex, earthSpecTex, q, enuX, enuY, enuZ, lod);
            if (tcAxE.w <= 0.5 && h >= 60000.0 && hT > 0.0) {              // from orbit: the smooth Earth's point, lifted to its height
                t -= hT / max(-dot(dir, normalize(vec3(q.xy, R_EARTH + q.z))), 0.2);
                q  = eye + t * dir;
                uv = tdUV(q, enuX, enuY, enuZ);
            }
            float share;
            vec3  g = tsSlope(q, enuX, enuY, enuZ, max(3.0 * pixA * t, 0.25), share).xyz;
            // The coast is the ground's zero: the sea is BELOW it (the bake: land 0.05 m and more, the sea -0.02 and less; past the
            // last level the sea is -1, and all land the DEM has under its first 35-m step, or under the sea, is 0: the Central
            // Valley, the Netherlands, Death Valley). A lake is the water map's, where the ground is flat.
            landK = 1.0;
            if (hT < 0.0) landK = 0.0;
            if (water && wm.g > 15.5 / 255.0 && dot(g, g) < 0.03 * 0.03) landK = 0.0;   // (level byte 15 = the sea: its map has no small islands)
            if (landK > 0.5) {
                vec3 nE = normalize(tdUpECEF(q, enuX, enuY, enuZ) - g);
                nrm = vec3(dot(nE, enuX), dot(nE, enuY), dot(nE, enuZ));
            } else if (hT < 0.0 && tSea > 0.0) {
                t  = tSea;
                q  = eye + t * dir;
                hT = 0.0;
            }
        }
#endif
    }

    vec3  color;
    float alpha = 1.0;
    outDepthCopy = 1.0;
    if (t > 0.0) {
        // ── Ground ─────────────────────────────────────────────────────────────
        vec3  p  = vec3(q.xy, R_EARTH + q.z), up = normalize(p);
        float mu = dot(up, sunN);                                              // the local Sun: the terminator is where it is
        vec4  sunL = tabRow(1, mu);
        // The air in front, from the smooth Earth's row of this distance; nearer or farther, and to high ground, by the air
        // passed through.
        float tC = clamp(t, h, tHor * 0.9999);
        float v  = potatoVOfAB(tC - h, tHor - tC);
        vec3  shape = tabRow(2, potatoAirMu(dir, h, sunN)).rgb;               // (A and S are stored over it: the terminator stays the pixel's own)
        vec4  A  = tabBlock(kPotatoRowA, kPotatoGndN, u, v);
        vec3  T  = tabBlock(kPotatoRowG, kPotatoGndN, u, v).rgb;
        float k  = t / tC * airShare(h, max(hT, 0.0));
        vec3  T1 = max(T, vec3(1e-6));
        T1 = exp(log(T1) * k);
        vec3  xe = A.rgb * shape * ((vec3(1.0) - T1) / max(vec3(1.0) - T, vec3(1e-5)));
        T = T1;

        vec3 surf;
        // The mirrors' light: a few pools, each one site's beams together (the prototype "Light beams": the nearest site's beams singly).
        vec3  pool = vec3(0.0), poolE = vec3(0.0), poolD = 1e-6 * up, gD = up;   // (poolD: toward the mirrors, by their light)
        float gK = 0.0;
        vec4  L  = tabRow(0, mu);                                              // (w: the night's exposure x 0.12, nothing by day)
        if (landK < 0.5) nrm = up;
        if (L.w > 0.0) {
            for (int i = 0; i < 36; ++i) {
                if (i >= int(poolHead.x)) break;
                vec4 c = pools[i].c;
                vec3 d = q - c.xyz;
                if (dot(d, d) > c.w) continue;
                float u2 = max(dot(pools[i].m0.xyz, d * d) + 2.0 * dot(pools[i].m1.xyz, vec3(d.x * d.y, d.x * d.z, d.y * d.z)), 0.0);
                // one beam: bvDisk; many together have no edge of their own (the same light in both)
                float many = max(1.0 - 0.5 * u2, 0.0);
                float disk = mix((1.0 - 0.30 * min(u2, 1.0)) * (1.0 - smoothstep(0.68, 1.12, sqrt(u2))) * 1.3996, 1.5 * many * many, pools[i].gdir.w);
                if (disk <= 0.0) continue;
                vec4  pd = pools[i].dir, pl = pools[i].light;
                pool  += pl.rgb * (disk * (max(dot(nrm, pd.xyz), 0.0) * pd.w + 0.06 * (1.0 + dot(nrm, up))));
                poolE += pl.rgb * disk;
                poolD += pd.xyz * (pl.g * disk);
                if (pl.w * disk > gK) { gK = pl.w * disk; gD = pools[i].gdir.xyz; }
            }
            if (pool.r > 0.0) {
                float cl = phoneBeamCloud(q, gD) * (L.w / 0.12);
                pool *= cl; poolE *= cl; gK *= cl;
            }
        }
        if (landK < 0.5) {
            // The waves: noise standing on the ground, stretched along the crests, between the drawn pixel's size and the resolved one's
            // (two neighbouring sizes of it crossfaded), drifting downwind; flatter with the pixel, whose own average the glint's
            // spread and the table hold.
            vec3  off  = tdSphereOffset(q);
#ifdef TD_CLIPMAP
            vec2  wP   = tcPlane(off.x * enuX + off.y * enuY + off.z * enuZ) + tcObs.xy;
#else
            vec2  wP   = off.xy;
#endif
            float px = pixA * sqrt(upS) * t / sqrt(max(-dot(dir, up), 0.02));
            float fw = max(log2(px / kWaveCell) + 0.4, 0.0), fm = max(fw - kWaveFull, 0.0);
            float s0 = exp2(-floor(fw)) / (kWaveCell * float(textureSize(noiseTex, 0).x));
            const vec2 wd = vec2(0.8, 0.6), wc = vec2(-0.6, 0.8);       // downwind, along the crests
            wP += wd * (pc.gmst * 13713.0 * 6.0);                        // m/s (an Earth radian is 13713 s)
            wP  = vec2(dot(wP, wd), 0.5 * dot(wP, wc));
            vec2  wN = potatoWave(mix(textureLod(noiseTex, wP * s0, 0.0), textureLod(noiseTex, wP * (0.5 * s0), 0.0), fract(fw)));
            wN = (wd * wN.x + wc * (0.5 * wN.y)) * (kWaveSlope * exp2(-kWaveFade * fm));
#ifdef PHONE_REFL
            const float waveK = 0.0, colK = 0.0, calm = 1.0;
#else
            // Near: the desktop's waves themselves, each where it hides the ones behind it.
            // (their slopes over a pixel as long as between its width and its length on the water: crests alternate along the view)
            float foot = px / sqrt(sqrt(max(-dot(dir, up), 0.02)));
            float waveK = (1.0 - smoothstep(9.0, 26.0, foot)) * (1.0 - smoothstep(3000.0, 7000.0, t)), crest = 0.0, sea = cloud.oceanState.z;
            const bool noSea = (cloud.dbgDisableMask & 268435456u) != 0u;   // phone.sea_waves off (the harness)
            if (noSea) waveK = 0.0;
            float offM = (spec - 0.5) * 2.0 * kShoreSdfMaxM, br = 1.0;
            bool  lake = waterG > 15.5 / 255.0;
            if (!lake && sunDirENU.w < 0.2 && offM < 14000.0) br = shelterBreeze(seaShelter(earthSpecTex, uv, offM), sunDirENU.w, sea);
            float amp = phoneSeaAmp(sea, lake, offM, br, sunDirENU.w), calm = clamp(amp, 0.12, 1.0);   // (calm: a sheltered lake's small slopes, 1 the sea's)
            wN *= sqrt(calm);
            // Beyond the drawn waves, the same water: its faces seen lean to the eye on average and mirror a higher sky than a level sea would.
            // From 3 .. 12 km away and 1 .. 3 km up it is the level sea of the table.
            float colK = max(waveK, (1.0 - smoothstep(3000.0, 12000.0, t)) * (1.0 - smoothstep(1000.0, 3000.0, h)));
            if (noSea) colK = 0.0;
            vec2  lean = normalize(dir.xy + 1e-6) * (-0.13 * colK * (1.0 - waveK) * sqrt(calm));
            if (waveK > 0.0) {
                float chop = phoneSeaChop(sea), down = max(-dir.z, 1e-3), tW = t;
                float rise = amp * (1.0 - smoothstep(300.0, 1000.0, h)) * waveK;
                vec2  sl, wo = cloud.oceanState.xy, edge = vec2(0.0);
                if (rise > 0.02) tW = phoneSeaTrace(dir, down, t * down, wo, pc.pad, rise, px, chop, pixA * sqrt(upS), edge);
                crest = amp * phoneSea(dir.xy * tW + wo, pc.pad, 5, max(foot * tW / t, 0.2), chop, sl);
                float fv = min(tW * pixA * sqrt(upS) / max(dot(normalize(vec3(-sl * amp, 1.0)), -dir), 0.05), 3.0);   // the pixel on the face itself
                if (fv > 1.5 * max(foot * tW / t, 0.2)) phoneSea(dir.xy * tW + wo, pc.pad, 5, fv, chop, sl);
                if (edge.y > 0.0) {                            // a crest the ray just clears has its share of the pixel
                    vec2 sE;
                    crest = mix(crest, amp * phoneSea(dir.xy * edge.x + wo, pc.pad, 5, max(foot * edge.x / t, 0.2), chop, sE), edge.y);
                    sl = mix(sl, sE, edge.y);
                }
                wN = mix(wN, -sl * amp, waveK);
                float nv = dot(vec3(wN, 1.0), -dir);           // (a face turned from the eye is one the trace went past: leaned back)
                if (nv < 0.05) wN -= normalize(dir.xy) * ((0.05 - nv) / max(length(dir.xy), 0.1));
            }
#endif
            vec3  skyL = max(L.rgb - tabRow(4, mu).rgb * faceLit(mu), vec3(0.0));
            // (far, the pixel holds every slope and all the glitter; near, the noise has its share, and sparkles past white, which are not
            // drawn here, would lose theirs: the glint is weaker)
            float farK = smoothstep(0.0, 4.0, fm);
            surf  = potatoSea(up, dir, sunN, sunL.rgb * mix(0.6, cloud.surgeInfo.z, max(farK, colK)), skyL, shape, mu, u, v, wN, mix(0.04, 0.075, farK) * calm);
#ifndef PHONE_REFL
            if (colK > 0.0) {
                // What a wave's face mirrors: the sky where the reflected ray goes, which the table holds as the flat sea's mirror of it, at the
                // distance where a level sea would send the eye there; steeper up, the sky's mean. A face that mirrors the next wave
                // shows that one's water. (sat_sky.frag getSeaColor: its Fresnel, its water, its light in the crests.)
                vec3  N  = normalize(vec3(wN + lean, 1.0)), rd = reflect(dir, N), flat0 = tabBlock(kPotatoRowS, kPotatoGndN, u, v).rgb * shape;
                float c0 = max(-dot(dir, up), 0.0), F = min(pow(clamp(1.0 + dot(dir, N), 0.0, 1.0), 3.0), 0.5), er = max(rd.z, 0.02);
                float tr = clamp(h / er, h, tHor * 0.9999), fr = min(pow(1.0 - er, 3.0), 0.5);
                vec3  water = vec3(0.01, 0.04, 0.08) * L.rgb * (1.0 / 1.1), mir;
                vec3  dr = normalize(vec3(rd.xy + 1e-6, -er));
                mir = tabBlock(kPotatoRowS, kPotatoGndN, potatoUOfAz(vec2(dot(dr.xy, sH), sH.x * dr.y - sH.y * dr.x)), potatoVOfAB(tr - h, tHor - tr)).rgb
                    * tabRow(2, potatoAirMu(dr, h, sunN)).rgb;
                mir = mix(max(mir - water * (1.0 - fr), vec3(0.0)) / max(fr, 0.02), skyL, smoothstep(0.35, 0.7, er));
                mir = mix(mir, water + skyL * 0.15, smoothstep(0.0, 0.12, -rd.z));
                vec3  body = mix(water, mir, F) + vec3(0.02, 0.05, 0.085) * L.rgb * (0.16 * max(crest - 2.0, 0.0) * max(1.0 - t * t * 1e-5, 0.0));
                surf += (body - max(flat0 + skyL * (seaFresnel(dot(normalize(up + vec3(wN, 0.0)), -dir)) - seaFresnel(c0)), flat0 * 0.3)) * colK;
            }
#endif
            // The Moon's path: sat_sky.frag's own lobe (L.w is the night's exposure x 0.12, nothing by day). Its waves keep their slopes
            // three octaves out: flatter ones ended the path half way to the horizon. And they are as steep along the crests as across:
            // the halved slope there turned the path towards the crests (32 px in 100 rows).
            float moonK = L.w * moonDirENU.w * clamp(moonDirENU.z, 0.0, 1.0);
            if (moonK > 0.0) {
                vec3 mN = normalize(up + vec3((wN + wc * dot(wN, wc)) * (kMoonSlope * exp2(kWaveFade * min(fm, 3.0))), 0.0));
                surf += vec3(moonK * (0.006 / 0.12) * 5.093 * pow(max(dot(reflect(dir, mN), normalize(moonDirENU.xyz)), 0.0), 120.0));
            }
            if (pool.r > 0.0) surf += poolOnWater(pool, poolE, normalize(up + vec3(wN * kMoonSlope, 0.0)), dir, normalize(poolD));
            alpha = 0.5;
        } else {
            vec3  upE  = tdUpECEF(q, enuX, enuY, enuZ);
            float foot = pixA * t, grz = max(-dot(dir, up), 0.2);
            float cosL = max(length(upE.xy), 0.05);
            // The maps' level from the footprint (screen derivatives jump at every crest, and at the date line).
            float mapL = log2(max(foot / sqrt(grz) * float(textureSize(earthDayTex, 0).x) / (6.2831853 * R_EARTH * cosL), 1.0));
            vec3  day  = potatoLand(textureLod(earthDayTex, uv, mapL).rgb, spec);
#ifdef TD_CLIPMAP
            GiMap gM = giMapAt(q, dir, t, nrm, pixA, enuX, enuY, enuZ);
            vec4  gi = giGround(gM);
            day = mix(day, gi.rgb, gi.a);
            if (gM.foot < 7.0) {                                               // the streets' asphalt over the pictures' 10 m
                float rW, rE = stRoadEdge(gM, rW), rF = 0.5 * gM.foot + 0.15;
                float road = rW * gi.a * 0.85 * (1.0 - smoothstep(-rF, rF, rE)) * (1.0 - smoothstep(2.5, 7.0, gM.foot));
                day = mix(day, vec3(1.0, 0.99, 0.97) * min(0.11, 0.35 * dot(day, kLum) + 0.03), road);
            }
#endif
            // The nearest solar park's rows of glass (one of the eight is worked out: they do not overlap by more than their edges).
            float pv = 0.0, pvS2 = 1.5e-4;
            vec3  pvN = up;
            {
                int   at = -1;
                float best = 1e9;
                for (int i = 0; i < 8; ++i) {
                    if (i >= int(siteHead.y)) break;
                    vec4  c = solarSites[i].centerQ;
                    float r = length(q - c.xyz) / max(c.w, 1.0);
                    if (r < best) { best = r; at = i; }
                }
                if (at >= 0 && best < 1.6 + 4.0 * foot / (grz * solarSites[at].centerQ.w)) {
                    float blockK, parkK, radK, shade;
                    float urban = smoothstep(0.004, 0.02, max(dot(textureLod(earthNightTex, uv, mapL).rgb, kLum) - 0.0065, 0.0));
                    pv  = solarSiteAt(solarSites[at], q, dir, up, sunN, pixA * sqrt(upS), t, urban, blockK, parkK, radK, shade, pvN, pvS2);
                    day = mix(day, day * vec3(0.88, 0.87, 0.85) * (1.0 - 0.75 * shade), blockK);
                    if (dot(-dir, pvN) > 0.0) day = mix(day, vec3(0.018, 0.022, 0.036), pv);
                    else { day = mix(day, vec3(0.16, 0.16, 0.165), pv); pv = 0.0; }      // from behind
                }
            }
            vec3  l  = L.rgb;
            float sh = 1.0;
#ifdef TD_CLIPMAP
            if (cloud.terrainShadowStrength > 0.0 && mu > -0.05) {
                vec2 sd = texelFetch(sceneDepthTex, ivec2(gl_FragCoord.xy / vec2(cloud.skyScreenW, cloud.skyScreenH) * vec2(textureSize(sceneDepthTex, 0))), 0).rg;
                float s1 = sd.g;
                if (s1 < 0.0) s1 = -s1 - 1.0;
                if (s1 <= 1.5 && abs(sd.r - t) < 0.05 * t + 5.0) sh = mix(1.0, s1, cloud.terrainShadowStrength);
            }
#endif
            l += tabRow(4, mu).rgb * (faceLit(dot(nrm, sunN)) * mix(0.15, 1.0, sh) - faceLit(mu));
            surf = day * max(l, vec3(0.0));
            if (pv > 0.0) {                                                    // the glass: the sky in it, and the Sun
                vec3 skyL = max(L.rgb - tabRow(4, mu).rgb * faceLit(mu), vec3(0.0));
                surf += skyL * (pv * (0.03 + 0.97 * pow(1.0 - clamp(dot(-dir, pvN), 0.0, 1.0), 5.0)))
                      + sunL.rgb * (pv * sh * solarGlint(pvN, -dir, sunN, pvS2));
            }
            if (L.w > 0.0) {
                // (near a coast the streamed heights give the sea 0 and it is drawn from the pictures: its light is the water's all the same)
                if (spec > 0.5 && hT < 0.02) surf += poolOnWater(pool, poolE, up, dir, normalize(poolD));
                else surf += day * pool;
                if (pv * gK > 0.0) surf += vec3(1.0, 0.97, 0.92) * (pv * gK * solarGlint(pvN, -dir, gD, pvS2));
                surf += day * tabRow(3, dot(nrm, normalize(moonDirENU.xyz))).rgb;
                float f1 = foot / grz;
                // (the lamps' mean colour: a fifth sodium, the rest LEDs of 4000 and 5000 K; the map's own colours are its sensor's)
                vec3  lamp = mix(0.5 * (kLampLedW + kLampLedC), kLampAmber, cityOldShare(0.2));
                float map  = max(dot(textureLod(earthNightTex, uv, mapL).rgb, kLum) - 0.0065, 0.0);
                float city = map * mix(mix(0.02, 0.06, smoothstep(0.0, 2.0, f1)), 0.4, smoothstep(0.1 * cloud.cityLod.w, 0.6 * cloud.cityLod.w, f1));
                vec3  cityC = lamp * city;
#ifdef TD_CLIPMAP
                float ptK = 0.75 * smoothstep(100.0, 400.0, f1);             // points from there on, as the streets' light (cityOf)
                if (city * ptK > 0.0) cityC = city * mix(lamp, cityGlint(uv, f1 * upS), ptK);
                if (stPar.x > 0.0) {
                    vec4 st = stLight(gM, 1.0);
                    vec3 off = tdSphereOffset(q);
                    if (st.w > 0.0 && (cloud.dbgDisableMask & 67108864u) == 0u)
                        cityC = mix(cityC, cityOf(gM, st, tcPlane(off.x * enuX + off.y * enuY + off.z * enuZ) + tcObs.xy, f1, upS, lamp), st.w);
                    else                                                       // (knockout phone_city_lamps: the streets' even light)
                        cityC = mix(cityC, lamp * (st.x * mix(0.12, 1.0, smoothstep(0.1 * cloud.cityLod.w, 0.875 * cloud.cityLod.w, f1))), st.w);
                }
#endif
                surf += cityC * (L.w * cloud.cityLightsStrength);
            }
        }
        xe += T * surf;
#ifdef PHONE_REFL
        color = xe;
#else
        color = potatoGrade(skyAgX(xe), cloud.taaJitter.z * sunL.w);
#endif
        vec4 nightH = tabHdr(kPotatoHdrNight);
        color += vec3(0.0008, 0.001, 0.002) * nightH.w + nightH.rgb * (A.w / 16.0);
        outDepthCopy = sceneDepthFromDistance(t);
    } else {
        // ── Sky ────────────────────────────────────────────────────────────────
        float zTop = potatoSkyTop(h, limbZ, R_ATMOS);
        vec4  sky  = tabSky(u, potatoVOfAB(max(dir.z - limbZ, 0.0), zTop - dir.z));
#ifdef PHONE_REFL
        color = unAgX(sky.rgb);       // (the Sun's image is the lighting's own lobe)
#else
        color = sky.rgb + potatoSun(dir, sunN);
#endif
        // The Moon: its glow, and the disc: its light joins the sky's own in front of it before the display's curve (by day it stands
        // out by contrast, a thin crescent washes into the blue).
        vec3  moonN = normalize(moonDirENU.xyz);
        vec4  moonH = tabHdr(kPotatoHdrMoon);
        float moonAng = length(dir - moonN);
        color += vec3(0.92, 0.94, 1.00) * (moonH.w * exp(-moonAng * moonAng / (2.0 * 0.012 * 0.012)));
        vec4  moonL = phoneMoon(dir, moonN, sunN, moonH.rgb * tabHdr(kPotatoHdrExpo).x, h, pixA * upS);
        float moonCov = moonL.a;
        if (moonCov > 0.0) {
#ifdef PHONE_REFL
            color += moonL.rgb * moonCov;
#else
            // (as what it adds: the sky's own colour stays to the bit where the disc is dark. A round trip through unAgX left a black hole.)
            vec3 behind = unAgX(color);
            color += max(skyAgX(behind + moonL.rgb) - skyAgX(behind), vec3(0.0)) * moonCov;
            alpha = 0.975;
#endif
        }
        if (moonCov > 0.5) outDepthCopy = sceneDepthFromDistance(cloud.moonMisc.w * 1000.0);
        // The Milky Way (sat_sky.frag's look; how much of it the sky leaves is the table's).
        if (sky.a > 0.002 && moonCov < 0.5) {
            vec3  g  = vec3(dot(dir, cloud.mwBasisRow0.xyz), dot(dir, cloud.mwBasisRow1.xyz), dot(dir, cloud.mwBasisRow2.xyz));
            vec2  mv = vec2(0.5 + atan(g.y, g.x) / (2.0 * PI), 0.5 + asin(clamp(g.z, -1.0, 1.0)) / PI);
            float ml = log2(max(pixA * float(textureSize(milkyWayTex, 0).x) / 6.2831853, 1.0));
            vec3  mw = textureLod(milkyWayTex, mv, ml).rgb * cloud.mwBasisRow0.w;
            float lm = max(dot(mw, kLum), 1e-8), space = clamp((h - 40000.0) / 60000.0, 0.0, 1.0);
            mw  = mix(mw, vec3(0.90, 1.00, 1.24) * lm, cloud.mwLook2.y * (1.0 - space)) * pow(lm / 0.01, mix(0.0, cloud.mwLook.z - 1.0, space));
            color += mw * (mix(cloud.mwLook.x, cloud.mwLook.y, space) * sky.a * cloud.exposureScale);
#ifdef PHONE_REFL
            color += starsAt(re) * (sky.a * smoothstep(0.015, 0.08, length(dir - sunN)));
#endif
        }
    }

#ifdef PHONE_REFL
    // Back to the light before the exposure and the white balance (skyView[3]: what the lighting puts it through again), x the mirror's weight.
    outColor = vec4(max(color, vec3(0.0)) * pc.skyView[3].xyz / pc.skyView[3].w * vec3(unpackHalf2x16(rg.y), unpackHalf2x16(rg.z).x), 1.0);
#else
    // The aurora, the red airglow and the beams (cloud_march.comp's composite; an image of zeros while none can be seen).
    if (sunDirENU.w < 0.05 || pc.obsECEFDir.w > 1e5) {
        vec3 glow = textureLod(cloudTargetA, gl_FragCoord.xy / vec2(cloud.skyScreenW, cloud.skyScreenH), 0.0).rgb;
        if (max(glow.r, max(glow.g, glow.b)) > 1e-7) {
            // Over a ridge: only the texels that are sky where this pixel is, or ground where it is (dark steps stood in the glow).
            ivec2 gs = textureSize(cloudTargetA, 0);
            vec2  gp = gl_FragCoord.xy / vec2(cloud.skyScreenW, cloud.skyScreenH) * vec2(gs) - 0.5, gf = fract(gp);
            ivec2 g0 = ivec2(floor(gp));
            vec4  gsum = vec4(0.0);
            float same = 0.0, here = step(0.0, t);
            for (int i = 0; i < 4; ++i) {
                ivec2 o = ivec2(i & 1, i >> 1), at = clamp(g0 + o, ivec2(0), gs - 1);
                if (abs(step(texelFetch(sceneDepthTex, at, 0).r, 0.5 * kNoSurfaceT) - here) < 0.5) {
                    vec2 w = mix(vec2(1.0) - gf, gf, vec2(o));
                    gsum += vec4(texelFetch(cloudTargetA, at, 0).rgb, 1.0) * (w.x * w.y + 1e-3);
                    same += 1.0;
                }
            }
            if (same > 0.5 && same < 3.5) glow = gsum.rgb / gsum.w;
            color += max(skyAgX(glow * tabHdr(kPotatoHdrExpo).x) - skyAgX(vec3(0.0)), vec3(0.0));
        }
    }

    if (sunDirENU.w > limbZ - 0.05) color += potatoFlare(limbZ);
    outColor = vec4(color, alpha);
#endif
}
