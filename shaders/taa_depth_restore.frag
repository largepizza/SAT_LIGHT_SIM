#version 450
// Sky TAA (sky_taa.comp): restores the background's unified log-depth into the main render pass (colour writes off).
// sky_taa.comp stores depth in .r (negated for dynamic pixels) and flags opaque-cloud-only depth via .g < 0:
//   mode 0 (before meshes): restore solid terrain/ocean/Moon depth only (cloud pixels -> 1.0) so meshes are never
//                           hard-clipped by half-res opaque cloud depth (they veil smoothly via volT/volA);
//   mode 1 (after meshes, depthCompareOp=LESS): restore opaque-cloud depth where .g < 0 for stars/points behind clouds;
//   mode 2 (no meshes): restore all depth in one draw.
layout(set = 0, binding = 0) uniform sampler2D skyDepth;
// scale: the resolved frame's size over the screen's (1 on a desktop; a phone resolves its background smaller).
layout(push_constant) uniform PC { float mode; float scale; } pc;
void main() {
    vec2 hd = texelFetch(skyDepth, min(ivec2(gl_FragCoord.xy * pc.scale), textureSize(skyDepth, 0) - 1), 0).rg;
    if (pc.mode > 0.5 && pc.mode < 1.5) {
        if (hd.y >= 0.0) discard;
        gl_FragDepth = abs(hd.x);
        return;
    }
    if (pc.mode < 0.5 && hd.y < 0.0) {
        gl_FragDepth = 1.0;
        return;
    }
    gl_FragDepth = abs(hd.x);
}
