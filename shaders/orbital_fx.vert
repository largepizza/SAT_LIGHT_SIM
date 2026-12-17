#version 450
#include "depth.glsl"
#define CLOUD_PARAMS_BINDING 0
#include "cloud_params.glsl"
#include "common.glsl"
#define CV2_PARAMS_BINDING 1
#define CV2_PARAMS_ONLY
#include "clouds_v2.glsl"
#include "orbital_fx.glsl"

layout(location = 0) out vec2       vLocal;   // quad local [-1, 1]
layout(location = 1) flat out vec4  vColor;   // mode 1/3: pre-tonemap linear rgb, a = coverage/alpha (mode 3 acoustic: xyz=center, w=R)
layout(location = 2) flat out vec4  vMeta;    // mode 0/2: x=idx; mode 1: x=pxW,y=pxH,z=distM,w=isChunk; mode 3: x=pxW/pi, y=pxH/ph, z=distM/gEff, w=shapeKind (0=puff,1=spark,2=acousticShell)

uvec3 ofxPcg3d(uvec3 v)
{
    v = v * 1664525u + 1013904223u;
    v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;
    v ^= v >> 16u;
    v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;
    return v;
}

vec3 ofxRnd(uint a, uint b, uint c)
{
    return vec3(ofxPcg3d(uvec3(a, b, c)) >> 8u) * (1.0 / 16777216.0);
}

void cullVert()
{
    gl_Position = vec4(0.0, 0.0, 2.0, 1.0);
    vLocal = vec2(0.0);
    vColor = vec4(0.0);
    vMeta  = vec4(0.0);
}

// Project a camera-relative ENU point to NDC xy and return camera-space -z (forward depth, m).
bool projectEnu(vec3 pEnu, float tanHalfY, out vec2 ndc, out float fwd)
{
    vec3 vc = (pc.skyView * vec4(pEnu, 0.0)).xyz;
    fwd = -vc.z;
    if (fwd <= 0.05) { ndc = vec2(0.0); return false; }
    ndc = vec2(vc.x / (fwd * tanHalfY * pc.aspect), -vc.y / (fwd * tanHalfY));
    return true;
}

// Emit screen-space bounding quad covering a truncated cone box [c0, c1] with radii [b0, b1].
bool projectConeQuad(vec3 c0, vec3 c1, vec3 u, vec3 v, float b0, float b1, float tanHalfY,
                     out vec2 mn, out vec2 mx)
{
    const vec2 kQuad[4] = vec2[4](vec2(-1.0, -1.0), vec2(1.0, -1.0), vec2(-1.0, 1.0), vec2(1.0, 1.0));
    mn = vec2(1e9);
    mx = vec2(-1e9);
    int behind = 0;
    for (int end = 0; end < 2; ++end)
    {
        vec3 c = (end == 0) ? c0 : c1;
        float br = (end == 0) ? b0 : b1;
        for (int cIdx = 0; cIdx < 4; ++cIdx)
        {
            vec2 s = kQuad[cIdx];
            vec3 pt = c + u * (s.x * br) + v * (s.y * br);
            vec2 nd;
            float fwd;
            if (projectEnu(pt, tanHalfY, nd, fwd))
            {
                mn = min(mn, nd);
                mx = max(mx, nd);
            }
            else
            {
                ++behind;
            }
        }
    }
    if (behind == 8) return false;
    if (behind > 0)
    {
        mn = vec2(-1.0);
        mx = vec2(1.0);
        return true;
    }
    vec2 pad = vec2(4.0 / max(pc.screenW, 1.0), 4.0 / max(pc.screenH, 1.0));
    mn = clamp(mn - pad, vec2(-1.05), vec2(1.05));
    mx = clamp(mx + pad, vec2(-1.05), vec2(1.05));
    return (mx.x > mn.x && mx.y > mn.y);
}

void main()
{
    const vec2 kQuad[4] = vec2[4](vec2(-1.0, -1.0), vec2(1.0, -1.0), vec2(-1.0, 1.0), vec2(1.0, 1.0));
    vec2 corner = kQuad[gl_VertexIndex & 3];
    float tanHalfY = tan(0.5 * pc.fovYRad);
    int mode = int(pc.params.x + 0.5);

    if (mode == 0)
    {
        // ── Mode 0: Tight screen-space bounding quad for analytical Starship orbital vent cone ──
        uint vi = uint(gl_InstanceIndex);
        if (vi >= uint(pc.params.y + 0.5) || vi >= kMaxOrbitalVents) { cullVert(); return; }
        GpuOrbitalVent V = ofx.vents[vi];
        float lenM = V.dirLen.w;
        if (lenM <= 0.1 || V.colLit.a <= 1e-4) { cullVert(); return; }

        vec3 p0   = V.posR0.xyz;
        float r0  = V.posR0.w;
        vec3 ax   = normalize(V.dirLen.xyz);
        float tanH = V.opt.x;
        float r1  = r0 + tanH * lenM;
        float b0 = max(2.6 * r0, 2.5);
        float b1 = max(2.6 * r1, 12.0);

        vec3 upRef = abs(ax.z) < 0.9 ? vec3(0.0, 0.0, 1.0) : vec3(1.0, 0.0, 0.0);
        vec3 u = normalize(cross(ax, upRef));
        vec3 v = cross(ax, u);

        vec2 mn, mx;
        if (!projectConeQuad(p0 - ax * 0.5, p0 + ax * lenM, u, v, b0, b1, tanHalfY, mn, mx))
        {
            cullVert();
            return;
        }
        vec2 ndc = mix(mn, mx, 0.5 * corner + 0.5);
        gl_Position = vec4(ndc, 0.0, 1.0);
        vLocal = corner;
        vColor = vec4(0.0);
        vMeta  = vec4(float(vi), 0.0, 0.0, 0.0);
        return;
    }

    if (mode == 2)
    {
        // ── Mode 2: Tight screen-space bounding quad for analytical rocket plume cone + shock diamonds ──
        uint pi = uint(gl_InstanceIndex);
        if (pi >= uint(pc.params.y + 0.5) || pi >= kMaxOrbitalPlumes) { cullVert(); return; }
        GpuOrbitalPlume P = ofx.plumes[pi];
        float lenM = P.dirLen.w;
        if (lenM <= 0.5 || P.coreCol.a <= 1e-4) { cullVert(); return; }

        vec3 p0    = P.posR0.xyz;
        float r0   = P.posR0.w;
        vec3 ax    = normalize(P.dirLen.xyz);
        float tanH = P.atm.z;
        float b0   = max(2.4 * r0, 5.0);
        float b1   = max(2.6 * (r0 + tanH * lenM * 1.28), 14.0);

        vec3 upRef = abs(ax.z) < 0.9 ? vec3(0.0, 0.0, 1.0) : vec3(1.0, 0.0, 0.0);
        vec3 u = normalize(cross(ax, upRef));
        vec3 v = cross(ax, u);

        vec2 mn, mx;
        if (!projectConeQuad(p0 - ax * 1.2, p0 + ax * lenM, u, v, b0, b1, tanHalfY, mn, mx))
        {
            cullVert();
            return;
        }
        vec2 ndc = mix(mn, mx, 0.5 * corner + 0.5);
        gl_Position = vec4(ndc, 0.0, 1.0);
        vLocal = corner;
        vColor = vec4(0.0);
        vMeta  = vec4(float(pi), 0.0, 0.0, 0.0);
        return;
    }

    if (mode == 3)
    {
        // ── Mode 3: Near-field plume shear particles + pad flame-diverter + 3D acoustic launch ripples ──
        uint id = uint(gl_InstanceIndex);
        uint pi = id / kPlumeParticlesPerStage;
        uint si = id - pi * kPlumeParticlesPerStage;
        if (pi >= uint(pc.params.y + 0.5) || pi >= kMaxOrbitalPlumes) { cullVert(); return; }

        GpuOrbitalPlume P = ofx.plumes[pi];
        float lenM = P.dirLen.w;
        float inten = P.coreCol.a;
        if (lenM <= 0.5 || inten <= 1e-4) { cullVert(); return; }

        float simT   = pc.params.w;
        float r0     = P.posR0.w;
        vec3  p0     = P.posR0.xyz;
        vec3  ax     = normalize(P.dirLen.xyz);
        float pAtm   = P.atm.x;
        float altM   = P.atm.y;
        float tanH   = P.atm.z;
        float soot   = P.atm.w;
        float gEff   = P.padUpDiv.w;
        uint  seed   = floatBitsToUint(P.padDir.w);

        // ── Family C (si in [960, 968)): 8 Expanding 3D Hemispherical Acoustic Shockwave Shells (Shot 4!) ──
        if (si >= 960u)
        {
            if (gEff <= 0.01) { cullVert(); return; }
            uint wi = si - 960u; // 0..7
            // Speed of sound c_s = 340 m/s, 8 staggered waves over 0.88 s period -> new ripple every 0.11 s!
            const float kPeriod = 0.88;
            float ph = fract(simT / kPeriod + float(wi) * 0.125);
            float R  = 12.0 + ph * (340.0 * kPeriod); // 12 m -> 311 m
            // Origin sits between the launch mount impingement zone and the engine exit plane
            vec3 padPos = P.padPosH.xyz;
            vec3 padUp  = normalize(P.padUpDiv.xyz);
            float hOrigin = min(max(P.padPosH.w * 0.45, 6.0), 40.0);
            vec3 center = padPos + padUp * hOrigin;

            vec3 uR = normalize(P.padDir.xyz);
            vec3 vR = cross(padUp, uR);
            float bR = R + 8.0;
            vec2 mn, mx;
            if (!projectConeQuad(center - padUp * 6.0, center + padUp * bR, uR, vR, bR, bR, tanHalfY, mn, mx))
            {
                cullVert();
                return;
            }
            vec2 ndc = mix(mn, mx, 0.5 * corner + 0.5);
            gl_Position = vec4(ndc, 0.0, 1.0);
            vLocal = corner;
            vColor = vec4(center, R); // passed to frag for exact 3D ray-sphere acoustic shell intersection
            vMeta  = vec4(float(pi), ph, gEff, 2.0); // shapeKind 2 = 3D acoustic shell
            return;
        }

        // Pad ground-effect & flame-diverter families only active near ground
        if (si >= 512u && gEff <= 0.01) { cullVert(); return; }

        vec3 h0 = ofxRnd(si, seed, 0x3141u);
        vec3 h1 = ofxRnd(si, seed, 0x5926u);
        vec3 h2 = ofxRnd(si, seed, 0x5358u);

        vec3 pEnu;
        vec3 vFlow;
        float physLen;
        float physWid;
        vec3 rad;
        float alpha = 0.0;
        float shapeKind = 0.0; // 0 = organic cloud/gas wisp puff, 1 = crisp motion-stretched spark/filament

        if (si < 512u)
        {
            // ── Family A: Near-field plume shear-layer, skirt-transition wisps & sparks/ice filaments ──
            vec3 upRef = abs(ax.z) < 0.9 ? vec3(0.0, 0.0, 1.0) : vec3(1.0, 0.0, 0.0);
            vec3 uB = normalize(cross(ax, upRef));
            vec3 vB = cross(ax, uB);

            float seaW = smoothstep(0.06, 0.40, pAtm);
            float vacW = smoothstep(85000.0, 170000.0, altM);
            float hiW  = clamp(1.0 - seaW - vacW, 0.0, 1.0);

            bool isSpark = (h2.x > 0.62);
            float life = mix(0.22, 0.68, h0.y) * (1.0 + 0.55 * vacW);
            float f = fract(simT / life + h0.x);

            // Concentrate strongly near the nozzle skirt (z = 0..0.4 lenM) to smooth out skirt & clip transitions!
            float zMax = lenM * (isSpark ? 1.15 : 1.45);
            float z = zMax * pow(f, isSpark ? 1.12 : 1.32);

            // Clip particles above the pad ground plane when near liftoff
            if (P.padPosH.w >= 0.0 && z > P.padPosH.w + 4.0) { cullVert(); return; }

            float ang = 6.2831853 * h0.z + (h1.x - 0.5) * 1.4 * f;
            float rc = r0 + tanH * z * (0.95 + 0.25 * (hiW + vacW));
            // Place particles along the shear boundary & outer skirt edge so they soften the plume silhouette
            float uRad = isSpark ? mix(0.35, 1.18, pow(h1.y, 0.7)) : mix(0.68, 1.38, pow(h1.y, 0.65));
            float swirl = (h1.z - 0.5) * 0.22 * rc * sin(f * 6.2831853 + h2.y * 6.28);
            vec3 radDir = cos(ang) * uB + sin(ang) * vB;
            vec3 tanDir = -sin(ang) * uB + cos(ang) * vB;

            pEnu = p0 + ax * z + radDir * (rc * uRad) + tanDir * swirl;
            vFlow = normalize(ax + radDir * (tanH * uRad * 1.05));

            // Fade particles out smoothly if camera is practically touching them (Shot 3 end-on cleanliness)
            float camDist = length(pEnu);
            float nearEyeFade = smoothstep(4.0, 22.0, camDist);
            float fade = smoothstep(0.0, 0.07, f) * (1.0 - smoothstep(0.55, 1.0, f)) * nearEyeFade;
            if (isSpark)
            {
                // Fast fine fiery sparks (atm) or delicate supersonic ice micro-filaments (vacuum)
                shapeKind = 1.0;
                physWid = mix(0.06, 0.16, h2.y) * max(r0 * 0.22, 0.35) * (1.0 + 0.9 * f * (hiW + vacW));
                physLen = physWid * mix(4.5, 12.0, h2.z) * (1.0 + 0.6 * vacW);
                vec3 sparkAtm = mix(vec3(1.0, 0.78, 0.48), vec3(1.0, 0.50, 0.14), soot);
                vec3 sparkHi  = mix(vec3(1.0, 0.72, 0.56), vec3(0.80, 0.84, 1.0), h2.y);
                vec3 sparkVac = vec3(0.62, 0.86, 1.0);
                vec3 col = sparkAtm * seaW + sparkHi * hiW + sparkVac * vacW;
                rad = col * (inten * fade * mix(0.65, 0.28, vacW) * (0.5 + 0.8 * h2.z));
            }
            else
            {
                // Silky fine shear-layer gas micro-wisps smoothing the skirt & plume boundary (never big white ovals!)
                shapeKind = 0.0;
                float baseSz = max(r0 * 0.34, 0.75) * mix(0.65, 1.65, h2.y);
                physWid = baseSz * (0.55 + 1.45 * pow(f, 0.85)) * (1.0 + 0.65 * (hiW + vacW));
                physLen = physWid * mix(1.4, 2.8, h2.z);
                vec3 col = mix(P.coreCol.rgb, P.outerCol.rgb, clamp(0.45 + 0.55 * f, 0.0, 1.0));
                float gainW = mix(0.075, 0.042, vacW) * (1.0 - 0.30 * seaW);
                rad = col * (inten * fade * gainW);
            }
        }
        else
        {
            // ── Family B (si in [512, 960)): Pad Ground-Effect, Twin Flame-Diverter Jets, Deluge Steam & Embers ──
            vec3 padPos = P.padPosH.xyz;
            vec3 padUp  = normalize(P.padUpDiv.xyz);
            vec3 padX   = normalize(P.padDir.xyz);         // flame trench primary axis (+X / -X, perp to catch tower!)
            vec3 padY   = normalize(cross(padUp, padX));   // +Y away from catch tower (tower sits at -32 m on -Y)
            float hPad  = max(P.padPosH.w, 1.0);

            if (si < 672u)
            {
                // ── B1 (160 particles): Twin High-Speed Flame-Diverter Exhaust Jets blasting out +/- padX ──
                float side = (si % 2u == 0u) ? 1.0 : -1.0;
                float life = mix(0.65, 1.45, h0.y);
                float f = fract(simT / life + h0.x);

                // Fan out +/- 24 deg horizontally from trench axis, biased slightly toward +padY (away from tower)
                float fanAng = (h0.z - 0.5) * 0.78;
                vec3 jetDir = normalize(padX * (side * cos(fanAng)) + padY * (sin(fanAng) + 0.16));
                float distOut = 9.0 + f * mix(90.0, 210.0, h1.x);
                // Buoyant upward curl at the outer ends as hot gas expands and rises off the concrete pad
                float curlUp = 1.8 + 3.5 * h1.y + pow(f, 2.0) * mix(20.0, 52.0, h1.z);
                float latJit = (h2.x - 0.5) * (4.0 + 18.0 * f);

                pEnu = padPos + jetDir * distOut + padUp * curlUp + cross(padUp, jetDir) * latJit;
                vFlow = normalize(jetDir + padUp * (0.12 + 0.55 * f));

                shapeKind = 0.0;
                float grow = mix(8.0, 30.0, pow(f, 0.78)) * mix(0.8, 1.45, h2.y);
                physWid = grow;
                physLen = grow * mix(1.45, 2.10, 1.0 - f * 0.4);

                // Fiery rich orange-amber throat -> warm billowing backlit cream/apricot steam (pure additive: zero dark smudges!)
                vec3 fiery = mix(vec3(1.0, 0.72, 0.30), vec3(1.0, 0.38, 0.08), smoothstep(0.0, 0.42, f));
                vec3 steam = mix(vec3(0.96, 0.62, 0.32), vec3(0.84, 0.78, 0.72), smoothstep(0.35, 0.88, f));
                vec3 col = mix(fiery, steam, smoothstep(0.18, 0.62, f));
                float fade = smoothstep(0.0, 0.08, f) * (1.0 - smoothstep(0.55, 1.0, f));
                float nearFire = 1.0 + 1.15 * exp(-f * 4.5);
                rad = col * (inten * gEff * fade * nearFire * 0.14);
                alpha = 0.0;
            }
            else if (si < 832u)
            {
                // ── B2 (160 particles): 360-deg Ground-Effect Deluge Steam & Dust Rollout Ring ──
                float life = mix(1.2, 2.5, h0.y);
                float f = fract(simT / life + h0.x);
                float az = 6.2831853 * h0.z;
                vec3 rDir = cos(az) * padX + sin(az) * padY;

                float distOut = 12.0 + pow(f, 0.76) * mix(70.0, 175.0, h1.x);
                // Toroidal vortex rollout hugging the ground then curling upward
                float liftH = 2.0 + 6.0 * h1.y + pow(f, 1.60) * mix(16.0, 44.0, h1.z);
                pEnu = padPos + rDir * distOut + padUp * liftH;
                vFlow = normalize(rDir + padUp * (0.15 + 0.35 * f));

                shapeKind = 0.0;
                float sz = mix(9.5, 34.0, pow(f, 0.80)) * mix(0.8, 1.4, h2.y);
                physWid = sz;
                physLen = sz * mix(1.10, 1.40, h2.z);

                // Inner face richly fire-lit orange-amber, outer billowing deluge steam warm twilight cream (pure additive!)
                float fireLit = exp(-distOut / 55.0);
                vec3 steamCol = mix(vec3(0.78, 0.74, 0.70), vec3(1.0, 0.50, 0.16), clamp(fireLit * 1.1, 0.0, 1.0));
                float fade = smoothstep(0.0, 0.12, f) * (1.0 - smoothstep(0.55, 1.0, f));
                rad = steamCol * (inten * gEff * fade * (0.070 + 0.14 * fireLit));
                alpha = 0.0;
            }
            else
            {
                // ── B3 (128 particles): Ballistic Incandescent Pad Sparks, Embers & Concrete Debris ──
                float life = mix(0.55, 1.45, h0.y);
                float f = fract(simT / life + h0.x);
                float tBall = f * life;

                // Launch outward mostly along flame-diverter lanes + radial scatter
                bool inTrench = (h2.x < 0.65);
                float az = inTrench ? ((si % 2u == 0u ? 0.0 : 3.14159265) + (h0.z - 0.5) * 1.1) : (6.2831853 * h0.z);
                vec3 hDir = cos(az) * padX + sin(az) * padY;
                float vH = mix(42.0, 135.0, h1.x);
                float vU = mix(8.0, 44.0, h1.y);
                vec3 vel0 = hDir * vH + padUp * vU;

                vec3 disp = vel0 * tBall - padUp * (4.9 * tBall * tBall);
                if (dot(disp, padUp) < -2.0) { cullVert(); return; }
                pEnu = padPos + hDir * (7.0 + 5.0 * h1.z) + padUp * 2.5 + disp;
                vFlow = normalize(vel0 - padUp * (9.8 * tBall));

                shapeKind = 1.0;
                physWid = mix(0.14, 0.34, h2.y);
                physLen = physWid * mix(6.0, 15.0, h2.z);

                vec3 sparkCol = mix(vec3(1.0, 0.90, 0.58), vec3(1.0, 0.36, 0.06), f);
                float fade = smoothstep(0.0, 0.04, f) * (1.0 - smoothstep(0.60, 1.0, f));
                rad = sparkCol * (inten * gEff * fade * (1.45 + 1.2 * h2.z));
                alpha = 0.0;
            }
        }

        float distM = length(pEnu);
        if (distM < 1.0) { cullVert(); return; }

        vec2 ndc;
        float fwd;
        if (!projectEnu(pEnu, tanHalfY, ndc, fwd)) { cullVert(); return; }
        if (abs(ndc.x) > 1.35 || abs(ndc.y) > 1.35) { cullVert(); return; }

        float pxPerM = (0.5 * pc.screenH) / (fwd * tanHalfY);
        float minPx  = (shapeKind > 0.5) ? 1.8 : 3.0;
        float maxPx  = (shapeKind > 0.5) ? 64.0 : 280.0;
        float drawW  = clamp(physLen * pxPerM, minPx, maxPx);
        float drawH  = clamp(physWid * pxPerM, minPx, maxPx);

        // Project 3D velocity axis to screen space so motion streaks align cleanly with flow
        vec2 ndcTip;
        float fwdTip;
        vec2 screenDir = vec2(1.0, 0.0);
        if (projectEnu(pEnu + vFlow * max(physLen * 0.5, 1.0), tanHalfY, ndcTip, fwdTip))
        {
            vec2 dPx = (ndcTip - ndc) * vec2(pc.screenW, pc.screenH);
            float dl = length(dPx);
            if (dl > 1e-3) screenDir = dPx / dl;
        }
        // Subtle random roll for billowing cloud puffs so they look organic
        if (shapeKind < 0.5)
        {
            float roll = (h2.z - 0.5) * 1.2;
            float cr = cos(roll), sr = sin(roll);
            screenDir = vec2(cr * screenDir.x - sr * screenDir.y, sr * screenDir.x + cr * screenDir.y);
        }
        vec2 screenPerp = vec2(-screenDir.y, screenDir.x);

        vec2 pxOff = screenDir * (corner.x * (0.5 * drawW + 1.0)) + screenPerp * (corner.y * (0.5 * drawH + 1.0));
        vec2 ndcOff = vec2(pxOff.x * (2.0 / max(pc.screenW, 1.0)), pxOff.y * (2.0 / max(pc.screenH, 1.0)));

        float zDepth = sceneDepthFromDistance(distM);
        gl_Position = vec4(ndc + ndcOff, zDepth, 1.0);
        vLocal = corner;
        vColor = vec4(rad, alpha);
        vMeta  = vec4(drawW, drawH, distM, shapeKind);
        return;
    }

    // ── Mode 1: Procedural instanced ballistic tumbling & glittering collision micro-debris ──
    uint id = uint(gl_InstanceIndex);
    uint ci = id / kOrbitalShardsPerColl;
    uint si = id - ci * kOrbitalShardsPerColl;
    if (ci >= uint(pc.params.y + 0.5) || ci >= kMaxOrbitalColls) { cullVert(); return; }

    GpuOrbitalColl C = ofx.colls[ci];
    float age = C.posAge.w;
    float fadeOut = C.ampSeed.z;
    if (age <= 1e-4 || fadeOut <= 1e-4) { cullVert(); return; }

    uint seed = floatBitsToUint(C.ampSeed.w);
    vec3 h0 = ofxRnd(si, seed, 0x1357u);
    vec3 h1 = ofxRnd(si, seed, 0x2468u);
    vec3 h2 = ofxRnd(si, seed, 0x9ABCu);
    vec3 h3 = ofxRnd(si, seed, 0xDEF1u);

    // Orthonormal basis aligned with collision relative-velocity stream axis uDir
    vec3 uAx = normalize(C.uDirSv.xyz);
    vec3 refV = abs(uAx.z) < 0.9 ? vec3(0.0, 0.0, 1.0) : vec3(1.0, 0.0, 0.0);
    vec3 t1  = normalize(cross(uAx, refV));
    vec3 t2  = cross(uAx, t1);

    // Box-Muller approximate Gaussian samples (clamped to +-3 sigma)
    float g1 = clamp(sqrt(-2.0 * log(max(h0.x, 1e-5))) * cos(6.2831853 * h0.y), -3.0, 3.0);
    float g2 = clamp(sqrt(-2.0 * log(max(h0.z, 1e-5))) * sin(6.2831853 * h1.x), -3.0, 3.0);
    float g3 = clamp(sqrt(-2.0 * log(max(h1.y, 1e-5))) * cos(6.2831853 * h1.z), -3.0, 3.0);

    // Assign shard to Stream 0, Stream 1, or isotropic contact-zone core matching DustJet momentum
    float w0 = C.st0.x;
    float w1 = C.st1.x;
    float pick = h2.x;
    vec3 vKick;
    float svCore = C.uDirSv.w;
    if (pick < w0 && w0 > 1e-4)
    {
        float vAlong = C.st0.y + g1 * C.st0.z;
        float vPerp  = length(vec2(abs(vAlong) * C.st0.w, 0.28 * svCore));
        vKick = uAx * vAlong + (t1 * g2 + t2 * g3) * (0.55 * vPerp);
    }
    else if (pick < w0 + w1 && w1 > 1e-4)
    {
        float vAlong = C.st1.y + g1 * C.st1.z;
        float vPerp  = length(vec2(abs(vAlong) * C.st1.w, 0.28 * svCore));
        vKick = uAx * vAlong + (t1 * g2 + t2 * g3) * (0.55 * vPerp);
    }
    else
    {
        // Isotropic core + slow tumbling structural chunks lingering near CoM
        float slowMul = (h2.y < 0.35) ? (0.18 + 0.35 * h2.z) : 1.0;
        vKick = (uAx * g1 + t1 * g2 + t2 * g3) * (0.62 * svCore * slowMul);
    }

    // Subtle 2nd-order Clohessy-Wiltshire orbital curl so shards stay locked to CW dust over 10-60 s
    vec3 R  = C.cwAxis.xyz;
    vec3 S0 = C.alongLit.xyz;
    float nM = C.cwAxis.w;
    float vR = dot(vKick, R);
    float vS = dot(vKick, S0);
    // CW leading 2nd-order acceleration: a_R = 2 n v_S, a_S = -2 n v_R
    vec3 cwDrift = (R * (nM * vS) - S0 * (nM * vR)) * (age * age);

    // Initial offset on parent hull (~parentRadiusM) so at age -> 0 cloud starts at real satellite size!
    vec3 initOff = normalize(vec3(g1, g2, g3) + vec3(1e-4)) * (C.ampSeed.y * pow(h3.x, 0.5));
    vec3 pEnu = C.posAge.xyz + initOff + vKick * age + cwDrift;

    float distM = length(pEnu);
    if (distM < 0.5) { cullVert(); return; }

    vec2 ndc;
    float fwd;
    if (!projectEnu(pEnu, tanHalfY, ndc, fwd)) { cullVert(); return; }
    if (abs(ndc.x) > 1.08 || abs(ndc.y) > 1.08) { cullVert(); return; }

    // Physical shard dimensions: power-law from 8 cm glitter foil flecks up to 1.8 m structural panels
    float szU = h3.y;
    bool isChunk = (szU > 0.78);
    float physLen = isChunk ? mix(0.55, 1.85, (szU - 0.78) / 0.22) : mix(0.08, 0.48, pow(szU / 0.78, 1.4));
    float aspectR = isChunk ? mix(1.2, 3.6, h3.z) : mix(1.0, 2.4, h3.z);
    float physWid = physLen / aspectR;

    // 3D tumbling orientation: deterministic axis + spin rate (3..26 rad/s)
    vec3 spinAx = normalize(vec3(h2.y - 0.5, h2.z - 0.5, h3.x - 0.5) + vec3(0.0, 0.0, 1e-4));
    vec3 refN   = abs(spinAx.z) < 0.9 ? vec3(0.0, 0.0, 1.0) : vec3(1.0, 0.0, 0.0);
    vec3 bA     = normalize(cross(spinAx, refN));
    vec3 bB     = cross(spinAx, bA);
    float omega = isChunk ? mix(2.5, 11.5, h1.x) : mix(6.0, 26.0, h1.x);
    float ph    = 6.2831853 * h1.y + omega * age;
    vec3 nFacet = cos(ph) * bA + sin(ph) * bB;

    // Apparent foreshortened width as flat chunk tumbles
    vec3 viewDir = pEnu / distM; // eye -> shard
    float faceVis = mix(0.28, 1.0, abs(dot(nFacet, viewDir)));

    float pxPerM = (0.5 * pc.screenH) / (fwd * tanHalfY);
    float rawW = physLen * pxPerM;
    float rawH = physWid * faceVis * pxPerM;

    // Material tint: brushed aluminum/white MLI, gold Kapton foil, dark blue solar silicon
    float matPick = fract(h0.x * 7.31 + h2.z * 3.17);
    vec3 albedo;
    float specBase;
    float gloss;
    if (matPick < 0.45) {
        albedo = vec3(0.92, 0.94, 0.98); specBase = 2.0; gloss = 90.0;  // silver/white MLI & hull
    } else if (matPick < 0.72) {
        albedo = vec3(1.00, 0.78, 0.34); specBase = 3.0; gloss = 120.0; // gold Kapton foil (strong glitter!)
    } else {
        albedo = vec3(0.36, 0.48, 0.78); specBase = 4.0; gloss = 160.0; // solar panel silicon (razor mirror glint!)
    }

    // Solar illumination + sharp specular glitter glint as tumbling normal crosses sun-eye half vector
    vec3 sunDir = normalize(pc.sunDirExp.xyz);
    vec3 H = normalize(sunDir - viewDir);
    float ndl = abs(dot(nFacet, sunDir));
    float ndh = abs(dot(nFacet, H));
    float lit = C.alongLit.w;

    float diffuse = (0.15 + 0.85 * ndl) * lit;
    // Mirror-like glitter flash: narrow lobe producing dazzling brief star-like sparkles while rotating!
    float glint      = pow(ndh, gloss) * (specBase * 45.0) * lit;
    float glintBroad = pow(ndh, 16.0) * (specBase * 1.8) * lit;

    // Prompt impact flash illumination on shards near the hot fireball during the first ~0.35 s
    float flashFalloff = 1.0 / (1.0 + 0.001 * dot(vKick * age, vKick * age));
    vec3 hotLight = C.flashCol.rgb * (C.flashCol.w * flashFalloff * 3.0);

    vec3 surfRad = albedo * diffuse + vec3(1.0, 0.98, 0.94) * (glint + glintBroad) + albedo * hotLight;

    float glintStrength = clamp(glint * 0.06, 0.0, 1.0);
    float minPx = mix(isChunk ? 1.85 : 1.45, 3.4, glintStrength);
    float drawW = max(rawW, minPx);
    float drawH = max(rawH, minPx);
    float covPhys = clamp((rawW * rawH) / max(drawW * drawH, 1e-4), 0.0, 1.0);
    float resMix  = smoothstep(0.6, 2.2, rawW);
    float ptScale = mix(min(covPhys * 1600.0, 1.0), 1.0, resMix);
    ptScale = max(ptScale, glintStrength * min(covPhys * 12000.0, 1.0));

    vec3 rad = surfRad * (C.ampSeed.x * fadeOut * ptScale);
    float lum = dot(rad, vec3(0.2126, 0.7152, 0.0722));
    if (lum < 2e-4) { cullVert(); return; }

    // Rotate quad on screen following shard's projected spin angle
    float rotAng = 6.2831853 * h0.z + omega * 0.65 * age;
    float cs = cos(rotAng), sn = sin(rotAng);
    vec2 pxOff = vec2(corner.x * (0.5 * drawW + 0.75), corner.y * (0.5 * drawH + 0.75));
    vec2 rotPx = vec2(cs * pxOff.x - sn * pxOff.y, sn * pxOff.x + cs * pxOff.y);
    vec2 ndcOff = vec2(rotPx.x * (2.0 / max(pc.screenW, 1.0)), rotPx.y * (2.0 / max(pc.screenH, 1.0)));

    float zDepth = sceneDepthFromDistance(distM);
    gl_Position = vec4(ndc + ndcOff, zDepth, 1.0);

    float alpha = mix(clamp(covPhys * 0.4, 0.0, 0.35), clamp(fadeOut * 0.92, 0.0, 0.92), resMix);
    vLocal = corner;
    vColor = vec4(rad, alpha);
    vMeta  = vec4(drawW, drawH, distM, isChunk ? 1.0 : 0.0);
}
