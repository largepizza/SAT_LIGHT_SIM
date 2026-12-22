#version 450
// ── water_points.frag — one image of a source mirrored in water (water_points.comp), into the glare's float sum ──
#define POINT_STYLE_BINDING 11
#include "point_style.glsl"
layout(location = 0) flat in vec3 vColor;
layout(location = 1) flat in vec2 vPsf;
layout(location = 2) flat in float vSize;
layout(location = 0) out vec4 outColor;
void main() {
    float b = vPsf.y * pointPixelGauss((gl_PointCoord - 0.5) * vSize, vPsf.x);
    outColor = vec4(vColor * b, b);
}
