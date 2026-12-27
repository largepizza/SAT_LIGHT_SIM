// What phone_shafts.vert and .frag share (SatelliteSimPhoneBeams.cpp, the prototype "Light beams").
#include "common.glsl"
#include "atmosphere.glsl"
#include "beam_vol_warp.glsl"
#define SHAFT_MAX 24
layout(push_constant) uniform PC {
    mat4  view;
    float tanHalf, aspect, width, height;
    float eyeH, rayleigh, mie, haze;   // the eye over the sea (m); the air's gains
    float gain, pixA, pad0, pad1;      // the shafts' brightness; a texel (rad)
    vec4  sun;                         // xyz toward the Sun
} pc;
struct Shaft {
    vec4 g;    // xyz the ground it lands on (ENU from the eye), w = its radius there (m), below 0: several beams together
    vec4 s;    // xyz toward its mirror, w = its light (the eye's display Suns, before the air)
};
layout(std430, set = 0, binding = 0) readonly buffer ShaftBuf { vec4 notHere[1997]; Shaft shafts[SHAFT_MAX]; };   // (GpuGroundBeams)
layout(set = 0, binding = 1) uniform sampler2D sceneDepthTex;
const float kShaftTopM = 40000.0;      // its light above that is under a hundredth
