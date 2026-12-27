#version 450
// A phone's launch plumes over the finished sky and stars: phone_plume.frag's two pictures, one optical depth, one tone curve (the sky's).
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 outColor;   // the blend: rgb + what is there x a
layout(set = 0, binding = 0) uniform sampler2D fineL;
layout(set = 0, binding = 1) uniform sampler2D wideL;
layout(set = 0, binding = 2) uniform sampler2D fineM;
layout(set = 0, binding = 3) uniform sampler2D wideM;
layout(push_constant) uniform PC {
    vec4  tone;    // cv2.tone
    float expo;    // the sky's exposure
    float wide, high;   // the part of the wide picture in use
    float pad;
} cv2;
#include "sky_agx.glsl"
#include "depth.glsl"

void main()
{
    vec2 w = min(uv * vec2(cv2.wide, cv2.high), vec2(cv2.wide, cv2.high) - 0.5 / vec2(textureSize(wideL, 0)));
    vec4 l = textureLod(fineL, uv, 0.0) + textureLod(wideL, w, 0.0);
    if (!(l.a > 2e-5)) discard;
    vec2  m = (textureLod(fineM, uv, 0.0).rg + textureLod(wideM, w, 0.0).rg) / l.a;
    float T = exp(-l.a), a = 1.0 - T;
    vec3  c = max(skyAgX(l.rgb * (a / l.a * cv2.expo)) - skyAgX(vec3(0.0)), vec3(0.0));
    // What it takes of the light behind: two thirds of what it scatters goes on forward. What comes from in front stays.
    float stays = mix(exp(-0.35 * l.a), 1.0, clamp(m.x, 0.0, 1.0));
    // (light added to a bright sky adds less: the curve's shoulder)
    outColor = vec4(c, stays * (1.0 - 0.6 * dot(c, vec3(0.2126, 0.7152, 0.0722))));
    gl_FragDepth = sceneDepthFromDistance(max(m.y, 0.0) * 1e5);
}
