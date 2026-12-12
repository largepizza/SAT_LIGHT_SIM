#version 450
// Photo mode's one primitive (docs/subsystems/photo-mode.md, "Points and streaks"): a Gaussian PSF swept along the
// segment from a source's sensor position at the start of a sub-step to its position at the end, as an instanced
// quad around the segment. A stationary source is the zero-length case.
layout(location = 0) in vec4 inSeg;  // p0.xy, p1.xy in target pixels (pixel i spans [i, i + 1))
layout(location = 1) in vec4 inFlux; // rgb = electrons per band over the whole segment, a = sigma (px)

layout(push_constant) uniform PC
{
    vec4 size; // xy = the target's size in pixels
} pc;

layout(location = 0) flat out vec4 vSeg;
layout(location = 1) flat out vec4 vFlux;
layout(location = 2) flat out vec2 vStamp; // x = stamps along the segment, y = reach (px)

void main()
{
    vec2 p0 = inSeg.xy, p1 = inSeg.zw;
    vec2 d = p1 - p0;
    float L = length(d);
    float sigma = max(inFlux.a, 0.05);
    // Stamps 1.25 sigma_eff apart (sigma_eff: the Gaussian with the pixel's box): the ripple along the streak is
    // 2 exp(-2 pi^2 / 1.25^2) = 7e-6 of the level.
    float sEff = sqrt(sigma * sigma + 1.0 / 12.0);
    float n = max(1.0, ceil(L / (1.25 * sEff)));
    float R = 4.0 * sigma + 1.5;
    vec2 u = L > 1e-6 ? d / L : vec2(1.0, 0.0);
    vec2 v = vec2(-u.y, u.x);
    int k = gl_VertexIndex;
    float cx = (k == 1 || k == 2 || k == 4) ? 1.0 : 0.0;
    float cy = (k == 2 || k == 4 || k == 5) ? 1.0 : 0.0;
    vec2 pos = p0 + u * mix(-R, L + R, cx) + v * mix(-R, R, cy);
    vSeg = inSeg;
    vFlux = vec4(inFlux.rgb, sigma);
    vStamp = vec2(n, R);
    gl_Position = vec4(pos / pc.size.xy * 2.0 - 1.0, 0.0, 1.0);
}
