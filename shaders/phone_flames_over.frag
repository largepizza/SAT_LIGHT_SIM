#version 450
// A phone's engine flames, a small picture (orbital_fx.frag -DOFX_TILE), over the screen (SatelliteSimPhoneFx.cpp).
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 outColor;   // added
layout(set = 0, binding = 0) uniform sampler2D lightTex;   // the light, as shown
layout(set = 0, binding = 1) uniform sampler2D moreTex;    // a weight; x it: how far off (in shares of ref, less 1), its square
layout(set = 0, binding = 2, r32f) uniform readonly image2D meshDistImg;
layout(push_constant) uniform PC {
    vec4  map;     // a pixel's place in them: (pixel - xy) x zw
    vec2  last;    // no further than the last texel's middle that was drawn: beyond it there is nothing to mix with
    float ref;     // m
    float meshes;  // 1: models in this picture
} pc;
#include "depth.glsl"

void main()
{
    vec2 at = min((gl_FragCoord.xy - pc.map.xy) * pc.map.zw, pc.last);
    vec3 m = textureLod(moreTex, at, 0.0).rgb;
    if (!(m.r > 1e-4)) discard;
    vec3  c = textureLod(lightTex, at, 0.0).rgb;
    float x = m.g / m.r, md = pc.meshes > 0.5 ? imageLoad(meshDistImg, ivec2(gl_FragCoord.xy)).r : 0.0;
    gl_FragDepth = sceneDepthFromDistance(max(1.0 + x, 0.0) * pc.ref);
    if (md > 0.0) {
        // On a model: the share of the light that is in front of it. One depth for all of it drew hard blots, now on the model, now off.
        float s = sqrt(max(m.b / m.r - x * x, 0.0) + 4e-5);
        c *= 1.0 / (1.0 + exp(clamp(1.7 * (x + 1.0 - md / pc.ref) / s, -30.0, 30.0)));
        gl_FragDepth = 0.0;
    }
    outColor = vec4(c, 1.0);
}
