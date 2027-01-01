// The staged march's rays and samples (2026-12-22, cloud_v2_march.comp CV2_STAGE): what its three passes hand each other.
//
//   1 WALK   steps every ray through the field, keeps its samples (chunks of 4 off a pool, linked per ray) and lists the
//            samples that need a light march;
//   2 LIGHT  runs that list, one thread a sample (dispatched indirectly): the only other pass that reads the field;
//   3 SHADE  lights each ray's samples from what the two left here, adds the fog, writes the ray's output.
//
// WHY: as one shader the march compiles to 255 registers on NVIDIA, which holds two groups of 32 rays in flight in each of
// an SM's four register files; the walk alone and the light march alone take 128, four groups, and nearly all of either's
// time is waiting on the field's textures. And the light march's threads are all busy: in the one shader a group waited
// out its ray with the most lit samples. (docs/subsystems/clouds.md "The staged march")
//
// One buffer: the header below, then rData = the rays (kCv2RayW words each, by sparse-grid texel), the chunks' links, the
// samples (kCv2SmpW each, 4 a chunk), the light list (kCv2LitW each: 2 in, 4 out; the full marches from its start, the
// probe-only ones from rCapLit: a thread that reads the field once does not wait on one that reads it eleven times) and
// the light pass's workgroups (each a run of 64 entries of either kind, taken by the entry that opens it, which also
// counts the indirect dispatch). The host resets the header each frame. A ray's first chunk is the one of its number, never
// off the pool. Full pools are not an error: past a full one the ray's last two samples stand for the rest of it (the
// walk), a lit one without a list entry takes its own density along the light. The host grows the pools before that (it
// reads the header back). Past the buffer's budget the grid is marched in ROUNDS, bands of rows that reuse the buffer one
// after the other (rRow0 / rRow1).
#ifndef CV2_RAYS_GLSL
#define CV2_RAYS_GLSL

layout(std430, set = 0, binding = CV2_RAY_BINDING) buffer CV2Rays {   // == GpuCv2RayHeader (SatelliteSim.h)
    uint rArgX, rArgY, rArgZ;           // the light pass's workgroups (VkDispatchIndirectCommand)
    uint rChunks, rLit, rProbe;         // taken so far (atomic; may pass the caps)
    uint rCapChunk, rCapLit, rCapProbe; // the pools' sizes
    uint rONext, rOSmp, rOLit, rOGrp;   // where the links, samples, light list and groups start in rData (the rays at 0)
    uint rRow0, rRow1;                  // this round's rows of the sparse grid (the host marches in rounds when memory asks)
    uint rKind;                         // 1: the adaptive rate's pass B (its rays by tile), 0: the grid's
    uint rData[];
};
const uint kCv2RayW = 12u, kCv2SmpW = 8u, kCv2LitW = 6u;
const uint kCv2None = 0xFFFFFFFFu;

// A distance as 16 bits of its log2 (1 m .. 16,700 km: 0.025%), "none" (> 1e29) kept. For contact distances that only
// order or fade things (the opacity profile, the beams' occlusion), never for a position.
uint  cv2TCode(float t)  { return t > 1e29 ? 0xFFFFu : uint(clamp(log2(max(t, 1.0)) * (65534.0 / 24.0) + 0.5, 0.0, 65534.0)); }
float cv2TUncode(uint c) { return c == 0xFFFFu ? 1e30 : exp2(float(c) * (24.0 / 65534.0)); }
uint  cv2TCode2(float a, float b) { return cv2TCode(a) | (cv2TCode(b) << 16u); }
vec2  cv2TUncode2(uint c) { return vec2(cv2TUncode(c & 0xFFFFu), cv2TUncode(c >> 16u)); }

// sigma and the weights are kept scaled into a half-float's normal range.
float cv2SigmaKept(float s) { return unpackHalf2x16(packHalf2x16(vec2(min(s * 1024.0, 65000.0), 0.0))).x * (1.0 / 1024.0); }

#if CV2_STAGE == 1
// A kept sample (the walk's): its field, distance, the transmittance within its cloud (Tr), its weight in the ray's light,
// the map's cover under thin ice, the view depth into the cloud (hV), its own optical depth over its step (tS), its entry
// in the light list, whether its light march is the deep one (the probe alone, "DEEP LIGHT"), and a storm object's share (7 bits).
void cv2SmpWrite(uint o, CV2Field f, float t, float Tr, float w, float cov, float hV, float tS, uint lit, bool deep, float storm)
{
    rData[o]      = floatBitsToUint(t);
    rData[o + 1u] = packHalf2x16(vec2(min(f.sigma * 1024.0, 65000.0), min(tS, 65000.0)));
    rData[o + 2u] = packHalf2x16(vec2(w * 1024.0, min(-log(max(Tr, 1e-30)), 100.0)));
    rData[o + 3u] = uint(clamp(f.topH * 2.0 + 0.5, 0.0, 65535.0)) | (uint(clamp(f.hf, 0.0, 1.0) * 65535.0 + 0.5) << 16u);
    rData[o + 4u] = packHalf2x16(vec2(f.msBright, f.ambient));
    rData[o + 5u] = packSnorm4x8(vec4(f.deck, f.soft, f.thin, f.rain > 0.0 ? max(f.rain, 1.0 / 127.0) : 0.0));
    rData[o + 6u] = uint(clamp(cov, 0.0, 1.0) * 255.0 + 0.5) | (deep ? 0x100u : 0u) | (uint(clamp(storm, 0.0, 1.0) * 127.0 + 0.5) << 9u) | (uint(clamp(hV, 0.0, 1.0) * 65535.0 + 0.5) << 16u);
    rData[o + 7u] = lit;
}
// An entry of the light list for sample smp of the ray (its texel and flags: main), or none left.
uint cv2LitAlloc(uint smp, uint ray, bool probe)
{
    uint i = probe ? atomicAdd(rProbe, 1u) : atomicAdd(rLit, 1u);
    if (i >= (probe ? rCapProbe : rCapLit)) return kCv2None;
    if ((i & 63u) == 0u) {
        uint g = atomicAdd(rArgX, 1u);
        rData[rOGrp + g] = (i >> 6u) | (probe ? 0x80000000u : 0u);
    }
    if (probe) i += rCapLit;
    uint o = rOLit + i * kCv2LitW;
    rData[o] = smp;
    rData[o + 1u] = ray;
    return i;
}
#else
struct CV2Smp { CV2Field f; float t, Tr, w, cov, hV, tS, storm; uint lit; bool deep; };
CV2Smp cv2SmpRead(uint o)
{
    CV2Smp s;
    s.t = uintBitsToFloat(rData[o]);
    vec2 a = unpackHalf2x16(rData[o + 1u]), b = unpackHalf2x16(rData[o + 2u]), c = unpackHalf2x16(rData[o + 4u]);
    vec4 d = unpackSnorm4x8(rData[o + 5u]);
    uint h = rData[o + 3u], k = rData[o + 6u];
    s.f.sigma = a.x * (1.0 / 1024.0); s.tS = a.y;
    s.w = b.x * (1.0 / 1024.0);       s.Tr = exp(-b.y);
    s.f.topH = float(h & 0xFFFFu) * 0.5; s.f.hf = float(h >> 16u) * (1.0 / 65535.0);
    s.f.msBright = c.x; s.f.ambient = c.y;
    s.f.deck = d.x; s.f.soft = d.y; s.f.thin = d.z; s.f.rain = d.w;
    s.cov = float(k & 0xFFu) * (1.0 / 255.0); s.deep = (k & 0x100u) != 0u; s.storm = float((k >> 9u) & 127u) * (1.0 / 127.0); s.hV = float(k >> 16u) * (1.0 / 65535.0);
    s.lit = rData[o + 7u];
    return s;
}
#endif

#endif // CV2_RAYS_GLSL
