#version 450

// The rasterized terrain depth (terrain_raster.vert): the distance (m) along this pixel's ray to the lifted mesh. The
// ray is the sky pass's own (same projection and jitter), and the interpolated eye-relative position lies on the
// triangle where that ray meets it, so its length IS that ray's t. R32F: never a distance in a half-float.

layout(location = 0) in vec3 vRel;
layout(location = 0) out float outT;

void main() {
    outT = length(vRel);
}
