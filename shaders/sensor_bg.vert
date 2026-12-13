#version 450
// Photo mode's sky background: a coarse grid over the sensor, each vertex the electrons per pixel this batch of
// sub-steps adds (starSkyLum per direction, SatelliteSimPhoto.cpp). Additive.
layout(location = 0) in vec4 inPos; // xy = NDC
layout(location = 1) in vec4 inE;   // rgb = electrons per pixel per band
layout(location = 0) out vec3 vE;
void main()
{
    vE = inE.rgb;
    gl_Position = vec4(inPos.xy, 0.0, 1.0);
}
