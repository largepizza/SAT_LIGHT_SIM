#ifndef SATLIGHTSIM_SAT_MESH_LIGHT_GLSL
#define SATLIGHTSIM_SAT_MESH_LIGHT_GLSL
// The satellite meshes' lighting model: the BRDF (the photometry's), the probes' SH irradiance and the model's own
// shadow rays. Shared by sat_mesh.frag (the model viewer, the photometric check: forward) and
// mesh_deferred_light.comp (the scene: deferred). Moved here from sat_mesh.frag unchanged (2026-12-08).
// Needs sat_mesh_common.glsl, and MESH_SELF_COMPONENT: the component being shaded (a primitive never occludes its
// own surface) - sat_mesh.frag's vComponent, the G-buffer's in the deferred pass.

layout(set = 0, binding = 8, std430) readonly buffer ProbeSh { vec4 probeSh[]; };
const uint  kProbeCount     = 8u;          // SatEnvProbes::kProbes
// Probes differ in size (the viewer's slot 0 is finer than the scene's), so the mip-0 texel and the
// last useful level come from the bound cube itself.

vec3 probeIrradiance(uint slot, vec3 n)
{
    uint b = slot * 9u;
    vec3 e = probeSh[b].rgb + probeSh[b + 1u].rgb * n.y + probeSh[b + 2u].rgb * n.z + probeSh[b + 3u].rgb * n.x
           + probeSh[b + 4u].rgb * (n.x * n.y) + probeSh[b + 5u].rgb * (n.y * n.z)
           + probeSh[b + 6u].rgb * (3.0 * n.z * n.z - 1.0) + probeSh[b + 7u].rgb * (n.x * n.z)
           + probeSh[b + 8u].rgb * (n.x * n.x - n.y * n.y);
    return max(e, vec3(0.0));
}

// The Sun's disc (sat_orbit.comp sunA2 / SatModel.cpp sunDiscA2, 2026-10-21): an anisotropic α² pair, 1/(s·h) wider
// across the plane of incidence, so the render's pixel sum stays the lobe model's intensity at any incidence.
const float SUN_ALPHA = 0.00208;
const float SUN_W_GGX = 1.125, SUN_K_GGX = 4.0, SUN_W_BECK = 0.5625, SUN_K_BECK = 3.0;
void sunA2(float a2Mat, bool beck, float c, out float a2p, out float a2q)
{
    const float S = SUN_ALPHA * SUN_ALPHA;
    float v = beck ? SUN_W_BECK : SUN_W_GGX, k = beck ? SUN_K_BECK : SUN_K_GGX;
    float Sq = S / max(c * c, 0.0025);
    a2p = a2Mat + S * (v + (1.0 - v) / (1.0 + k * a2Mat / S));
    a2q = a2Mat + Sq * (v + (1.0 - v) / (1.0 + k * a2Mat / Sq));
}

// π·f_spec·(n·l) for unit N, V, L (both above the surface) — sat_orbit.comp's lobe formula per pixel. `a2` is the
// material's α² (plus an isotropic source's size); sunDisc folds the Sun's disc in as sat_orbit.comp does.
float specCos(vec3 N, vec3 V, vec3 L, float a2, float f0, bool beckmann, bool sunDisc)
{
    float nl = dot(N, L), nv = dot(N, V);
    if (nl <= 0.0 || nv <= 0.0) return 0.0;
    vec3  H  = normalize(L + V);
    float nh = max(dot(N, H), 0.0);
    vec3  cx = cross(N, H);
    float sin2 = dot(cx, cx); // exact near the peak, where 1 − nh² cancels
    float lh = max(dot(L, H), 0.0);
    float F  = f0 > 0.0 ? f0 + (1.0 - f0) * pow(1.0 - lh, 5.0) : 0.0; // F0 = 0: no specular (SatModel.cpp lobeIntensity)
    // Ultra-sharp Beckmann mirrors lit by the Sun (2026-12-07; mirrors SatModel.cpp / sat_photometry_common.glsl).
    if (sunDisc && beckmann && a2 < 2.5e-6) {
        if (F <= 0.0) return 0.0;
        const float kSunR = 0.004654;
        vec3  r     = 2.0 * nl * N - L;
        float theta = atan(length(cross(r, V)), clamp(dot(r, V), -1.0, 1.0));
        float w     = max(2.0 * sqrt(max(a2, 0.0)), 1e-5);
        float x     = (theta - kSunR) / w;
        if (x > 8.5) return 0.0;
        float ax    = abs(x);
        float t     = 1.0 / (1.0 + 0.3275911 * ax);
        float poly  = t * (0.254829592 + t * (-0.284496736 + t * (1.421413741 + t * (-1.453152027 + t * 1.061405429))));
        float erfcA = poly * exp(-min(ax * ax, 80.0));
        float gate  = 0.5 * (x >= 0.0 ? erfcA : 2.0 - erfcA);
        float wr2   = (w / kSunR) * (w / kSunR);
        float u2    = min((theta / kSunR) * (theta / kSunR), 1.0);
        float mu    = sqrt((1.0 - u2) + 0.5 * wr2) / sqrt(1.0 + 0.5 * wr2);
        float ld    = 1.0 - 0.6 * (1.0 - mu);
        float pSun  = ld * gate / (0.8 * PI * kSunR * kSunR * (1.0 + 0.32 * wr2));
        return PI * F * pSun * min(nl / nv, 1.0);
    }
    float a2q = a2, nq2 = 0.0;
    if (sunDisc) {
        float a2m = a2;
        sunA2(a2m, beckmann, min(lh, 1.0), a2, a2q);
        vec3  q   = cross(L, V);
        float ql2 = dot(q, q);
        if (ql2 > 1e-12) { float nq = dot(N, q); nq2 = min(sin2, nq * nq / ql2); }
    }
    float eps = sin2 / a2 - nq2 * (a2q - a2) / (a2 * a2q);
    float aa  = sunDisc ? sqrt(a2 * a2q) : a2;
    if (beckmann) {
        if (nh <= 0.0) return 0.0;
        float nh2 = nh * nh;
        float D = sunDisc ? exp(-eps / nh2) / (PI * aa * nh2 * nh2) : exp(-sin2 / (nh2 * a2)) / (PI * a2 * nh2 * nh2);
        float alpha = sqrt(a2);
        float cL = nl / (alpha * sqrt(max(1e-12, 1.0 - nl * nl)));
        float cV = nv / (alpha * sqrt(max(1e-12, 1.0 - nv * nv)));
        float gL = cL >= 1.6 ? 1.0 : (3.535 * cL + 2.181 * cL * cL) / (1.0 + 2.276 * cL + 2.577 * cL * cL);
        float gV = cV >= 1.6 ? 1.0 : (3.535 * cV + 2.181 * cV * cV) / (1.0 + 2.276 * cV + 2.577 * cV * cV);
        return PI * D * F * gL * gV / (4.0 * nv);
    }
    float D;
    if (sunDisc) {
        float kap = eps + nh * nh;
        D = 1.0 / (PI * aa * kap * kap);
    } else {
        float den = nh * nh * a2 + sin2;
        D = a2 / (PI * den * den);
    }
    float gL = 2.0 * nl / (nl + sqrt(a2 + (1.0 - a2) * nl * nl));
    float gV = 2.0 * nv / (nv + sqrt(a2 + (1.0 - a2) * nv * nv));
    return PI * D * F * gL * gV / (4.0 * nv);
}

// Exact limb-darkened solar disc reflection for near-perfect mirrors (roughness < 0.005, visual render only):
// folding the Sun's angular disc into a GGX kernel leaves a heavy 1/theta^4 grey fog across an entire 55 m
// Reflect Orbital sail even 10 deg off-axis, drowning out SKY_REFL stars and Earth. This exact disc keeps the
// same solid-angle integral (pi * F / Omega_sun, peak ~4.6e4 * F) while dropping sharply to black outside the
// Sun's 0.267 deg disc + a tight ~0.7 deg membrane micro-haze.
float specCosMirrorSun(vec3 N, vec3 V, vec3 L, float a2, float f0)
{
    float nl = dot(N, L), nv = dot(N, V);
    if (nl <= 0.0 || nv <= 0.0) return 0.0;
    vec3  H  = normalize(L + V);
    float lh = max(dot(L, H), 0.0);
    float F  = f0 > 0.0 ? f0 + (1.0 - f0) * pow(1.0 - lh, 5.0) : 0.0; // F0 = 0: no specular (SatModel.cpp lobeIntensity)
    vec3  R  = reflect(-V, N);
    float theta = atan(length(cross(R, L)), clamp(dot(R, L), -1.0, 1.0));
    const float kSunR = 0.00465; // solar angular radius (rad, 0.2665 deg)
    float sig = max(sqrt(a2) * 2.0, 0.00035);
    float disc = 1.0 - smoothstep(kSunR - sig, kSunR + sig, theta);
    float u = clamp(theta / kSunR, 0.0, 1.0);
    float ld = (1.0 - 0.6 * (1.0 - sqrt(max(1.0 - u * u, 0.0)))) / 0.8; // mean 1 over disc
    // 98.5% sharp solar disc + 1.5% tight Gaussian membrane micro-haze (drops to 0 by ~3 deg off-axis).
    float core = 0.985 * disc * ld / (kSunR * kSunR);
    const float hSig = 0.012;
    float aura = theta < 0.08 ? 0.015 * exp(-0.5 * (theta * theta) / (hSig * hSig)) / (2.0 * hSig * hSig) : 0.0;
    return F * (core + aura);
}

// A material's specular with its haze (SatMaterial::hazeFraction, 2026-10-21): (1 − f)·core + f·haze, the haze
// lobe at its own α (hazeA2), as the photometry's two lobes. f = 0: the core alone.
// Minnaert diffuse (2026-10-22, SatMaterial::minnaertK): the factor on Lambert's albedo·cos i, (k+1)/2·(ci·cv)^(k−1) —
// the photometry's (k+1)/(2π)·(cos i·cos e)^k per unit area. 1 at k = 1.
float minnaertFac(float ci, float cv, float k)
{
    return k >= 0.9999 ? 1.0 : 0.5 * (k + 1.0) * pow(max(ci * cv, 1e-3), k - 1.0);
}

float specCosMat(vec3 N, vec3 V, vec3 L, float a2, float f0, bool beckmann, bool sunDisc, float hazeF, float hazeA2)
{
    float sc = specCos(N, V, L, a2, f0, beckmann, sunDisc);
    if (hazeF <= 0.0) return sc;
    return (1.0 - hazeF) * sc + hazeF * specCos(N, V, L, hazeA2, f0, beckmann, sunDisc);
}

// Mirror of rayHitsOccluder() in SatModel.cpp / sat_orbit.comp: the ray org + t·dir (t > tMin) in
// the occluder's LOCAL frame.
bool rayHitsOccluder(uint kind, vec3 hf, vec3 org, vec3 dir)
{
    const float tMin = 1e-5;
    if (kind == 0u) {
        if (abs(dir.z) < 1e-9) return false;
        float t = -org.z / dir.z;
        if (t <= tMin) return false;
        vec2 p = org.xy + t * dir.xy;
        return abs(p.x) <= hf.x && abs(p.y) <= hf.y;
    }
    if (kind == 1u) {
        float tNear = -1e30, tFar = 1e30;
        for (int a = 0; a < 3; ++a) {
            if (abs(dir[a]) < 1e-12) {
                if (abs(org[a]) > hf[a]) return false;
                continue;
            }
            float t0 = (-hf[a] - org[a]) / dir[a];
            float t1 = ( hf[a] - org[a]) / dir[a];
            tNear = max(tNear, min(t0, t1));
            tFar  = min(tFar,  max(t0, t1));
        }
        return tNear <= tFar && tFar > tMin;
    }
    if (kind == 5u) { // exact cone frustum (a Profile): radius hf.x at z = -hf.z, hf.y at +hf.z
        float hh = hf.z, rm = 0.5 * (hf.x + hf.y), k = (hf.y - hf.x) / (2.0 * max(hh, 1e-9));
        float q = rm + k * org.z, kd = k * dir.z;
        float a = dot(dir.xy, dir.xy) - kd * kd;
        float b = 2.0 * (dot(org.xy, dir.xy) - q * kd);
        float c = dot(org.xy, org.xy) - q * q;
        float ts[2] = float[2](-1.0, -1.0);
        if (abs(a) > 1e-12) {
            float disc = b * b - 4.0 * a * c;
            if (disc >= 0.0) {
                float sq = sqrt(disc);
                ts[0] = (-b - sq) / (2.0 * a);
                ts[1] = (-b + sq) / (2.0 * a);
            }
        } else if (abs(b) > 1e-12) {
            ts[0] = -c / b;
        }
        for (int i = 0; i < 2; ++i) {
            float z = org.z + ts[i] * dir.z;
            if (ts[i] > tMin && abs(z) <= hh && rm + k * z >= 0.0) return true;
        }
        if (abs(dir.z) > 1e-12) {
            for (int e = 0; e < 2; ++e) {
                float rc = e == 0 ? hf.x : hf.y;
                float t = ((e == 0 ? -hh : hh) - org.z) / dir.z;
                if (t > tMin) {
                    vec2 p = org.xy + t * dir.xy;
                    if (dot(p, p) <= rc * rc) return true;
                }
            }
        }
        return false;
    }
    if (kind == 4u) {
        float b = dot(org, dir), c = dot(org, org) - hf.x * hf.x;
        float disc = b * b - c;
        return disc >= 0.0 && (-b + sqrt(disc)) > tMin;
    }
    float r = hf.x, hh = hf.z;
    float a = dot(dir.xy, dir.xy);
    if (a > 1e-12) {
        float b = 2.0 * dot(org.xy, dir.xy);
        float c = dot(org.xy, org.xy) - r * r;
        float disc = b * b - 4.0 * a * c;
        if (disc >= 0.0) {
            float sq = sqrt(disc);
            float t1 = (-b - sq) / (2.0 * a), t2 = (-b + sq) / (2.0 * a);
            if (t1 > tMin && abs(org.z + t1 * dir.z) <= hh) return true;
            if (t2 > tMin && abs(org.z + t2 * dir.z) <= hh) return true;
        }
    }
    if (abs(dir.z) > 1e-12) {
        for (int k = 0; k < 2; ++k) {
            float t = ((k == 0 ? -hh : hh) - org.z) / dir.z;
            if (t > tMin) {
                vec2 p = org.xy + t * dir.xy;
                if (dot(p, p) <= r * r) return true;
            }
        }
    }
    return false;
}

// True if the ray from world point p toward dir is blocked by another component of this instance
// (a primitive never occludes its own surface — the photometry's rule, exact for convex/flat parts).
bool rayBlocked(MeshInstance inst, vec3 p, vec3 dir)
{
    for (uint i = 0u; i < inst.occluderCount; ++i) {
        if (i == MESH_SELF_COMPONENT) continue;
        MeshOccluder O = occluders[inst.firstOccluder + i];
        if (O.kind > 5u) continue; // 0xFF: an open lattice (truss) — light passes between its members
        vec3 sa;
        float sroot;
        bool sradial;
        if (instStowScale(inst, i, sa, sroot, sradial) < 1.0) continue; // stowed: not where its occluder says (launches)
        vec3 fpnt, fax;
        if (instFoldAngle(inst, i, fpnt, fax) != 0.0) continue; // folded: likewise
        if (instCompAbsent(inst, i)) continue; // a station module not launched yet
        mat3 R = instGroupRot(inst, O.group);
        vec3 pr = transpose(R) * (p - inst.origin.xyz - inst.trans[O.group].xyz -
                                  instPivotOffset(inst, O.group, i)) - O.center; // occluder i = component i
        vec3 dr = transpose(R) * dir;
        vec3 org = vec3(dot(pr, O.axisX.xyz), dot(pr, O.axisY.xyz), dot(pr, O.axisZ.xyz));
        vec3 dl  = vec3(dot(dr, O.axisX.xyz), dot(dr, O.axisY.xyz), dot(dr, O.axisZ.xyz));
        if (rayHitsOccluder(O.kind, O.halfExt, org, dl)) return true;
    }
    return false;
}

// ── Shadow-ray acceleration (2026-10-20, SatMeshRenderer::writeShadowAccel) ─────────────────
// For the instances largest on screen (inst.earthShC.w = slot + 1) the CPU has posed every blocking
// occluder in world space with a bounding sphere, and binned the spheres' shadows on a 16x16 grid across
// the Sun. A sun ray tests only its cell's occluders; any ray rejects an occluder by its sphere before the
// exact test. Same tests, same answer as rayBlocked() (which the rest still use): it was ~60 ms with the
// ISS filling a 1920x1009 screen (three rays x ~50 occluders per pixel, each composing its pose).
layout(set = 0, binding = 10, std430) readonly buffer MeshShadowAccel { uvec4 accel[]; };
const uint kAccelGridN  = 16u;
const uint kAccelMaxOcc = 64u;
const uint kAccelStride = 4u + kAccelMaxOcc * 5u + kAccelGridN * kAccelGridN / 2u;

bool accelOccHit(uint base, uint k, vec3 p, vec3 dir)
{
    uint o = base + 4u + k * 5u;
    vec4 c = uintBitsToFloat(accel[o]);
    vec3 v = c.xyz - p;
    float vv = dot(v, v), b = dot(v, dir), r2 = c.w * c.w;
    if (vv > r2 && (b <= 0.0 || vv - b * b > r2)) return false; // misses the bounding sphere
    uvec4 meta = accel[o + 4u];
    if (meta.y == MESH_SELF_COMPONENT) return false; // a primitive never occludes its own surface
    vec4 ax = uintBitsToFloat(accel[o + 1u]), ay = uintBitsToFloat(accel[o + 2u]), az = uintBitsToFloat(accel[o + 3u]);
    vec3 d = -v;
    return rayHitsOccluder(meta.x, vec3(ax.w, ay.w, az.w), vec3(dot(d, ax.xyz), dot(d, ay.xyz), dot(d, az.xyz)),
                           vec3(dot(dir, ax.xyz), dot(dir, ay.xyz), dot(dir, az.xyz)));
}

bool accelSunBlocked(uint base, vec3 p, vec3 S)
{
    vec4 h0 = uintBitsToFloat(accel[base]), h1 = uintBitsToFloat(accel[base + 1u]);
    uvec4 h2 = accel[base + 2u];
    vec2 uv = vec2(dot(p, h0.xyz) - h0.w, dot(p, h1.xyz) - h1.w) * uintBitsToFloat(h2.xy);
    if (h2.w == 0u || any(lessThan(uv, vec2(0.0))) || any(greaterThanEqual(uv, vec2(float(kAccelGridN)))))
        return false; // no occluder's shadow reaches this point
    uint cell = uint(uv.y) * kAccelGridN + uint(uv.x);
    uvec4 pair = accel[base + 4u + kAccelMaxOcc * 5u + cell / 2u];
    uvec2 m = (cell & 1u) == 0u ? pair.xy : pair.zw;
    while (m.x != 0u) {
        uint k = uint(findLSB(m.x));
        m.x &= m.x - 1u;
        if (accelOccHit(base, k, p, S)) return true;
    }
    while (m.y != 0u) {
        uint k = uint(findLSB(m.y));
        m.y &= m.y - 1u;
        if (accelOccHit(base, k + 32u, p, S)) return true;
    }
    return false;
}

bool accelRayBlocked(uint base, vec3 p, vec3 dir)
{
    uint n = accel[base + 2u].w;
    for (uint k = 0u; k < n; ++k)
        if (accelOccHit(base, k, p, dir)) return true;
    return false;
}

// The sun ray (dir = inst.sun) or any other: the accel where the instance has one, else the full loop.
bool shadowBlocked(MeshInstance inst, vec3 p, vec3 dir, bool isSun)
{
    // earthShC.w = the accel slot (1-based, its integer part) + 0.49 x the engine glow (2026-10-20: both shared w).
    if (inst.earthShC.w >= 1.0) {
        uint base = (uint(floor(inst.earthShC.w)) - 1u) * kAccelStride;
        return isSun ? accelSunBlocked(base, p, dir) : accelRayBlocked(base, p, dir);
    }
    return rayBlocked(inst, p, dir);
}

#endif
