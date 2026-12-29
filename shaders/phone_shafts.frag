#version 450
// One beam's lit air at one texel: the light the air scatters to the eye over the way of this ray through the beam, in closed form
// (cloud_v2_beamvol.comp does the same for the sites without a box). Molecules and haze thin out with the height, the haze within the
// first two kilometres: that is what makes the shaft bright at its foot.
#extension GL_GOOGLE_include_directive : require
#include "phone_shafts.glsl"

layout(location = 0) flat in vec4 vG;
layout(location = 1) flat in vec4 vS;
layout(location = 0) out vec4 outColor;      // added to the composite's light; its alpha stays

// The mean of exp(-h / H) between the heights a and b.
float airMean(float a, float b, float H)
{
    float ea = exp(-max(a, 0.0) / H), eb = exp(-max(b, 0.0) / H), x = (b - a) / H;
    if (abs(x) < 0.02) return 0.5 * (ea + eb);
    return clamp((ea - eb) / x, 0.0, 1.0);
}

void main() {
    vec2  ndc = gl_FragCoord.xy / vec2(pc.width, pc.height) * 2.0 - 1.0;
    vec3  dir = normalize(transpose(mat3(pc.view)) * vec3(ndc.x * pc.tanHalf * pc.aspect, -ndc.y * pc.tanHalf, -1.0));
    vec3  S   = vS.xyz, c0 = -vG.xyz;
    bool  many = vG.w < 0.0;                             // several beams together: no edge of its own, 3 (1 - r2 / 2.5 R2)^2 / 2.5
    float R   = abs(vG.w), b = dot(dir, S), e = dot(c0, S);
    vec3  a   = dir - S * b, p0 = c0 - S * e;            // across the axis: the ray's way, and the eye
    float A = dot(a, a), B = dot(a, p0), C = dot(p0, p0);
    float tc = 0.0, d2 = C;
    if (A > 1e-7) { tc = -B / A; d2 = max(C - B * B / A, 0.0); }
    // The edge is soft: a texel at the beam's distance, and the Sun's disc in the mirror (bvDisk).
    float Ro = R + max(0.06 * R, 1.5 * max(tc, 0.0) * pc.pixA);
    if (many) Ro = max(1.5811 * R, Ro);
    if (d2 >= Ro * Ro) discard;
    float hw = 1.0e6;
    if (A > 1e-7) hw = sqrt((Ro * Ro - d2) / A);
    float t0 = max(tc - hw, 0.0), t1 = min(tc + hw, texelFetch(sceneDepthTex, ivec2(gl_FragCoord.xy), 0).r);
    // From its foot to the thin air.
    float s1 = kShaftTopM / max(S.z, 0.08);
    if (b > 1e-5)       { t0 = max(t0, -(e + 0.5 * R) / b); t1 = min(t1, (s1 - e) / b); }
    else if (b < -1e-5) { t1 = min(t1, -(e + 0.5 * R) / b); t0 = max(t0, (s1 - e) / b); }
    t1 = min(t1, t0 + 80000.0);
    if (t1 <= t0) discard;
    vec3  eye = vec3(0.0, 0.0, R_EARTH + pc.eyeH);
    float len = t1 - t0, tq = max(t0 + 0.4 * len, 1.0);
    float lit = len * (R * R) / (Ro * Ro);
    if (many) {
        float k = 1.0 - d2 / (Ro * Ro), qa = A / (Ro * Ro), ta = t0 - tc, tb = t1 - tc, xa = qa * ta * ta, xb = qa * tb * tb;
        lit = 3.0 * (R * R) / (Ro * Ro) * (tb * (k * k - 0.66667 * k * xb + 0.2 * xb * xb) - ta * (k * k - 0.66667 * k * xa + 0.2 * xa * xa));
    }
    float h0 = length(eye + dir * t0) - R_EARTH, h1 = length(eye + dir * t1) - R_EARTH;
    vec3  X  = eye + dir * tq;
    float hM = max(length(X) - R_EARTH, 0.0);
    vec3  bR = BETA_R_BASE * pc.rayleigh;
    float bM = BETA_M_BASE * pc.mie;
    vec3  sc = bR * (airMean(h0, h1, H_R) * phaseR(b)) + vec3(bM * pc.haze * airMean(h0, h1, H_M) * phaseM(b));
    vec3  tau = bR * (H_R * atmColumn(eye, dir, tq, H_R)) + vec3(bM * 1.1 * H_M * atmColumn(eye, dir, tq, H_M));
    vec3  up = normalize(X);
    float sinE = max(dot(S, up), 0.05), day = clamp((dot(up, pc.sun.xyz) + 0.2) / 0.5, 0.0, 1.0);
    vec3  air = bvAirTransmit(sinE, hM, pc.rayleigh, pc.mie) * bvAirTint(sinE, hM, pc.rayleigh);
    vec3  L = sc * air * exp(-tau) * vec3(1.0, 0.97, 0.92) * (vS.w * pc.gain * (1.0 - day) * max(lit, 0.0));
    outColor = vec4(clamp(L, vec3(0.0), vec3(64.0)), 0.0);
}
