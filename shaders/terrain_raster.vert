#version 450
#extension GL_EXT_control_flow_attributes : require // [[dont_unroll]] in terrain_detail.glsl

// ── The rasterized terrain depth (render rework Phase 3, SatelliteSimTerrainRaster.cpp) ───────────────────────────────
//
// A polar grid round the observer, displaced by the terrain the marches see, rasterized at the SKY pass's resolution
// with its exact rays (its projection, its TAA jitter). The fragment writes the distance along the pixel's ray to the
// mesh (terrain_raster.frag). It is a SEED, never the drawn surface: scene_depth.comp's half-res march and sat_sky.frag's
// full-res march start from it and finish on the true surface. That makes the one requirement on the mesh that it lie
// ABOVE the true surface everywhere (a march started under the ground returns its start: the ridge would be cut to the
// mesh), and so each vertex is lifted to the most the surface reaches round it:
//   - the height (the DEM + the clipmap's value octaves, terrain_detail.glsl's own functions) at the vertex and at four
//     points half a cell round it, the highest;
//   - + the bound on every octave this LOD leaves out (tdTailBound), and on the erosion (tdErosionBound) where the
//     march evaluates it;
//   - + pc.proj.w x the cell (the DEM's bilinear kinks and the chord between the samples).
// The LOD here is never finer than the march's (its 1.2%-of-the-distance floor), so the octaves left out are the only
// difference between the two surfaces, and the bound covers them whichever way they go.
//
// The grid (no vertex buffer: gl_VertexIndex = ring * columns + column): ring i at the ground distance
// s_i = a sinh(k i) (a ~ the eye's height above the ground, k so the last ring reaches rMax), column j at the bearing
// 2 pi j / columns. Its cells are a fixed fraction of the distance from the eye (k sqrt(s^2 + a^2) radially, 2 pi s /
// columns across), the march's own LOD law. Points are placed on the sphere exactly (azimuthal equidistant about the
// observer's sea-level point) and formed observer-relative, like the marches' q: no ECEF coordinate is ever formed.

#define TD_CLIPMAP

layout(push_constant) uniform PC {
    mat4 skyView;      // ENU -> camera                                                                 offset 0
    vec4 proj;         // x = 1 / (tanHalfFov aspect), y = 1 / tanHalfFov, z = near (m), w = lift / cell    64
    vec4 jit;          // xy = the TAA jitter in NDC (-2 jitter / extent), z = rMax (m), w = rings - 1       80
    vec4 obsECEFDir;   // xyz = the observer's up (ECEF), w = obsHeightOffset                               96
    vec4 grid;         // x = columns, y = the sinh scale's floor (m), z = the scale x eye AGL, w = samples   112
} pc;

layout(set = 0, binding = 0) uniform sampler2D earthElevTex;
layout(set = 0, binding = 1) uniform sampler2D earthSpecTex;
#define CLOUD_PARAMS_BINDING 2
#include "cloud_params.glsl"
layout(set = 0, binding = 3, std430) readonly buffer TerrainFrame { vec4 terrainFrame; };

#include "common.glsl"
#include "terrain.glsl"
#include "terrain_detail.glsl"

layout(location = 0) out vec3 vRel;   // eye-relative, camera axes (m)

// The marched surface at a sea-level point: the DEM, the clipmap's value octaves at lodM and the erosion (evaluated,
// as the march does where it can reach the surface: its bound is tens of metres, and lifted by that the mesh stood
// over the eye on any slope). amp0 = its octave-0 amplitude.
float rasterHeight(vec3 q0, vec3 enuX, vec3 enuY, vec3 enuZ, float lodM, out float amp0) {
#ifdef TD_STREAM
    amp0 = 0.0;
    return max(tsGround(earthElevTex, earthSpecTex, q0, enuX, enuY, enuZ, lodM), 0.0);
#else
    float h0, hMip3;
    tdDemAt(earthElevTex, earthSpecTex, q0, enuX, enuY, enuZ, h0, hMip3);
    amp0 = 0.0;
    if (!tdEnabled()) return h0;
    amp0 = tdAmp0(h0, hMip3) * TD_PAD_LAST;
    float h = h0 + tdClipH(q0, enuX, enuY, enuZ, lodM);
    if (amp0 > 0.0) {
        TdState st = tdBegin(q0, enuX, enuY, enuZ, h0, hMip3);
        tdClipErosion(earthElevTex, st, q0, enuX, enuY, enuZ, lodM);
        h += st.hEro;
    }
    return h;
#endif
}

// The sea-level point at ground distance s, bearing (c, sn) from the observer's, observer-relative (ENU), and its up.
vec3 rasterSeaPoint(float s, vec2 cs, out vec3 up) {
    float sg = s / R_EARTH;
    float sh = sin(0.5 * sg);
    up = vec3(sin(sg) * cs, cos(sg));
    return vec3(R_EARTH * sin(sg) * cs, -2.0 * R_EARTH * sh * sh);
}

void main() {
    const int cols = int(pc.grid.x + 0.5);
    const int ring = gl_VertexIndex / cols;
    const int col  = gl_VertexIndex - ring * cols;

    vec3 enuX, enuY, enuZ;
    enuBasis(pc.obsECEFDir.xyz, enuX, enuY, enuZ);
    float hEye = terrainFrame.x + 2.0;                                   // the marches' eye (observerPos)
    float agl  = max(hEye - terrainFrame.y, 0.0);                        // .y: the ground under it (scene_depth.comp)
    float a    = max(pc.grid.y, pc.grid.z * agl);
    float rMax = pc.jit.z;
    float k    = log(rMax / a + sqrt(rMax * rMax / (a * a) + 1.0)) / pc.jit.w;   // asinh(rMax / a) / (rings - 1)

    float s    = a * sinh(k * float(ring));
    float th   = 6.28318530718 * float(col) / float(cols);
    vec2  cs   = vec2(cos(th), sin(th));
    // The cell: the larger of the radial and the across spacing; the slant distance from the eye (the march's t).
    float cellR = a * k * cosh(k * float(ring));
    float cellT = s * 6.28318530718 / float(cols);
    float cell  = max(cellR, cellT);
    vec3  up;
    vec3  q0 = rasterSeaPoint(s, cs, up);
    // The LOD: never finer than the march's at this point (its 1.2%-of-the-distance floor, tdGeomLodM; the pixel term
    // is below it at any FOV), the distance taken from a first height at the cell's LOD; x1.05 for the cell's extent.
    float amp0;
    float H;
    if (pc.grid.w < 0.5) {
        // Phase 5C true-surface raster mode (Low preset): single un-lifted height sample at vertex LOD,
        // skipping the 4-neighbor max loop and conservative lift so scene_depth.comp and sat_sky.frag
        // shade directly from trDistImg with 0 terrain march steps.
        // Estimate slant distance at the observer's ground elevation (not sea level!) so high-altitude
        // mountains (e.g. 4200 m Alps at 50 m AGL) keep full foreground geometry LOD.
        float tEst = length(q0 + terrainFrame.y * up - vec3(0.0, 0.0, hEye));
        float hC   = rasterHeight(q0, enuX, enuY, enuZ, max(cell, 0.012 * tEst), amp0);
        H = max(hC, 0.0);
    } else {
        float hC  = rasterHeight(q0, enuX, enuY, enuZ, cell, amp0);
        float tSl = length(q0 + hC * up - vec3(0.0, 0.0, hEye));
        float lod = max(cell, 0.0126 * tSl);

        // The highest of five samples: the vertex, half a cell out and in, half a cell either side.
        vec2  csP  = vec2(-cs.y, cs.x);
        float hMax = (lod == cell) ? hC : -1e9;
        float ampMax = amp0;
        const int nEnd = int(pc.grid.w + 0.5);   // 5: the five samples; 1: the vertex alone, the bound below widened
        [[dont_unroll]] for (int n = (lod == cell) ? 1 : 0; n < nEnd; ++n) {
            vec3 qn = q0;
            if (n > 0) {
                float ds = (n == 1) ? 0.5 * cellR : (n == 2 ? -0.5 * min(cellR, s) : 0.0);
                float dt = (n == 3) ? 0.5 * cell : (n == 4 ? -0.5 * cell : 0.0);
                vec2  csN = cs;
                if (dt != 0.0 && s > 1.0) { float aN = dt / s; csN = cs * cos(aN) + csP * sin(aN); }
                vec3 upN;
                qn = rasterSeaPoint(max(s + ds, 0.0), csN, upN);
            }
            float h = rasterHeight(qn, enuX, enuY, enuZ, lod, amp0);
            hMax   = max(hMax, h);
            ampMax = max(ampMax, amp0);
        }
        // What this LOD weighs differently from the march's: the octaves whose cell is under 2 lod (tcDetail weighs those
        // < 1), and the erosion where its finer octave is under 4 lod (tdErosionFace's fade) but the march still has it.
        float lift = 0.0;
        if (ampMax > 0.0) {
            float kc = floor(log2(kTdBaseCellM / (2.0 * lod))) + 1.0;   // the first octave not at full weight
            // (One sample: the two octaves above it are not resolved between the vertices either: their whole amplitude.)
            if (nEnd < 5) kc -= 2.0;
            if (kc < float(kTdOctaves)) lift += tdTailBound(ampMax * pow(cloud.terrainDetailGain, max(kc, 0.0)));
            float eroFine = kTdBaseCellM * exp2(-float(tdErosionK() + kTdErosionOctaves - 1));
            if (eroFine < 4.0 * lod && 2.0 * eroFine > 2.0 * 0.012 * tSl) lift += tdErosionBound(ampMax);
        }
#ifdef TD_STREAM
        lift += 0.35 * lod;   // what the streamed ground can rise between the vertices beyond the samples
#endif
        lift += pc.proj.w * cell + 0.25;
        H = max(hMax, 0.0) + lift;
    }

    vec3 q   = q0 + H * up;
    vec3 rel = q - vec3(0.0, 0.0, hEye);
    vec3 c   = mat3(pc.skyView) * rel;
    vRel = c;
    float w = -c.z;
    // sat_sky.vert's ray through NDC n is (n.x tanH aspect, -n.y tanH, -1): the inverse, and the jitter (the sky pass's
    // pixel p samples the ray at p + jitter, so a point shows at its own NDC minus the jitter's), reverse-Z, infinite.
    gl_Position = vec4(c.x * pc.proj.x + pc.jit.x * w, -c.y * pc.proj.y + pc.jit.y * w, pc.proj.z, w);
}
