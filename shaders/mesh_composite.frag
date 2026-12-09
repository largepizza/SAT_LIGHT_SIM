#version 450
// The scene meshes over the finished background (2026-12-08; docs/subsystems/satellites.md "Deferred mesh pipeline").
// mesh_deferred_light.comp lit and resolved them at the swapchain's resolution: rgb = display-linear colour x coverage,
// a = the share of the background they hide. Drawn twice in the main pass, right after the background (its depth is in
// the attachment):
//   colour  (pc.depthOnly 0)  premultiplied blend, depth-tested at the pixel's nearest mesh sample against the
//                             background (terrain, sea, opaque cloud), no depth write;
//   depth   (pc.depthOnly 1)  colour writes off: the mesh's depth where it covers half the pixel or more (the distance
//                             is positive there), so the points, stars and planets drawn next are hidden behind it.
#include "depth.glsl"
layout(set = 0, binding = 0) uniform sampler2D meshDisplay;
layout(set = 0, binding = 1) uniform sampler2D meshDist; // the nearest covered sample's true distance (m), 0 = none
layout(push_constant) uniform PC { float depthOnly; } pc;
layout(location = 0) out vec4 outColor;
void main()
{
    ivec2 p = ivec2(gl_FragCoord.xy);
    vec4  c = texelFetch(meshDisplay, p, 0);
    float t = texelFetch(meshDist, p, 0).r;
    if (t == 0.0 || (pc.depthOnly > 0.5 && t < 0.0)) discard;
    gl_FragDepth = sceneDepthFromDistance(abs(t));
    outColor = c;
}
