#version 450
#extension GL_GOOGLE_include_directive : require
// The first draw of the main pass (every machine's since 2026-12-28; `display.sky_grain` false: the blit): taa_depth_restore.frag's modes 0 and 2 and the resolved picture in one, instead of a
// blit into the screen's image in a pass of its own (on a tiled GPU 8 MB written and read back before anything is drawn).
#include "dither.glsl"   // (half a step of grain: this draw rounds the picture to 8 bits; by the pixel alone, so a kept frame has the same)
layout(set = 0, binding = 0) uniform sampler2D skyDepth;
layout(set = 0, binding = 1) uniform sampler2D skyColour;   // bilinear, as the blit
layout(push_constant) uniform PC { float mode; float scale; vec2 texel; } pc;   // texel: 1 / the screen's size
layout(location = 0) out vec4 outColour;
void main() {
    outColour = vec4(ditherSrgb8(textureLod(skyColour, gl_FragCoord.xy * pc.texel, 0.0).rgb, gl_FragCoord.xy), 1.0);
    vec2 hd = texelFetch(skyDepth, min(ivec2(gl_FragCoord.xy * pc.scale), textureSize(skyDepth, 0) - 1), 0).rg;
    gl_FragDepth = pc.mode < 0.5 && hd.y < 0.0 ? 1.0 : abs(hd.x);
}
