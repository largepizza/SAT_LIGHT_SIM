// sensor_psf.glsl: photo mode's swept point-spread function, one body for both accumulation paths
// (sensor_splat.vert / .frag with additive blending, sensor_accum.comp without). docs/subsystems/photo-mode.md,
// "The pupil PSF on the sensor". Define PSF_SET (the descriptor set of the four bindings) before including.
//
// An instance is a segment p0 -> p1 in target pixels and the electrons it carries per band; flux.a says how it is
// drawn (SatelliteSimPhotoPsf.cpp, pushPsfInst):
//   a > 0        the Gaussian of sigma a px, integrated exactly over each pixel (the A/B model)
//   a = -1       core tier: F x the core kernel (every phase of the kernel sums to 1)
//   a = -2       wide tier: F x the whole kernel out to the wide kernel's edge, in true fractions of the PSF
//   a <= -16     far wings beyond the wide kernel: the halo's radial profile + the spikes' line densities, out to
//                (-a - 16) px
// A kernel texel is the integral of the PSF over one WHOLE pixel whose centre is (texel - centre) / os pixels from
// the source, so a tap at (pixel centre - source) x os is that pixel's share at the source's own sub-pixel phase;
// taps between texels are bilinear. The sweep is the midpoint rule: n stamps along the segment, each depositing 1 / n.
#ifndef PSF_SET
#define PSF_SET 0
#endif

layout(std140, set = PSF_SET, binding = 0) uniform PsfParams
{
    vec4 core;         // x = texels per pixel (os), y = the centre texel, z = half footprint (px), w = stamp spacing (px)
    vec4 wide;         // the same for the wide kernel; w = far-wing stamp spacing (px)
    vec4 wing;         // x = arcsec per pixel, y = ln(r0 arcsec), z = 1 / ln step, w = table length
    vec4 spike;        // x = spikes, y = 1 / (sqrt(2) sigma_t px), z = the wide kernel's half extent in texels, w = unused
    vec4 spikeDir[12]; // xy = the spike's direction (image +x right, +y down), z = its row in the wing table
} psf;
layout(set = PSF_SET, binding = 1) uniform sampler2D psfCoreTex; // rgb per band
layout(set = PSF_SET, binding = 2) uniform sampler2D psfWideTex;
layout(set = PSF_SET, binding = 3) uniform sampler2D psfWingTex; // ln of: row 0 the halo per arcsec^2, row 1 + s spike s per arcsec

// Abramowitz & Stegun 7.1.26 (|error| < 1.5e-7). The error cancels across a shared pixel edge.
float psfErf(float x)
{
    float ax = abs(x);
    float t = 1.0 / (1.0 + 0.3275911 * ax);
    float y = 1.0 - (((((1.061405429 * t - 1.453152027) * t) + 1.421413741) * t - 0.284496736) * t + 0.254829592) * t * exp(-ax * ax);
    return x < 0.0 ? -y : y;
}

// How far from its segment an instance puts light, along (x) and across (y) the direction u. A kernel's footprint
// is an axis-aligned square, so its reach along a slanted direction is half x (|u.x| + |u.y|).
float psfReach(float a, vec2 u)
{
    if (a > 0.0) return 4.0 * max(a, 0.05) + 1.5;
    if (a > -15.0) return (a > -1.5 ? psf.core.z : psf.wide.z) * (abs(u.x) + abs(u.y));
    return -a - 16.0;
}

// The stamps of a segment L px long along u. For the Gaussian and the core / wide kernels the step along the
// segment's major axis is a whole fraction of a pixel (1 / m, m an integer, no longer than the kernel's spacing):
// a kernel is the PSF integrated over a whole pixel, and stamps a whole fraction of a pixel apart along x (or y)
// sum to the same light at every sub-pixel phase of the trail. At any other step a trail of an undersampled PSF
// ripples along its length: a 147-degree `landscape` frame's 600-s trails, drawn as a few long segments, carried a
// 3 % ripple (1.3 sigma) at a step of 0.36 px across x and y, where the same trail drawn per 0.5-s sub-step had none.
float psfStamps(float a, float L, vec2 u)
{
    if (a <= -15.0) return clamp(ceil(L / psf.wide.w), 1.0, 48.0);
    float sp;
    if (a > 0.0)
    {
        float s = max(a, 0.05);
        sp = 1.25 * sqrt(s * s + 1.0 / 12.0);
    }
    else
        sp = psf.core.w;
    if (L <= sp) return 1.0;
    float ud = max(abs(u.x), abs(u.y));
    float m = ceil(1.0 / (sp * ud) - 1e-4);
    return max(1.0, floor(L * ud * m + 0.5));
}

vec3 psfTap(sampler2D tex, vec4 k, vec2 d)
{
    vec2 t = d * k.x + k.y;
    vec2 hi = vec2(textureSize(tex, 0) - 1);
    if (t.x < 0.0 || t.y < 0.0 || t.x >= hi.x || t.y >= hi.y) return vec3(0.0);
    ivec2 i = ivec2(t);
    vec2 f = t - vec2(i);
    vec3 a = texelFetch(tex, i, 0).rgb, b = texelFetch(tex, i + ivec2(1, 0), 0).rgb;
    vec3 c = texelFetch(tex, i + ivec2(0, 1), 0).rgb, e = texelFetch(tex, i + ivec2(1, 1), 0).rgb;
    return mix(mix(a, b, f.x), mix(c, e, f.x), f.y);
}

vec3 psfWingRow(float rPx, int row)
{
    float x = clamp((log(max(rPx * psf.wing.x, 1e-9)) - psf.wing.y) * psf.wing.z, 0.0, psf.wing.w - 1.001);
    int i = int(x);
    return exp(mix(texelFetch(psfWingTex, ivec2(i, row), 0).rgb, texelFetch(psfWingTex, ivec2(i + 1, row), 0).rgb, x - float(i)));
}

// The PSF beyond the wide kernel at d px from the source, per pixel: the halo (per arcsec^2 x the pixel's area)
// plus each spike (per arcsec of length x a Gaussian across it, integrated over the pixel's width). It fades to
// nothing over the last fifth of its reach, and is zero where the wide kernel has already put the light.
vec3 psfFar(vec2 d, float reach)
{
    float r = length(d);
    if (r >= reach) return vec3(0.0);
    vec2 q = clamp(psf.spike.z + 1.0 - abs(d) * psf.wide.x, 0.0, 1.0);
    float outside = 1.0 - q.x * q.y;
    if (outside <= 0.0) return vec3(0.0);
    vec3 v = psfWingRow(r, 0) * (psf.wing.x * psf.wing.x);
    int ns = int(psf.spike.x);
    for (int s = 0; s < ns; ++s)
    {
        vec2 dir = psf.spikeDir[s].xy;
        float u = dot(d, dir);
        float t = d.x * -dir.y + d.y * dir.x;
        if (u <= 0.0 || abs(t) * psf.spike.y > 3.5) continue;
        float across = 0.5 * (psfErf((t + 0.5) * psf.spike.y) - psfErf((t - 0.5) * psf.spike.y));
        v += psfWingRow(u, int(psf.spikeDir[s].z)) * (psf.wing.x * across);
    }
    return v * (outside * smoothstep(reach, 0.8 * reach, r));
}

// The electrons one instance gives the pixel whose top-left corner is px0.
vec3 psfSplat(vec2 px0, vec4 seg, vec4 flux)
{
    vec2 p0 = seg.xy;
    vec2 d = seg.zw - p0;
    float a = flux.a;
    float L = length(d);
    vec2 u = L > 1e-6 ? d / L : vec2(1.0, 0.0);
    float R = psfReach(a, u);
    float n = psfStamps(a, L, u);
    int i0 = 0, i1 = 0;
    if (n > 1.5)
    {
        float t = dot(px0 + 0.5 - p0, u);
        float stepL = L / n;
        i0 = int(clamp(floor((t - R) / stepL - 0.5), 0.0, n - 1.0));
        i1 = int(clamp(ceil((t + R) / stepL - 0.5), 0.0, n - 1.0));
    }
    if (a > 0.0)
    {
        float inv = 1.0 / (max(a, 0.05) * 1.41421356);
        float acc = 0.0;
        for (int i = i0; i <= i1; ++i)
        {
            vec2 s = p0 + d * ((float(i) + 0.5) / n);
            vec2 lo = (px0 - s) * inv, hi = (px0 + 1.0 - s) * inv;
            acc += (psfErf(hi.x) - psfErf(lo.x)) * (psfErf(hi.y) - psfErf(lo.y));
        }
        return flux.rgb * (0.25 * acc / n);
    }
    vec3 acc = vec3(0.0);
    vec2 c = px0 + 0.5;
    if (a > -1.5)
        for (int i = i0; i <= i1; ++i) acc += psfTap(psfCoreTex, psf.core, c - (p0 + d * ((float(i) + 0.5) / n)));
    else if (a > -15.0)
        for (int i = i0; i <= i1; ++i) acc += psfTap(psfWideTex, psf.wide, c - (p0 + d * ((float(i) + 0.5) / n)));
    else
        for (int i = i0; i <= i1; ++i) acc += psfFar(c - (p0 + d * ((float(i) + 0.5) / n)), R);
    return flux.rgb * (acc / n);
}
