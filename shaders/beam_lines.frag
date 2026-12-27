#version 450
// One beam's line at one texel of the half-size composite: cloud_march.comp's beam loop (its body) without its clouds.
#extension GL_GOOGLE_include_directive : require
#include "beam_lines.glsl"

layout(location = 0) flat in vec3 vSat;
layout(location = 1) flat in vec4 vDir;
layout(location = 2) flat in vec3 vK;
layout(location = 0) out vec4 outColor;      // added to the composite's light; its alpha (a distance) stays

void main() {
    vec2  ndc = gl_FragCoord.xy / vec2(pc.width, pc.height) * 2.0 - 1.0;
    vec3  dir = normalize(transpose(mat3(pc.view)) * vec3(ndc.x * pc.tanHalf * pc.aspect, -ndc.y * pc.tanHalf, -1.0));
    float b = dot(dir, vDir.xyz), d = -dot(dir, vSat), e = -dot(vDir.xyz, vSat), den = 1.0 - b * b;
    float s = clamp(den > 1e-6 ? (e - b * d) / den : e, 0.0, vDir.w);
    float t = s * b - d;
    if (t < 0.0) { t = 0.0; s = clamp(e, 0.0, vDir.w); }
    float perp = length(vSat + vDir.xyz * s - dir * t), radius = max(kLineRadiusM, t * kLineMinAngRad);
    if (perp > radius * 4.0) discard;
    float room = texelFetch(sceneDepthTex, ivec2(gl_FragCoord.xy), 0).r - t;     // to the ground behind it (kNoSurfaceT: the sky)
    if (room <= 0.0) discard;
    vec3  eye  = vec3(0.0, 0.0, R_EARTH + pc.obsEffH + 2.0);
    float alt  = length(eye + vSat + vDir.xyz * s) - R_EARTH;
    float fade = 1.0 - smoothstep(pc.shafts > 0.0 ? 1000.0 : 8000.0, lineTopM(), alt);
    if (fade <= 0.0) discard;
    // (the air as far as the beam: on to the end of a ray that meets the ground it is a hundred airmasses, and no beam showed
    // in front of the ground)
    float lit = mix(1.0, smoothstep(vK.y - 500.0, vK.y, alt), vK.z);     // the beam's own light past the clouds over this point
    vec3  col = pc.shafts > 0.0 ? vec3(0.29, 0.55, 1.0) * (0.004 * 0.93 / 0.55 * pc.lineGain) : vec3(1.0, 0.95, 0.72) * 0.004;
    outColor = vec4(col * (0.05 * 2.7e-4 * vK.x * exp(-(perp * perp) / (2.0 * radius * radius)) * fade * fade * lit
                           * smoothstep(0.0, 2.0 * radius, room)      // its foot melts into the ground
                           * pow(10.0, -0.4 * atmExtinctionMag(eye, dir, max(t, 1.0), pc.extinction))), 0.0);
}
