#version 450
#include "depth.glsl"
#define CLOUD_PARAMS_BINDING 0
#include "cloud_params.glsl"
#include "common.glsl"
#define CV2_PARAMS_BINDING 1
#define CV2_PARAMS_ONLY
#include "clouds_v2.glsl"
#include "orbital_fx.glsl"

layout(location = 0) out vec2       vLocal;   // mode 0: unused; mode 1: quad local [-1, 1]
layout(location = 1) flat out vec4  vColor;   // mode 1: pre-tonemap linear rgb, a = coverage/alpha
layout(location = 2) flat out vec4  vMeta;    // mode 0: x = ventIdx; mode 1: x = pxW, y = pxH, z = distM, w = shapeKind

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

void main()
{
    const vec2 kQuad[4] = vec2[4](vec2(-1.0, -1.0), vec2(1.0, -1.0), vec2(-1.0, 1.0), vec2(1.0, 1.0));
    vec2 corner = kQuad[gl_VertexIndex & 3];
    float tanHalfY = tan(0.5 * pc.fovYRad);
    int mode = int(pc.params.x + 0.5);

    if (mode == 0)
    {
        // ── Mode 0: Tight screen-space bounding quad for analytical Starship vent cone ──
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
        // 2.6 sigma radial envelope so Gaussian cone tail never clips at the bounding box
        float b0 = max(2.6 * r0, 6.0);
        float b1 = max(2.6 * r1, 12.0);

        vec3 upRef = abs(ax.z) < 0.9 ? vec3(0.0, 0.0, 1.0) : vec3(1.0, 0.0, 0.0);
        vec3 u = normalize(cross(ax, upRef));
        vec3 v = cross(ax, u);

        vec2 mn = vec2(1e9), mx = vec2(-1e9);
        int behind = 0;
        for (int end = 0; end < 2; ++end)
        {
            vec3 c = (end == 0) ? (p0 - ax * 2.0) : (p0 + ax * lenM);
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
        if (behind == 8) { cullVert(); return; }
        if (behind > 0)
        {
            // Camera is inside or straddling the bounding box: cover full viewport cleanly
            mn = vec2(-1.0);
            mx = vec2(1.0);
        }
        else
        {
            vec2 pad = vec2(4.0 / max(pc.screenW, 1.0), 4.0 / max(pc.screenH, 1.0));
            mn = clamp(mn - pad, vec2(-1.05), vec2(1.05));
            mx = clamp(mx + pad, vec2(-1.05), vec2(1.05));
            if (mx.x <= mn.x || mx.y <= mn.y) { cullVert(); return; }
        }

        vec2 ndc = mix(mn, mx, 0.5 * corner + 0.5);
        gl_Position = vec4(ndc, 0.0, 1.0); // depth written per-pixel in frag from exact cone intersection
        vLocal = corner;
        vColor = vec4(0.0);
        vMeta  = vec4(float(vi), 0.0, 0.0, 0.0);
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

    // Resolved-to-unresolved photometry:
    //   Resolved (rawW >= 2 px): physical PBR surface radiance.
    //   Unresolved (1-50 km): sunlit metallic fragments are bright point sources (mag -3..-10 at 3 km!),
    //   so their sub-pixel flux scales with covPhys * kPointBoost (matching sat_point's night-sky visibility)
    //   and bright specular glints expand slightly to a crisp 2-3.5 px sparkling star!
    float glintStrength = clamp(glint * 0.06, 0.0, 1.0);
    float minPx = mix(isChunk ? 1.85 : 1.45, 3.4, glintStrength);
    float drawW = max(rawW, minPx);
    float drawH = max(rawH, minPx);
    float covPhys = clamp((rawW * rawH) / max(drawW * drawH, 1e-4), 0.0, 1.0);
    float resMix  = smoothstep(0.6, 2.2, rawW);
    float ptScale = mix(min(covPhys * 1600.0, 1.0), 1.0, resMix);
    // Keep glint flashes dazzling even on small sub-pixel foil flecks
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

    // Alpha: solid opaque for resolved chunks, additive-leaning (low alpha) for dazzling sub-pixel glints
    float alpha = mix(clamp(covPhys * 0.4, 0.0, 0.35), clamp(fadeOut * 0.92, 0.0, 0.92), resMix);
    vLocal = corner;
    vColor = vec4(rad, alpha);
    vMeta  = vec4(drawW, drawH, distM, isChunk ? 1.0 : 0.0);
}
