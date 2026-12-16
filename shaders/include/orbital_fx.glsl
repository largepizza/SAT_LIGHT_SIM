#ifndef SATLIGHTSIM_ORBITAL_FX_GLSL
#define SATLIGHTSIM_ORBITAL_FX_GLSL

// Shared layout for near-field orbital micro-effects (SatelliteSimOrbitalFx.cpp,
// shaders/orbital_fx.vert / .frag):
//   Mode 0: Sharp analytical Starship orbital vent cone (depth-tested against 3D hull,
//           crossfading smoothly into cloud_march.comp's volumetric fan).
//   Mode 1: Procedural instanced ballistic tumbling/glittering collision micro-debris shards
//           (crossfading smoothly into kesslerFillDust's expanding volumetric dust cloud).

const uint kMaxOrbitalVents      = 16u;
const uint kMaxOrbitalColls      = 16u;
const uint kOrbitalShardsPerColl = 2048u;

struct GpuOrbitalVent {
    vec4 posR0;     // xyz = aft vent port (camera-relative ENU, m), w = initial port radius r0 (m)
    vec4 dirLen;    // xyz = unit aft cone axis (ENU), w = near-field cone length lenM (m)
    vec4 opt;       // x = tanHalf (spread/v), y = fluxScale (dSigma/dz, m), z = fadeStartM (m), w = rUm (um)
    vec4 colLit;    // rgb = sunlit/extinguished radiance factor (matches addPlume colOut * pExt), a = Earth-shadow lit
};

struct GpuOrbitalColl {
    vec4 posAge;    // xyz = collision CoM (camera-relative ENU, m), w = age (s)
    vec4 uDirSv;    // xyz = unit vrel axis (ENU), w = svCore (m/s)
    vec4 st0;       // x = weight0, y = mean0 (m/s), z = sd0 (m/s), w = tanC0
    vec4 st1;       // x = weight1, y = mean1 (m/s), z = sd1 (m/s), w = tanC1
    vec4 cwAxis;    // xyz = orbital radial up R (ENU), w = mean motion nM (rad/s)
    vec4 alongLit;  // xyz = orbital along-track S0 (ENU), w = Earth-shadow lit (0..1)
    vec4 ampSeed;   // x = visual gain, y = parentRadiusM (m), z = fadeOut (0..1), w = uintBitsToFloat(seed32)
    vec4 flashCol;  // rgb = prompt impact hot flash colour, w = hotFlashBoost (0..1)
};

layout(push_constant) uniform OrbitalFxPC {
    mat4 skyView;       // 64 B: camera view matrix (ENU)
    float fovYRad;      // 4 B
    float aspect;       // 4 B
    float screenW;      // 4 B
    float screenH;      // 4 B
    vec4 sunDirExp;     // 16 B: xyz = sunDirENU, w = skyExposure()
    vec4 params;        // 16 B: x = mode (0=vent, 1=shards), y = count, z = manualDepth, w = simTimeSec
    vec4 aux;           // 16 B: x = plumeMieOn, y = highlightRolloff, z = 0, w = 0
} pc;

layout(set = 0, binding = 2, std430) readonly buffer OrbitalFxSSBO {
    GpuOrbitalVent vents[16];
    GpuOrbitalColl colls[16];
} ofx;

#endif
