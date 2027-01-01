#ifndef SATLIGHTSIM_SEA_LIGHTS_PC_GLSL
#define SATLIGHTSIM_SEA_LIGHTS_PC_GLSL
// sea_slopes.comp's, sea_lights.frag's, sea_lamps.*'s (== SeaLightsPC, SatelliteSimWaterPoints.cpp)
layout(push_constant) uniform PC {
    vec4  camX, camY, camZ;   // the camera's right, up and back in ENU; w: tan(half the height's angle) x aspect, that, a pixel (rad)
    vec4  sun;                // its direction (ENU), w the sine of its elevation
    vec4  obsECEFDir;         // w the exposure
    float waveTime, clock;    // s: the sky pass's for the field, and the ripples' own (real time x 4 at most, wraps at kRipClock)
    float landK, gain;        // > 0: landImg is this frame's; the night's, the height's and the setting's share
} pc;
#endif
