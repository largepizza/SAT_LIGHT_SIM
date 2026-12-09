#ifndef SATLIGHTSIM_SAT_MESH_LATTICE_GLSL
#define SATLIGHTSIM_SAT_MESH_LATTICE_GLSL
// Filtered line / grid cover and the open lattice's (sat_mesh.frag, mesh_shadow.frag: moved here unchanged,
// 2026-12-08, so the Sun's shadow maps cut the same truss the scene draws). Include after sat_mesh_common.glsl,
// in a fragment shader that declares `vUv` (metres along the surface).

// Fraction of a pixel footprint covered by periodic lines: each period (length 1, in period units)
// starts with a line of width w (0..1); x is the position, f the footprint width, both in periods.
// lineBox is the exact box filter of the pattern (after Inigo Quilez's filtered grid): its average over any
// area is the true line fraction, so the pattern keeps its mean at every distance.
// lineCover is that box averaged at four offsets across the footprint: nearly a TENT two footprints wide
// (2026-12-08, issue_20261208_185855). With the box alone a line narrower than a pixel sat wholly in one pixel row
// and jumped to the next as it moved: drawn at the swapchain's resolution with no temporal filter (the deferred mesh
// pipeline), a solar array's cell gaps were stepped dashes that crawled with every sub-pixel of motion (0.3 px a
// frame: 6.9 levels of frame-to-frame change inside a Starmind panel against 3.0 through the sky TAA). The tent hands
// a line over from one row to the next in proportion, as a bilinear reconstruction does. Mean-preserving like the box.
float lineBox(float x, float w, float f)
{
    float a = x + 0.5 * f, b = x - 0.5 * f;
    float ia = floor(a) * w + min(fract(a), w);
    float ib = floor(b) * w + min(fract(b), w);
    return (ia - ib) / f;
}
float lineCover(float x, float w, float f)
{
    f = max(f, 1e-4);
    return clamp(0.25 * (lineBox(x - 0.375 * f, w, f) + lineBox(x - 0.125 * f, w, f) +
                         lineBox(x + 0.125 * f, w, f) + lineBox(x + 0.375 * f, w, f)), 0.0, 1.0);
}
// Grid of lines in both directions: p and fw (= fwidth(p)) in period units, w the line fraction.
float gridCover(vec2 p, vec2 w, vec2 fw)
{
    vec2 c = vec2(lineCover(p.x, w.x, fw.x), lineCover(p.y, w.y, fw.y));
    return 1.0 - (1.0 - c.x) * (1.0 - c.y);
}

// ── Open lattice (truss): which pixels are members ───────────────────────────────────────────
// Members on a square bay grid (pitch lattice.y, UV metres from a face corner) in both directions,
// plus one diagonal per bay, alternating like a Warren truss; member width lattice.z bays, sized on
// the CPU so the drawn area fraction is the material's coverage (the photometry's). Box-filtered
// over the pixel, then kept with that probability against a fixed per-pixel threshold: sharp members
// close up, and at a distance, where a member is sub-pixel, the right fraction of pixels — the far
// side's inner faces showing through the rest — with no shimmer while the view is still.
float latticeCover(MeshMaterial mat)
{
    const float P = mat.lattice.y, x = mat.lattice.z;
    vec2 b  = vUv / P;                       // bay units
    vec2 fw = max(fwidth(b), vec2(1e-5));
    // Grid members centred on the bay edges: shift by half a member so lineCover's line starts there.
    float grid = gridCover(b + 0.5 * x, vec2(x), fw);
    // One diagonal per bay, direction alternating with the bay parity.
    vec2  cell = floor(b), f = b - cell;
    bool  up   = mod(cell.x + cell.y, 2.0) < 0.5;
    float s    = up ? (f.x - f.y) : (f.x + f.y - 1.0);          // signed offset from the diagonal
    float d    = abs(s) * 0.70710678;                            // perpendicular distance, bays
    float fwd  = 0.70710678 * (fw.x + fw.y) * 0.5;
    float diag = 1.0 - smoothstep(0.5 * x - fwd, 0.5 * x + fwd, d);
    return mat.lattice.w > 1.5 ? grid : max(grid, diag); // a grid fin: plates, no diagonals
}

#endif // SATLIGHTSIM_SAT_MESH_LATTICE_GLSL
