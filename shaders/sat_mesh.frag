#version 450
// Satellite mesh shading (lighting overhaul Phase 4, .plans/SAT_RENDERER_PHASE4.md).
//
// Units: sat_sky.frag's pre-exposure radiance, "π × radiance per unit solar irradiance" — a sunlit
// white Lambertian face reads its albedo × cos, as terrain does. The BRDF is the photometry's
// (modelFlux / lobeIntensity): Lambert + GGX (or Beckmann) · Schlick · Smith, with the sun's disc
// folded into α (sunA2: anisotropic, as the photometry) and a material's haze lobe (specCosMat), so summing a
// render's pixels reproduces the lobe model's intensity.
//   sun          direct, × litFactor (Earth shadow) × tint, shadowed by the model's own primitives
//   earthshine   diffuse from the whole lit Earth cap (SatEarthLight, the photometry's table) — or,
//                with an environment probe, the probe's SH irradiance: the full renderer's Earth
//                (clouds, oceans, terminator, city lights, aurora) as seen from this satellite
//   reflections  the reflected ray into the probe (SatEnvProbes: sat_sky.frag -DSKY_ENV cube faces,
//                a mip per roughness), else into earth_env.glsl (the analytic Potato-derived
//                fallback) — replaces the earthshine specular lobe, which it contains
//   moonlight    diffuse, directional

// The scene (2026-12-08, CMakeLists: sat_mesh_gbuf.frag.spv): MESH_GBUF_PASS writes the surface into the 4x MSAA
// G-buffer of include/mesh_gbuf.glsl instead of shading it; mesh_deferred_light.comp lights and resolves it
// (docs/subsystems/satellites.md "Deferred mesh pipeline"). This file's own shading is the model viewer's and the
// photometric check's. The two must stay in step: the lighting model is include/sat_mesh_light.glsl for both.

#include "common.glsl"
#include "terrain.glsl"
#include "sat_mesh_common.glsl"
#include "earth_env.glsl"

layout(location = 0) in vec3 vWorld;
layout(location = 1) in vec3 vNormal;
layout(location = 2) in vec2 vUv;
layout(location = 3) flat in uint vMaterial;
layout(location = 4) flat in uint vComponent;
layout(location = 5) flat in uint vInstance;
layout(location = 6) in vec3 vRest;
layout(location = 7) flat in uint vGroup;
layout(location = 8) in vec3 vRestNormal; // rest-pose body normal (the lobe explorer's colour-by-lobe)

#ifdef MESH_GBUF_PASS
#include "mesh_gbuf.glsl"
layout(location = 0) out vec4  outG0;
layout(location = 1) out vec4  outG1;
layout(location = 2) out vec4  outG2;
layout(location = 3) out float outG3;
#else
layout(location = 0) out vec4 outColor;
layout(location = 1) out float outDist; // other modes have no attachment at location 1 and the write is dropped
#endif

// Environment probes (SatEnvProbes, 2026-09-24): set 1 is this instance's probe, bound per draw;
// binding 8 holds every probe's order-2 SH irradiance (env_probe_sh.comp): E(n)/π = Σ c_k·P_k(n).
layout(set = 1, binding = 0) uniform samplerCube probeTex;
#define MESH_SELF_COMPONENT vComponent
#include "sat_mesh_light.glsl"

// ── Procedural surface detail (SatSurfacePattern, SatModel.h) ────────────────────────────────
// Visual only, and photometrically neutral: each pattern scales the diffuse albedo by a factor whose
// AREA-WEIGHTED MEAN is 1, so the lobe model's scalar albedo stays the average of what is drawn. The
// specular part is left alone (the cover glass over solar cells is continuous). Every pattern fades
// to the plain material once its features shrink below a pixel (`resolve`), so a distant model
// shades exactly like the photometry.
uint hashU(uvec3 v)
{
    uint h = v.x * 0x8da6b343u ^ v.y * 0xd8163841u ^ v.z * 0xcb1ab31fu;
    h ^= h >> 16; h *= 0x7feb352du; h ^= h >> 15; h *= 0x846ca68bu; h ^= h >> 16;
    return h;
}
vec3 hash3(uvec3 v)
{
    uint h = hashU(v);
    return vec3(h & 0x3FFu, (h >> 10) & 0x3FFu, (h >> 20) & 0x3FFu) / 1023.0;
}
vec3 valueNoise3(vec3 p) // three decorrelated channels of trilinear value noise, 0..1
{
    vec3 i = floor(p), f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    ivec3 b = ivec3(i);
    vec3 r = vec3(0.0);
    for (int k = 0; k < 8; ++k) {
        ivec3 o = ivec3(k & 1, (k >> 1) & 1, (k >> 2) & 1);
        vec3 w = mix(1.0 - f, f, vec3(o));
        r += w.x * w.y * w.z * hash3(uvec3(b + o + ivec3(4096)));
    }
    return r;
}

struct Surface {
    vec3  N;        // shading normal (world)
    vec3  tint;     // diffuse colour
    float albedoM;  // albedo multiplier (area mean 1)
    float rough;    // roughness actually used
    float transM;   // transmission multiplier (area mean 1): the gaps between cells carry it all
};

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
// Tilts N by a small random rotation seeded by `cell` (rest-frame jitter, posed with the group).
vec3 jitterNormal(vec3 N, mat3 R, ivec2 cell, float amount)
{
    vec3 j = hash3(uvec3(ivec3(cell + ivec2(8192), int(vMaterial)))) - 0.5;
    vec3 t = R * j;
    return normalize(N + amount * (t - dot(t, N) * N));
}

Surface applyPattern(MeshMaterial mat, MeshInstance inst, vec3 N)
{
    Surface s = Surface(N, mat.color, 1.0, mat.roughness, 1.0);
    if (frame.params.z < 0.5)
        return s;
    const vec2  fwUv   = max(fwidth(vUv), vec2(1e-6));       // metres per pixel along u, v
    const float pxRest = max(length(fwidth(vRest)), 1e-6);
    const mat3  R      = instGroupRot(inst, vGroup);
    if (mat.pattern == 1u) {
        // Solar array: 8 x 4 cm cells with 2.5 mm gaps, grouped into 0.4 m modules with 1 cm gaps;
        // both gaps show the lighter substrate. Each module sits ~0.25 deg off the panel plane (each
        // cell ~0.5 deg once resolved), so a glint breaks up module by module, then cell by cell.
        const vec2 cellP = vec2(0.080, 0.040), modP = vec2(0.40, 0.40);
        const vec2 cellW = vec2(0.0025) / cellP, modW = vec2(0.010) / modP;
        float gapCells = gridCover(vUv / cellP, cellW, fwUv / cellP);
        float gapMods  = gridCover(vUv / modP, modW, fwUv / modP);
        float gap = 1.0 - (1.0 - gapCells) * (1.0 - gapMods);
        // Mean-preserving: the area mean of the multiplier is exactly 1.
        vec2  fc = 1.0 - cellW, fm = 1.0 - modW;
        float gFrac = 1.0 - fc.x * fc.y * fm.x * fm.y;
        const float mGap = 4.0;
        float mCell = (1.0 - gFrac * mGap) / (1.0 - gFrac);
        s.albedoM = mix(mCell, mGap, gap);
        s.tint    = mix(mat.color, vec3(0.85, 0.82, 0.70), gap);
        s.transM  = gap / gFrac; // only the open substrate between cells lets light through
#ifdef MESH_GBUF_PASS
        // The module tilt fades out as a module shrinks under ~3 pixels (2026-12-08, issue_20261208_185855): a tilt per
        // module with a module a pixel wide gave every pixel its own normal under a sharp lobe, and the panel shimmered
        // as it moved. Unresolved, the panel shades as the plain material: the photometry's.
        const float modRes = 1.0 - smoothstep(0.17, 0.33, max(fwUv.x, fwUv.y) / modP.x);
        s.N = jitterNormal(N, R, ivec2(floor(vUv / modP)), 0.009 * modRes);
#else
        s.N = jitterNormal(N, R, ivec2(floor(vUv / modP)), 0.009);
#endif
        float cellRes = clamp((0.5 * cellP.y - max(fwUv.x, fwUv.y)) / (0.3 * cellP.y), 0.0, 1.0);
        s.N = jitterNormal(s.N, R, ivec2(floor(vUv / cellP)) + ivec2(3000, 0), 0.017 * cellRes);
    } else if (mat.pattern == 2u) {
        // MLI blanket: quilting seams every ~0.35 m (darker stitch lines) and crinkled film as explicit
        // micro-facets (12 cm + 4 cm) with a smaller residual roughness, so it breaks into glints
        // instead of one blurred lobe; statistically about the same spread.
        const float quiltP = 0.35, quiltW = 0.006 / 0.35;
        vec2  q  = vUv / quiltP;
        float st = gridCover(q, vec2(quiltW), fwUv / quiltP);
        const float mSt = 0.45;
        float qFrac = 1.0 - (1.0 - quiltW) * (1.0 - quiltW);
        s.albedoM = mix((1.0 - qFrac * mSt) / (1.0 - qFrac), mSt, st);
        const float scale = 0.12;
        float resolve = clamp((scale - 3.0 * pxRest) / (0.5 * scale), 0.0, 1.0);
        vec3 n3 = (valueNoise3(vRest / scale) - 0.5) + 0.5 * (valueNoise3(vRest / (scale / 3.0) + 17.0) - 0.5);
        vec3 t  = R * n3;
        s.N = normalize(N + resolve * 0.7 * (t - dot(t, N) * N));
        s.rough = mix(mat.roughness, mat.roughness * 0.4, resolve);
    } else if (mat.pattern == 3u) {
        // Panel seams every 0.5 m, 4 mm wide, darker.
        const float pitch = 0.5, w = 0.004 / 0.5;
        float seam = gridCover(vUv / pitch, vec2(w), fwUv / pitch);
        const float mSeam = 0.4;
        float sFrac = 1.0 - (1.0 - w) * (1.0 - w);
        s.albedoM = mix((1.0 - sFrac * mSeam) / (1.0 - sFrac), mSeam, seam);
    } else if (mat.pattern == 5u) {
        // Heat-shield tiles (Starship-style): hexagons 0.31 m across the flats in staggered rows, 6 mm gaps
        // showing the lighter felt under them, each tile a little darker or lighter than the next and ~1.5%
        // pale replacement tiles; each tile ~0.6 deg off the surface. Mean-preserving: tile factors average 1
        // over the population, the gaps' share is taken out of the tiles' level; fades to the plain material
        // once a tile is under ~3 pixels.
        const float tileP = 0.31;                    // across the flats, metres
        vec2  q  = vUv / tileP;
        const vec2 hs = vec2(1.0, 1.7320508);
        vec4  hc = floor(vec4(q, q - vec2(0.5, 1.0)) / hs.xyxy) + 0.5;
        vec4  h  = vec4(q - hc.xy * hs, q - (hc.zw + 0.5) * hs);
        bool  firstSet = dot(h.xy, h.xy) < dot(h.zw, h.zw);
        vec2  lq = firstSet ? h.xy : h.zw;
        vec2  id = firstSet ? hc.xy : hc.zw + 0.5;
        vec2  aq = abs(lq);
        float edge = 0.5 - max(dot(aq, vec2(0.5, 0.8660254)), aq.x); // distance to the tile's edge, tiles
        const float g = 0.003 / tileP;               // half the gap, tiles
        float fw = max(length(fwUv) / tileP, 1e-5);
        float gap = 1.0 - smoothstep(g - 0.5 * fw, g + 0.5 * fw, edge);
        const float gFrac = 4.0 * g;                 // the gap band's share of a hexagon's area
        const float mGap = 6.0;                      // the felt between tiles: off-white under black tiles
        float mTile = (1.0 - gFrac * mGap) / (1.0 - gFrac);
        vec3  hr = hash3(uvec3(ivec3(ivec2(floor(id * 2.0)) + ivec2(16384), 7)));
        // Pale replacement tiles are a grey TILE, darker than the felt round them so their gap outline still shows
        // (2026-10-27, issue 20261027_184725 "Missing tiles on starship"): at 2.5x in the felt's grey (0.62) they
        // filled the whole hexagon in about the gaps' tone and read as tiles missing.
        bool  pale = hr.x < 0.015;
        float shade = pale ? 1.6 : 1.0 + 0.5 * (hr.y - 0.5);
        shade /= 1.009;                              // the population mean (pale tiles included) is 1
        float resolve = clamp((tileP - 3.0 * max(fwUv.x, fwUv.y)) / (3.0 * max(fwUv.x, fwUv.y) + 1e-6), 0.0, 1.0);
        float m = mix(mTile * shade, mGap, gap);
        s.albedoM = mix(1.0, m, resolve);
        s.tint = mix(mix(mat.color, vec3(0.50, 0.50, 0.49), pale ? 1.0 - gap : 0.0), vec3(0.55, 0.53, 0.50), gap * resolve);
        s.N = jitterNormal(N, R, ivec2(floor(id * 2.0)), 0.011 * resolve);
    }
    return s;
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

// ── The lobe explorer's colour-by-lobe (2026-12-01; SatMeshRenderer::setLobeTint, frame.tint) ──────────────────────
// The table of the viewed type: per component (x = its first entry, y = its entry count), then the entries (xyz = a
// lobe's rest-pose normal on that component, w = the lobe). A pixel takes the lobe of its component whose normal is
// nearest its own rest normal: the photometric bake's assignment, read per pixel (no gl_PrimitiveID: that needs the
// geometryShader feature, which MoltenVK lacks).
layout(set = 0, binding = 11, std430) readonly buffer MeshLobeTint { vec4 lobeTint[]; };
int lobeTintPick(uint comp, vec3 n)
{
    if (float(comp) >= frame.tint.z)
        return -1;
    const vec4 h = lobeTint[comp];
    const int first = int(h.x), count = int(h.y);
    int best = -1;
    float bd = -2.0;
    for (int k = 0; k < count; ++k) {
        const vec4 e = lobeTint[first + k];
        const float d = dot(e.xyz, n);
        if (d > bd) { bd = d; best = int(e.w + 0.5); }
    }
    return best;
}
// The explorer's lobe colours (SatelliteSimLobeExplorer.cpp lobeColour: a curated dozen, then golden-angle hues), sRGB.
vec3 lobeTintColour(int i)
{
    const vec3 k[12] = vec3[12](vec3(0.92, 0.34, 0.34), vec3(0.36, 0.72, 0.98), vec3(0.98, 0.79, 0.30),
                                vec3(0.44, 0.82, 0.59), vec3(0.74, 0.48, 0.92), vec3(0.95, 0.60, 0.29),
                                vec3(0.35, 0.88, 0.88), vec3(0.96, 0.52, 0.78), vec3(0.70, 0.86, 0.36),
                                vec3(0.58, 0.62, 0.98), vec3(0.86, 0.70, 0.56), vec3(0.62, 0.90, 0.74));
    if (i < 12)
        return k[max(i, 0)];
    const float h = fract(0.11 + 0.618034 * float(i)) * 6.0, s = 0.55, v = 0.95;
    const float c = v * s, x = c * (1.0 - abs(mod(h, 2.0) - 1.0)), m = v - c;
    vec3 r = h < 1.0 ? vec3(c, x, 0.0) : h < 2.0 ? vec3(x, c, 0.0) : h < 3.0 ? vec3(0.0, c, x)
           : h < 4.0 ? vec3(0.0, x, c) : h < 5.0 ? vec3(x, 0.0, c) : vec3(c, 0.0, x);
    return r + vec3(m);
}

void main()
{
    MeshInstance inst = instances[vInstance];
    MeshMaterial mat  = materials[vMaterial];
    // The haze (packSatMeshMaterial): its fraction in beckmann's high bits, its α in pattern's.
    const float hazeF  = float(mat.beckmann >> 16u) * (1.0 / 65535.0);
    const float hazeAl = float(mat.pattern >> 16u) * (1.0 / 65535.0);
    const float hazeA2 = max(hazeAl * hazeAl, 1e-8);
    const float minK   = 1.0 - float((mat.beckmann >> 1u) & 127u) * (1.0 / 127.0); // Minnaert k (1 = Lambert)
    mat.beckmann &= 0xFFFFu;
    mat.pattern  &= 0xFFFFu;
    // A grid fin's cells finer than a few pixels (2026-10-21: the plates were a speckle of kept / dropped pixels at
    // any normal distance, and swam as the view moved): drawn SOLID, at the grid's mean look (the plates plus the
    // shaded inner walls and back plates seen through the cells), fading in from 6 to 3 px a cell. (Derivatives taken
    // here, in uniform control flow, for the depth pre-pass and the scene pass to agree.)
    vec2  fwUvL    = fwidth(vUv);
    float latSolid = 0.0;
    if (mat.lattice.x < 1.0 && mat.lattice.w > 1.5) {
        vec2 fwb = fwUvL / mat.lattice.y;
        latSolid = 1.0 - smoothstep(3.0, 6.0, 1.0 / max(max(fwb.x, fwb.y), 1e-5));
    }
#ifdef MESH_GBUF_PASS
    // (uniform control flow: before any discard)
    const vec3 dNx = dFdx(vNormal), dNy = dFdy(vNormal);
    // An open lattice is COVERAGE here: of the pixel's four samples, as many as its filtered cover needs (taken in a
    // fixed per-pixel order), each holding the same share of the cover as its OPACITY (the G-buffer's 5 spare bits;
    // mesh_deferred_light.comp weights the sample by it). A truss member a fraction of a pixel wide resolves to that
    // fraction of its colour, continuously: with whole samples only, the fraction left over was dithered by a
    // per-pixel hash, a quarter of the member's light switched on or off from pixel to pixel as it moved.
    gl_SampleMask[0] = 0xF;
    float gOpacity = 1.0;
    if (mat.lattice.x < 1.0) {
        const float keep = mix(latticeCover(mat), 1.0, latSolid) * 4.0;
        if (keep < 0.5 / 31.0) discard;
        const int nS = clamp(int(ceil(keep - 1e-3)), 1, 4);
        gOpacity = clamp(keep / float(nS), 0.0, 1.0);
        if (nS < 4) {
            const uint m = (1u << uint(nS)) - 1u, r = hashU(uvec3(uvec2(gl_FragCoord.xy), 977u)) & 3u;
            gl_SampleMask[0] = int(((m << r) | (m >> (4u - r))) & 0xFu);
        }
    }
#else
    if (mat.lattice.x < 1.0) {
        // Not optional detail (the Detail toggle keeps it): the gaps are the part's real geometry.
        float keep = mix(latticeCover(mat), 1.0, latSolid);
        // The threshold. In the main view with the sky TAA on (frame.marker0.y, 2026-10-20): interleaved gradient noise
        // stepped by the golden ratio each frame (marker0.x), so the TAA averages a sub-pixel truss to its mean coverage
        // (a catch tower from ~1 km, a booster's grid fins): with one fixed per-pixel hash the drawn pixels were a fixed
        // speckle that swam and shimmered as the view moved. Elsewhere (the viewer's MSAA, TAA off) the fixed hash.
        // Not for an instance that moves against the static world (inst.trans[2].w = 1, set by the CPU past 0.25 px a
        // frame; 2026-11-21, issue_20261121_154126 "especially see trusses"): the TAA reprojects a static world, so such
        // a model has no history to average the stepped threshold, and each frame showed another draw of it — riding
        // beside the ISS, every truss member's edge and every sub-pixel member flickered frame to frame.
        float thr;
        if (frame.params.w > 1.5 && frame.marker0.y > 0.5 && inst.trans[2].w < 0.5)
            thr = fract(fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715)))) + frame.marker0.x);
        else
            thr = float(hashU(uvec3(uvec2(gl_FragCoord.xy), 977u)) & 0xFFFFu) / 65536.0;
        if (keep <= thr) discard;
    }
#endif
    vec3 N = normalize(vNormal);
    vec3 V = normalize(frame.camPos.xyz - vWorld);
    float nv = dot(N, V);
    if (nv < 0.0) { // smooth-normal silhouettes: keep the lit side's normal just past grazing
        N = normalize(N - V * (nv - 1e-3));
        nv = 1e-3;
    }

    // Photometric check (frame.params.w): sun only, scalar (the photometry has no colour), no
    // patterns; output L·d² so the CPU's Σ L·d²·Ω/π is the model's radiant intensity toward the camera.
    // params.w is a MODE (0 viewer, 1 check, 2 scene, 3 viewer glare source), not a flag: the first
    // scene-pass cut tested `> 0.5` here, so the scene rendered check output (red L·d², distance 0) — a
    // glowing red silhouette in the bloom and no mesh in the sky.
    // Mode 3 (2026-09-26) shades exactly as the check does, for viewer_glare_find.comp, and writes the
    // SPECULAR part of the sunlight: the viewer glares each glint by its share of the flare.
    const bool glareSrc = abs(frame.params.w - 3.0) < 0.5;
    const bool check = abs(frame.params.w - 1.0) < 0.5 || glareSrc;
    const vec3 Ngeo = N; // before the pattern's micro-normals: which SIDE the light is on
    Surface sf = check ? Surface(N, vec3(1.0), 1.0, mat.roughness, 1.0) : applyPattern(mat, inst, N);
    sf.albedoM *= mix(1.0, mat.lattice.x + (1.0 - mat.lattice.x) * 0.3, latSolid);
    N  = sf.N;
    nv = max(dot(N, V), 1e-3);

#ifdef MESH_GBUF_PASS
    {
        // Geometric specular anti-aliasing (Kaplanyan & Hill 2016): the normal's variation across the pixel widens the
        // lobe (alpha^2 += min(2 sigma^2, 0.18)), so a curved part a few pixels wide under a sharp lobe keeps its
        // highlight's energy spread over the pixel instead of sparkling. A flat face (a mirror) has none.
        const float nVar = 0.25 * (dot(dNx, dNx) + dot(dNy, dNy)) / max(dot(vNormal, vNormal), 1e-8);
        const float kern = min(2.0 * nVar, 0.18);
        const float rough = kern > 1e-7 ? sqrt(clamp(sf.rough * sf.rough + kern, 0.0, 1.0)) : sf.rough;
        outG0 = vec4(sqrt(clamp(sf.tint * (mat.albedo * sf.albedoM), vec3(0.0), vec3(1.0))),
                     gbufRoughEncode(rough, mat.roughness));
        outG1 = gbufNormalEncode(N);
        outG2 = gbufPackIds(vMaterial - inst.firstMaterial, instCompRenderOnly(inst, vComponent), vInstance, vComponent,
                            gOpacity);
        outG3 = gbufTransEncode(sf.transM);
    }
#else
    const float a2    = max(sf.rough * sf.rough, 1e-8);
    const bool  beck  = (mat.beckmann & 1u) != 0u;
    const vec3  diffC = sf.tint * (mat.albedo * sf.albedoM);
    const vec3  specC = (mat.f0 >= 0.5 && !check) ? mat.color : vec3(1.0); // metals tint their reflection
    const bool  shadows = frame.params.x > 0.5;

    vec3 L = vec3(0.0);
    vec3 Lspec = vec3(0.0); // the sunlight's specular part (mode 3 writes it: the glints the viewer glares)
    vec3 LspecHaze = vec3(0.0); // its haze lobe's share, unweighted (a broad haze never glares)

    // ── Sun ──────────────────────────────────────────────────────────────────
    vec3  S  = inst.sun.xyz;
    float ns = dot(N, S);
    if (inst.sun.w > 0.0 && ns > 0.0) {
        bool blocked = shadows && inst.occluderCount > 0u && shadowBlocked(inst, vWorld, S, true);
        if (!blocked) {
            vec3 E = inst.sunColor.rgb * inst.sun.w;
            float sc = (!check && a2 < 2.5e-5) ? specCosMirrorSun(N, V, S, a2, mat.f0)
                                               : specCos(N, V, S, a2, mat.f0, beck, true);
            Lspec = E * specC * sc;
            if (hazeF > 0.0) { // the haze lobe (kept apart: a broad haze never glares)
                LspecHaze = E * specC * specCos(N, V, S, hazeA2, mat.f0, beck, true);
                Lspec = (1.0 - hazeF) * Lspec + hazeF * LspecHaze;
            }
            L += E * diffC * (ns * minnaertFac(ns, nv, minK)) + Lspec;
        }
    }

    // ── Transmission (Phase 4f): light on the far side of a translucent blanket leaks through ──
    // Lambertian out of this side: π·L = T·E·(−n·s), the photometry's T/π·A·(−n·s)(n·o) per pixel.
    // Tinted amber (Kapton) and, with the cell pattern, only through the gaps between cells.
    const float Tm = mat.extra.a;
    const vec3  tC = Tm * sf.transM * (check ? vec3(1.0) : mat.extra.rgb);
    if (Tm > 0.0) {
        float nsB = -dot(Ngeo, S);
        if (inst.sun.w > 0.0 && nsB > 0.0 && !(shadows && inst.occluderCount > 0u && shadowBlocked(inst, vWorld, S, true)))
            L += inst.sunColor.rgb * inst.sun.w * tC * nsB;
    }

    if (check) {
        vec3 d = vWorld - frame.camPos.xyz;
        // Mode 3: the specular sunlight (a reflection, however rough, never a diffuse face) as L·d², and
        // the whole sunlit L; both luminance (L is sunColor × a scalar here).
        const vec3 kLum = vec3(0.2126, 0.7152, 0.0722);
        // Only a Sun-LIKE reflection glares: a mirror-smooth surface shows the Sun as a compact, intense image; a
        // rough lobe (stainless steel 0.12, paint) spreads it over degrees, and at grazing incidence (Fresnel -> 1,
        // the 1/(2 alpha) of the masking term) such lobes still reached glare levels along every edge and panel
        // seam of a Starship in daylight: dozens of flares (the user's QA, 2026-10-19).
        float Ls = dot(Lspec - hazeF * LspecHaze, kLum) * meshGlareRoughK(sf.rough) +
                   hazeF * dot(LspecHaze, kLum) * meshGlareRoughK(hazeAl);
        outColor = glareSrc ? vec4(Ls * dot(d, d), dot(L, kLum), Ls, 1.0) : vec4(L.r * dot(d, d), 0.0, 0.0, 1.0);
        outDist  = 0.0;
        return;
    }

    // ── Earthshine (diffuse; its specular part is the reflection below) ─────
    // The whole lit cap, not one direction (instEarthDiffuse): a face edge-on to the Earth light still
    // sees a large part of the disk — the photometry's SatEarthLight. With a probe, what is drawn is
    // the probe's irradiance instead (the real Earth below, lit and coloured as the sky draws it);
    // the photometric value still feeds the bloom normalisation below.
    const bool hasProbe = inst.probeSlot < kProbeCount;
    const float eDif = instEarthDiffuse(inst, N);
    // Minnaert under the broad cap: its irradiance as one source at cos i = eDif / E (satLobeEarthIntensity). The
    // probe's irradiance below takes the same factor.
    const float eMinn = (minK < 0.9999 && inst.earthshine.w > 0.0)
                            ? minnaertFac(clamp(eDif / inst.earthshine.w, 1e-4, 1.0), nv, minK) : 1.0;
    vec3 earthPhot = diffC * (eDif * eMinn);
    if (Tm > 0.0) // and through a translucent blanket from its far side (the lit Earth behind it)
        earthPhot += tC * instEarthDiffuse(inst, -Ngeo);
    vec3 earthDrawn = earthPhot;
    if (hasProbe && !check) {
        earthDrawn = diffC * eMinn * probeIrradiance(inst.probeSlot, N);
        if (Tm > 0.0)
            earthDrawn += tC * probeIrradiance(inst.probeSlot, -Ngeo);
    }
    // Everything so far is what the photometric model counts (sunlight + earthshine through its
    // lobes); moonlight and the reflected Earth below are not in it. The bloom seed is normalised by
    // the model's intensity, so it must only be fed this part — feeding it the reflections made a
    // satellite edge-on to the Sun (model intensity ~0, reflections bright) explode into bloom.
    const vec3 Lphot = L + earthPhot;
    L += earthDrawn;

    // ── Moonlight ────────────────────────────────────────────────────────────
    {
        float nm = max(dot(N, frame.moonDir.xyz), 0.0);
        L += frame.moonDir.w * diffC * (nm * minnaertFac(nm, nv, minK));
    }

    // ── Local lights (2026-10-21): a burning engine, the floods of a pad or a ship at night ──
    // Irradiance I / (r^2 + rs^2) in suns (the lights are lifted at night as the moonlight is), diffuse + the
    // material's specular lobe. No shadow rays (cost): a light inside a hull lights none of its outward faces anyway.
    // Not in the photometric model (Lphot): it seeds no bloom.
    {
        // (2026-10-21, cost) Only the lights the CPU found can reach this instance (meshLightMask: its bounding
        // sphere, the beam's cone, a displayed-light threshold): inst.trans[1].w = their bits. Per pixel, a light
        // under ~1e-4 of white at this exposure is skipped before its specular lobe.
        uint lmask = uint(inst.trans[1].w + 0.5);
        int nLoc = lmask == 0u ? 0 : int(frame.lightInfo.x + 0.5);
        for (int i = 0; i < nLoc; ++i) {
            if ((lmask & (1u << uint(i))) == 0u) continue;
            vec3  dl = frame.lightPos[i].xyz - vWorld;
            float r2 = dot(dl, dl);
            float rs = frame.lightCol[i].w;
            float E  = frame.lightPos[i].w / (r2 + rs * rs);
            if (E * frame.camPos.w < 1e-4) continue;
            vec3  l  = dl * inversesqrt(max(r2, 1e-6));
            float nl = dot(N, l);
            // (2026-10-21) A light of radius rs is a sphere, not a point: faces turned past it still see part of it
            // (the classic sphere-light wrap). An engine's light (rs ~10 m behind the nozzles) reaches the hull above
            // at a grazing angle: as a point it left a flying rocket's hull black at night.
            float sinA = rs * inversesqrt(r2 + rs * rs);
            float nlw = clamp((nl + sinA) / (1.0 + sinA), 0.0, 1.0);
            if (nlw <= 0.0) continue;
            // A floodlight lights its beam (soft over its outer 10 degrees), not what stands beside or behind it.
            vec4  ad = frame.lightDir[i];
            if (ad.w > -1.5)
                E *= smoothstep(ad.w, min(ad.w + 0.17 * sqrt(max(1.0 - ad.w * ad.w, 0.0)) + 0.015, 1.0), dot(-l, ad.xyz));
            L += frame.lightCol[i].rgb * E * (diffC * (nlw * minnaertFac(nlw, nv, minK)) + (nl > 0.0 ? specC * specCosMat(N, V, l, a2, mat.f0, beck, false, hazeF, hazeA2) : vec3(0.0)));
        }
    }

    // ── Reflection of the Earth / atmosphere / clouds ────────────────────────
    if (frame.params.y > 0.5) {
        vec3 Rd = reflect(-V, N);
        // The facing test first: a reflection that leaves below the surface is not drawn, blocked or not.
        bool blocked = dot(Rd, N) <= 0.0 || (shadows && inst.occluderCount > 0u && shadowBlocked(inst, vWorld, Rd, false));
        if (!blocked) {
            // The core lobe, then a hazy material's haze lobe at its own roughness (hazeF of the reflectance).
            for (int lb = 0; lb < (hazeF > 0.0 ? 2 : 1); ++lb) {
            const float rough = lb == 0 ? sf.rough : hazeAl;
            const float wLb   = hazeF > 0.0 ? (lb == 0 ? 1.0 - hazeF : hazeF) : 1.0;
            float Fr  = wLb * (mat.f0 + (max(1.0 - rough, mat.f0) - mat.f0) * pow(1.0 - nv, 5.0));
            // A mirror-smooth pixel (a membrane mirror; most of a quartz radiator) of an instance picked
            // for sharp reflections: that share goes to the G-buffer, the rest (a rougher lobe) to the
            // probe, which is right for it. A probe texel is 0.35 deg: a mirror filling the screen
            // magnified each one over dozens of pixels.
            const float sharp = 0.0; // (the scene's sharp reflections: mesh_deferred_light.comp)
            vec3 env = vec3(0.0);
            if (sharp >= 1.0) {
                // all of it in the sharp pass
            } else if (hasProbe) {
                // The full renderer's view from this satellite: a mip whose texel spans the lobe (~2α).
                float texelRad = 1.5707963 / float(textureSize(probeTex, 0).x);
                float maxLod = float(textureQueryLevels(probeTex)) - 2.0;
                float lod = clamp(log2(max(2.0 * rough / texelRad, 1.0)), 0.0, maxLod);
                env = textureLod(probeTex, Rd, lod).rgb;
            } else {
                vec3  ro = vWorld - frame.earthCenter.xyz;
                // Texture lod from the reflected footprint on the ground: a lobe ~2α wide seen from the
                // satellite's altitude, against a ~4.9 km texel at the base level (8K equirect).
                float h   = max(length(ro) - R_EARTH, 1000.0);
                float lod = log2(max(2.0 * rough * h / 4900.0, 1.0));
                env = earthEnv(ro, Rd, frame.sunDir.xyz, lod, frame.earthCenter.w);
            }
            L += env * specC * Fr * (1.0 - sharp);
            }
        }
    }

    // ── A burning rocket stage's nozzles (2026-10-20, issue 20261019_222938 shot 2) ──
    // The inside of every bell (the rocket models' "soot", lattice.w = 1) glows while the stage burns
    // (earthShC.w, the CPU's SatOrbitElems::engineGlow): from below, the engine cluster reads as a ring of lit
    // nozzles instead of a black disc. Far brighter than a sunlit face (the combustion seen down the bell), white
    // hot at the throat end, orange at the lip. Render-only parts: no bloom or glare share (photFrac 0).
    // Its colour is held through the exposure (2026-10-20): at night the view's exposure is ~5x the day's, and the
    // physical glow (orange at the lip, white-hot at the throat) saturated every channel to a white ring. Each channel
    // is capped at what displays as orange (the lip) .. yellow-white (the throat) at this frame's exposure
    // (frame.camPos.w, the sky's: 1 - exp(-x) of x = 2.0 / 0.7 / 0.18 is ~(0.86, 0.50, 0.16)).
    float engineGlow = fract(inst.earthShC.w) / 0.49; // (w's fraction: its integer part is the accel slot)
    if (engineGlow > 0.0 && abs(mat.lattice.w - 1.0) < 0.5) {
        float throat = clamp(0.5 + 0.5 * dot(Ngeo, V), 0.0, 1.0); // looking up the bell: the hot end shows
        float t2     = throat * throat;
        vec3  phys   = mix(vec3(3.0, 1.3, 0.45), vec3(14.0, 10.0, 6.5), t2);
        vec3  capD   = mix(vec3(2.0, 0.7, 0.18), vec3(3.2, 1.9, 0.9), t2);
        L += engineGlow * min(phys, capD / max(frame.camPos.w, 1e-3));
    }

    // Scene output (4c): pre-exposure radiance (sat_sky.frag applies the atmosphere in front of it
    // and the frame's exposure) scaled by the sprite→mesh hand-off fade, and the distance for the
    // shared scene depth.
    if (frame.params.w > 1.5) {
        // a = instance slot + 1, plus (fraction) the share of this pixel's light that is photometric
        // (Lphot) — mesh_bloom.frag seeds only that share.
        const vec3 kLum = vec3(0.2126, 0.7152, 0.0722);
        // A render-only part has no share (instCompRenderOnly): its light is not in the model.
        float photFrac = instCompRenderOnly(inst, vComponent)
                       ? 0.0 : clamp(dot(Lphot, kLum) / max(dot(L, kLum), 1e-12), 0.0, 0.999);
        outColor = vec4(L * inst.origin.w, float(vInstance + 1u) + meshSharePack(photFrac, meshGlareRoughK(sf.rough)));
        outDist  = length(vWorld - frame.camPos.xyz);
        return;
    }

    // Viewer output: the sky's own exposure curve, straight into the display-format target.
    vec3 col = vec3(1.0) - exp(-frame.camPos.w * L);
    // The lobe explorer's colour-by-lobe (the viewed satellite only): flat lobe colours shaded by the view angle, so
    // the shape reads whatever the lighting; a singled-out lobe stays coloured and the rest go grey.
    if (frame.tint.x > 0.5 && vInstance == 0u) {
        const int lobe = lobeTintPick(vComponent, normalize(vRestNormal));
        const float shade = 0.22 + 0.78 * clamp(dot(normalize(vNormal), V), 0.0, 1.0);
        vec3 tc = lobe >= 0 ? pow(lobeTintColour(lobe), vec3(2.2)) : vec3(0.02);
        if (frame.tint.y > -0.5 && lobe != int(frame.tint.y + 0.5))
            tc = vec3(dot(tc, vec3(0.2126, 0.7152, 0.0722)) * 0.25);
        col = tc * shade;
    }
    outColor = vec4(col, 1.0);
    outDist  = 0.0;
#endif // !MESH_GBUF_PASS
}
