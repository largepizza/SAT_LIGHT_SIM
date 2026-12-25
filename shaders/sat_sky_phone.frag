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
// -DTD_CLIPMAP -DTD_STREAM: with the terrain's textures (CMakeLists.txt); without them a smooth Earth in the maps' colours.

#include "common.glsl"
#include "terrain.glsl"
#include "terrain_geom.glsl"
#include "depth.glsl"
#include "potato_sky.glsl"
#include "city_lamps.glsl"

// The fields of the frame's CloudParams this shader reads, at their offsets (static_assert'ed in SatelliteSim.h), as in
// sat_sky_minimal.frag: the whole header would be a tenth of this shader.
layout(set = 0, binding = 9, std140) uniform CloudParamsPhone {
    layout(offset = 112)   vec4  mwBasisRow0;   // ENU to galactic; w = the panorama's gain
    layout(offset = 128)   vec4  mwBasisRow1;
    layout(offset = 144)   vec4  mwBasisRow2;
    layout(offset = 488)   uint  dbgDisableMask;
    layout(offset = 524)   float skyScreenW;
    layout(offset = 528)   float skyScreenH;
    layout(offset = 640)   float terrainShadowStrength;
    layout(offset = 696)   float cityLightsStrength;
    layout(offset = 708)   float exposureScale;
    layout(offset = 768)   vec4  taaJitter;     // xy = the jitter (pixels), z = the orbit's grade
    layout(offset = 784)   vec4  moonCenter;    // w = the Moon's drawn angular radius
    layout(offset = 800)   vec4  moonMisc;      // w = its distance (km)
    layout(offset = 816)   vec4  cityLod;       // w = the ground footprint (m a pixel) the night map's texels need
    layout(offset = 832)   vec4  cityLod2;      // x = the streets' share of the light close up
    layout(offset = 11168) vec4  surgeInfo;     // w = the Sun's drawn angular radius (rad)
    layout(offset = 12256) vec4  mwLook;        // the band's gain on the ground / above the air, its contrast there
    layout(offset = 12272) vec4  mwLook2;       // y = night vision's share
} cloud;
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
layout(set = 0, binding = 15) uniform sampler2D potatoTex;      // potato_sky.comp's table
layout(set = 0, binding = 19) uniform sampler2D sceneDepthTex;  // half size: x = the distance, y = the Sun's shadow
layout(set = 0, binding = 26, std430) readonly buffer TerrainFrame { vec4 terrainFrame; };   // x = the ground under the eye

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
layout(location = 1) out float outDepthCopy;

#define POTATO_LOD
#include "potato_draw.glsl"

const vec3  kLum   = vec3(0.2126, 0.7152, 0.0722);
const float kHazeH = 5000.0;   // the air's scale height for the haze in front of high ground (between the molecules' and the dust's)

// sat_sky.frag's sunlight on a face (sunLit).
float faceLit(float c) { return clamp(c * 1.5, 0.0, 1.0) + 0.05 * (1.0 - smoothstep(0.0, 0.2, c * 1.5)); }

// The air's mean density between the eye's height and hT, over that down to the sea.
float airShare(float h, float hT)
{
    float a = max(abs(h - hT) / kHazeH, 1e-3), b = max(h / kHazeH, 1e-3);
    return exp(-min(h, hT) / kHazeH) * (1.0 - exp(-a)) * b / (a * (1.0 - exp(-b)));
}

void main()
{
    vec3 dir = normalize(enuDir + dFdx(enuDir) * cloud.taaJitter.x + dFdy(enuDir) * cloud.taaJitter.y);
    vec3 enuX, enuY, enuZ;
    enuBasis(pc.obsECEFDir.xyz, enuX, enuY, enuZ);
    vec3  sunN = normalize(sunDirENU.xyz);
    float pixA = pc.fovYRad / max(cloud.skyScreenH, 1.0);

    float h    = max(terrainFrame.x, max(pc.obsECEFDir.w, 0.0)) + 2.0, obsR = R_EARTH + h;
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
    if (t > 0.0) {
        uv = tdUV(q, enuX, enuY, enuZ);
        bool water = textureLod(earthSpecTex, uv, 0.0).r > 0.5;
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
            // The coast is the ground's zero; a lake is the water map's, where the ground is flat.
            landK = 1.0;
            if (hT <= 0.0) landK = 0.0;
            if (water && dot(g, g) < 0.03 * 0.03) landK = 0.0;
            if (landK > 0.5) {
                vec3 nE = normalize(tdUpECEF(q, enuX, enuY, enuZ) - g);
                nrm = vec3(dot(nE, enuX), dot(nE, enuY), dot(nE, enuZ));
            } else if (hT <= 0.0 && tSea > 0.0) {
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
        vec4  A  = tabBlock(kPotatoRowA, kPotatoGndN, u, v);
        vec3  T  = tabBlock(kPotatoRowG, kPotatoGndN, u, v).rgb;
        float k  = t / tC * airShare(h, max(hT, 0.0));
        vec3  T1 = max(T, vec3(1e-6));
        T1 = exp(log(T1) * k);
        vec3  xe = A.rgb * ((vec3(1.0) - T1) / max(vec3(1.0) - T, vec3(1e-5)));
        T = T1;

        vec3 surf;
        if (landK < 0.5) {
            surf  = potatoSea(p, up, dir, sunN, sunL.rgb, mu, t, u, v);
            alpha = 0.5;
        } else {
            vec3  upE  = tdUpECEF(q, enuX, enuY, enuZ);
            float foot = pixA * t, grz = max(-dot(dir, up), 0.2);
            float cosL = max(length(upE.xy), 0.05);
            // The maps' level from the footprint (screen derivatives jump at every crest, and at the date line).
            float mapL = log2(max(foot / sqrt(grz) * float(textureSize(earthDayTex, 0).x) / (6.2831853 * R_EARTH * cosL), 1.0));
            vec3  day  = textureLod(earthDayTex, uv, mapL).rgb;
#ifdef TD_CLIPMAP
            GiMap gM = giMapAt(q, dir, t, nrm, pixA, enuX, enuY, enuZ);
            vec4  gi = giGround(gM);
            day = mix(day, gi.rgb, gi.a);
#endif
            vec4  L  = tabRow(0, mu);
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
            if (L.w > 0.0) {
                surf += day * tabRow(3, dot(nrm, normalize(moonDirENU.xyz))).rgb;
                float f1 = foot / grz;
                // (the lamps' mean colour: a third sodium, the rest LEDs of 4000 and 5000 K; the map's own colours are its sensor's)
                vec3  lamp = mix(0.5 * (kLampLedW + kLampLedC), kLampSodium, 0.35);
                float map  = max(dot(textureLod(earthNightTex, uv, mapL).rgb, kLum) - 0.0065, 0.0);
                float city = map * mix(mix(0.02, 0.06, smoothstep(0.0, 2.0, f1)), 0.4, smoothstep(0.1 * cloud.cityLod.w, 0.6 * cloud.cityLod.w, f1));
#ifdef TD_CLIPMAP
                if (stPar.x > 0.0) {
                    // The share of a city's light that lies along its streets (sat_sky.frag cityLightStreets; the rest stands in
                    // points, the sprites'), and how dark a city is between its lights close up.
                    vec4 st = stLight(gM, 1.0);
                    city = mix(city, st.x * mix(cloud.cityLod2.x, 0.25, smoothstep(8.0, 120.0, f1))
                                          * mix(0.12, 1.0, smoothstep(0.1 * cloud.cityLod.w, 0.875 * cloud.cityLod.w, f1)), st.w);
                }
#endif
                vec3 cityC = lamp * city;
                surf += cityC * (L.w * cloud.cityLightsStrength);
            }
        }
        xe += T * surf;
        color = potatoGrade(skyAgX(xe), cloud.taaJitter.z * sunL.w);
        vec4 nightH = tabHdr(kPotatoHdrNight);
        color += vec3(0.0008, 0.001, 0.002) * nightH.w + nightH.rgb * (A.w / 16.0);
        outDepthCopy = sceneDepthFromDistance(t);
    } else {
        // ── Sky ────────────────────────────────────────────────────────────────
        float zTop = potatoSkyTop(h, limbZ, R_ATMOS);
        vec4  sky  = tabBlock(0, kPotatoSkyN, u, potatoVOfAB(max(dir.z - limbZ, 0.0), zTop - dir.z));
        color = sky.rgb + potatoSun(dir, sunN);
        float moonCov;
        color += potatoMoon(dir, normalize(moonDirENU.xyz), sunN, cloud.moonCenter.w, vec3(enuX.z, enuY.z, enuZ.z), moonCov);
        if (moonCov > 0.0) alpha = 0.975;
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
        }
    }

    // The aurora, the red airglow and the beams (cloud_march.comp's composite; an image of zeros while none can be seen).
    if (sunDirENU.w < 0.05 || pc.obsECEFDir.w > 1e5) {
        vec3 glow = textureLod(cloudTargetA, gl_FragCoord.xy / vec2(cloud.skyScreenW, cloud.skyScreenH), 0.0).rgb;
        if (max(glow.r, max(glow.g, glow.b)) > 1e-7)
            color += max(skyAgX(glow * tabHdr(kPotatoHdrExpo).x) - skyAgX(vec3(0.0)), vec3(0.0));
    }

    if (sunDirENU.w > limbZ - 0.05) color += potatoFlare(limbZ);
    outColor = vec4(color, alpha);
}
