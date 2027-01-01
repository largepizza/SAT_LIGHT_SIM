#version 450
// ── glare.vert — per-satellite glare sprites (2026-09-24) ─────────────────────────────────────
// The bloom (flare_source → flare_blur → flare_composite) is a broad, quarter-resolution glow: right
// for a crowd of satellites, but a single bright glint came out as a soft, six-pointed white blob.
// This pass draws, at FULL resolution over the composite, a glare sprite for each satellite bright
// enough to bloom at all: a sharp core, a tight halo and thin spikes (include/glare.glsl). Same
// compact visible list, projection and occlusion tests as flare_source.*;
// occlusion is tested at the SOURCE's screen position (a sprite pixel far from it says nothing about
// the source's visibility), in the fragment stage, where those textures' barriers already point.

struct SatVisible { // GpuSatVisible (SatelliteSim.h)
    vec3  skyDir;
    float flareIntensity;
    uint  color;
    float angularSize;
    float rangeM;
    float glareFlare; // sat_flare.comp: a point-like mesh's glare (its sprite's effectFlare x glare keep)
};
layout(set = 0, binding = 1) readonly buffer SatVisibleBuf { SatVisible satellites[]; };

#define GLARE_GRID_SET 1
#define GLARE_GRID_BINDING 1
#include "glare.glsl"
#include "cloud_occlusion.glsl"
#include "mesh_hide.glsl"

layout(set = 0, binding = 5) uniform sampler2D cloudTargetA;
layout(set = 0, binding = 6) uniform sampler2D cloudTargetB;
layout(set = 0, binding = 7) uniform sampler2D sceneDepthTex;

layout(location = 0) out vec3  gColor;
layout(location = 1) out float gStrength; // 0..1+: how far past the threshold
layout(location = 2) out float gRadiusPx;
layout(location = 4) flat out vec3 gSrc;  // xy = the source's screen uv, z = its range (m)
layout(location = 5) out vec2  gKeep;     // in a cluster: the share of its spikes it keeps, its halo's width (glare.glsl)
#ifdef GLARE_GRID_EIGHT
layout(location = 6) flat out vec2 gDrawn; // a phone's: half the size it is drawn at (px), the source's visibility
#endif

void cull()
{
    gl_Position  = vec4(0.0, 0.0, 2.0, 1.0);
    gl_PointSize = 1.0;
    gColor = vec3(0.0);
    gStrength = 0.0;
    gRadiusPx = 0.0;
    gSrc = vec3(0.0);
    gKeep = vec2(0.0);
#ifdef GLARE_GRID_EIGHT
    gDrawn = vec2(0.0);
#endif
}

void main()
{
    SatVisible sat = satellites[gl_VertexIndex];
    // The bloom's own response (flare_source.frag): 0 below effectFlare 1 (~ mag 0.8), up to 4.
    // A satellite handing over to its mesh keeps its glare here, at its centre, while the mesh is
    // still point-like (the record's last field), after its point and bloom have gone.
    // Up to 8 (effectFlare 65536, ~magnitude -10; it was 4, ~-4.5, while sat_flare.comp's ceiling capped the record
    // at ~-3 anyway): a far brighter flare glares wider and stronger instead of looking the same.
    vec4  colA = unpackUnorm4x8(sat.color);
    // colA.a = bloomGlareKeep (sat_flare.comp): 0 for grey diffuse/Earth-lit resolved sprites, 1 for unresolved
    // points; sat.glareFlare already carries the CPU's specular glintShare handoff unaffected by colA.a.
    float b = glareLogB(max(sat.flareIntensity * colA.a, sat.glareFlare));
    float s = b - gpc.threshold;
#ifdef GLARE_GRID_EIGHT   // (a phone: how far the eye went since the list was made, SatelliteSim::phoneListView)
    vec3 cam = (gpc.skyView * vec4(sat.skyDir, sat.rangeM > 0.0 ? 1.0 / sat.rangeM : 0.0)).xyz;
#else
    vec3 cam = (gpc.skyView * vec4(sat.skyDir, 0.0)).xyz;
#endif
    if (s <= 0.0 || cam.z >= -0.001 || gpc.gain <= 0.0) { cull(); return; }

    float tanHalfFov = tan(gpc.fovYRad * 0.5);
    vec2  ndc = vec2(cam.x / (-cam.z) / (tanHalfFov * gpc.aspect), -cam.y / (-cam.z) / tanHalfFov);
    if (any(greaterThan(abs(ndc), vec2(1.3)))) { cull(); return; }

    // A light on the ground (glareFlare -1) behind a model; a satellite's own model stands before its centre.
    if (sat.glareFlare < -0.5 && behindMesh(ndc * 0.5 + 0.5, kGroundLightNear * sat.rangeM)) { cull(); return; }

    float radius = gpc.sizePx * (0.6 + s) * glareNearScale(sat.rangeM); // a near source glares wider
    gl_Position  = vec4(ndc, 0.5, 1.0);
    gl_PointSize = min(2.0 * radius, gpc.maxPointSize);
    gColor    = unpackUnorm4x8(sat.color).rgb;
    gStrength = s * gpc.gain;
    gRadiusPx = gl_PointSize * 0.5;
    gSrc  = vec3(ndc * 0.5 + 0.5, sat.rangeM > 0.0 ? sat.rangeM : 5.0e29);
    // Its share of the spikes (and its halo's width) among the glaring sources around it (glare_cluster.comp wrote the grid with the
    // same weight and visibility: alone, it keeps them all).
    float vis = cloudPointVisibilityAt(cloudTargetA, cloudTargetB, gSrc.xy, gSrc.z, 1.0);
    if (textureLod(sceneDepthTex, gSrc.xy, 0.0).r < gSrc.z) vis = 0.0;
    gKeep = glareClusterKeep(gSrc.xy * gpc.screenSizePx, glareClusterQ(s, vis), radius);
#ifdef GLARE_GRID_EIGHT
    // Most of a glare's square is empty: its halo falls off within a third of the radius, and in a cluster it has no spikes. Drawn only as far as
    // it adds a 16384th; its shape is that of the full radius. (A crowd's halos add up: no coarser.)
    if (vis <= 0.001) { cull(); return; }
    float most = gStrength * vis;
    if (0.6 * gKeep.x * most < 1.0 / 2048.0) gKeep.x = 0.0;
    float halo = (0.05 * gRadiusPx + 1.5) * gKeep.y * log(max(0.4 * most * 16384.0, 1.0)), core = 1.5 * 4.6;
    // The longest spike ends at that share of the radius (glareProfile's len), and before it where it falls under a 4096th.
    float spike = gKeep.x > 0.0 ? gRadiusPx * mix(0.55, 1.0, gKeep.x) * (1.0 - pow(min(1.0 / (4096.0 * 0.6 * gKeep.x * most), 1.0), 1.0 / max(gpc.falloff, 0.1))) : 0.0;
    gDrawn = vec2(min(max(max(halo, core), spike), gRadiusPx), vis);
    gl_PointSize = 2.0 * gDrawn.x;
#endif
}
