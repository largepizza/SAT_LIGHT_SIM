#version 450
// The Sun's shadow maps of the scene's hero meshes (2026-12-08, mesh rework phase 2; SatMeshRenderer::recordShadowMaps).
// Depth only: every component of an instance, render-only parts too, posed exactly as sat_mesh.vert draws it
// (include/sat_mesh_pose.glsl), seen from the Sun through one hero's orthographic frustum (the push constant).

#include "sat_mesh_common.glsl"
#include "sat_mesh_pose.glsl"

layout(location = 0) in vec3 inPos;     // rest pose, body frame (m)
layout(location = 2) in vec2 inUv;      // metres along the surface (an open lattice's members)
layout(location = 3) in uint inPacked;  // group | material << 8 | component << 20

layout(location = 0) out vec2 vUv;
layout(location = 1) flat out uint vMaterial; // global material index

layout(push_constant) uniform ShadowPC {
    mat4 lightVP; // world (the scene's camera-relative frame) -> the layer's clip space (z 0 at the Sun's side .. 1)
    vec4 pad[4];
} spc;

void main()
{
    MeshInstance inst = instances[gl_InstanceIndex];
    uint g = inPacked & 0xFFu;
    uint comp = (inPacked >> 20) & 0xFFFu;
    vec3 pos = inPos, nrm = vec3(0.0, 0.0, 1.0);
    meshPoseRest(inst, comp, pos, nrm);
    vUv = inUv;
    vMaterial = inst.firstMaterial + ((inPacked >> 8) & 0xFFFu);
    gl_Position = spc.lightVP * vec4(meshPoseWorld(inst, g, comp, instGroupRot(inst, g), pos), 1.0);
    // A station's module not launched yet: no area, no shadow (as sat_mesh.vert).
    if (instCompAbsent(inst, comp))
        gl_Position = vec4(0.0, 0.0, -2.0, 1.0);
}
