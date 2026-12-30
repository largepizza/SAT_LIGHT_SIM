#version 450
// Photo mode Live View GPU-resident satellite streak vertex shader:
// reads liveSatSnapBuf (GPU snapshot of pre-flare satVisibleBuf) + satVisibleIdxBuf + satOrbitBuf via
// indirect draw, projects start (t0) and exact orbital end (t0 + liveShutterS) into liveImg pixels,
// applies atmospheric extinction and liveSceneTex occlusion/clouds, and emits a swept Gaussian quad.
const float R_EARTH = 6371000.0;
#include "atmosphere.glsl"

const float TWO_PI = 6.283185307179586;
const float SSO_PREC_RATE = TWO_PI / (365.25 * 86400.0);
const uint FORMATION_BIT = 0x80000000u;

struct SatOrbit
{
    float raan;
    float u0;
    float R_sat;
    float meanMot;
    float cosI;
    float sinI;
    float cosRaan;
    float sinRaan;
    float tumbleRate;
    float tumblePhase;
    float tumbleAxisX;
    float tumbleAxisY;
    float tumbleAxisZ;
    float alignTerminator;
    uint typeIdx;
    uint constIdx;
};

struct SatVisible
{
    vec3 skyDir;
    float flareIntensity;
    uint color;
    float angularSize;
    float rangeM;
    float meshPx;
};

layout(std140, set = 0, binding = 0) uniform LivePassUBO
{
    vec4 bx0;          // xyz = sensor right at t0 (ECI), w = focalPx (liveImg px)
    vec4 by0;          // xyz = sensor up    at t0 (ECI), w = centreX (liveImg px)
    vec4 bz0;          // xyz = sensor bore  at t0 (ECI), w = centreY (liveImg px)
    vec4 bx1;          // xyz = sensor right at t1 (ECI), w = liveW
    vec4 by1;          // xyz = sensor up    at t1 (ECI), w = liveH
    vec4 bz1;          // xyz = sensor bore  at t1 (ECI), w = sigmaPx (liveImg px)
    vec4 enuX;         // xyz = East  in ECI at t0,       w = deltaT (s)
    vec4 enuY;         // xyz = North in ECI at t0,       w = liveShutterS (streak dt, s)
    vec4 enuZ;         // xyz = Up    in ECI at t0,       w = areaScaleInv (liveW*liveH / (tw*th))
    vec4 obsEci;       // xyz = obs ECI at t0 (m),        w = extinctionCoeff
    vec4 satFluxScale; // rgb = e-/targetPx per unit physFlare, w = wantOcclude (0/1)
    vec4 extra;        // x = earthOmega * liveShutterS,  y = cosField, z = minFlare, w = satOrbitCount
    vec4 starScale;    // rgb = exposureS * areaScaleInv per band, w = bands (1 or 3)
} u;

layout(set = 0, binding = 1) uniform sampler2D uLiveScene;
layout(std430, set = 0, binding = 2) readonly buffer SatOrbitBuf { SatOrbit orbits[]; };
layout(std430, set = 0, binding = 3) readonly buffer SatVisibleBuf { SatVisible vis[]; };
layout(std430, set = 0, binding = 4) readonly buffer SatVisibleIdxBuf { uint visIdx[]; };

layout(location = 0) flat out vec4 vSeg;
layout(location = 1) flat out vec4 vFlux;

vec3 satEciAt(SatOrbit orb, float evalDeltaT)
{
    float uAng = mod(orb.u0 + orb.meanMot * evalDeltaT, TWO_PI);
    float cosU = cos(uAng);
    float sinU = sin(uAng);
    float cosR, sinR;
    if (orb.alignTerminator > 0.5)
    {
        float liveRaan = mod(orb.raan + SSO_PREC_RATE * evalDeltaT, TWO_PI);
        cosR = cos(liveRaan);
        sinR = sin(liveRaan);
    }
    else
    {
        cosR = orb.cosRaan;
        sinR = orb.sinRaan;
    }
    float ex = cosR * cosU - sinR * sinU * orb.cosI;
    float ey = sinR * cosU + cosR * sinU * orb.cosI;
    float ez = sinU * orb.sinI;
    vec3 rHat = vec3(ex, ey, ez);
    vec3 p = rHat * orb.R_sat;
    if ((orb.constIdx & FORMATION_BIT) != 0u)
    {
        vec3 vHat = vec3(-sinU * cosR - cosU * orb.cosI * sinR,
                         -sinU * sinR + cosU * orb.cosI * cosR,
                          cosU * orb.sinI);
        vec3 hHat = vec3(orb.sinI * sinR, -orb.sinI * cosR, orb.cosI);
        float fx = orb.tumbleAxisX * cosU - orb.tumbleAxisY * sinU;
        float fy = -2.0 * (orb.tumbleAxisX * sinU + orb.tumbleAxisY * cosU);
        p += fx * rHat + fy * vHat + (orb.tumbleAxisZ * fx) * hHat;
    }
    return p;
}

void main()
{
    SatVisible rec = vis[gl_InstanceIndex];
    float rawFlare = rec.flareIntensity;
    if (rawFlare <= 1e-20)
    {
        gl_Position = vec4(2.0, 2.0, 0.0, 1.0);
        return;
    }

    vec3 d0 = normalize(u.enuX.xyz * rec.skyDir.x + u.enuY.xyz * rec.skyDir.y + u.enuZ.xyz * rec.skyDir.z);
    float cz0 = dot(d0, u.bz0.xyz);
    if (cz0 < u.extra.y - 0.05 || cz0 <= 1e-4)
    {
        gl_Position = vec4(2.0, 2.0, 0.0, 1.0);
        return;
    }

    // End direction at t0 + liveShutterS from closed-form orbit + Earth-rotated observer
    vec3 d1 = d0;
    uint satIdx = visIdx[gl_InstanceIndex];
    if (u.enuY.w > 1e-6 && satIdx < uint(u.extra.w))
    {
        SatOrbit orb = orbits[satIdx];
        vec3 sat1 = satEciAt(orb, u.enuX.w + u.enuY.w);
        // A satellite that is not in its slot (dead and drifted, sat_orbit.comp rosterLaw): on from where it is seen, about
        // its orbit's axis.
        vec3 sat0 = u.obsEci.xyz + d0 * rec.rangeM;
        if (distance(sat0, satEciAt(orb, u.enuX.w)) > 5000.0 + 0.02 * rec.rangeM)
        {
            float r = orb.alignTerminator > 0.5 ? mod(orb.raan + SSO_PREC_RATE * u.enuX.w, TWO_PI) : atan(orb.sinRaan, orb.cosRaan);
            vec3  h = vec3(orb.sinI * sin(r), -orb.sinI * cos(r), orb.cosI);
            float a = orb.meanMot * u.enuY.w;
            sat1 = sat0 * cos(a) + cross(h, sat0) * sin(a) + h * (dot(h, sat0) * (1.0 - cos(a)));
        }
        float dAng = u.extra.x;
        float cE = cos(dAng), sE = sin(dAng);
        vec3 obs1 = vec3(cE * u.obsEci.x - sE * u.obsEci.y, sE * u.obsEci.x + cE * u.obsEci.y, u.obsEci.z);
        vec3 v1 = sat1 - obs1;
        float l1 = length(v1);
        if (l1 > 1.0) d1 = v1 / l1;
    }
    float cz1 = dot(d1, u.bz1.xyz);
    if (cz1 <= 1e-4)
    {
        gl_Position = vec4(2.0, 2.0, 0.0, 1.0);
        return;
    }

    float f = u.bx0.w;
    vec2 ctr = vec2(u.by0.w, u.bz0.w);
    vec2 p0 = vec2(ctr.x + f * (dot(d0, u.bx0.xyz) / cz0), ctr.y - f * (dot(d0, u.by0.xyz) / cz0));
    vec2 p1 = vec2(ctr.x + f * (dot(d1, u.bx1.xyz) / cz1), ctr.y - f * (dot(d1, u.by1.xyz) / cz1));
    float sig = max(u.bz1.w, 0.65);
    float R = 3.5 * sig + 1.5;
    vec2 sz = vec2(u.bx1.w, u.by1.w);
    if (max(p0.x, p1.x) < -R || min(p0.x, p1.x) > sz.x + R || max(p0.y, p1.y) < -R || min(p0.y, p1.y) > sz.y + R)
    {
        gl_Position = vec4(2.0, 2.0, 0.0, 1.0);
        return;
    }

    float extT = 1.0;
    if (u.obsEci.w > 0.0)
        extT = pow(10.0, -0.4 * atmExtinctionMag(u.obsEci.xyz, d0, max(rec.rangeM, 0.0), u.obsEci.w));
    float physFlare = rawFlare * extT;
    if (physFlare < u.extra.z)
    {
        gl_Position = vec4(2.0, 2.0, 0.0, 1.0);
        return;
    }

    float sceneTr = 1.0;
    if (u.satFluxScale.w > 0.5)
    {
        vec2 mid = clamp(0.5 * (p0 + p1), vec2(0.0), sz - vec2(1.0));
        float a = texelFetch(uLiveScene, ivec2(mid), 0).a;
        if (a > 0.0)
        {
            // Terrain/sea hit at distance a: visible only if satellite is in front of it
            sceneTr = (rec.rangeM > 0.0 && rec.rangeM < a) ? 1.0 : 0.0;
        }
        else
        {
            sceneTr = clamp(-a, 0.0, 1.0);
        }
        if (sceneTr <= 1e-4)
        {
            gl_Position = vec4(2.0, 2.0, 0.0, 1.0);
            return;
        }
    }

    vec3 flux = u.satFluxScale.rgb * (physFlare * sceneTr);
    if (flux.r + flux.g + flux.b <= 1e-6)
    {
        gl_Position = vec4(2.0, 2.0, 0.0, 1.0);
        return;
    }

    vec2 d = p1 - p0;
    float L = length(d);
    vec2 uu = L > 1e-6 ? d / L : vec2(1.0, 0.0);
    vec2 vv = vec2(-uu.y, uu.x);
    int k = gl_VertexIndex;
    float cx = (k == 1 || k == 2 || k == 4) ? 1.0 : 0.0;
    float cy = (k == 2 || k == 4 || k == 5) ? 1.0 : 0.0;
    vec2 pos = p0 + uu * mix(-R, L + R, cx) + vv * mix(-R, R, cy);
    vSeg = vec4(p0, p1);
    vFlux = vec4(flux, sig);
    gl_Position = vec4(pos / sz * 2.0 - 1.0, 0.0, 1.0);
}
