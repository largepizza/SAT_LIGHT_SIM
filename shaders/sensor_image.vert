#version 450
// Photo mode's image-add pass (docs/subsystems/photo-mode.md, "Image layers"): a float32 raster in electrons per
// second per pixel, covering the target's rectangle rect, added into the target times `seconds`. One texel is one
// target pixel (texelFetch: no filtering, no PSF), or with misc.w = s > 1 a node every s target pixels, blended
// bilinearly (sensor_image_sample.glsl). Additive, as sensor_bg and sensor_splat.
layout(push_constant) uniform PC
{
    vec4 rect; // x, y, w, h in target pixels (inside the target)
    vec4 misc; // target w, target h, seconds, the layer's scale (target pixels per texel)
    vec4 src;  // the layer pixel under the rectangle's first pixel (x, y), node 0's place (scaled layers)
} pc;
void main()
{
    // Two triangles: (0,0) (1,0) (1,1) and (0,0) (1,1) (0,1).
    const vec2 kCorner[6] = vec2[6](vec2(0.0, 0.0), vec2(1.0, 0.0), vec2(1.0, 1.0), vec2(0.0, 0.0), vec2(1.0, 1.0), vec2(0.0, 1.0));
    vec2 px = pc.rect.xy + kCorner[gl_VertexIndex] * pc.rect.zw;
    gl_Position = vec4(px / pc.misc.xy * 2.0 - 1.0, 0.0, 1.0);
}
