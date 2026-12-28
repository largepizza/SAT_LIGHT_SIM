#version 450
// ── A phone's rain and snow at the eye (SatelliteSimPhoneRain.cpp, web/MOBILE.md "The rain") ──
// rain_particles.vert's drops, far fewer: nested boxes that stand still in the world, box k 4 m x 2^k wide and seen from L/4 to L/2, the
// same fall, wind and redrawing (cv2.rainMotion, snowMotion), one rate and one light for all of them (phone_rain_probe.comp). As many
// drops in every box, and none of them so strong that it stands out as a blot: the far rain is the curtain's.
#include "common.glsl"
#define CV2_PARAMS_BINDING 0
#define CV2_PARAMS_ONLY
#include "clouds_v2.glsl"
#include "sky_agx.glsl"
#define PCL_SET 0
#define PCL_B0 2
#define PCL_UBO_ONLY
#define PCL_NO_UP
#include "phone_cloud_map.glsl"
layout(std140, set = 0, binding = 1) uniform Rain { vec4 rate, amb, key; } rn;   // == phone_rain_probe.comp
layout(push_constant) uniform PC {   // == RainDrawPC
    mat4  skyView;
    float fovYRad, dropLambda, screenW, screenH;
    vec4  eyeVel;      // xyz the eye's (ENU, m/s), w the shutter (s)
    vec4  params;      // x drops in a box, y boxes, z how visible, w the eye's height over the ground (m)
    vec4  obsECEFDir;  // xyz up there (the Earth's frame), w free
} pc;
layout(location = 0) out vec2 vLocal;        // px along the streak and across it
layout(location = 1) flat out vec4 vColor;   // the light on the screen, and how much of the pixel
layout(location = 2) flat out vec2 vSeg;     // px: its length, its width
const float kBox = 4.0;

vec3 rnd(uint j, uint k, uint salt)
{
    uvec3 v = uvec3(j, k, salt) * 1664525u + 1013904223u;
    v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;
    v ^= v >> 16u;
    v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;
    return vec3(v >> 8u) * (1.0 / 16777216.0);
}
float hg(float c, float g) { return (1.0 - g * g) / pow(1.0 + g * g - 2.0 * g * c, 1.5); }
void none() { gl_Position = vec4(0.0, 0.0, 2.0, 1.0); vLocal = vSeg = vec2(0.0); vColor = vec4(0.0); }

void main()
{
    uint  id = uint(gl_InstanceIndex), n = uint(pc.params.x), k = id / n, j = id % n;
    float L = kBox * float(1u << k), f = clamp(sqrt(rn.rate.x * 2.0), 0.0, 1.0);
    vec3  hK = rnd(j, k, 0x91u);
    float pres = clamp((f - hK.z) * 20.0, 0.0, 1.0);          // (more drops as it rains harder)
    if (pres <= 0.0) { none(); return; }
    bool  flake = hK.x > smoothstep(-1.0, 2.5, cv2.precip.x);
    uint  ep = 0u;
    float wE = 1.0;
    if (!flake && cv2.snowMotion.w > 0.5) {                   // (a drop is drawn anew elsewhere: rain_particles.vert)
        float e = cv2.snowMotion.z + hK.y, ph = fract(e);
        ep = uint(floor(e)) + 1u;
        wE = smoothstep(0.0, 0.2, ph) * (1.0 - smoothstep(0.8, 1.0, ph)) * 1.25;
    }
    vec3  h0 = rnd(j, k | (ep << 3u), 0x51u), h1 = rnd(j, k | (ep << 3u), 0xA7u);
    float mm, v;
    if (flake) { mm = 2.0 + 6.0 * h1.y; v = 0.8 + 0.6 * h1.z; }
    else {
        mm = clamp(-(log(max(1.0 - h1.x, 1e-6)) + log(max(1.0 - h1.y, 1e-6)) + log(max(1.0 - h1.z, 1e-6))) / max(pc.dropLambda, 0.5), 0.5, 6.0);
        v  = max(9.65 - 10.3 * exp(-0.6 * mm), 1.0);
    }
    float qv = max(floor(v * 64.0 + 0.5), 1.0);
    vec2  mo = flake ? cv2.snowMotion.xy : cv2.rainMotion.xy, wind = cv2.rainWind.xy * (flake ? cv2.precip.z : 1.0);
    vec2  drift = mod(flake ? cv2.rainWind.zw : cv2.rainMotion.zw, L);
    if (flake) drift += 0.07 * vec2(sin(cv2.precip.y * (3.0 + floor(5.0 * h1.x)) * 0.62831853 + 6.2831853 * h0.x), cos(cv2.precip.y * (3.0 + floor(5.0 * h1.y)) * 0.62831853));
    vec3  pos = h0 * L + vec3(drift, -fract(qv * mod(mo.x, L) / L) * L);
    vec3  rel = mod(pos - mod(vec3(cv2.rainE.w, cv2.rainN.w, cv2.rainU.w), L) + 0.5 * L, L) - 0.5 * L;
    float r = length(rel);
    float w = (k == 0u ? 1.0 : smoothstep(0.2 * L, 0.25 * L, r)) * (1.0 - smoothstep(0.4 * L, 0.5 * L, r)) * smoothstep(0.25, 0.6, r);

    vec3  eZ = normalize(pc.obsECEFDir.xyz), eX = normalize(cross(vec3(0.0, 0.0, 1.0), eZ)), eY = cross(eZ, eX);
    vec3  q = rel.x * cv2.rainE.xyz + rel.y * cv2.rainN.xyz + rel.z * cv2.rainU.xyz, p = vec3(dot(q, eX), dot(q, eY), dot(q, eZ));
    if (w <= 0.0 || p.z < -pc.params.w) { none(); return; }   // (none under the ground)
    q = wind.x * cv2.rainE.xyz + wind.y * cv2.rainN.xyz - (qv / 64.0 * mo.y) * cv2.rainU.xyz;
    vec3  vel = vec3(dot(q, eX), dot(q, eY), dot(q, eZ)) - pc.eyeVel.xyz;
    vec3  c1 = (pc.skyView * vec4(p, 0.0)).xyz, c0 = (pc.skyView * vec4(p - vel * (pc.eyeVel.w * (flake ? 0.35 : 1.0)), 0.0)).xyz;
    if (max(c0.z, c1.z) > -0.05) { none(); return; }
    vec2  scr = vec2(pc.screenW, pc.screenH);
    float px = 0.5 * pc.screenH / tan(pc.fovYRad * 0.5);
    vec2  P0 = vec2(c0.x, -c0.y) / -c0.z * px + 0.5 * scr, P1 = vec2(c1.x, -c1.y) / -c1.z * px + 0.5 * scr;
    float len = length(P1 - P0), wide = max(mm * 1e-3 * px / r, max(1.4, pc.screenH * (1.0 / 600.0)));

    // The rain's cross-section a cubic metre (Marshall-Palmer) shared out among the drops drawn, over the streak's pixels.
    float lam = max(pc.dropLambda, 0.5), sect = 8000.0 * 1.5707963 / (lam * lam * lam) * 1e-6 * (flake ? 4.0 : 1.0);
    float a = sect * L * L * L / (max(f, 0.05) * float(n)) * (px / r) * (px / r) / (max(len, wide) * wide) * pc.params.z;
    float most = (flake ? 0.75 : 0.55) * (0.4 + 0.6 * hK.y) * mix(1.0, 0.55, float(k) / 3.0);
    a = most * (1.0 - exp(-a / most)) * w * pres * wE;
    if (a < 4e-3) { none(); return; }

    float cosK = dot(p / r, pcl.key.xyz);
    vec3  Lr = rn.amb.rgb + rn.key.rgb * (0.3 * hg(cosK, 0.93) + 0.55 * hg(cosK, 0.35));
    // A drop is a lens: it shows what is on the other side, the sky before the ground and the dark ground before the sky. So it is seen before either.
    Lr *= flake ? 1.2 : mix(1.4, mix(1.2, 0.4, smoothstep(-0.12, 0.02, pcl.sun.z)), smoothstep(-0.1, 0.1, p.z / r));
    vec2  ax = len > 1e-3 ? (P1 - P0) / len : vec2(1.0, 0.0), ay = vec2(-ax.y, ax.x);
    float hw = 0.5 * wide + 1.0, u = (gl_VertexIndex & 1) != 0 ? len + hw : -hw, s = (gl_VertexIndex & 2) != 0 ? hw : -hw;
    gl_Position = vec4((P0 + ax * u + ay * s) / scr * 2.0 - 1.0, 0.5, 1.0);
    vLocal = vec2(u, s);
    vColor = vec4(skyAgX(Lr), min(a, 1.0));
    vSeg   = vec2(len, wide);
}
