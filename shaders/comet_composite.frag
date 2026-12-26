#version 450
// ── comet_composite.frag — comet tails + comae onto the sky (2026-10-28; SatelliteSimComets.cpp, CLAUDE.md "Comets") ──
// The tail particles' light (the half-res splat target: surface brightness in the Milky Way's anchor units, lum 0.05
// = 21 mag/arcsec^2, linear in the physical surface brightness) plus each coma (a Haser-like column, 1/rho x
// exp(-rho / rho_s), softened inside the point's ~1 arcmin, round on the sky, no edge), then as the Milky Way: the line
// of sight's extinction, the dark-sky gate against the sky's own surface brightness in this direction (darksky.glsl:
// city glow, twilight, daylight with its aureole round the Sun, moonlight), the global exposure, cloud occlusion and a
// soft shoulder on the luminance (hue kept) so a bright head region is never a white blob. Added post-tonemap. The
// colours are the particles' own (comet_splat.vert: dust a warm white, ions a deep CO+ indigo): this shader scales them
// and never tints them — except the analytic coma, which turns faintly C2 green outward (the one hue chosen here).

#extension GL_EXT_control_flow_attributes : require
#include "common.glsl"
#define CLOUD_PARAMS_BINDING 4
#include "cloud_params.glsl"
layout(std430, set = 0, binding = 5) readonly buffer LightDomeBuf {
    float lightDome[16];
    float lightDomeEased[16];
    vec4  skyglowInfo;         // x = the skyglow model's zenith ratio (artificial / natural), eased x gain
};
#include "atmosphere.glsl"
#include "darksky.glsl"
#include "cloud_occlusion.glsl"
#include "comet_frame.glsl"

layout(set = 0, binding = 1) uniform sampler2D cloudTargetA;
layout(set = 0, binding = 2) uniform sampler2D cloudTargetB;
layout(set = 0, binding = 3) uniform sampler2D sceneDepthTex;
layout(set = 0, binding = 6) uniform sampler2D splatTex;   // the splat atlas: the particles' light (6 levels)
layout(set = 0, binding = 7) uniform sampler2D fieldTex;   // the dust's light-weighted (te, ln beta) field, same atlas
layout(set = 0, binding = 8) uniform sampler2D gradTex;    // its light-weighted screen gradients (comet_field.frag)

layout(push_constant) uniform PC {
    vec4 sunDirENU;   // xyz, w = sin(elevation)
    vec4 obs;         // x observer radius (m), y extinction k, z atmFrac, w moonBright
    vec4 misc;        // x display gain, y manual terrain test, z the Sun above the apparent horizon, w glare gate
    vec4 screen;      // xy target size, z eclipse sun share, w mode: 0 = eye, 1 = photo HQ (u), 2 = photo live (u + reproject)
    vec4 camR;        // live mode: xyz photo camera right (ENU), w tanHalfFovX
    vec4 camU;        // live mode: xyz photo camera up (ENU),    w tanHalfFovY
    vec4 camF;        // live mode: xyz photo camera forward (ENU), w unused
    vec4 pad1;        // 128 bytes
} pc;

layout(location = 0) in vec2 vUV;
layout(location = 0) out vec4 outColor;

// The sky's surface brightness (mag/arcsec^2) in direction d: city glow + twilight + daylight (+ its aureole round the
// Sun) + moonlight, added as light; the glare round the Sun from anywhere it is above the horizon.
float cometSkyMag(vec3 d)
{
    const float kM = 0.4 * 2.302585093;
    float L = exp(-kM * darkSkyPollutionMagPhys(d));
    float atm = pc.obs.z;
    float ecl = pc.screen.z; // a solar eclipse dims every term the Sun lights
    L += atm * ecl * exp(-kM * darkSkyTwilightMag(d, pc.sunDirENU.xyz, pc.sunDirENU.w));
    float cosS = clamp(dot(d, pc.sunDirENU.xyz), -1.0, 1.0);
    float thDeg = degrees(acos(cosS));
    if (pc.sunDirENU.w > -0.02) {
        float s = smoothstep(-0.02, 0.5, pc.sunDirENU.w);
        float mDay = 11.0 - 7.0 * sqrt(s);
        float aur = 1.0 + 9.0 / max(thDeg * thDeg, 0.09);
        L += atm * ecl * exp(-kM * mDay) * aur;
    }
    if (pc.misc.z > 0.5)
        L += ecl * exp(-kM * 9.0) * 4.0 / max(thDeg * thDeg, 0.09);
    L += atm * pc.obs.w * exp(-kM * 18.0);
    return -(1.0 / kM) * log(max(L, 1e-30));
}

uint hashU(uint x)
{
    x ^= x >> 16; x *= 0x7feb352du;
    x ^= x >> 15; x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}
// A smooth value noise in [-1, 1] (hashed knots, smoothstep blend), mean 0, sharpened into bands.
float band(float x, uint seed)
{
    float fl = floor(x);
    float f = x - fl;
    uint i = uint(int(fl) + 1048576);
    float a = float(hashU(i * 0x9E3779B1u ^ seed) >> 8) * (1.0 / 16777216.0);
    float b = float(hashU((i + 1u) * 0x9E3779B1u ^ seed) >> 8) * (1.0 / 16777216.0);
    float n = mix(a, b, f * f * (3.0 - 2.0 * f)) * 2.0 - 1.0;
    return clamp(1.7 * n, -1.0, 1.0);
}
// An octave of period P (in the coordinate x) shows once its bands are a few screen pixels apart (g = |dx/dpx|).
float octave(float x, float g, float sd, float P, float c, uint seed)
{
    // ... and once the field's own spread here (sd) is well under its period
    float f = smoothstep(4.0, 10.0, P / max(g, 1e-30)) * (1.0 - smoothstep(0.12, 0.3, sd / P));
    return f > 0.0 ? 1.0 + c * f * band(x / P, seed) : 1.0;
}

// The tail's zoom detail (2026-10-28, issue 20261028_221703), a multiplier on the dust's light with mean 1: the emission
// is time-variable (jets switching with the nucleus's rotation, outbursts) — SYNCHRONIC BANDS in the emission time te;
// fragmentation events release all sizes at once from fragments that drift off — STRIAE, bands of te + 0.7 ln beta,
// oblique to the synchrones, in old dust; size sorting — FILAMENTS along the syndynes, bands in ln beta. Each octave
// fades in as its bands become a few pixels apart, so zooming in resolves finer ones.
float tailDetail(float te, float lb, float sd, float nT, float nB, float nS)
{
    // te is days from now (-age): striae only in dust older than a few days (fragments need time to drift off)
    float st = smoothstep(2.0, 8.0, -te);
    float m = octave(te, nT, sd, 1.7, 0.45, 0x1234u);
    m *= octave(te, nT, sd, 0.42, 0.45, 0x2345u);
    m *= octave(te, nT, sd, 0.105, 0.5, 0x3456u);
    m *= octave(te, nT, sd, 0.026, 0.55, 0x4567u);
    m *= octave(te, nT, sd, 0.0065, 0.55, 0x4568u);
    m *= octave(lb, nB, 0.0, 0.4, 0.3, 0x5678u);
    m *= octave(lb, nB, 0.0, 0.1, 0.3, 0x6789u);
    float sc = te + 0.7 * lb;
    m *= octave(sc, nS, sd, 0.9, 0.45 * st, 0x789Au);
    m *= octave(sc, nS, sd, 0.22, 0.45 * st, 0x89ABu);
    return m;
}

void main()
{
    vec2 uv = gl_FragCoord.xy / pc.screen.xy;
    vec2 ndc = uv * 2.0 - 1.0;
    const bool photoMode = pc.screen.w > 0.5;
    const bool liveMode  = pc.screen.w > 1.5;

    // This pixel's ENU direction `d` and the UV into the eye's splat/cloud/depth buffers (`sampleUv`).
    vec3 d;
    vec2 sampleUv = uv;
    bool inEye = true;
    if (liveMode) {
        d = normalize(pc.camR.xyz * (ndc.x * pc.camR.w) + pc.camU.xyz * (-ndc.y * pc.camU.w) + pc.camF.xyz);
        vec3 cEye = (F.skyView * vec4(d, 0.0)).xyz;
        inEye = cEye.z < -1e-5;
        vec2 eUv = vec2(0.5 + 0.5 * cEye.x / max(-cEye.z * F.proj.x * F.proj.y, 1e-6),
                        0.5 - 0.5 * cEye.y / max(-cEye.z * F.proj.x, 1e-6));
        inEye = inEye && all(greaterThanEqual(eUv, vec2(0.0))) && all(lessThanEqual(eUv, vec2(1.0)));
        sampleUv = clamp(eUv, vec2(0.0), vec2(1.0));
    } else {
        float tanH = F.proj.x, aspect = F.proj.y;
        vec3 cam = normalize(vec3(ndc.x * tanH * aspect, -ndc.y * tanH, -1.0));
        d = transpose(mat3(F.skyView)) * cam;
    }

    // Photo mode's Sun and Moon are drawn where the air lifts them: so is the tail, by its head's lift (F.pad[3].x).
    vec2 tailUv = sampleUv;
    if (photoMode && inEye && F.pad[3].x != 0.0) {
        vec3 dn = vec3(0.0, 0.0, 1.0) - d * d.z;
        vec3 dT = d * cos(F.pad[3].x) - dn * (sin(F.pad[3].x) / max(length(dn), 1e-6));
        vec3 cT = mat3(F.skyView) * dT;
        if (cT.z < -1e-5)
            tailUv = clamp(vec2(0.5 + 0.5 * cT.x / max(-cT.z * F.proj.x * F.proj.y, 1e-6),
                                0.5 - 0.5 * cT.y / max(-cT.z * F.proj.x, 1e-6)), vec2(0.0), vec2(1.0));
    }
    // the splat atlas's levels added back (bilinear: a coarse level holds only particles wider than its pixels); the
    // field atlas (a quarter of the splat's size) only where the tails hold light: plane 0 the light-weighted (te,
    // ln beta) moments and (a second image, same layout) the light-weighted magnitudes of their screen gradients
    vec3 rgb = vec3(0.0);
    vec4 fld = vec4(0.0), fg = vec4(0.0);
    if (inEye) {
        [[dont_unroll]] for (int pass = 0; pass < 3; ++pass) {
            if (pass == 1 && dot(rgb, vec3(0.2126, 0.7152, 0.0722)) < 1e-9) break;
#ifdef PHONE_PIECES
            if (pass == 1 && F.pad[0].x <= 0.0) break;   // (no field was drawn)
            if (pass == 1 && max(rgb.r, max(rgb.g, rgb.b)) * cloud.exposureScale * pc.misc.x < 1.0 / 4096.0) break;
#endif
            vec4 geo = pass == 0 ? F.pad[1] : F.pad[2]; // the colour atlas, the field atlas
            vec2 W0 = geo.xy, AT = geo.zw;
            vec2 org = vec2(0.0);
            for (int k = 0; k < 6; ++k) {
                vec2 wh = max(floor(W0 * exp2(-float(k))), vec2(1.0));
                if (k == 1) org.x = W0.x;
                vec2 auv = clamp(org + tailUv * wh, org + 0.5, org + wh - 0.5) / AT;
                if (pass == 0) rgb += texture(splatTex, auv).rgb;
                else if (pass == 1) fld += texture(fieldTex, auv);
                else fg += texture(gradTex, auv);
                if (k >= 1) org.y += wh.y;
            }
        }
    }
    // the dust's zoom detail where the field holds light
    float wF = fld.z;
    float iw = 1.0 / max(wF, 1e-30);
    float te = fld.x * iw, lb = fld.y * iw;
    float sd = sqrt(max(fld.w * iw - te * te, 0.0)); // the field's spread here (days)
    float mDet = 1.0;
    if (wF > 1e-12) {
        vec3 g = fg.xyz / max(fg.w, 1e-30);
        if (any(isinf(fg)) || any(isnan(g))) g = vec3(10.0); // (a half-float overflow: no octave)
        mDet = tailDetail(te, lb, sd, g.x, g.y, g.z);
        // never more than the light here (the field atlas is coarser than the colour one: at an edge its weight can
        // exceed the light the colour atlas holds, and a dark band took the pixel to black)
        float lumC = dot(rgb, vec3(0.2126, 0.7152, 0.0722));
        rgb = max(rgb + (mDet - 1.0) * min(wF, lumC) * vec3(1.05, 0.98, 0.86), vec3(0.0));
    }
    if (!photoMode && F.pad[0].w > 0.5) { // debug views (comets.tail_debug): 1 the emission time (fract per day), 2 the detail's share
        float lumT = max(dot(rgb, vec3(0.2126, 0.7152, 0.0722)), 1e-30);
        outColor = F.pad[0].w < 1.5 ? vec4(fract(te), fract(te * 4.0), wF > 1e-9 ? 0.3 : 0.0, 0.0)
                                    : vec4(clamp(wF / lumT, 0.0, 1.0), clamp(sd, 0.0, 1.0), clamp(sd * 10.0, 0.0, 1.0), 0.0);
        return;
    }
    // the comae (always evaluated directly at the exact pixel ray `d`, even outside the eye frustum in Live View)
    [[dont_unroll]] for (int s = 0; s < 3; ++s) {
        vec4 c1 = F.coma[3 * s + 1];
        if (c1.w < 0.5) continue;
        vec4 c0 = F.coma[3 * s];
        float rho = 2.0 * asin(clamp(0.5 * length(d - c0.xyz), 0.0, 1.0));
        float x = rho / c0.w;
        if (x > 12.0) continue;
        // (faded out to x = 12: a cut there drew a hard circle round a bright head, issue 20261030_140112)
        float L = c1.x * exp(-x) / sqrt(rho * rho + c1.y * c1.y) * (1.0 - smoothstep(5.0, 12.0, x));
        // white in the inner (dust) coma, toward C2 green outward where the gas dominates
        vec3 green = vec3(0.62, 1.12, 0.70);
        vec3 col = mix(F.coma[3 * s + 2].rgb, mix(vec3(1.0), green, 0.3 * c1.z), smoothstep(0.3, 2.0, x));
        rgb += col * L;
    }
    float lum = dot(rgb, vec3(0.2126, 0.7152, 0.0722));
    if (lum <= 1e-7) { outColor = vec4(0.0); return; }
#ifdef PHONE_PIECES    // a phone's: what no step of the picture can show, before the air, the clouds and the sky are asked (they only take away)
    if (max(rgb.r, max(rgb.g, rgb.b)) * cloud.exposureScale * pc.misc.x < 1.0 / 1024.0) { outColor = vec4(0.0); return; }
#endif
    float ext = pow(10.0, -0.4 * atmExtinctionMag(vec3(0.0, 0.0, pc.obs.x), d, 0.0, pc.obs.y));
    float lumObs = lum * ext;
    if (lumObs <= 1e-9) { outColor = vec4(0.0); return; }
    float cloudVis = inEye ? cloudPointVisibilityAt(cloudTargetA, cloudTargetB, sampleUv, 1.0e12, 3.0) : 1.0;
    if (pc.misc.y >= 0.5 && inEye && texture(sceneDepthTex, sampleUv).r < 5.0e29) cloudVis = 0.0;

    if (photoMode) {
        // Physical linear radiance in u (1 u = 1.075 mag/arcsec^2; comet lum 0.05 = 21.0 mag/arcsec^2 -> 1.071519e-8 u).
        // Added straight into the RGBA32F sensor scene target with alpha write untouched (ONE, ONE / ZERO, ONE).
        const float kCometUPerLum = 2.1430386e-7;
        float rObs = max(pc.obs.x, R_EARTH + 1.0);
        float zLimb = -sqrt(max(0.0, 1.0 - (R_EARTH / rObs) * (R_EARTH / rObs)));
        if (d.z < zLimb) cloudVis = 0.0;
        // Behind the Moon's disc (an eclipse beside the comet): its topocentric direction from the Earth-centred position.
        vec3 toMoon = normalize(cloud.moonCenter.xyz - vec3(0.0, 0.0, pc.obs.x * 1e-3));
        if (length(cross(d, toMoon)) < cloud.moonCenter.w && dot(d, toMoon) > 0.0) cloudVis = 0.0;
        outColor = vec4(rgb * (kCometUPerLum * ext * cloudVis), 0.0);
        return;
    }

    float objMag = 21.0 - 2.5 * log(lumObs / 0.05) / log(10.0);
    float vis = darkSkyVis(objMag, cometSkyMag(d)) * pc.misc.w;
    float x = lumObs * vis * cloud.exposureScale * pc.misc.x;
    // A soft shoulder on the BRIGHTEST channel, the hue kept: the head end rolls off instead of saturating, and a bright
    // ion tail stays its deep CO+ blue. (On the luminance, a blue whose blue channel is 2.6x its luminance clipped at
    // the display and read as a pale sky blue: issue 20261028_221813.) K (1 - (1 + x / (K p))^-p): slope 1 at 0 like the
    // x / (1 + x / K) it replaced (p = 1), but a decade of brightness still reads as one (p 0.5): the bright ion tail
    // and the head were a flat band at the shoulder (issue 20261030_140112).
    float mx = max(rgb.r, max(rgb.g, rgb.b));
    float xm = x * mx / lum;
    const float kShoulder = 0.92, kP = 0.5;
    float disp = kShoulder * (1.0 - pow(1.0 + xm / (kShoulder * kP), -kP));
    outColor = vec4((rgb / mx) * disp * cloudVis, 0.0);
}
