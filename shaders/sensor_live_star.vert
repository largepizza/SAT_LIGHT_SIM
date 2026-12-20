#version 450
// Photo mode Live View bright stars + planets vertex shader: projects each catalog star at t0 and t1,
// applies atmospheric extinction and liveSceneTex occlusion/clouds, and emits a swept Gaussian quad.
const float R_EARTH = 6371000.0;
#include "atmosphere.glsl"

struct LiveStar
{
    vec4 dirEci;  // xyz = unit ECI direction, w = unused
    vec4 rateRgb; // rgb = above-atmosphere e-/s per band, w = unused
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
layout(std430, set = 0, binding = 2) readonly buffer LiveStarBuf
{
    LiveStar stars[];
};

layout(location = 0) flat out vec4 vSeg;
layout(location = 1) flat out vec4 vFlux;

void main()
{
    LiveStar st = stars[gl_InstanceIndex];
    vec3 dir = st.dirEci.xyz;
    float cz0 = dot(dir, u.bz0.xyz);
    float cz1 = dot(dir, u.bz1.xyz);
    if (cz0 < u.extra.y && cz1 < u.extra.y)
    {
        gl_Position = vec4(2.0, 2.0, 0.0, 1.0);
        return;
    }
    if (cz0 <= 1e-4 || cz1 <= 1e-4)
    {
        gl_Position = vec4(2.0, 2.0, 0.0, 1.0);
        return;
    }

    float f = u.bx0.w;
    vec2 ctr = vec2(u.by0.w, u.bz0.w);
    vec2 p0 = vec2(ctr.x + f * (dot(dir, u.bx0.xyz) / cz0), ctr.y - f * (dot(dir, u.by0.xyz) / cz0));
    vec2 p1 = vec2(ctr.x + f * (dot(dir, u.bx1.xyz) / cz1), ctr.y - f * (dot(dir, u.by1.xyz) / cz1));
    float sig = max(u.bz1.w, 0.55);
    float R = 3.5 * sig + 1.5;
    vec2 sz = vec2(u.bx1.w, u.by1.w);
    if (max(p0.x, p1.x) < -R || min(p0.x, p1.x) > sz.x + R || max(p0.y, p1.y) < -R || min(p0.y, p1.y) > sz.y + R)
    {
        gl_Position = vec4(2.0, 2.0, 0.0, 1.0);
        return;
    }

    // Horizon cull + scene occlusion/clouds at midpoint
    float sceneTr = 1.0;
    if (u.satFluxScale.w > 0.5)
    {
        vec2 mid = clamp(0.5 * (p0 + p1), vec2(0.0), sz - vec2(1.0));
        float a = texelFetch(uLiveScene, ivec2(mid), 0).a;
        sceneTr = (a > 0.0) ? 0.0 : clamp(-a, 0.0, 1.0);
        if (sceneTr <= 1e-4)
        {
            gl_Position = vec4(2.0, 2.0, 0.0, 1.0);
            return;
        }
    }
    else
    {
        // Basic Earth limb cull when occlusion is disabled
        float obsR = length(u.obsEci.xyz);
        float sinLimb = -sqrt(max(0.0, 1.0 - (ATM_R / max(obsR, ATM_R)) * (ATM_R / max(obsR, ATM_R))));
        if (dot(dir, u.enuZ.xyz) < sinLimb)
        {
            gl_Position = vec4(2.0, 2.0, 0.0, 1.0);
            return;
        }
    }

    float extT = 1.0;
    if (u.obsEci.w > 0.0)
        extT = pow(10.0, -0.4 * atmExtinctionMag(u.obsEci.xyz, dir, 0.0, u.obsEci.w));

    vec3 flux = st.rateRgb.rgb * u.starScale.rgb * (extT * sceneTr);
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
