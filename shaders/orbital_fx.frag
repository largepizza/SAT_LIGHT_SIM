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

// Reconstruct world ENU unit ray from gl_FragCoord.xy
vec3 pixelRayEnu(out vec2 uv)
{
    uv = gl_FragCoord.xy / vec2(max(pc.screenW, 1.0), max(pc.screenH, 1.0));
    vec2 ndc = uv * 2.0 - 1.0;
    float tanHalfY = tan(0.5 * pc.fovYRad);
    vec3 dirCam = normalize(vec3(ndc.x * tanHalfY * pc.aspect, -ndc.y * tanHalfY, -1.0));
    return normalize(transpose(mat3(pc.skyView)) * dirCam);
}

// Analytic ray intersection with a truncated envelope cone using camera-closest-approach
// origin shift (tRef = dot(p0, dir)) so there is ZERO float32 catastrophic cancellation
// even when the ship is 400-1000 km away and r0 is only ~0.2-4 m!
bool intersectTruncatedCone(vec3 dir, vec3 p0, vec3 ax, float r0, float tanEnv, float lenM,
                            out float tNear, out float tFar)
{
    float tRef = max(dot(p0, dir), 0.0);
    vec3 oLocal = dir * tRef - p0;

    float zApex = r0 / max(tanEnv, 1e-4);
    vec3 co = oLocal + ax * zApex;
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
            // A > 0 (ray steeper than cone wall): forward nappe is z_apex_coord >= 0.0 (NOT zApex, which is z=0 base!).
            float zLo = cv + lo * dv;
            float zHi = cv + hi * dv;
            if (dv > 0.0 && zHi >= 0.0) { u0 = hi; u1 = 1e30; }
            else if (dv < 0.0 && zLo >= 0.0) { u0 = -1e30; u1 = lo; }
            else if (zHi >= 0.0) { u0 = hi; u1 = 1e30; }
            else if (zLo >= 0.0) { u0 = -1e30; u1 = lo; }
            else return false;
        }
    }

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
        // ── Mode 0: Sharp analytical Starship orbital vent cone from point skirt relief port ──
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

        vec2 uv;
        vec3 dir = pixelRayEnu(uv);

        float tanEnv = 2.5 * tanH;
        float r0Env  = max(2.5 * r0, 0.45);
        float tNear, tFar;
        if (!intersectTruncatedCone(dir, p0, ax, r0Env, tanEnv, lenM, tNear, tFar))
            discard;

        tFar = min(tFar, tNear + lenM * 2.5);

        if (pc.params.z > 0.5)
        {
            float dScene = texture(sceneDepthTex, uv).r;
            if (dScene > 0.0 && dScene < tNear) discard;
            if (dScene > 0.0 && dScene < tFar)  tFar = dScene;
            if (tFar <= tNear + 1e-3) discard;
        }

        // Write exact front-surface logarithmic depth so hardware LESS test clips razor-sharp
        // against Starship's 4x MSAA 3D hull without cutting the hull.
        gl_FragDepth = sceneDepthFromDistance(tNear);

        vec3 upRef = abs(ax.z) < 0.9 ? vec3(0.0, 0.0, 1.0) : vec3(1.0, 0.0, 0.0);
        vec3 uB = normalize(cross(ax, upRef));
        vec3 vB = cross(ax, uB);

        float tRef = max(dot(p0, dir), 0.0);
        vec3 oLocal = dir * tRef - p0;
        const int kSteps = 28;
        float dt = (tFar - tNear) / float(kSteps);
        float tau = 0.0;
        float throatGlow = 0.0;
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
            // Crisp conical profile emerging tightly from the skirt relief port + subtle supersonic striations
            float ang = atan(dot(perp, vB), dot(perp, uB));
            float stria = 1.0 + 0.14 * sin(5.0 * ang + 1.1) * exp(-z / 35.0);
            float radProf = exp(-0.62 * u2) * smoothstep(6.25, 3.4, u2) * stria;
            // Tight entrance right at the skirt relief nozzle (0.35 m) + smooth far handoff
            float zIn   = smoothstep(0.0, 0.35, z);
            float zFade = 1.0 - smoothstep(fadeStart, lenM, z);
            float rho   = (fluxScale / (2.0 * PI * max(rc * rc, 1e-4))) * radProf * zIn * zFade;
            tau += rho * dt;
            // Condensed sunlit ice-crystal relief core near the aft skirt port (z < 65 m) so the pinpoint
            // relief jet reads unmistakably even when launches.orbit_vent is dialed low (e.g. 0.04x in Shot 7).
            float zCore = exp(-z / 30.0) * smoothstep(0.0, 0.20, z);
            throatGlow += (zCore * exp(-1.15 * u2) / max(rc, 0.18)) * dt;
        }
        if (tau < 1e-5 && throatGlow < 1e-4) discard;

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
        float att = (1.0 - exp(-tau)) / max(tau, 1e-7);
        vec3 L = V.colLit.rgb * (V.colLit.a * tau * att * 1.45) * (phI + msI * msCI);
        // Add crisp sunlit condensed relief-valve core jet emerging directly from the pinpoint aft skirt port
        float coreSat = (1.0 - exp(-throatGlow * 1.45)) * V.colLit.a;
        vec3 coreIce = vec3(0.76, 0.90, 1.0) * (coreSat * (0.65 / max(expo, 0.25)));
        L += coreIce;

        vec3 disp = skyAgX(L * expo);
        // Purely additive scatter (alpha = 0) so the crisp vent cone NEVER punches a dark hole in the
        // sunlit blue volumetric plume behind it (issue_20261216_183909 Shot 7).
        outColor = vec4(disp, 0.0);
        return;
    }

    if (mode == 2)
    {
        // ── Mode 2: Analytical Air-Pressure-Responsive Rocket Plume Cone + Mach Shock Diamonds ──
        uint pi = uint(vMeta.x + 0.5);
        GpuOrbitalPlume P = ofx.plumes[pi];
        vec3  p0     = P.posR0.xyz;
        float r0     = P.posR0.w;
        vec3  ax     = normalize(P.dirLen.xyz);
        float lenM   = P.dirLen.w;
        float pAtm   = P.atm.x;
        float altM   = P.atm.y;
        float tanH   = P.atm.z;
        float soot   = P.atm.w;
        float inten  = P.coreCol.a;
        float engN   = P.outerCol.a;
        float simT   = pc.params.w;

        vec2 uv;
        vec3 dir = pixelRayEnu(uv);

        float tanEnv = max(2.25 * tanH, 0.28);
        float r0Env  = max(2.2 * r0, 1.8);
        float tNear, tFar;
        if (!intersectTruncatedCone(dir, p0, ax, r0Env, tanEnv, lenM, tNear, tFar))
            discard;

        tFar = min(tFar, tNear + lenM * 2.2);

        if (pc.params.z > 0.5)
        {
            float dScene = texture(sceneDepthTex, uv).r;
            if (dScene > 0.0 && dScene < tNear) discard;
            if (dScene > 0.0 && dScene < tFar)  tFar = dScene;
            if (tFar <= tNear + 1e-3) discard;
        }

        // Clip cleanly at the pad ground plane when burning near liftoff / landing
        bool hasPad = (P.padPosH.w >= 0.0);
        vec3 padPos = P.padPosH.xyz;
        vec3 padUp  = hasPad ? normalize(P.padUpDiv.xyz) : vec3(0.0, 0.0, 1.0);
        if (hasPad)
        {
            float dnP = dot(dir, padUp);
            float hEye = dot(-padPos, padUp);
            if (abs(dnP) > 1e-5)
            {
                float tGnd = -(hEye + 1.5) / dnP;
                if (dnP < 0.0) tFar = min(tFar, tGnd);
                else tNear = max(tNear, tGnd);
                if (tFar <= tNear + 1e-3) discard;
            }
        }

        gl_FragDepth = sceneDepthFromDistance(tNear);

        vec3 upRef = abs(ax.z) < 0.9 ? vec3(0.0, 0.0, 1.0) : vec3(1.0, 0.0, 0.0);
        vec3 uB = normalize(cross(ax, upRef));
        vec3 vB = cross(ax, uB);

        // Smooth air-pressure regime weights: sea-level Mach diamonds -> high-alt barrel shock -> vacuum Prandtl-Meyer bell
        float seaW = smoothstep(0.06, 0.40, pAtm);
        float vacW = smoothstep(85000.0, 170000.0, altM);
        float hiW  = clamp(1.0 - seaW - vacW, 0.0, 1.0);

        float lamSea = max(2.05 * (2.0 * r0), 4.0);
        float D = 2.0 * r0;

        // End-on translucency when camera looks straight up into the nozzles (Shot 3 at 22.8 m)
        float endOnFade = mix(1.0, 0.14, smoothstep(0.55, 0.94, abs(dot(dir, ax))));
        float nozzleFreq = clamp(engN, 3.0, 12.0);
        if (engN > 15.0) nozzleFreq = 12.0; // outer ring azimuthal streaks on 33-engine Super Heavy

        vec3 coreCol  = P.coreCol.rgb;
        vec3 outerCol = P.outerCol.rgb;
        vec3 shockCol = mix(vec3(0.88, 0.84, 1.00), vec3(1.00, 0.94, 0.78), soot);

        float tRef = max(dot(p0, dir), 0.0);
        vec3 oLocal = dir * tRef - p0;
        const int kSteps = 32;
        float dt = (tFar - tNear) / float(kSteps);
        vec3 accum = vec3(0.0);

        for (int s = 0; s < kSteps; ++s)
        {
            float t = tNear + (float(s) + 0.5) * dt;
            vec3 q = oLocal + dir * (t - tRef);
            float z = dot(q, ax);
            if (z < 0.0 || z > lenM) continue;

            float nearCam = smoothstep(3.5, 16.0, t);
            vec3 perp = q - ax * z;
            float r = length(perp);
            float ang = atan(dot(perp, vB), dot(perp, uB));

            // Air-pressure-responsive plume boundary radius rc(z)
            float breath = 1.0 + 0.16 * sin(6.2831853 * z / lamSea) * exp(-z / (4.2 * lamSea));
            float rcSea = r0 * breath + tanH * z;
            float rcHi  = r0 + tanH * z * (0.86 + 0.36 * smoothstep(0.0, 0.35 * lenM, z));
            float rcVac = r0 + tanH * z * (1.05 + 0.28 * smoothstep(0.0, 0.25 * lenM, z));
            float rc = rcSea * seaW + rcHi * hiW + rcVac * vacW;

            float u = r / max(rc, 0.1);
            if (u > 2.2) continue;
            float envCut = smoothstep(2.2, 1.35, u);

            // High-speed axial flow turbulence
            float phT = z * (0.35 / max(r0, 1.0)) - simT * 26.0;
            float turb = 0.5 + 0.5 * sin(phT + 2.1 * sin(ang * 3.0 + phT * 0.33) + 1.3 * cos(ang * 5.0 - z * 0.14));

            float zIn  = smoothstep(0.0, 0.45, z);
            float zOut = 1.0 - smoothstep(0.55 * lenM, lenM, z);

            // 1) Incandescent nozzle throat core with multi-nozzle exit streaks
            float nozStreaks = 0.5 + 0.5 * cos(nozzleFreq * ang + 0.3 * sin(z * 0.25));
            float throat = exp(-z / (2.8 * r0)) * exp(-u * u * 2.1) * (0.76 + 0.24 * nozStreaks);

            vec3 em = vec3(0.0);

            // 2) Sea-level / tropospheric collimated Mach shock diamond train (Shot 4!)
            if (seaW > 1e-3)
            {
                // Tighter shock-diamond spacing (~1.35 * D = ~11.6 m for Super Heavy) so 3-4 vivid diamonds show
                // even above the 25 m OLM launch table at T+5 s!
                float lamD = max(1.35 * D, 3.2);
                float phD = z / lamD;
                float cell = fract(phD) - 0.5;
                // Crisp X-shaped oblique shock diamonds + brilliant compression nodes
                float diamond = exp(-pow(abs(cell) * 2.5 + u * 0.90, 2.0) * 3.8) * exp(-z / (5.5 * lamD));
                float apex    = pow(max(0.0, cos(3.14159265 * (phD - 0.5))), 10.0) * exp(-u * u * 6.0) * exp(-z / (6.0 * lamD));
                float coreJet = exp(-u * u * 2.5) * exp(-z / (0.60 * lenM));
                float shear   = exp(-pow((u - 0.88) / 0.30, 2.0)) * exp(-z / (0.80 * lenM)) * (0.62 + 0.42 * turb);

                vec3 seaEm = coreCol * (throat * 1.45 + coreJet * 0.32)
                           + shockCol * (diamond * 1.65 + apex * 2.85)
                           + outerCol * (shear * 0.58);
                em += seaEm * seaW;
            }

            // 3) High-altitude ascent under-expanded barrel shock + Mach disc + peach-violet mantle (Shots 1-3 at 67.6 km!)
            if (hiW > 1e-3)
            {
                // Luminous curved barrel shock boundary shell with dramatic hollow interior contrast!
                float barrelRim = exp(-pow((u - 0.82) / 0.17, 2.0)) * exp(-z / (0.45 * lenM)) * (0.78 + 0.26 * turb);
                // Crisp primary & secondary Mach shock discs inside the hollow barrel
                float disc1 = exp(-pow((z - 0.11 * lenM) / (0.026 * lenM), 2.0)) * exp(-u * u * 2.8);
                float disc2 = exp(-pow((z - 0.26 * lenM) / (0.042 * lenM), 2.0)) * exp(-u * u * 2.2) * 0.55;
                // Subtle oblique shock cone feeding into the first Mach disc
                float obShock = exp(-pow(abs(u - 0.72 * (1.0 - z / max(0.11 * lenM, 1.0))), 2.0) * 18.0) *
                                smoothstep(0.14 * lenM, 0.08 * lenM, z) * smoothstep(0.0, 0.03 * lenM, z);
                float innerGlow = exp(-u * u * 1.6) * exp(-z / (0.30 * lenM)) * 0.22;
                float outerMantle = exp(-u * u * 0.90) * exp(-z / (0.58 * lenM)) * (0.65 + 0.35 * turb);

                vec3 hiEm = coreCol * (throat * 1.35 + innerGlow * 0.45)
                          + shockCol * ((disc1 * 2.4 + disc2 * 1.6 + obShock * 1.1))
                          + mix(coreCol, vec3(0.95, 0.52, 0.78), 0.45) * (barrelRim * 0.95)
                          + outerCol * (outerMantle * 0.24);
                em += hiEm * hiW;
            }

            // 4) Vacuum Prandtl-Meyer wide expansion bell + multi-nozzle interference filaments (Shots 5-6 at 318 km!)
            if (vacW > 1e-3)
            {
                float axDecay = 1.0 / (1.0 + pow(z / (5.8 * r0), 1.55));
                // Multi-nozzle collision sheets (3 RVac + 3 RSea -> crisp 3-fold / 6-fold radial cyan-violet rays!)
                float filK = (engN >= 3.0) ? 3.0 : 4.0;
                float rays = pow(0.5 + 0.5 * cos(filK * ang + 0.25), 3.0) * exp(-pow((u - 0.52) / 0.28, 2.0));
                float machRim = exp(-pow((u - 0.78) / 0.20, 2.0)) * 0.62;
                float bellFill = exp(-u * u * 1.25) * 0.26;
                float coreCone = exp(-u * u * 3.2) * exp(-z / (0.26 * lenM)) * 0.95;

                vec3 vacEm = coreCol * (throat * 1.60 + coreCone * 0.85)
                           + vec3(0.52, 0.84, 1.0) * (rays * axDecay * 1.05)
                           + mix(outerCol, vec3(0.68, 0.62, 1.0), 0.25) * ((machRim + bellFill) * axDecay * 0.58);
                em += vacEm * vacW;
            }

            // 5) Pad ground-impingement stagnation fireball where plume slams into the launch mount/flame trench (Shot 4!)
            if (hasPad && P.padUpDiv.w > 0.01)
            {
                vec3 qWorld = dir * t;
                float hGnd = max(dot(qWorld - padPos, padUp), 0.0);
                float splash = exp(-hGnd / 6.0) * exp(-u * u * 0.60) * P.padUpDiv.w;
                em += mix(vec3(1.0, 0.82, 0.45), vec3(1.0, 0.42, 0.10), 0.55) * (splash * 1.15);
            }

            accum += em * (zIn * zOut * envCut * nearCam * dt / max(D * 2.1, 2.0));
        }

        vec3 L = accum * (inten * endOnFade);
        float lum = dot(L, vec3(0.2126, 0.7152, 0.0722));
        if (lum < 1e-4) discard;

        vec3 disp = skyAgX(L * expo);
        outColor = vec4(disp, 0.0); // purely additive luminous plasma
        return;
    }

    if (mode == 3)
    {
        // ── Mode 3: Plume Shear Particles + Pad Flame-Diverter + 3D Analytical Acoustic Launch Ripples ──
        float shapeKind = vMeta.w;

        if (shapeKind > 1.5)
        {
            // ── Family C: 3D Analytical Expanding Hemispherical Acoustic Shockwave / Condensation Ripple ──
            uint pi = uint(vMeta.x + 0.5);
            GpuOrbitalPlume P = ofx.plumes[pi];
            vec3  center = vColor.xyz;
            float R      = vColor.w;
            float ph     = vMeta.y;
            float gEff   = vMeta.z;
            float simT   = pc.params.w;

            vec2 uv;
            vec3 dir = pixelRayEnu(uv);

            // Ray-sphere intersection (origin at eye = 0): |t*dir - center|^2 = R^2
            float bProj = dot(center, dir);
            vec3 perpV = dir * bProj - center;
            float b2 = dot(perpV, perpV);
            // Crisp atmospheric shockwave / condensation shell (1.4..3.8 m): clearly visible fast ripples without chalkiness
            float dr = mix(1.4, 3.8, ph);
            float rOuter = R + dr;
            if (b2 >= rOuter * rOuter) discard;

            float halfChordOut = sqrt(max(rOuter * rOuter - b2, 0.0));
            float tNearHit = bProj - halfChordOut;
            float tFarHit  = bProj + halfChordOut;
            if (tFarHit <= 1.0) discard;

            float tHit = (tNearHit > 1.0) ? tNearHit : tFarHit;
            vec3 hitPos = dir * tHit;
            vec3 padPos = P.padPosH.xyz;
            vec3 padUp  = normalize(P.padUpDiv.xyz);

            // Clip hemispherical shockwave strictly above the pad ground plane (never paints rings over foreground dirt!)
            float hHit = dot(hitPos - padPos, padUp);
            if (hHit < 0.0) discard;
            float gndFade = smoothstep(0.0, 12.0, hHit);
            // Fade smoothly if the expanding wave passes right across the camera lens
            float camFade = smoothstep(25.0, 95.0, tHit);

            if (pc.params.z > 0.5)
            {
                float dScene = texture(sceneDepthTex, uv).r;
                if (dScene > 0.0 && dScene < tHit) discard;
            }
            gl_FragDepth = sceneDepthFromDistance(tHit);

            // Crisp thin dual-crest N-wave acoustic limb-brightened profile
            float b = sqrt(b2);
            float dLead  = (b - R) / max(dr * 0.38, 0.45);
            float dTrail = (b - (R - dr * 1.25)) / max(dr * 0.48, 0.55);
            float crestLead  = exp(-dLead * dLead);
            float crestTrail = exp(-dTrail * dTrail) * 0.36;
            float shellGlow = crestLead + crestTrail;
            if (shellGlow < 1e-3) discard;

            // Organic atmospheric turbulence / condensation shimmer along the expanding shockwave arc
            vec3 nSph = normalize(hitPos - center);
            float azA = atan(nSph.y, nSph.x);
            float elA = asin(clamp(nSph.z, -1.0, 1.0));
            float n1 = 0.5 + 0.5 * sin(azA * 13.0 + elA * 9.0 - simT * 10.0) * cos(azA * 7.0 - elA * 11.0);
            float n2 = 0.5 + 0.5 * sin(azA * 27.0 - elA * 19.0 + simT * 18.0);
            float crackle = 0.34 + 0.66 * (0.65 * n1 + 0.35 * n2);
            // Moisture/mist catches the acoustic wave strongest in the lower ~140 m above the pad
            float airMist = mix(0.60, 1.0, exp(-hHit / 140.0));

            float lifeFade = smoothstep(0.0, 0.04, ph) * pow(1.0 - ph, 1.35);
            vec3 waveCol = mix(vec3(1.0, 0.82, 0.54), vec3(0.86, 0.92, 1.0), smoothstep(0.08, 0.48, ph));
            vec3 L = waveCol * (shellGlow * crackle * airMist * lifeFade * gndFade * camFade * gEff * P.coreCol.a * 0.32);

            vec3 disp = skyAgX(L * expo);
            outColor = vec4(disp, 0.0);
            return;
        }

        // ── Family A & B particle sprites (shear wisps, diverter jets, deluge steam, glowing sparks) ──
        float distM = vMeta.z;
        if (pc.params.z > 0.5)
        {
            vec2 uv = gl_FragCoord.xy / vec2(max(pc.screenW, 1.0), max(pc.screenH, 1.0));
            float dScene = texture(sceneDepthTex, uv).r;
            if (dScene > 0.0 && dScene < distM) discard;
        }
        gl_FragDepth = gl_FragCoord.z;

        float r2 = dot(vLocal, vLocal);
        if (r2 >= 1.0) discard;

        float cov;
        if (shapeKind > 0.5)
        {
            // Crisp motion-stretched glowing spark / ember / vacuum filament
            float core = exp(-4.8 * vLocal.y * vLocal.y) * exp(-2.2 * vLocal.x * vLocal.x);
            cov = core * smoothstep(1.0, 0.25, r2);
        }
        else
        {
            // Organic 4-lobe turbulent billow puff SDF so deluge steam & diverter plumes merge seamlessly
            float w0 = exp(-2.2 * r2);
            vec2 o1 = vLocal - vec2( 0.26,  0.18);
            vec2 o2 = vLocal - vec2(-0.24, -0.16);
            vec2 o3 = vLocal - vec2(-0.20,  0.22);
            vec2 o4 = vLocal - vec2( 0.22, -0.22);
            float lobes = 0.42 * exp(-4.8 * dot(o1, o1)) + 0.40 * exp(-5.0 * dot(o2, o2)) +
                          0.34 * exp(-5.4 * dot(o3, o3)) + 0.34 * exp(-5.4 * dot(o4, o4));
            cov = clamp(w0 * 0.58 + lobes * 0.52, 0.0, 1.0) * smoothstep(1.0, 0.18, r2);
        }
        if (cov <= 1e-3) discard;

        vec3 disp = skyAgX(vColor.rgb * expo) * cov;
        float a = vColor.a * cov;
        outColor = vec4(disp, a);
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

    gl_FragDepth = gl_FragCoord.z;

    vec2 halfPx = 0.5 * vec2(drawW, drawH);
    vec2 pPx = abs(vLocal) * (halfPx + vec2(0.75));
    float cov;
    if (isChunk && drawW > 2.2)
    {
        vec2 q = pPx - halfPx;
        float sdf = length(max(q, vec2(0.0))) + min(max(q.x, q.y), 0.0);
        cov = clamp(0.5 - sdf, 0.0, 1.0);
    }
    else
    {
        float r2 = dot(vLocal, vLocal);
        cov = exp(-3.4 * r2) * smoothstep(1.0, 0.45, r2);
    }
    if (cov <= 1e-3) discard;

    vec3 disp = skyAgX(vColor.rgb * expo) * cov;
    float a = vColor.a * cov;
    outColor = vec4(disp, a);
}
