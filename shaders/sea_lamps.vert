#version 450
// ── sea_lamps.vert — a city lamp's path of light on water: the strip of sea that can show it (water_points.comp's list) ──
// docs/subsystems/terrain.md "Lights on water". The strip lies on the water from the lamp's side to the eye's, as wide as the waves'
// slopes reach; sea_lamps.frag shades it.
#include "common.glsl"
#include "sea_path.glsl"
layout(std430, set = 1, binding = 8) readonly buffer SeaBeamBits { uint bitHead[4]; uint beamBits[2048]; uint pathArgs[4]; SeaPath paths[]; };
#include "sea_lights_pc.glsl"
layout(location = 0) flat out vec4 vP;
layout(location = 1) flat out vec4 vB;

// Where along the way to the lamp (m) a facet of slope a along the view shows it: water_points.comp facetLamp.
float pathAt(float a, float D, float h, float hl)
{
    float x = 0.0, he = h, hs = hl;
    for (int i = 0; i < 3; ++i) {
        float B = he + hs + 2.0 * a * D;
        x  = 2.0 * he * D / max(B + sqrt(max(B * B - 8.0 * a * he * D, 0.0)), 1e-3);
        x  = clamp(x, 0.0, D - 0.5);
        he = max(h - x * x / (2.0 * R_EARTH), 0.05);
        hs = max(hl - (D - x) * (D - x) / (2.0 * R_EARTH), 0.05);
    }
    return x;
}

void main()
{
    SeaPath s = paths[gl_InstanceIndex];
    vP = s.P;
    vB = s.b;
    const int kCorner[6] = int[6](0, 1, 2, 2, 1, 3);
    int   c  = kCorner[gl_VertexIndex % 6], row = gl_VertexIndex / 6 + (c >> 1);
    float side = float(c & 1) * 2.0 - 1.0, h = s.b.x, reach = s.b.y * s.b.z;
    float D  = length(s.P.xy), hl = max(s.P.z + h + D * D / (2.0 * R_EARTH), 0.5), pix = pc.camZ.w;
    vec2  u  = s.P.xy / max(D, 1e-3);
    // (evenly in the slope; an end a few pixels further, for calm water)
    float x  = pathAt(mix(-reach, reach, float(row) / float(kPathSteps)), D, h, hl);
    float pad = 4.0 * pix * x * max(x / h, 1.0);
    if (row == 0) x = min(x + pad, D);
    if (row == kPathSteps) x = max(x - pad, 0.02);
    float y  = side * (reach * (h / max(x, 0.1) + hl / max(D - x, 1.0)) * x * (D - x) / D + 4.0 * pix * x);
    vec3  p  = vec3(u * x + vec2(-u.y, u.x) * y, -h - x * x / (2.0 * R_EARTH));
    vec3  v  = vec3(dot(pc.camX.xyz, p), dot(pc.camY.xyz, p), dot(pc.camZ.xyz, p));
    gl_Position = vec4(v.x / pc.camX.w, -v.y / pc.camY.w, -0.5 * v.z, -v.z);
}
