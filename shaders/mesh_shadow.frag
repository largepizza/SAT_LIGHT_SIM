#version 450
// The Sun's shadow maps of the scene's hero meshes (mesh_shadow.vert): depth only. A solid part writes its depth.
// An open lattice (a truss, a grid fin) keeps a share of its texels:
//   members a few texels wide or less (the ISS's truss in a map of the whole station: 11 cm a texel) — the lattice's
//     MEAN cover against a 3x3 ordered threshold in the map's own texels (10 levels). The lighting's PCF
//     (mesh_deferred_light.comp shadowMapSun) is a 3x3 grid of bilinear taps one texel apart, which sums a pattern
//     of period 3 to exactly its mean, so it reads an even partial shadow, 1 - cover of the sunlight, with no trace
//     of the pattern. Drawing the members themselves at that size made a blotched shadow: four faces of bars two
//     texels wide, blurred over four. (Every face keeps the SAME texels, so a box truss the light crosses twice
//     shades by one face's cover, not 1 - (1 - cover)^2: lighter than the truth, even, and stable);
//   members six texels wide or more (the map zoomed in on what the camera sees) — the members themselves, cut at
//     half cover.
// The threshold pattern is fixed to the hero (the map's grid is anchored to its body), so it does not crawl.

#include "sat_mesh_common.glsl"

layout(location = 0) in vec2 vUv;
layout(location = 1) flat in uint vMaterial;

#include "sat_mesh_lattice.glsl"

const float kDither3[9] = float[9](0.5, 5.5, 7.5, 6.5, 2.5, 3.5, 4.5, 8.5, 1.5);

void main()
{
    MeshMaterial mat = materials[vMaterial];
    if (mat.lattice.x < 1.0) {
        vec2  fwb = max(fwidth(vUv / mat.lattice.y), vec2(1e-5));   // bays a texel
        float resolved = smoothstep(3.0, 6.0, mat.lattice.z / max(fwb.x, fwb.y)); // a member's width in texels
        float keep = mix(mat.lattice.x, latticeCover(mat), resolved);
        ivec2 t = ivec2(gl_FragCoord.xy) % 3;
        if (keep * 9.0 <= mix(kDither3[t.y * 3 + t.x], 4.5, resolved)) discard;
    }
}
