// What beam_lines.vert and .frag share. The constants are cloud_march.comp's (its beam loop draws the same lines).
#include "common.glsl"
#include "atmosphere.glsl"
#include "reflect_beam.glsl"
const float kLineRadiusM = 700.0, kLineMinAngRad = 0.0015, kLineMaxLenM = 3000000.0, kLineAimMaxRad = radians(10.0);
const float kSkyBeamFadeM = 200000.0;
layout(push_constant) uniform PC {
    mat4  view;
    float tanHalf, aspect, width, height;
    float obsEffH, extinction, rangeM, shafts;
    float lineGain, pad0, pad1, pad2;
    vec4  pad3;
} pc;
layout(std430, set = 0, binding = 0) readonly buffer ReflectBeamsBuf {
    uint         beamCount, beamPad0, beamPad1, beamPad2;
    ReflectBeam  beams[BEAM_MAX_ACTIVE];
};
layout(set = 0, binding = 1) uniform sampler2D sceneDepthTex;
float lineTopM() { return pc.shafts > 0.0 ? 20000.0 : 50000.0; }
