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
    float lineGain, crowd, pad1, pad2;     // crowd: the lines' brightness where many stand over the eye (SatelliteSim::beamLineCrowd)
    vec4  pad3;
} pc;
layout(std430, set = 0, binding = 0) readonly buffer ReflectBeamsBuf {
    uint         beamCount, beamPad0, beamPad1, beamPad2;
    ReflectBeam  beams[BEAM_MAX_ACTIVE];
};
layout(set = 0, binding = 1) uniform sampler2D sceneDepthTex;
// Under 50,000 mirrors thousands are listed: past this many a share of them draws lines, chosen by the satellite (the same ones every
// frame), each brighter by what the others leave. cloud_march.comp's beamLineShare with a phone's number.
const float kLinesMax = 400.0;
float lineShare(float satId) {
    float keep = kLinesMax / float(max(beamCount, 1u));
    if (keep >= 1.0) return 1.0;
    uint h = uint(satId);
    h ^= h >> 16; h *= 0x7feb352du; h ^= h >> 15; h *= 0x846ca68bu; h ^= h >> 16;
    float x = float(h >> 8) * (1.0 / 16777216.0);
    return clamp((keep - x) / (0.15 * keep) + 0.5, 0.0, 1.0) / keep;
}
float lineTopM() { return pc.shafts > 0.0 ? 20000.0 : 50000.0; }
