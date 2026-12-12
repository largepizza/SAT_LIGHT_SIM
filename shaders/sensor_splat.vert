#version 450
// Photo mode's one primitive (docs/subsystems/photo-mode.md, "Points and streaks" and "The pupil PSF on the sensor"):
// a point-spread function swept along the segment from a source's sensor position at the start of a sub-step to its
// position at the end, as an instanced quad around the segment. A stationary source is the zero-length case. The
// quad's half-width is the reach of the instance's tier (include/sensor_psf.glsl).
#define PSF_SET 0
#include "sensor_psf.glsl"

layout(location = 0) in vec4 inSeg;  // p0.xy, p1.xy in target pixels (pixel i spans [i, i + 1))
layout(location = 1) in vec4 inFlux; // rgb = electrons per band over the whole segment, a = the tier (sensor_psf.glsl)

layout(push_constant) uniform PC
{
    vec4 size; // xy = the target's size in pixels
} pc;

layout(location = 0) flat out vec4 vSeg;
layout(location = 1) flat out vec4 vFlux;

void main()
{
    vec2 p0 = inSeg.xy, p1 = inSeg.zw;
    vec2 d = p1 - p0;
    float L = length(d);
    vec2 u = L > 1e-6 ? d / L : vec2(1.0, 0.0);
    vec2 v = vec2(-u.y, u.x);
    float R = psfReach(inFlux.a, u);
    int k = gl_VertexIndex;
    float cx = (k == 1 || k == 2 || k == 4) ? 1.0 : 0.0;
    float cy = (k == 2 || k == 4 || k == 5) ? 1.0 : 0.0;
    vec2 pos = p0 + u * mix(-R, L + R, cx) + v * mix(-R, R, cy);
    vSeg = inSeg;
    vFlux = inFlux;
    gl_Position = vec4(pos / pc.size.xy * 2.0 - 1.0, 0.0, 1.0);
}
