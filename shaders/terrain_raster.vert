#version 450
#extension GL_EXT_control_flow_attributes : require // [[dont_unroll]] in terrain_detail.glsl

// ── The rasterized terrain depth (render backend phase 3) ───────────────────────────────────────────────────────────
// Draws the ground as a GPU-displaced mesh into a hardware depth buffer (D32, reverse-Z, no fragment shader). It
// replaces scene_depth.comp's quarter-resolution march from the eye: the half-resolution depth pass starts each ray
// at this depth instead (scene_depth.comp -DSD_RASTER), a step or two from the surface.
//
// The mesh is a polar grid round the observer's nadir, on the sea-level sphere: column = azimuth, ring k at the ground
// distance a sinh(c k). With a = the eye's height above the nearest ground, a ring's spacing is c x its distance from
// the eye, and c ~ 1.2% is the march's own geometry LOD (tdGeomLodM), so the mesh resolves the surface the march
// defines at every range with one index buffer: centimetres under a 2-m eye, kilometres at the limb from orbit.
// Every ray from the eye keeps the azimuth of its ground track, so the sectors outside the frustum's azimuth range
// hold nothing it can see: the CPU draws the others (instance = sector).
//
// Each vertex is lifted to the height the march intersects: the DEM (tdDemAt: water levels, launch pads, coast
// patches), the detail's value octaves from the height clipmap at the vertex's geometry LOD, and the erosion octaves
// evaluated at the vertex. Nothing reads this depth as the surface: it is a starting distance, and the pass that
// reads it steps back when a start lies inside the true surface (the mesh is linear between vertices; the surface
// is not).
//
// No vertex buffer: the index buffer addresses (ring, column in sector) as ring * (kTrSectorCols + 1) + column.

layout(push_constant) uniform PC {
    mat4  skyView;          // ENU → camera space                          — offset 0
    float fovYRad;          //                                              — offset 64
    float aspect;           // the true swapchain aspect                    — offset 68
    uint  debugDisableMask; // (unused here)                                — offset 72
    float pad0;             //                                              — offset 76
    vec4  obsECEFDir;       // xyz = observer ECEF unit vec, w = height     — offset 80
    vec4  grid;             // x = a (m), y = c, z = the depth pass's pixel angle (rad), w = lift (x the LOD) — offset 96
} pc;

layout(set = 0, binding = 0) uniform sampler2D earthElevTex;
layout(set = 0, binding = 1) uniform sampler2D earthSpecTex;
#define CLOUD_PARAMS_BINDING 4
#include "cloud_params.glsl"
// x = the observer's eye ground height with terrain detail (scene_depth.comp's frame pass, earlier this frame).
layout(set = 0, binding = 5, std430) readonly buffer TerrainFrame { vec4 terrainFrame; };

#include "common.glsl"
#include "terrain.glsl"
#ifndef TD_CLIPMAP
#define TD_CLIPMAP   // the value octaves from the height clipmap (set 1): this pass exists only where it does
#endif
#include "terrain_detail.glsl"
#include "terrain_raster.glsl"

void main() {
    const int stride = kTrSectorCols + 1;
    int   ring = gl_VertexIndex / stride;
    int   col  = (gl_VertexIndex % stride + kTrSectorCols * gl_InstanceIndex) & (kTrAzCols - 1);
    // Azimuth from north, clockwise (the CPU's sector culling uses the same).
    float az  = float(col) * (2.0 * PI / float(kTrAzCols));
    float rho = pc.grid.x * sinh(pc.grid.y * float(ring));
    float th  = rho / R_EARTH;
    float sT  = sin(th), cT = cos(th), sH = sin(0.5 * th);
    vec2  hz  = vec2(sin(az), cos(az));
    // The vertex's sea-level point, as an offset from the observer's (z formed without the 6.4e6-m cancellation),
    // and the up there.
    vec3  q0  = vec3(R_EARTH * sT * hz, -2.0 * R_EARTH * sH * sH);
    vec3  up  = vec3(sT * hz, cT);

    vec3 enuX, enuY, enuZ;
    enuBasis(pc.obsECEFDir.xyz, enuX, enuY, enuZ);

    float h0, hMip3;
    tdDemAt(earthElevTex, earthSpecTex, q0, enuX, enuY, enuZ, h0, hMip3);
    vec3  eye = vec3(0.0, 0.0, terrainFrame.x + 2.0);
    float H   = h0;
    if (tdEnabled()) {
        float t   = length(q0 + h0 * up - eye);
        float lod = tdGeomLodM(t, pc.grid.z);
        TdState st = tdBegin(q0, enuX, enuY, enuZ, h0, hMip3);
        tdClipErosion(earthElevTex, st, q0, enuX, enuY, enuZ, lod);
        // The lift (pc.grid.w, clouds.terrain_raster_lift, default 0): a triangle cuts the corner of every bump
        // between its vertices, by up to the amplitude of the octaves near the mesh's spacing (the LOD); raised by a
        // fraction of that, most starts lie just outside the surface. Measured SLOWER than no lift (the depth pass
        // marches in from the raised mesh for longer than it steps back from an unraised one), so it ships at 0.
        // Only where there is detail: flat ground stays where it is at any setting.
        float kf   = clamp(log2(kTdBaseCellM / max(2.0 * lod, 1e-3)), 0.0, float(kTdOctaves - 1));
        float lift = pc.grid.w * st.amp0 * pow(cloud.terrainDetailGain, kf) * min(1.0, lod * lod * (1.0 / 64.0));
        H += tdClipH(q0, enuX, enuY, enuZ, lod) + st.hEro + lift;
    }
    vec3 v = mat3(pc.skyView) * (q0 + H * up - eye);
    float tanH = tan(0.5 * pc.fovYRad);
    gl_Position = vec4(v.x / (tanH * pc.aspect), -v.y / tanH, kTrNearM, -v.z);
}
