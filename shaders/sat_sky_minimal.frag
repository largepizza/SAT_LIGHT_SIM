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
// Four fields of the frame's CloudParams UBO (binding 9, sat_sky.frag's cloud_params.glsl; 2026-11-18): the Sun's drawn
// radius ("Sun size (x real)"), the target's height for a pixel's angle, the orbit's colour grade, the city lights'
// close-up footprint. Declared at their offsets, not by including
// the header: its ~400 member names and decorations would cost ~10 KB of this tier's 46-KB SPIR-V budget. The offsets
// are static_assert'ed against GpuCloudParams (SatelliteSim.h): keep the two in step.
layout(set = 0, binding = 9, std140) uniform CloudParamsSun {
    layout(offset = 528)   float skyScreenH;
    layout(offset = 768)   vec4  taaJitter;   // z = the orbit's grade
    layout(offset = 816)   vec4  cityLod;     // w = the ground footprint (m a pixel) the night map's texels need
    layout(offset = 11168) vec4  surgeInfo;   // w = the Sun's drawn angular radius (rad)
} cloud;
layout(set = 0, binding = 31, std140) uniform CloudsV2Tone { layout(offset = 1776) vec4 tone; } cv2;
#include "sky_agx.glsl"

// NOTE: the Milky Way was tried here (Sept 2026) and dropped for good. Textured panorama → 2 FPS
// (atan/asin equirect projection + a texture fetch are the occupancy killers on this GCN1/MoltenVK
// combo). A no-trig procedural galactic band fit performance-wise but looked poor — the discrete
// star catalogue (star_point.*) alone covers the night sky here.

// ── TUNE ─────────────────────────────────────────────────────────────────────────────────────
const float kCloudShellAltM  = 3000.0; // flat cloud deck altitude (single thin shell)
const float kCloudCoverage   = 0.55;   // 0..1 — higher = more sky covered
const float kCloudDensity    = 3.0;    // coverage-threshold hardness (edge sharpness)
const float kCloudAlphaMax   = 0.95;   // deck never fully opaque
const float kCloudDriftRate  = 0.03;   // longitude drift per radian of Earth rotation (0 = locked)

const float kOceanWaveScale  = 0.0016; // wave-noise frequency (1/metres)
const float kOceanWaveStr    = 0.03;   // the waves' slopes in the mirror and the glint
const float kOceanS2         = 0.039;  // the glint's slope variance (sat_sky.frag: 0.003 + 0.00512 x 7 m/s)

const float kMoonAngR        = 0.004578 * 3.0; // lunar disc angular radius, drawn 3x for visibility
const float kMoonRadiance    = 1.0;    // lunar surface brightness (vs the sky it competes with)
// ─────────────────────────────────────────────────────────────────────────────────────────────

layout(set = 0, binding = 3)  uniform sampler2D earthDayTex;
layout(set = 0, binding = 4)  uniform sampler2D earthNightTex;
layout(set = 0, binding = 5)  uniform sampler2D earthElevTex;
layout(set = 0, binding = 6)  uniform sampler2D earthSpecTex;
layout(set = 0, binding = 7)  uniform samplerCube earthCloudsCube;   // the v2 weather cube (sat_sky.frag)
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

// The table: a block's rows by v (0 .. 1 from its first row's centre to its last's), a single row, a header texel.
vec4 tabBlock(int row0, int n, float u, float v) { return textureLod(potatoTex, vec2(u, (float(row0) + 0.5 + v * float(n - 1)) / float(kPotatoH)), 0.0); }
vec4 tabRow(int row, float mu) { return textureLod(potatoTex, vec2(potatoUOfMu(mu), (float(kPotatoRowL + row) + 0.5) / float(kPotatoH)), 0.0); }
vec4 tabHdr(int i) { return texelFetch(potatoTex, ivec2(i, kPotatoRowH), 0); }

// ── Flat cloud deck ──────────────────────────────────────────────────────────
// One thin shell at R_EARTH + kCloudShellAltM: the weather cube at the hit point's geographic lat/lon, thresholded to an
// alpha. xyz the deck's light there (the table's, by the Sun's height at the CLOUD's own place), w the alpha; t = where.
vec4 flatDeck(vec3 obsPos, vec3 dir, float tGround, vec3 enuX, vec3 enuY, vec3 enuZ, vec3 sunN, out float t) {
#ifdef POTATO_NO_DECK
    t = 0.0; return vec4(0.0);
#else
    vec2  tc = raySphere(obsPos, dir, R_EARTH + kCloudShellAltM);
    t = (tc.x > 1.0) ? tc.x : tc.y;
    if (t <= 1.0 || (tGround > 0.0 && t >= tGround)) return vec4(0.0);

    vec3  hit = normalize(obsPos + dir * t);
    vec3  dE  = hit.x * enuX + hit.y * enuY + hit.z * enuZ;
    // Slow longitude drift so the deck isn't frozen to the ground. pc.gmst is Earth's rotation
    // angle (advances with sim time), so this is a genuine cloud-vs-terrain relative motion.
    float dph = 6.2831853 * pc.gmst * kCloudDriftRate;
    float raw = texture(earthCloudsCube, vec3(dE.x * cos(dph) - dE.y * sin(dph), dE.x * sin(dph) + dE.y * cos(dph), dE.z)).r;
    float alpha = clamp((raw - (1.0 - kCloudCoverage)) * kCloudDensity, 0.0, kCloudAlphaMax);
    return alpha > 0.0 ? vec4(tabRow(2, dot(hit, sunN)).rgb, alpha) : vec4(0.0);
#endif
}

#include "lens_flare.glsl"   // lensFlare: the full sky's (noiseTex)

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

    vec4  moonH = tabHdr(kPotatoHdrMoon), nightH = tabHdr(kPotatoHdrNight);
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
        vec3  surf;
        if (texture(earthSpecTex, uv).r > 0.5) {
            // The sea: the mirrored sky and the water's colour, the lookup moved by the waves' slopes; the Sun's glint
            // (Beckmann, sat_sky.frag's). One noise read is the waves.
            vec2  slope = (texture(noiseTex, p.xy * kOceanWaveScale + pc.gmst * 0.15).xy - 0.5) * kOceanWaveStr * exp(-tGround / 40000.0);
            surf = tabBlock(kPotatoRowS, kPotatoGndN, u, clamp(v + slope.x, 0.0, 1.0)).rgb;
            if (mu > -0.02) {
                vec3  N   = normalize(up + vec3(slope, 0.0));
                vec3  H   = normalize(sunN - dir);
                float nh  = max(dot(N, H), 1e-3), cc = nh * nh;
                float D   = exp(-(1.0 - cc) / (cc * kOceanS2)) / (PI * kOceanS2 * cc * cc);
                float F   = 0.02 + 0.98 * pow(1.0 - max(dot(H, -dir), 0.0), 5.0);
                // (the waves' own shadowing at a grazing Sun and eye, Beckmann's)
                vec2  cg  = max(vec2(dot(N, -dir), mu), 1e-3), a = cg / sqrt(kOceanS2 * max(1.0 - cg * cg, 1e-6));
                vec2  G   = min((3.535 * a + 2.181 * a * a) / (1.0 + 2.276 * a + 2.577 * a * a), 1.0);
                surf += sunL.rgb * min(PI * F * D * G.x * G.y / (4.0 * max(cg.x, 0.05)), 25.0);
            }
        } else {
            // The cities are the night map alone, at every height (2026-11-21, issue_20261121_160405 shot 10: the tiled
            // city detail textures that were blended in within 300 km drew each lit texel of the map as a 20-km square
            // of street pattern with a soft halo). The factors on it are the light the full sky's street
            // lamps leave on average over the same ground (measured at New York and San Francisco, 2 m .. 500 km up).
            vec3  day = texture(earthDayTex, uv).rgb;
            vec4  L   = tabRow(0, mu);
            surf = day * L.rgb;
            if (L.w > 0.0) {
                float foot = tGround * pc.fovYRad / cloud.skyScreenH / max(-dot(dir, up), 0.2);
                surf += day * tabRow(3, dot(up, normalize(moonDirENU.xyz))).rgb
                      + max(texture(earthNightTex, uv).rgb - vec3(0.006, 0.006, 0.0132), 0.0)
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
        vec3  sky  = tabBlock(0, kPotatoSkyN, u, potatoVOfAB(dir.z - limbZ, zTop - dir.z)).rgb;
        color = sky;

        // The Sun: its disc at the main tier's drawn radius (cloud.surgeInfo.w, the true radius x "Sun size"; 2026-11-18),
        // where the air lifts it to, its edge +-3% of it or a pixel, and the glow round it (sat_sky.frag's). The chord,
        // not acos: a float's cos near 1 resolves only ~0.0003 rad.
        vec4  glareH = tabHdr(kPotatoHdrGlare), discH = tabHdr(kPotatoHdrDisc);
        vec3  sunA   = normalize(sunN + vec3(0.0, 0.0, discH.w));
        float sunR   = cloud.surgeInfo.w;
        float sunE   = max(0.03 * sunR, pc.fovYRad / cloud.skyScreenH);
        float sunAng = length(dir - sunA);
        float g      = max(dot(dir, sunA), 0.0);
        color += discH.rgb * (1.0 - smoothstep(sunR - sunE, sunR + sunE, sunAng));
        color += glareH.rgb * (pow(g, 1800.0) * 0.85 + pow(g, 320.0) * 0.13 + pow(g, 55.0) * 0.03
                               + 0.12 * exp(-sunAng * sunAng / (2.0 * glareH.w * glareH.w)));
        // The Moon's glow (its wide halo is in the table).
        float moonAng = length(dir - normalize(moonDirENU.xyz));
        color += vec3(0.92, 0.94, 1.00) * (moonH.w * exp(-moonAng * moonAng / (2.0 * 0.012 * 0.012)));

        // ── Textured moon disc ───────────────────────────────────────────────
        // Ray/sphere against the enlarged lunar disc; orthographic UV on the near face; sun-angle
        // phase terminator + sqrt limb darkening + a faint earthshine floor. Stripped from
        // sat_sky.frag: no refraction squish, no parallactic rotation beyond the fixed 180° flip
        // (kMoonTexRotDeg was 180 → a UV negate, no trig). Face-frame "up" = ECEF north in ENU.
        //
        // Daytime disappearance is CONTRAST, not opacity: the disc's own radiance is dimmed by the
        // atmospheric column (viewTrans) and ADDED on top of the sky's in-scattered airlight
        // (already in `color`). A bright gibbous/full moon still stands out against a blue sky; a
        // thin crescent or new moon washes into it. No day/night hack.
        {
            vec3  m3   = normalize(moonDirENU.xyz);
            float cosM = dot(dir, m3);
            float cov  = smoothstep(cos(kMoonAngR * 1.15), cos(kMoonAngR * 0.98), cosM);
            if (cov > 0.0) {
                float dm = max(0.0, cosM * cosM - (1.0 - kMoonAngR * kMoonAngR));
                vec3  n  = normalize((cosM - sqrt(dm)) * dir - m3);   // normal on near hemisphere
                vec3  mz = -m3;
                vec3  mx = normalize(cross(vec3(enuX.z, enuY.z, enuZ.z), mz));
                vec3  my = cross(mz, mx);
                vec2  mUV = 0.5 - vec2(dot(n, mx), dot(n, my)) * 0.5;  // *0.5+0.5 then 180° flip
                float lit  = max(0.0, dot(n, normalize(sunDirENU.xyz)));
                float limb = 0.35 + 0.65 * sqrt(max(0.0, dot(n, mz)));
                vec3  moonSurf = texture(moonTex, mUV).rgb * (lit * limb + 0.0015) * kMoonRadiance;
                color += moonSurf * moonH.rgb * cov;
            }
        }

        // The flat deck over it, fading into the sky's own colour with the air in front.
        float haze = 1.0 - exp(-tDeck * exp(-h / 8000.0) / 70000.0);
        if (deck.a > 0.0) color = mix(color, mix(skyAgX(deck.rgb), sky, haze), deck.a);
    }

    // ── Sun lens flare — sat_sky.frag's, the same function ────────────
    // Applied post-merge so it overlays the Earth + clouds as a pure camera-optics artifact,
    // exactly as sat_sky.frag's "Camera lens flares (post-tonemap)" block does. Projection math
    // copied from that block; cloud/terrain occlusion of the source omitted (no screen-space
    // depth/cloud textures in this shader).
    if (sunDirENU.w > limbZ - 0.05) {
        float tanHF     = tan(pc.fovYRad * 0.5);
        float invTanHF2 = 1.0 / (tanHF * 2.0);
        vec3  fragCamDir = mat3(pc.skyView) * enuDir;
        vec2  fragUV     = vec2(fragCamDir.x, -fragCamDir.y) * invTanHF2;
        vec3  sunCam     = mat3(pc.skyView) * normalize(sunDirENU.xyz);
        if (sunCam.z < -0.01) {
            float above   = sunDirENU.w - limbZ;
            vec2  sunUV    = vec2(sunCam.x, -sunCam.y) / (-sunCam.z * tanHF * 2.0);
            float sunFade  = clamp(above * 8.0, 0.0, 1.0);
            color += lensFlare(fragUV, sunUV, 10.0 * clamp(above / 0.5, 0.0, 1.0), 2.0)
                     * vec3(1.4, 1.2, 0.9) * sunFade * 0.45;
        }
    }

    outColor = vec4(color, 1.0);

    // Match sat_sky.frag: the unified depth of the first surface hit (include/depth.glsl), 1.0 for sky.
    gl_FragDepth = (tGround > 0.0) ? sceneDepthFromDistance(tGround) : 1.0;
}
