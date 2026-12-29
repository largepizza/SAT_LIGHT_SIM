// phone_cloud_noise.glsl — what a texel of a phone's coarse cloud maps is too coarse for (web/MOBILE.md "The map"): the desktop's own noises at a place
// (cv2FarColumn), taken out where the map is made (phone_cloud_map.comp) and put back at a pixel's footprint (phone_cloud_far.comp).
// Needs clouds_v2's parameters, and PCN_MESO / PCN_MORPH: the noise volume and the morphology.
#ifndef PHONE_CLOUD_NOISE_GLSL
#define PHONE_CLOUD_NOISE_GLSL
// In the margin's units: q on the sea in the clouds' frame from under the eye, uv the imagery's plane there, cv how convective.
// w: how much of each: x the cells, y the imagery's morphology, z the same four times as fine. ld: their lods.
float noises(vec3 q, vec2 uv, float cv, vec3 w, vec3 ld)
{
    float m = 0.0;
    if (w.x > 0.0) {
        vec4  a = textureLod(PCN_MESO, cv2.cellA.xyz + (cv2.shapeRotA[0].xyz * q.x + cv2.shapeRotA[1].xyz * q.y + cv2.shapeRotA[2].xyz * q.z) * cv2.anchorCell.w, ld.x);
        m = w.x * mix(0.3 * a.a + 0.2 * a.g, 0.68 * sqrt(a.g), cv);
    }
    float k = 0.78 * cv2.morph.y * cv2.morph.x;
    if (w.y > 0.0) { vec2 z = textureLod(PCN_MORPH, uv, ld.y).ra; m += w.y * k * mix(z.x * 0.894, z.y * 0.781, cv); }
    if (w.z > 0.0) m += w.z * k * mix(0.447, 0.625, cv) * textureLod(PCN_MORPH, uv * 4.0 + vec2(0.13, 0.57), ld.z).a;
    return m * (1.0 / 0.55);
}
vec2 imagery(vec3 q, vec3 wd)
{
    vec3 a = cv2.anchorMorph.xyz + q * cv2.anchorMorph.w, aw = abs(wd);
    return (aw.x >= aw.y && aw.x >= aw.z) ? a.yz : (aw.y >= aw.z ? a.xz + vec2(0.37) : a.xy + vec2(0.71));
}
// Their lods for a footprint of fp metres.
vec3 noiseLods(float fp) { return max(log2(vec3(128.0 * cv2.anchorCell.w, vec2(2048.0, 8192.0) * (cv2.anchorMorph.w * cv2.morph.w)) * fp), vec3(0.0)); }
// A coarse level (texels of 2 km and more) holds the desktop far layer's share, whose edge is narrow in a flat deck and wide among cells: the noises' weight there.
float ownPut(float cv) { return 0.437 / (mix(0.0375, 0.22, cv) + 0.06); }
#endif
