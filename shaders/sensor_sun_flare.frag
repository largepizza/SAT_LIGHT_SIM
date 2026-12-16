#version 450
// Photo mode's Live View: the Sun's flare for the instrument in use (issue_20261215_203855): the iris's sunstar, a
// telescope's vane / strut bands and round-edge halo, the optics' scatter, a lens's ghosts. The model, its units and
// where each number comes from: include/sensor_sun_flare.glsl (the same file is compiled into the C++ that adds the
// flare to an exposure's scene render). Added to liveImg after the background: electrons per target pixel.
#include "sensor_sun_flare.glsl"

layout(push_constant) uniform SunFlarePC
{
    vec4 sun, field, fan, fanC, ringC, scatter, ghost, fallE;
} pc;

layout(set = 0, binding = 0) uniform sampler2D uLiveScene;   // only its size is read here (liveImg's own)

layout(location = 0) in flat vec3 vSunE;
layout(location = 0) out vec4 outE;

void main()
{
    if (max(vSunE.r, max(vSunE.g, vSunE.b)) <= 0.0)
    {
        outE = vec4(0.0);
        return;
    }
    SunFlareParams P = SunFlareParams(pc.sun, pc.field, pc.fan, pc.fanC, pc.ringC, pc.scatter, pc.ghost, pc.fallE);
    vec2 ndc = gl_FragCoord.xy / vec2(textureSize(uLiveScene, 0)) * 2.0 - 1.0;
    vec2 p   = ndc * pc.field.xy;
    vec3 u   = sunFlareU(p, vSunE, P);
    // Electrons per target pixel at 1 u over the live exposure (sensor_live_bg.frag's ePerU), per band: the block's
    // three spare floats.
    vec3 ePerU = vec3(pc.fanC.a, pc.ringC.a, pc.scatter.w);
    outE = vec4(max(u, vec3(0.0)) * ePerU * sunFlareCos3(p), 0.0);
}
