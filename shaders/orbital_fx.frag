#version 450
#include "depth.glsl"
#define CLOUD_PARAMS_BINDING 0
#include "cloud_params.glsl"
#include "common.glsl"
#define CV2_PARAMS_BINDING 1
#define CV2_PARAMS_ONLY
#include "clouds_v2.glsl"
#include "sky_agx.glsl"
#include "orbital_fx.glsl"

layout(set = 0, binding = 3) uniform sampler2D plumeMieTex;
layout(set = 0, binding = 4) uniform sampler2D sceneDepthTex;
#include "plume_mie.glsl"

layout(location = 0) in vec2       vLocal;
layout(location = 1) flat in vec4  vColor;
layout(location = 2) flat in vec4  vMeta;

layout(location = 0) out vec4 outColor;

// Analytic ray intersection with a truncated envelope cone using camera-closest-approach
// origin shift (tRef = dot(p0, dir)) so there is ZERO float32 catastrophic cancellation
// even when the ship is 400-1000 km away and r0 is only ~2-4 m!
bool intersectTruncatedCone(vec3 dir, vec3 p0, vec3 ax, float r0, float tanEnv, float lenM,
                            out float tNear, out float tFar)
{
    // Shift ray origin to tRef along the ray (within ~0..2000 m of p0 instead of 420,000 m!)
    float tRef = max(dot(p0, dir), 0.0);
    vec3 oLocal = dir * tRef - p0; // ray point at u=0 relative to p0

    float zApex = r0 / max(tanEnv, 1e-4);
    vec3 co = oLocal + ax * zApex; // ray point at u=0 relative to cone apex
    float cos2 = 1.0 / (1.0 + tanEnv * tanEnv);
    float dv = dot(dir, ax);
    float cv = dot(co, ax);

    float A = dv * dv - cos2;
    float B = 2.0 * (dv * cv - dot(dir, co) * cos2);
    float C = cv * cv - dot(co, co) * cos2;

    float u0 = -1e30, u1 = 1e30;
    if (abs(A) < 1e-7)
    {
        if (abs(B) < 1e-7) return false;
        float uHit = -C / B;
        if (B > 0.0) { u0 = uHit; u1 = 1e30; } else { u0 = -1e30; u1 = uHit; }
    }
    else
    {
        float disc = B * B - 4.0 * A * C;
        if (disc <= 0.0) return false;
        float sq = sqrt(disc);
        float rA = (-B - sq) / (2.0 * A);
        float rB = (-B + sq) / (2.0 * A);
        float lo = min(rA, rB), hi = max(rA, rB);
        if (A < 0.0)
        {
            u0 = lo;
            u1 = hi;
        }
        else
        {
            float zLo = cv + lo * dv;
            float zHi = cv + hi * dv;
            if (zHi >= zApex) { u0 = hi; u1 = 1e30; }
            else if (zLo >= zApex) { u0 = -1e30; u1 = lo; }
            else return false;
        }
    }

    // Axial slab z in [0, lenM] -> dot(oLocal + u*dir, ax) in [0, lenM]
    float zOrig = dot(oLocal, ax);
    if (abs(dv) > 1e-6)
    {
        float uz0 = (0.0  - zOrig) / dv;
        float uz1 = (lenM - zOrig) / dv;
        u0 = max(u0, min(uz0, uz1));
        u1 = min(u1, max(uz0, uz1));
    }
    else
    {
        if (zOrig < 0.0 || zOrig > lenM) return false;
    }

    tNear = max(tRef + u0, 0.05);
    tFar  = tRef + u1;
    return tFar > tNear + 1e-3;
}

void main()
{
    int mode = int(pc.params.x + 0.5);
    float expo = pc.sunDirExp.w;

    if (mode == 0)
    {
        // ── Mode 0: Sharp analytical Starship orbital vent cone ──
        uint vi = uint(vMeta.x + 0.5);
        GpuOrbitalVent V = ofx.vents[vi];
        vec3  p0        = V.posR0.xyz;
        float r0        = V.posR0.w;
        vec3  ax        = normalize(V.dirLen.xyz);
        float lenM      = V.dirLen.w;
        float tanH      = V.opt.x;
        float fluxScale = V.opt.y;
        float fadeStart = V.opt.z;
        float rUm       = V.opt.w;

        // Reconstruct camera ray in ENU
        vec2 uv = gl_FragCoord.xy / vec2(max(pc.screenW, 1.0), max(pc.screenH, 1.0));
        vec2 ndc = uv * 2.0 - 1.0;
        float tanHalfY = tan(0.5 * pc.fovYRad);
        vec3 dirCam = normalize(vec3(ndc.x * tanHalfY * pc.aspect, -ndc.y * tanHalfY, -1.0));
        vec3 dir = normalize(transpose(mat3(pc.skyView)) * dirCam);

        // Envelope cone at 2.5 sigma so Gaussian radial profile decays smoothly to zero inside
        float tanEnv = 2.5 * tanH;
        float r0Env  = 2.5 * r0;
        float tNear, tFar;
        if (!intersectTruncatedCone(dir, p0, ax, r0Env, tanEnv, lenM, tNear, tFar))
            discard;

        // Cap chord length for numerical safety if ray runs nearly parallel to axis
        tFar = min(tFar, tNear + lenM * 2.5);

        // Manual half-res depth check if hardware depth wasn't populated (renderScale < 1 && !skyTaa)
        float tMid = 0.5 * (tNear + tFar);
        if (pc.params.z > 0.5)
        {
            float dScene = texture(sceneDepthTex, uv).r;
            if (dScene > 0.0 && dScene < tNear) discard;
            if (dScene > 0.0 && dScene < tFar)  tFar = dScene;
            if (tFar <= tNear + 1e-3) discard;
            tMid = 0.5 * (tNear + tFar);
        }

        // Write exact front-surface logarithmic depth so hardware LESS test clips razor-sharp
        // against Starship's 4x MSAA 3D hull (and terrain/clouds) without cutting the hull!
        gl_FragDepth = sceneDepthFromDistance(tNear);

        // 16-step midpoint integration along the cone chord using origin-shifted local coordinates
        // (zero float32 cancellation even at 420+ km!)
        float tRef = max(dot(p0, dir), 0.0);
        vec3 oLocal = dir * tRef - p0;
        const int kSteps = 16;
        float dt = (tFar - tNear) / float(kSteps);
        float tau = 0.0;
        for (int s = 0; s < kSteps; ++s)
        {
            float t = tNear + (float(s) + 0.5) * dt;
            vec3 q = oLocal + dir * (t - tRef);
            float z = dot(q, ax);
            if (z < 0.0 || z > lenM) continue;
            vec3 perp = q - ax * z;
            float r2 = dot(perp, perp);
            float rc = r0 + tanH * z;
            float u2 = r2 / max(rc * rc, 1e-4);
            // Crisp conical profile: sharp supersonic core + smooth outer edge
            float radProf = exp(-0.5 * u2) * smoothstep(6.25, 3.8, u2);
            // Clean entrance over first 2 m + complementary handoff tail
            float zIn   = smoothstep(0.0, 2.0, z);
            float zFade = 1.0 - smoothstep(fadeStart, lenM, z);
            float rho   = (fluxScale / (2.0 * PI * max(rc * rc, 1e-4))) * radProf * zIn * zFade;
            tau += rho * dt;
        }
        if (tau < 1e-5) discard;

        // Exact same Mie ice phase & multiple scattering as cloud_march.comp:928-941
        vec3 sunDir = normalize(pc.sunDirExp.xyz);
        float cosT = dot(dir, sunDir);
        float gP = 0.55;
        float hgP = (1.0 - gP * gP) / pow(max(1.0 + gP * gP - 2.0 * gP * cosT, 1e-4), 1.5);
        vec3 phI = vec3((0.45 * hgP + 0.55) * (1.0 / (4.0 * PI)));
        vec3 msCI = vec3(1.0);
        if (pc.aux.x > 0.5)
        {
            phI  = plumeMiePhase(cosT, rUm);
            msCI = plumeMieMean(rUm);
        }
        float msI = 0.075 * (1.0 - exp(-0.6 * tau)) + 0.17 * (1.0 - exp(-0.25 * tau * tau));
        // Radiance matching cloud_march.comp:2628 with 1.45x post-AgX handoff compensation
        float att = (1.0 - exp(-tau)) / max(tau, 1e-7);
        vec3 L = V.colLit.rgb * (V.colLit.a * tau * att * 1.45) * (phI + msI * msCI);

        vec3 disp = skyAgX(L * expo);
        float alpha = clamp(1.0 - exp(-tau * 0.75), 0.0, 0.88);
        outColor = vec4(disp, alpha);
        return;
    }

    // ── Mode 1: Rotating & glittering collision micro-debris shards ──
    float drawW = vMeta.x;
    float drawH = vMeta.y;
    float distM = vMeta.z;
    bool isChunk = vMeta.w > 0.5;

    if (pc.params.z > 0.5)
    {
        vec2 uv = gl_FragCoord.xy / vec2(max(pc.screenW, 1.0), max(pc.screenH, 1.0));
        float dScene = texture(sceneDepthTex, uv).r;
        if (dScene > 0.0 && dScene < distM) discard;
    }

    // Preserve hardware depth written by vertex shader
    gl_FragDepth = gl_FragCoord.z;

    // Antialiased rotated shard / plate SDF in pixel units
    vec2 halfPx = 0.5 * vec2(drawW, drawH);
    vec2 pPx = abs(vLocal) * (halfPx + vec2(0.75));
    float cov;
    if (isChunk && drawW > 2.2)
    {
        // Crisp beveled metallic plate / structural shard silhouette
        vec2 q = pPx - halfPx;
        float sdf = length(max(q, vec2(0.0))) + min(max(q.x, q.y), 0.0);
        cov = clamp(0.5 - sdf, 0.0, 1.0);
    }
    else
    {
        // Crisp sub-pixel / small sparkling metallic fleck (soft circular/elliptical kernel)
        float r2 = dot(vLocal, vLocal);
        cov = exp(-3.4 * r2) * smoothstep(1.0, 0.45, r2);
    }
    if (cov <= 1e-3) discard;

    vec3 disp = skyAgX(vColor.rgb * expo) * cov;
    float a = vColor.a * cov;
    outColor = vec4(disp, a);
}
