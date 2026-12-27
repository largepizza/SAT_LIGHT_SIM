#version 450
// A phone's small pictures over the screen: the launches' trails and the engines' flames (SatelliteSimPhoneFx.cpp). Two reads a pixel.
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 outColor;   // the blend: rgb + what is there x a
layout(set = 0, binding = 0) uniform sampler2D lightTex;   // rgb the light (as shown), a how much of what is there stays
layout(set = 0, binding = 1) uniform sampler2D moreTex;    // a weight; the depth x it
layout(push_constant) uniform PC {
    vec4  map;     // a pixel's place in them: (pixel - xy) x zw
    vec2  last;    // no further than the last texel's middle that was drawn: beyond it there is nothing to mix with
    float whole;   // 1 the weight says how much of a texel is there: beside one that is not (cut off by the ground) it reaches to the edge the depth draws
} pc;

void main()
{
    vec2 at = min((gl_FragCoord.xy - pc.map.xy) * pc.map.zw, pc.last);
    vec2 m = textureLod(moreTex, at, 0.0).rg;
    if (!(m.r > 1e-4)) discard;
    gl_FragDepth = clamp(m.g / m.r, 0.0, 1.0);
    vec4 c = textureLod(lightTex, at, 0.0);
    outColor = pc.whole > 0.5 ? vec4(c.rgb / m.r, 1.0 - (1.0 - c.a) / m.r) : c;
}
