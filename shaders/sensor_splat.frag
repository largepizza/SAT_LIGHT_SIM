#version 450
// The swept PSF of one instance at this pixel, additive into the float32 electron target. The body is
// include/sensor_psf.glsl (shared with sensor_accum.comp): the pupil PSF's kernels sampled at the source's own
// sub-pixel phase, or the Gaussian integrated exactly over the pixel's square; n stamps along the segment, each
// depositing 1 / n of the instance's electrons, so the flux is conserved at any speed.
#define PSF_SET 0
#include "sensor_psf.glsl"

layout(location = 0) flat in vec4 vSeg;
layout(location = 1) flat in vec4 vFlux;
layout(location = 0) out vec4 outE;

void main()
{
    outE = vec4(psfSplat(floor(gl_FragCoord.xy), vSeg, vFlux), 0.0);
}
