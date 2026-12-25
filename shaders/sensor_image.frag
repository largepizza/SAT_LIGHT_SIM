#version 450
// Photo mode's image-add pass: see sensor_image.vert. The layer is R32_SFLOAT (one band) or R32G32B32A32_SFLOAT.
layout(set = 0, binding = 0) uniform sampler2D imageSrc;
layout(push_constant) uniform PC
{
    vec4 rect;
    vec4 misc;
    vec4 src;
} pc;
layout(location = 0) out vec4 outE;
#include "sensor_image_sample.glsl"
void main()
{
    ivec2 t = ivec2(gl_FragCoord.xy) - ivec2(pc.rect.xy) + ivec2(pc.src.xy);
    outE = vec4(sensorImageSample(imageSrc, t, int(pc.misc.w + 0.5), pc.src.zw) * pc.misc.z, 0.0);
}
