#ifndef SATLIGHTSIM_SAT_MESH_POSE_GLSL
#define SATLIGHTSIM_SAT_MESH_POSE_GLSL
// A mesh vertex's pose (sat_mesh.vert, mesh_shadow.vert; include sat_mesh_common.glsl first). One body for the scene's
// G-buffer pass, the forward passes and the Sun's shadow maps, so a shadow is always cast by the part as it is drawn.

// The rest-pose position and normal of a vertex of component `comp`, in its group's frame, after the part's own
// deployment state: stowed, then folded about its hinge.
void meshPoseRest(MeshInstance inst, uint comp, inout vec3 pos, inout vec3 nrm)
{
    // Stowed (a satellite still unfolding after its release): the part packs toward its root along its stow axis
    // (positions scaled by sc beyond the root plane; normals by the inverse transpose).
    vec3 sa;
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
}

// Its world position: posed by its attitude group g (rotation R), world = origin + R·rest + t (+ its joint's pivot).
vec3 meshPoseWorld(MeshInstance inst, uint g, uint comp, mat3 R, vec3 pos)
{
    return inst.origin.xyz + R * pos + inst.trans[g].xyz + instPivotOffset(inst, g, comp);
}

#endif // SATLIGHTSIM_SAT_MESH_POSE_GLSL
