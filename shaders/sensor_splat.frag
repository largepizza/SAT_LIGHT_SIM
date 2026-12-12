#version 450
// The swept PSF, flux-conserving by construction: the segment is n point stamps (sensor_splat.vert), each the
// Gaussian integrated EXACTLY over this pixel's square (a product of erf differences). A stamp's pixel sums
// telescope, so every stamp deposits its whole share whatever sigma is, down to a star far smaller than a pixel;
// the stamp count only sets how smooth the streak is. Additive into the float32 electron target.
layout(location = 0) flat in vec4 vSeg;
layout(location = 1) flat in vec4 vFlux;
layout(location = 2) flat in vec2 vStamp;
layout(location = 0) out vec4 outE;

// Abramowitz & Stegun 7.1.26 (|error| < 1.5e-7). The error cancels across a shared pixel edge.
float erfA(float x)
{
    float ax = abs(x);
    float t = 1.0 / (1.0 + 0.3275911 * ax);
    float y = 1.0 - (((((1.061405429 * t - 1.453152027) * t) + 1.421413741) * t - 0.284496736) * t + 0.254829592) * t * exp(-ax * ax);
    return x < 0.0 ? -y : y;
}

void main()
{
    vec2 p0 = vSeg.xy;
    vec2 d = vSeg.zw - p0;
    float sigma = vFlux.a;
    float n = vStamp.x, R = vStamp.y;
    vec2 px0 = floor(gl_FragCoord.xy);
    float inv = 1.0 / (sigma * 1.41421356);
    int i0 = 0, i1 = 0;
    if (n > 1.5)
    {
        float L = length(d);
        float t = dot(px0 + 0.5 - p0, d / L);
        float stepL = L / n;
        i0 = int(clamp(floor((t - R) / stepL - 0.5), 0.0, n - 1.0));
        i1 = int(clamp(ceil((t + R) / stepL - 0.5), 0.0, n - 1.0));
    }
    float acc = 0.0;
    for (int i = i0; i <= i1; ++i)
    {
        vec2 s = p0 + d * ((float(i) + 0.5) / n);
        vec2 a = (px0 - s) * inv, b = (px0 + 1.0 - s) * inv;
        acc += (erfA(b.x) - erfA(a.x)) * (erfA(b.y) - erfA(a.y));
    }
    outE = vec4(vFlux.rgb * (0.25 * acc / n), 0.0);
}
