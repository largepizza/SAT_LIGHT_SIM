#version 450
// Satellite mesh (lighting overhaul Phase 4). One instance per gl_InstanceIndex (the draw's
// firstInstance selects it); each vertex is posed by its attitude group: world = origin + R·rest + t.

#include "sat_mesh_common.glsl"

layout(location = 0) in vec3 inPos;     // rest pose, body frame (m)
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec2 inUv;      // metres along the surface
layout(location = 3) in uint inPacked;  // group | material << 8 | component << 20

layout(location = 0) out vec3 vWorld;
layout(location = 1) out vec3 vNormal;
layout(location = 2) out vec2 vUv;
layout(location = 3) flat out uint vMaterial;  // global material index
layout(location = 4) flat out uint vComponent;
layout(location = 5) flat out uint vInstance;
layout(location = 6) out vec3 vRest;         // rest-pose body position (procedural patterns)
layout(location = 7) flat out uint vGroup;
layout(location = 8) out vec3 vRestNormal;   // rest-pose body normal (the lobe explorer's colour-by-lobe)
// The scene pass draws each mesh twice (a depth pre-pass, then shading with depth EQUAL): both must
// produce bit-identical positions.
invariant gl_Position;

void main()
{
    MeshInstance inst = instances[gl_InstanceIndex];
    uint g = inPacked & 0xFFu;
    mat3 R = instGroupRot(inst, g);
    uint comp = (inPacked >> 20) & 0xFFFu;
    // Stowed (a satellite still unfolding after its release): the part packs toward its root along its stow axis
    // (positions scaled by sc beyond the root plane; normals by the inverse transpose).
    vec3 pos = inPos, nrm = inNormal, sa;
    float sroot;
    bool sradial;
    float sc = instStowScale(inst, comp, sa, sroot, sradial);
    if (sc < 1.0) {
        if (sradial) {
            // A sail (2026-11-04): the extent across the axis shrinks toward it (normals: inverse transpose).
            vec3 along = sa * dot(sa, pos);
            pos = along + (pos - along) * sc;
            vec3 nAlong = sa * dot(sa, nrm);
            nrm = normalize(nAlong + (nrm - nAlong) * (1.0 / max(sc, 1e-3)));
        } else {
            pos -= sa * ((1.0 - sc) * max(dot(sa, pos) - sroot, 0.0));
            nrm = normalize(nrm + sa * (dot(sa, nrm) * (1.0 / max(sc, 1e-3) - 1.0)));
        }
    }
    // Folded (launches, 2026-10-20): then turned about its hinge line.
    vec3 fpnt, fax;
    float fa = instFoldAngle(inst, comp, fpnt, fax);
    if (fa != 0.0) {
        pos = fpnt + rotateAbout(pos - fpnt, fax, fa);
        nrm = rotateAbout(nrm, fax, fa);
    }
    vWorld  = inst.origin.xyz + R * pos + inst.trans[g].xyz + instPivotOffset(inst, g, comp);
    vNormal = R * nrm;
    vUv     = inUv;
    vMaterial  = inst.firstMaterial + ((inPacked >> 8) & 0xFFFu);
    vComponent = (inPacked >> 20) & 0xFFFu;
    vInstance  = uint(gl_InstanceIndex);
    vRest      = inPos;
    vGroup     = g;
    vRestNormal = inNormal;
    gl_Position = frame.viewProj * vec4(vWorld, 1.0);
    // A station's module not launched yet (2026-10-21): every vertex of the part at one point outside the clip volume,
    // so its triangles have no area and draw nothing (the same in the depth pre-pass and the shading pass).
    if (instCompAbsent(inst, comp))
        gl_Position = vec4(0.0, 0.0, -2.0, 1.0);
}
