#ifndef SATLIGHTSIM_MESH_GBUF_GLSL
#define SATLIGHTSIM_MESH_GBUF_GLSL
// The scene meshes' G-buffer (2026-12-08, the deferred mesh pipeline: docs/subsystems/satellites.md "Deferred mesh
// pipeline"). Written by sat_mesh.frag -DMESH_GBUF_PASS at the swapchain's resolution with 4x MSAA, read per sample by
// mesh_deferred_light.comp. Four colour attachments and the depth (infinite reverse-Z, near / z: 0 = no mesh):
//
//   g0  RGBA8   rgb = sqrt(diffuse colour: tint x albedo x the pattern's multiplier)
//               a   = the roughness (alpha) as a log2 ratio to its material's, 1/16 octave steps (64 = unchanged)
//   g1  RGBA8   the shading normal (world), octahedral, 16 bits a coordinate: rg = x (high, low byte), ba = y
//   g2  RGBA8   rg = the material's index in its type (10 bits) | render-only part << 10
//               ba = the instance's buffer slot (9 bits) | the component (7 bits, 127 = past the occluders) << 9
//   g3  R8      sqrt(the pattern's transmission multiplier / 16)
//
// Only RGBA8 / R8 UNORM: colour attachments every Vulkan device must support, at 4x (a multisampled integer
// attachment is optional: framebufferIntegerColorSampleCounts; so is RGBA16_UNORM as an attachment). A 16-bit integer
// is two UNORM8 channels, exact (nothing blends or filters them: every sample is one fragment's write).

vec2 gbufPack16(uint u) { return vec2(float((u >> 8u) & 255u), float(u & 255u)) / 255.0; }
uint gbufUnpack16(vec2 b) { return (uint(b.x * 255.0 + 0.5) << 8u) | uint(b.y * 255.0 + 0.5); }

vec2 gbufOctEncode(vec3 n)
{
    n /= abs(n.x) + abs(n.y) + abs(n.z);
    vec2 o = n.xy;
    if (n.z < 0.0) o = (1.0 - abs(n.yx)) * vec2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
    return o;
}
vec3 gbufOctDecode(vec2 o)
{
    vec3 n = vec3(o, 1.0 - abs(o.x) - abs(o.y));
    if (n.z < 0.0) n.xy = (1.0 - abs(n.yx)) * vec2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
    return normalize(n);
}

vec4 gbufNormalEncode(vec3 n)
{
    vec2 o = clamp(gbufOctEncode(n) * 0.5 + 0.5, 0.0, 1.0);
    return vec4(gbufPack16(uint(o.x * 65535.0 + 0.5)), gbufPack16(uint(o.y * 65535.0 + 0.5)));
}
vec3 gbufNormalDecode(vec4 v)
{
    vec2 o = vec2(float(gbufUnpack16(v.xy)), float(gbufUnpack16(v.zw))) / 65535.0;
    return gbufOctDecode(o * 2.0 - 1.0);
}

const float kGbufRoughSame = 64.0;
float gbufRoughEncode(float rough, float matRough)
{
    if (rough == matRough) return kGbufRoughSame / 255.0;
    float c = floor((log2(max(rough, 1e-5) / max(matRough, 1e-5)) + 4.0) * 16.0 + 0.5);
    return clamp(c, 0.0, 255.0) / 255.0;
}
float gbufRoughDecode(float code, float matRough)
{
    float c = floor(code * 255.0 + 0.5);
    return c == kGbufRoughSame ? matRough : max(matRough, 1e-5) * exp2(c / 16.0 - 4.0);
}

float gbufTransEncode(float transM) { return sqrt(clamp(transM / 16.0, 0.0, 1.0)); }
float gbufTransDecode(float v) { return v * v * 16.0; }

const uint kGbufCompNone = 127u;
// `opacity` (0..1, 5 bits): the share of each of the fragment's samples its surface fills (an open lattice's member
// narrower than a sample's share of the pixel; 1 for everything else).
vec4 gbufPackIds(uint matLocal, bool renderOnly, uint instSlot, uint comp, float opacity)
{
    uint b = (matLocal & 0x3FFu) | (renderOnly ? 0x400u : 0u) | (uint(clamp(opacity, 0.0, 1.0) * 31.0 + 0.5) << 11u);
    uint a = (instSlot & 0x1FFu) | (min(comp, kGbufCompNone) << 9u);
    return vec4(gbufPack16(b), gbufPack16(a));
}
float gbufOpacity(vec4 v) { return float(gbufUnpack16(v.xy) >> 11u) * (1.0 / 31.0); }
void gbufUnpackIds(vec4 v, out uint matLocal, out bool renderOnly, out uint instSlot, out uint comp)
{
    uint b = gbufUnpack16(v.xy), a = gbufUnpack16(v.zw);
    matLocal   = b & 0x3FFu;
    renderOnly = (b & 0x400u) != 0u;
    instSlot   = a & 0x1FFu;
    comp       = a >> 9u;
}
#endif
