#version 450
// Photo mode Live View point/streak fragment shader (shared by sensor_live_star.vert and sensor_live_sat.vert):
// flux-conserving swept Gaussian integrated over each pixel's square, additive into the float32 live target.
layout(location = 0) flat in vec4 vSeg;  // p0.xy, p1.xy in liveImg pixels
layout(location = 1) flat in vec4 vFlux; // rgb = electrons/targetPx integrated over segment, a = sigmaPx (> 0)

layout(location = 0) out vec4 outE;

float erfApprox(float x)
{
    // Abramowitz & Stegun 7.1.26 (max error 1.5e-7)
    float s = sign(x);
    float a = abs(x);
    float t = 1.0 / (1.0 + 0.3275911 * a);
    float y = 1.0 - (((((1.061405429 * t - 1.453152027) * t) + 1.421413741) * t - 0.284496736) * t + 0.254829592) * t * exp(-a * a);
    return s * y;
}

float gaussPix1D(float p, float c, float invS2)
{
    return 0.5 * (erfApprox((p + 1.0 - c) * invS2) - erfApprox((p - c) * invS2));
}

void main()
{
    vec2 p = floor(gl_FragCoord.xy);
    vec2 p0 = vSeg.xy, p1 = vSeg.zw;
    vec2 d = p1 - p0;
    float L = length(d);
    float sig = max(vFlux.a, 0.35);
    float invS2 = 0.70710678118 / sig;

    int n = clamp(int(ceil(L / max(0.5 * sig, 0.25))) + 1, 1, 64);
    float acc = 0.0;
    float invN = 1.0 / float(n);
    for (int i = 0; i < n; ++i)
    {
        float t = (float(i) + 0.5) * invN;
        vec2 q = p0 + d * t;
        acc += gaussPix1D(p.x, q.x, invS2) * gaussPix1D(p.y, q.y, invS2);
    }
    vec3 e = vFlux.rgb * (acc * invN);
    if (e.r + e.g + e.b <= 0.0) discard;
    outE = vec4(e, 0.0);
}
