#version 450
// Photo mode's Live View: the Sun's flare (sensor_sun_flare.frag; the model is include/sensor_sun_flare.glsl).
// A fullscreen triangle; each of its three vertices measures the Sun's light E as the scene pass drew it (the disc
// through the air, behind terrain, the Moon and the clouds) and hands it on flat, so the fragment shader does no
// texture reads: E = the sum over the disc of (radiance - kSunFlareFloorU) x the texel's solid angle, in u sr.
#include "sensor_sun_flare.glsl"

layout(set = 0, binding = 0) uniform sampler2D uLiveScene;   // rgb = radiance in u (Live View's scene pass)

layout(push_constant) uniform SunFlarePC
{
    vec4 sun, field, fan, fanC, ringC, scatter, ghost, fallE;
} pc;

layout(location = 0) out flat vec3 vSunE;

void main()
{
    vec2 v = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
    gl_Position = vec4(v * 2.0 - 1.0, 0.0, 1.0);

    vec2  size = vec2(textureSize(uLiveScene, 0));
    vec2  texT = 2.0 * pc.field.xy / size;                     // a texel on the tangent plane
    vec2  s    = pc.sun.xy;
    float rS   = pc.sun.z;
    // The disc on the tangent plane: an ellipse of at most rS (1 + |s|^2) along the radius; + 1.5 texels for its edge.
    vec2  half_ = vec2(rS * (1.0 + dot(s, s))) + 1.5 * texT;
    // Texel by texel while the box is at most 12 across, else 12 x 12 samples of it.
    vec2  nT   = min(ceil(2.0 * half_ / texT), vec2(12.0));
    vec2  stepT = 2.0 * half_ / nT;
    vec3  dS   = normalize(vec3(s, 1.0));
    vec3  E    = vec3(0.0);
    float nIn = 0.0, nDisc = 0.0;
    for (int j = 0; j < int(nT.y); ++j)
        for (int i = 0; i < int(nT.x); ++i)
        {
            vec2 p  = s - half_ + (vec2(i, j) + 0.5) * stepT;
            bool onDisc = length(normalize(vec3(p, 1.0)) - dS) < rS;
            vec2 uv = p / pc.field.xy * 0.5 + 0.5;
            if (onDisc) nDisc += 1.0;
            if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0)))) continue;
            if (onDisc) nIn += 1.0;
            vec3 L = max(textureLod(uLiveScene, uv, 0.0).rgb - vec3(kSunFlareFloorU), vec3(0.0));
            E += L * (stepT.x * stepT.y * sunFlareCos3(p));
        }
    // The part of the disc outside this image: the CPU's estimate (the limb, the Moon, the eye's Sun-line cloud, the
    // air). All of it x the hood's share (1 with the disc in the instrument's frame).
    float outShare = nDisc > 0.0 ? 1.0 - nIn / nDisc : 1.0;
    vSunE = (E + pc.fallE.rgb * outShare) * pc.field.w;
}
