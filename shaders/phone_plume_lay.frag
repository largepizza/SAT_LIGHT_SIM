#version 450
// A phone's launch plumes over the finished sky and stars: phone_plume.frag's two pictures, one optical depth, one tone curve (the sky's).
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 outColor;   // the blend: rgb + what is there x a
#ifdef LAY_SMALL
layout(location = 1) out vec2 outMore;    // into a small picture, whose own cost knows no screen (phone_over.frag lays it over): 1, the depth
#endif
layout(set = 0, binding = 0) uniform sampler2D fineL;
layout(set = 0, binding = 1) uniform sampler2D wideL;
layout(set = 0, binding = 2) uniform sampler2D fineM;
layout(set = 0, binding = 3) uniform sampler2D wideM;
layout(set = 0, binding = 4) uniform sampler2D skyTex;    // the finished sky (display-linear), as the picture has it
layout(push_constant) uniform PC {
    vec4  tone;    // cv2.tone
    vec4  ev[3];   // the curve backwards: log2 of the grey light that shows as ((i / 11)^2)^2.2
    float expo;    // the sky's exposure
    float wide, high;   // the part of the wide picture in use
    float sky;     // 1 the sky's picture is there; else < 0: minus what to take it for
    float thins;   // what a unit of optical depth takes of the light behind: by night 0.6 (four tenths go on forward), by day all
} cv2;
#include "sky_agx.glsl"
#include "depth.glsl"

// The light that shows as this much (encoded, the look's saturation off), a channel at a time.
float lightOf(float shown)
{
    float x = 11.0 * sqrt(clamp(shown, 0.0, 1.0));
    int   i = int(clamp(floor(x), 0.0, 10.0)), j = i + 1;
    return exp2(mix(cv2.ev[i >> 2][i & 3], cv2.ev[j >> 2][j & 3], x - float(i)));
}

void main()
{
    vec2 w = min(uv * vec2(cv2.wide, cv2.high), vec2(cv2.wide, cv2.high) - 0.5 / vec2(textureSize(wideL, 0)));
    vec4 l = textureLod(fineL, uv, 0.0) + textureLod(wideL, w, 0.0);
    if (!(l.a > 2e-5)) discard;
    vec2  m = (textureLod(fineM, uv, 0.0).rg + textureLod(wideM, w, 0.0).rg) / l.a;
    float T = exp(-l.a), a = 1.0 - T;
    // What it takes of the light behind. What comes from in front stays, and by day what it scatters of the sky toward the eye.
    float stays = mix(exp(-cv2.thins * l.a), 1.0, clamp(m.x, 0.0, 1.0));
    // Its light comes on top of the sky's before the curve, not after: on its own the curve's foot would swallow the faint parts and leave them blue.
    vec3  sky = cv2.sky > 0.0 ? textureLod(skyTex, uv, 0.0).rgb : vec3(-cv2.sky);
    vec3  e = pow(max(sky, vec3(0.0)), vec3(0.4545455));
    e = mix(vec3(dot(e, vec3(0.2126, 0.7152, 0.0722))), e, 1.0 / max(cv2.tone.y, 0.2));
    vec3  bg = vec3(lightOf(e.r), lightOf(e.g), lightOf(e.b));
    // (what the reading back gets wrong counts for as much as is left of the sky: at its full weight a bright sky dyed thick smoke in bands)
    vec3  c = skyAgX(bg * stays + l.rgb * (a / l.a * cv2.expo)) - skyAgX(bg) * stays;
    outColor = vec4(max(c, vec3(0.0)), stays);   // (what stands there but the sky, stars, dims alike)
    float depth = sceneDepthFromDistance(max(m.y, 0.0) * 1e5);
#ifdef LAY_SMALL
    outMore = vec2(1.0, depth);
#else
    gl_FragDepth = depth;
#endif
}
