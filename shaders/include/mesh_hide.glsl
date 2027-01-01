#ifndef SATLIGHTSIM_MESH_HIDE_GLSL
#define SATLIGHTSIM_MESH_HIDE_GLSL
// Does a 3D model stand before a light on the ground? For the draws over the point list's set (descSet) that do not go by
// the main pass's depth attachment: the city lights and fires (sat_point.frag gives them depth 0), their bloom and glare,
// and the images of lights in water. The shared scene depth holds no meshes (scene_depth.comp).
//
// The distance is the one the models are composited with (mesh_deferred_light.comp's outDist): swapchain resolution, no
// jitter, true metres; 0 = no mesh, negative = one that covers less than half the pixel. So a light is hidden in exactly
// the pixels that write a mesh's depth for the satellites and stars (mesh_composite.frag). Without a model it is 1x1 or
// zeros (SatMeshRenderer clears the last model's place), so no flag is needed.
layout(set = 0, binding = 13) uniform sampler2D meshDistTex;

// uv = the place on the screen (0..1), rangeM = the light's distance. For the records tagged as ground lights pass 0.95 of it
// (kGroundLightNear; sat_point.vert's fragRangeM has it): a pad's or a ship's lamps have that tag too, and one mounted on
// a tower stands within that of the surface behind which its centre lies.
const float kGroundLightNear = 0.95;
bool behindMesh(vec2 uv, float rangeM)
{
    ivec2 s = textureSize(meshDistTex, 0);
    float d = texelFetch(meshDistTex, clamp(ivec2(uv * vec2(s)), ivec2(0), s - 1), 0).r;
    return d > 0.0 && d < rangeM;
}
#endif
