#version 450

// ── Minimal sky/ground shader — Potato preset (knockout bit 262144) ───────────────────────────
// Cheap stand-in for sat_sky.frag on GPUs where that shader is unusably slow (measured ~490 ms/frame — the ENTIRE
// frame — on an AMD Radeon R9 M370X via MoltenVK on macOS 12; the cost is the shader's sheer size, not any single
// feature).
//
// THE COLOURS ARE THE FULL SKY'S (2026-12-24): potato_sky.comp runs the full sky's own air, exposure, white balance and
// tonemap into one small picture whenever the Sun, the eye's height or a gain changed (include/potato_sky.glsl has its
// rows), and this shader reads it:
//   * the sky is one read, already the colour on the screen; the Sun's disc and glow, the Moon and the lens flare are added
//     with the colours the table's header gives
//   * the ground is the flat Earth's day / night maps lit by the table's light at that point, behind the table's air (its
//     light and what it lets through, by azimuth and distance), then the full sky's tonemap (sky_agx.glsl)
//   * the sea is a third read by azimuth and distance (the mirrored sky and the water's own colour) plus the Sun's glint
// (Until 2026-12-24 a closed-form sky with a 32-tap loop of its own per pixel, no exposure and no tonemap: up to 90 levels
// of 255 off the full sky's by day, too bright and cyan at the horizon.)
// No volumetric clouds / ocean waves / Milky Way / aurora.
//
// Reuses skyBgPipeLayout / skyDescSet (declares only the bindings it reads; binding 15 is the table while this sky is
// drawn, SatelliteSim::updatePotatoDescriptors) and the same gl_FragDepth convention as sat_sky.frag.

#include "common.glsl"   // R_EARTH, PI, raySphere
#include "terrain.glsl"  // observerPos, enuBasis, posToUV
#include "depth.glsl"    // unified scene depth (gl_FragDepth)
#include "potato_sky.glsl"
#define CITY_LAMP_DIAL 0.0   // (Potato keeps the amber look: its SPIR-V budget is full)
#include "city_lamps.glsl"
// Four fields of the frame's CloudParams UBO (binding 9, sat_sky.frag's cloud_params.glsl; 2026-11-18): the Sun's drawn
// radius ("Sun size (x real)"), the target's height for a pixel's angle, the orbit's colour grade, the city lights'
// close-up footprint. Declared at their offsets, not by including
// the header: its ~400 member names and decorations would cost ~10 KB of this tier's 46-KB SPIR-V budget. The offsets
// are static_assert'ed against GpuCloudParams (SatelliteSim.h): keep the two in step.
layout(set = 0, binding = 9, std140) uniform CloudParamsSun {
    layout(offset = 488)   uint  dbgDisableMask;
    layout(offset = 528)   float skyScreenH;
    layout(offset = 768)   vec4  taaJitter;   // z = the orbit's grade
    layout(offset = 816)   vec4  cityLod;     // w = the ground footprint (m a pixel) the night map's texels need
    layout(offset = 11168) vec4  surgeInfo;   // w = the Sun's drawn angular radius (rad)
} cloud;
// (... and of the clouds' own (clouds_v2_params.glsl, GpuCloudV2Params): what places them, and the tonemap.)
layout(set = 0, binding = 31, std140) uniform CloudsV2Tone {
    layout(offset = 128) vec4 anchorCluster;
    layout(offset = 144) vec4 anchorCell;
    layout(offset = 208) vec4 look;
    layout(offset = 272) vec4 extra;
    layout(offset = 528) vec4 cover;
    layout(offset = 736) vec4 anchorFlow;
    layout(offset = 752) vec4 flow;
    layout(offset = 1024) vec4 morph;
    layout(offset = 1056) vec4 farTune;
    layout(offset = 1776) vec4 tone;
    layout(offset = 2384) vec4 cloudflip;
} cv2;
#include "sky_agx.glsl"
#include "dither.glsl"

// NOTE: the Milky Way was tried here (Sept 2026) and dropped for good. Textured panorama → 2 FPS
// (atan/asin equirect projection + a texture fetch are the occupancy killers on this GCN1/MoltenVK
// combo). A no-trig procedural galactic band fit performance-wise but looked poor — the discrete
// star catalogue (star_point.*) alone covers the night sky here.

// ── TUNE ─────────────────────────────────────────────────────────────────────────────────────
const float kCloudShellAltM  = 3000.0; // flat cloud deck altitude (single thin shell)
const float kCloudAlphaMax   = 0.95;   // deck never fully opaque


const float kMoonAngR        = 0.004578 * 3.0; // lunar disc angular radius, drawn 3x for visibility
// ─────────────────────────────────────────────────────────────────────────────────────────────

layout(set = 0, binding = 3)  uniform sampler2D earthDayTex;
layout(set = 0, binding = 4)  uniform sampler2D earthNightTex;
layout(set = 0, binding = 5)  uniform sampler2D earthElevTex;
layout(set = 0, binding = 6)  uniform sampler2D earthSpecTex;
layout(set = 0, binding = 7)  uniform samplerCube earthCloudsCube;   // the v2 weather cube (sat_sky.frag)
layout(set = 0, binding = 8)  uniform sampler3D mesoTex;             // the clouds' cells (cv2MesoTex; SatelliteSim::updatePotatoDescriptor)
layout(set = 0, binding = 1)  uniform sampler2D noiseTex;            // RGBA white noise, REPEAT
layout(set = 0, binding = 2)  uniform sampler2D moonTex;            // lunar albedo, equirect-ish
layout(set = 0, binding = 15) uniform sampler2D potatoTex;          // potato_sky.comp's picture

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

#include "potato_draw.glsl"  // the table's reads, the sea, the Sun, the Moon, the flare

// ── Flat cloud deck ──────────────────────────────────────────────────────────
// One thin shell at R_EARTH + kCloudShellAltM, its cover where the other modes have their low cloud. xyz the deck's light there
// (the table's, by the Sun's height at the CLOUD's own place and the angle to it, and the Moon's by night), w how much it
// hides; t = where.
vec4 meso(vec4 anchor, vec3 p, float fp) { return textureLod(mesoTex, anchor.xyz + p * anchor.w, log2(fp * anchor.w * 128.0)); }
// The low cloud's cover at the direction dE (ECEF), up the eye's: clouds_v2_low.glsl cv2FarColumn in short, kept in step BY
// HAND. The weather map in its drifted frame, moved by the flow, its brightness as the cover; the cells and the cluster field
// against it, so a broken sky is cells with clear sky between them and not one grey sheet. fp the pixel's footprint (m), mu the Sun's
// zenith cosine there.
float deckCover(vec3 dE, vec3 up, float fp, float mu)
{
    mat3  dr = mat3(cv2.cover.z, cv2.cover.w, 0.0, -cv2.cover.w, cv2.cover.z, 0.0, 0.0, 0.0, 1.0);   // cv2Drift
    vec3  wd = dr * dE, sP = (wd - dr * up) * R_EARTH, D = vec3(0.0);
    // The flow (cv2FlowDisp's eight waves: xyz the direction x the wave number, w the phase).
    const vec4 kd[8] = vec4[8](vec4(0.6202, 0.4802, 0.6202, 0.3), vec4(-0.8008, 0.3384, 0.7219, 2.1),
                               vec4(0.1566, -0.8092, 0.2784, 4.4), vec4(1.1152, 0.2755, -0.6297, 1.7),
                               vec4(-0.2521, -0.4079, -0.5636, 5.6), vec4(0.0758, 1.1675, -0.9704, 3.2),
                               vec4(-0.8375, -0.3722, 0.1582, 0.9), vec4(0.5323, -0.3509, 1.0284, 2.7));
    for (int i = 0; i < 8; ++i)
        D += normalize(kd[i].xyz) * cos(dot(kd[i].xyz, wd) * (6.2831853 * R_EARTH * cv2.anchorFlow.w) + kd[i].w + cv2.anchorFlow.x * 6.2831853);
    D = cross(wd, D) * (0.5 * cv2.flow.x);
    vec3  wf = wd + D / R_EARTH;
    float lW = log2(fp / 5000.0);
    vec4  cl = meso(cv2.anchorCluster, sP + D, fp), ce = meso(cv2.anchorCell, sP, fp);
    vec2  w  = textureLod(earthCloudsCube, wf + (vec3(ce.a, cl.a, 0.5 * (ce.a + cl.a)) - 0.5) * cv2.extra.y, lW).rg;
    vec2  cv = clamp((vec2(w.x, textureLod(earthCloudsCube, wf, max(lW, 3.0)).r) * cv2.look.x - cv2.cover.x) / (cv2.cover.y - cv2.cover.x), 0.0, 1.0);
    float cov = max(cv.x, 0.5 * cv.y), conv = min(w.y * 2.0, 1.0);   // (conv: the types' look.z, stratus 0 .. cumulus 1)
    float x   = mix(0.475 + 0.3 * ce.a + 0.2 * ce.g, 0.15 + 0.85 * sqrt(ce.g) * mix(0.6, 1.0, cl.r), conv)
              + 0.3 * cv2.morph.y * clamp((cl.a - 0.5) / 0.057, -2.5, 2.5) + cv2.farTune.y - 1.0 + cov
              - cv2.cloudflip.y * (1.0 - smoothstep(0.0, cv2.cloudflip.x + 1e-4, cov));
    // The share of the pixel under cloud, and the cloud's depth: thin at its edges (farTau's thickness; ~8 for a sheet), and
    // thinner under a low Sun and by night, as the far layer has it (cfDensityScale).
    float sig = 0.03 + 0.2 * conv * smoothstep(0.0, 3.0, log2(fp * cv2.anchorCell.w * 128.0)), e = clamp(x / 0.55, 0.0, 1.0);
    return clamp((x + 0.05) / (1.25 * sig * cv2.farTune.w + 0.1), 0.0, 1.0) * (1.0 - exp(-pow(cv2.farTune.z, 1.0 - exp(-sqrt(1.0 - mu * mu) / max(mu, 1e-3))) * (0.5 + 0.5 * e) * mix(8.0, 33.0 * max(e, 0.1), conv)));
}
vec4 flatDeck(vec3 obsPos, vec3 dir, float tGround, vec3 enuX, vec3 enuY, vec3 enuZ, vec3 sunN, out float t) {
#ifdef POTATO_NO_DECK
    t = 0.0; return vec4(0.0);
#else
    vec2  tc = raySphere(obsPos, dir, R_EARTH + kCloudShellAltM);
    t = (tc.x > 1.0) ? tc.x : tc.y;
    if (t <= 1.0 || (tGround > 0.0 && t >= tGround)) return vec4(0.0);

    vec3  hit = normalize(obsPos + dir * t);
    vec3  dE  = hit.x * enuX + hit.y * enuY + hit.z * enuZ;
    float mu = dot(hit, sunN), alpha = kCloudAlphaMax * deckCover(dE, enuZ, t * pc.fovYRad / cloud.skyScreenH / max(abs(dot(dir, hit)), 0.04), mu);
    if (alpha <= 0.0) return vec4(0.0);
    float nightK = 1.0 - min(clamp((mu + 0.2) * 2.0, 0.0, 1.0) * 3.0, 1.0);
    vec3  L  = tabBlock(kPotatoRowD, kPotatoDeckN, potatoUOfMu(mu), potatoVOfCos(dot(dir, sunN))).rgb;
    if (nightK > 0.0) {
        vec3 moonN = normalize(moonDirENU.xyz);
        L += tabBlock(kPotatoRowD + kPotatoDeckN, kPotatoDeckN, potatoUOfMu(dot(hit, moonN)), potatoVOfCos(dot(dir, moonN))).rgb * nightK;
    }
    return vec4(L, alpha);
#endif
}


// The eye's ground as v1.1's Potato shader had it: the DEM at the observer, sea level on water (the water map's
// R > 0.5). terrain.glsl's observerEffHeight now also places lakes at their level and banks shores — code this
// tier does not need (the flat Earth here draws water at sea level anyway).
float minimalEyeHeight(vec4 obsECEFDir) {
    vec2  uv = dirToUV(normalize(obsECEFDir.xyz));
    float g  = (textureLod(earthSpecTex, uv, 0.0).r > 0.5)
             ? 0.0 : max(0.0, textureLod(earthElevTex, uv, 0.0).r * kElevRange - kElevOffset);
    return max(g, max(0.0, obsECEFDir.w));
}

void main() {
    vec3 dir = normalize(enuDir);

    vec3 enuX, enuY, enuZ;
    enuBasis(pc.obsECEFDir.xyz, enuX, enuY, enuZ);
    vec3 sunN = normalize(sunDirENU.xyz);

    float obsEffH = minimalEyeHeight(pc.obsECEFDir);
    vec3  obsPos  = observerPos(obsEffH);                                  // ENU
    float h       = obsEffH + 2.0, obsR = R_EARTH + h;                     // (observerPos)

    // The flat Earth along the ray, without the cancellation of a near root: |obs|^2 - R^2 = h (2 R + h).
    float b  = obsR * dir.z, c2 = h * (2.0 * R_EARTH + h), disc = b * b - c2;
    float tGround = (b < 0.0 && disc >= 0.0) ? c2 / (-b + sqrt(disc)) : -1.0;

    // sin() of the geometric horizon depression — 0 at sea level, negative in space (you can see
    // the sun below the local horizontal because the limb has dropped away).
    float tHor  = sqrt(c2);
    float limbZ = -tHor / obsR;

    vec2  sH = potatoSunAz(sunN);
    float u  = potatoUOfAz(vec2(dot(dir.xy, sH), sH.x * dir.y - sH.y * dir.x));   // the table's column

    vec4  nightH = tabHdr(kPotatoHdrNight);
    vec3  color;
    float tDeck;
    vec4  deck = flatDeck(obsPos, dir, tGround, enuX, enuY, enuZ, sunN, tDeck);

    if (tGround > 0.0) {
        // ── Ground ─────────────────────────────────────────────────────────────
        float v  = potatoVOfAB(tGround - h, tHor - tGround);
        vec4  A  = tabBlock(kPotatoRowA, kPotatoGndN, u, v);        // the air in front: its light, and what it lets through
        vec3  T  = tabBlock(kPotatoRowG, kPotatoGndN, u, v).rgb;
        vec3  p  = obsPos + dir * tGround, up = normalize(p);
        vec2  uv = posToUV(p.x * enuX + p.y * enuY + p.z * enuZ);
        float mu = dot(up, sunN);                                   // the local Sun: the terminator is where it is
        vec4  sunL = tabRow(1, mu);
        // What A and S are stored over (potatoAirMu, in this shader's own numbers: its size has a limit).
        float hA    = min(18000.0, 0.5 * h), cA = c2 - hA * (2.0 * R_EARTH + hA);
        vec3  shape = tabRow(2, dot(normalize(obsPos + dir * (cA / (sqrt(max(b * b - cA, 0.0)) - b))), sunN)).rgb;
        A.rgb *= shape;
        vec3  surf;
        float water = texture(earthSpecTex, uv).r;
        // Close by, a shore blended here: the sampler's blend has 256 steps between two texels, teeth of 19 m along the coast.
        if (abs(water - 0.5) < 0.02 && tGround * pc.fovYRad < -1500.0 * cloud.skyScreenH * dot(dir, up)) {
            vec2 sz = vec2(textureSize(earthSpecTex, 0)), i = floor(uv * sz - 0.5), f = uv * sz - 0.5 - i;
            vec4 g  = textureGather(earthSpecTex, (i + 1.0) / sz);
            water = mix(mix(g.w, g.z, f.x), mix(g.x, g.y, f.x), f.y);
        }
        if (water > 0.5) {
            // (one noise read is the waves)
            vec2 slope = potatoWave(texture(noiseTex, p.xy * kOceanWaveScale + pc.gmst * 0.15)) * (kOceanWaveSlope * exp(-tGround / 40000.0));
            vec3 sky   = max(tabRow(0, mu).rgb - tabRow(4, mu).rgb * clamp(mu * 1.5, 0.0, 1.0), vec3(0.0));
            surf = potatoSea(up, dir, sunN, sunL.rgb, sky, shape, mu, u, v, slope, kOceanS2);
        } else {
            // The cities are the night map alone, at every height (2026-11-21, issue_20261121_160405 shot 10: the tiled
            // city detail textures that were blended in within 300 km drew each lit texel of the map as a 20-km square
            // of street pattern with a soft halo). The factors on it are the light the full sky's street
            // lamps leave on average over the same ground (measured at New York and San Francisco, 2 m .. 500 km up); their
            // colour is the lamps' mean (a third sodium), not the map's, which is its sensor's.
            vec3  day = potatoLand(texture(earthDayTex, uv).rgb, water);
            vec4  L   = tabRow(0, mu);
            surf = day * L.rgb;
            if (L.w > 0.0) {
                float foot = tGround * pc.fovYRad / cloud.skyScreenH / max(-dot(dir, up), 0.2);
                surf += day * tabRow(3, dot(up, normalize(moonDirENU.xyz))).rgb
                      + mix(0.5 * (kLampLedW + kLampLedC), kLampSodium, 0.35) * max(dot(texture(earthNightTex, uv).rgb, vec3(0.2126, 0.7152, 0.0722)) - 0.0065, 0.0)
                        * (L.w * mix(mix(0.02, 0.06, smoothstep(0.0, 2.0, foot)), 0.4, smoothstep(0.1 * cloud.cityLod.w, 0.6 * cloud.cityLod.w, foot)));
            }
        }
        vec3 xe = A.rgb + T * surf;
        // The deck between the eye and the ground: about 7 / 10 of the air of a view from space lies above 3 km.
        xe = mix(xe, A.rgb * 0.6 + mix(vec3(1.0), T, 0.6) * deck.rgb, deck.a);
        color = potatoGrade(skyAgX(xe), cloud.taaJitter.z * sunL.w);
        color += vec3(0.0008, 0.001, 0.002) * nightH.w + nightH.rgb * (A.w / 16.0);
    } else {
        // ── Sky ────────────────────────────────────────────────────────────────
        float zTop = potatoSkyTop(h, limbZ, R_ATMOS);
        vec3  sky  = tabSky(u, potatoVOfAB(dir.z - limbZ, zTop - dir.z)).rgb;
        color = sky;

        color += potatoSun(dir, sunN);
        float moonCov;
        color += potatoMoon(dir, normalize(moonDirENU.xyz), sunN, kMoonAngR, vec3(enuX.z, enuY.z, enuZ.z), moonCov);

        // The flat deck over it, fading into the sky's own colour with the air in front.
        float haze = 1.0 - exp(-tDeck * exp(-h / 8000.0) / 70000.0);
        if (deck.a > 0.0) color = mix(color, mix(skyAgX(deck.rgb), sky, haze), deck.a);
    }

    if (sunDirENU.w > limbZ - 0.05) color += potatoFlare(limbZ);

    // Straight into 8 bits: a phone (C++ sets the bit) gets the grain over the steps; a desktop's pictures and videos stay clean.
    outColor = vec4((cloud.dbgDisableMask & 134217728u) != 0u ? ditherSrgb8(color, gl_FragCoord.xy) : color, 1.0);

    // Match sat_sky.frag: the unified depth of the first surface hit (include/depth.glsl), 1.0 for sky.
    gl_FragDepth = (tGround > 0.0) ? sceneDepthFromDistance(tGround) : 1.0;
}
