#version 450
#extension GL_EXT_control_flow_attributes : require   // [[dont_unroll]] in terrain_detail.glsl
// The cars on the real streets by night (SatelliteSimCars.cpp; docs/subsystems/terrain.md "Cars"). Three soft shapes a car: its two
// headlights, its two tail lights, and the light on the road in front of it; each one a stroke between two points of the picture, never
// thinner than a pixel, so that far cars neither flicker nor vanish between pixels. They stand on the ground the picture shows.
#define TD_CLIPMAP
layout(push_constant) uniform PC {   // == SatelliteSim::RoadCars::Push
    mat4 skyView;      // ENU -> camera
    vec4 proj;         // x = 1 / (tanHalfFov aspect), y = 1 / tanHalfFov, zw = the picture (px)
    vec4 obs;          // xyz = the observer's up (ECEF), w = the exposure
    vec4 tone;         // cv2.tone
    vec4 look;         // x = how bright, y = the clouds' targets are there, z = a point's least size (px)
} pc;
layout(location = 0) out vec2 vAt;           // px along the stroke from its first end, and across
layout(location = 1) flat out vec4 vShape;   // its length, its width (sigma) at both ends (px), kind: 0 = two points, 1 = a stroke, 2 = the light on the road
layout(location = 2) flat out vec3 vLight;

#ifdef TD_STREAM
layout(set = 0, binding = 0) uniform sampler2D earthElevTex;
layout(set = 0, binding = 1) uniform sampler2D earthSpecTex;
#define CLOUD_PARAMS_BINDING 2
#include "cloud_params.glsl"
layout(set = 0, binding = 3, std430) readonly buffer TerrainFrame { vec4 terrainFrame; };
struct Car { vec4 at, how; };   // east, north (m from the observer), its way (east, north); metres it is drawn long, how much of it, 1 = a stretch of road's even light
layout(set = 0, binding = 4, std430) readonly buffer Cars { Car cars[]; };
layout(set = 0, binding = 5) uniform sampler2D sceneDepthTex;   // m to the first surface, 1e30 sky
layout(set = 0, binding = 6) uniform sampler2D cloudTargetA;
layout(set = 0, binding = 7) uniform sampler2D cloudTargetB;
#include "common.glsl"
#include "terrain.glsl"
#include "terrain_detail.glsl"
#include "cloud_occlusion.glsl"

const vec3  kHead = vec3(1.02, 1.0, 0.95), kTail = vec3(4.1, 0.17, 0.05);   // (luminance 1 each)
const float kHeadI = 26.0, kTailI = 4.5, kPoolL = 0.016;

vec3 gX, gY, gZ;
// A point up metres over the ground at p (east, north), from the eye.
vec3 onGround(vec2 p, float up)
{
    // (a series, no sin(): a graphics card's is off by some 1e-7 whatever the angle, and times the Earth's radius that is a metre: the
    // cars moved in jerks toward the eye and away from it. p is a few km at most.)
    float s = max(length(p), 1e-3), g2 = dot(p, p) / (R_EARTH * R_EARTH);
    vec3  q = vec3(p * (1.0 - g2 * (1.0 / 6.0)), -0.5 * dot(p, p) / R_EARTH * (1.0 - g2 * (1.0 / 12.0)));
    vec3  U = vec3(q.xy / R_EARTH, 1.0 - 0.5 * g2);
    float eye = terrainFrame.x + 2.0;
    float H = max(tsGround(earthElevTex, earthSpecTex, q, gX, gY, gZ, max(1.5, 0.012 * length(vec2(s, eye - terrainFrame.y)))), 0.0);
    return q + (H + up) * U - vec3(0.0, 0.0, eye);
}
vec2 onScreen(vec3 p, out float w)
{
    vec3 c = mat3(pc.skyView) * p;
    w = -c.z;
    return (vec2(c.x * pc.proj.x, -c.y * pc.proj.y) / max(w, 0.1) * 0.5 + 0.5) * pc.proj.zw;
}
#endif

void main()
{
    gl_Position = vec4(0.0, 0.0, 2.0, 1.0);
    vAt = vec2(0.0), vShape = vec4(0.0), vLight = vec3(0.0);
#ifdef TD_STREAM
    Car  c = cars[gl_InstanceIndex];
    int  part = gl_VertexIndex / 6, k = gl_VertexIndex % 6;
    vec2 corner = vec2(k == 1 || k == 2 || k == 4 ? 1.0 : 0.0, k == 2 || k == 4 || k == 5 ? 1.0 : 0.0), d = c.at.zw;
    bool even = c.how.z > 0.5;
    if (even && part == 2) return;
    vec3 bX, bY, bZ;
    enuBasis(pc.obs.xyz, bX, bY, bZ);   // (WGSL takes no global as an out parameter)
    gX = bX, gY = bY, gZ = bZ;

    float up = part == 2 ? 0.05 : 0.7, front = part == 0 ? 2.1 : -2.1, wM, w0, w1;
    vec2  side = vec2(d.y, -d.x);
    vec3  P = onGround(c.at.xy + (part == 2 ? 4.0 : even ? -0.5 * c.how.x : front) * d, up);
    float r = length(P);
    vec2  S = onScreen(P, w0), S1;
    if (w0 < 1.0) return;
    float pxM = 0.5 * pc.proj.y * pc.proj.w / r, least = 1.25 * pc.look.z;   // px a metre there
    vec3  toEye = -P / r;
    float len, sg0, sg1, kind, B = c.how.y * pc.look.x;
    if (part == 2) {
        // What the low beam lights: from 4 m on, 25 m long, wider with the distance.
        vec3 Q = onGround(c.at.xy + 28.0 * d, up);
        S1 = onScreen(Q, w1);
        if (w1 < 1.0) return;
        vec2 e = onScreen(P + vec3(side, 0.0), wM) - S, f = S1 - S;
        len = length(f);
        f = len > 1e-3 ? f / len : vec2(1.0, 0.0);
        float a = abs(e.x * f.y - e.y * f.x), own0 = 1.6 * a, own1 = 4.0 * a;
        sg0 = max(own0, least), sg1 = max(own1, least);
        // (as much light as it has on the picture, spread over a pixel)
        vLight = vec3(1.12, 0.98, 0.78) * (kPoolL * B * min(own0 / sg0 * 0.5 + own1 / sg1 * 0.5, 1.0) * min(len / (2.0 * least), 1.0)) * smoothstep(0.02, 0.2, toEye.z);
        kind = 2.0;
        r *= 0.98;
    } else {
        float cs = dot(vec3(d, 0.0), toEye) * (part == 0 ? 1.0 : -1.0);
        float I = part == 0 ? kHeadI * (0.05 * smoothstep(-0.15, 0.2, cs) + 0.95 * smoothstep(0.35, 0.97, cs))
                            : kTailI * (0.10 * smoothstep(-0.15, 0.2, cs) + 0.90 * smoothstep(0.1, 0.8, cs));
        if (I * B <= 0.0) return;
        float L = c.how.x;
        // Two lamps, or, when it moves far in a frame, the stroke it draws.
        vec2 e = (onScreen(P + vec3(side * 0.7, 0.0), wM) - S), b;
        vec3 Q = even ? onGround(c.at.xy + 0.5 * L * d, up) : onGround(c.at.xy + (front - L) * d, up);
        b = onScreen(Q, w1);
        if (w1 < 1.0) return;
        kind = 0.0;
        if (even) { S1 = b; kind = 1.0; }
        else if (L > 2.0) { S1 = b; kind = 1.0; }   // (by its metres, not by what shows of them: a car changed from one to the other on its way)
        else { S1 = S + e; S -= e; }
        len = length(S1 - S);
        sg0 = sg1 = max(0.09 * pxM, least);
        if (even) sg0 = max(1.5 * pxM, least), sg1 = max(0.75 * pc.proj.y * pc.proj.w / length(Q), least);   // (the lanes, not a thread)
        // I candela (of a kind) at r metres: the light on the picture, over the shape's pixels.
        vLight = (part == 0 ? kHead : kTail) * (I * B * 400.0 * pxM * pxM / (6.2831853 * sg0 * sg0) * (kind > 0.5 ? 1.0 : 0.5)) * 1e-4;
        if (kind > 0.5) vLight *= 2.5066283 * sg0 / max(len, 2.5066283 * sg0);
    }
    // Behind a hill, or a cloud. (The farthest of the texels round it: the ground's own distance jumps at a grazing angle.)
    vec2  uv = S / pc.proj.zw;
    ivec2 ds = textureSize(sceneDepthTex, 0), t0 = ivec2(uv * vec2(ds));
    float far = 0.0;
    for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x) far = max(far, texelFetch(sceneDepthTex, clamp(t0 + ivec2(x, y), ivec2(0), ds - 1), 0).r);
    float seen = smoothstep(0.90, 0.97, (far + 6.0) / r);
    if (pc.look.y > 0.5) seen *= cloudPointVisibilityAt(cloudTargetA, cloudTargetB, clamp(uv, 0.0, 1.0), r, 1.0);
    vLight *= seen;
    if (max(vLight.r, vLight.g) * pc.obs.w < 2e-3) return;

    vec2  f = len > 1e-3 ? (S1 - S) / len : vec2(1.0, 0.0);
    float m = (kind < 1.5 ? 6.0 : 3.0) * max(sg0, sg1) + 1.0;       // (a lamp has a faint halo)
    vAt = vec2(mix(-m, len + m, corner.x), mix(-m, m, corner.y));
    vShape = vec4(len, sg0, sg1, kind);
    gl_Position = vec4((S + f * vAt.x + vec2(-f.y, f.x) * vAt.y) / pc.proj.zw * 2.0 - 1.0, 0.5, 1.0);
#endif
}
