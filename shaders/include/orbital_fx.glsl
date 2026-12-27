#ifndef SATLIGHTSIM_ORBITAL_FX_GLSL
#define SATLIGHTSIM_ORBITAL_FX_GLSL

// Shared layout for near-field orbital & rocket-plume micro-effects (SatelliteSimOrbitalFx.cpp,
// shaders/orbital_fx.vert / .frag):
//   Mode 0: Sharp analytical Starship orbital vent cone from point skirt relief port (additive, depth-tested).
//   Mode 1: Procedural instanced ballistic tumbling/glittering collision micro-debris shards.
//   Mode 2: Analytical air-pressure-responsive rocket plume cone with Mach shock diamonds / barrel shock / vacuum fan.
//   Mode 3: Procedural instanced plume shear-layer particles + pad flame-diverter flame + sparks.

const uint kMaxOrbitalVents        = 16u;
const uint kMaxOrbitalColls        = 16u;
const uint kOrbitalShardsPerColl   = 2048u;
const uint kMaxOrbitalPlumes       = 16u;
const uint kPlumeParticlesPerStage = 800u; // 0..511 shear/skirt, 512..671 pad diverter flame, 672..799 pad sparks

struct GpuOrbitalVent {
    vec4 posR0;     // xyz = aft vent relief port (camera-relative ENU, m), w = initial port radius r0 (m)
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

struct GpuOrbitalPlume {
    vec4 posR0;     // xyz = engine exit plane center (camera-relative ENU, m), w = cluster radius r0 (m)
    vec4 dirLen;    // xyz = unit exhaust flow axis (-nose, ENU), w = analytical cone length lenM (m)
    vec4 atm;       // x = pAtm = exp(-altM/7200) [0..1], y = altM (m), z = tanHalf (pressure-driven), w = soot (0..1)
    vec4 coreCol;   // rgb = inner incandescent core / Mach diamond tint, a = intensity scale
    vec4 outerCol;  // rgb = outer mixing shear / vacuum mantle tint, a = engineCount
    vec4 padPosH;   // xyz = pad ground contact point (camera-relative ENU, m), w = hAbovePadM (<0 if aloft)
    vec4 padUpDiv;  // xyz = unit local up at pad (ENU), w = groundEffectStrength (0..1)
    vec4 padDir;    // xyz = primary flame-trench axis (ENU, perp to padUp), w = uintBitsToFloat(seed32)
};

layout(push_constant) uniform OrbitalFxPC {
    mat4 skyView;       // 64 B: camera view matrix (ENU)
    float fovYRad;      // 4 B
    float aspect;       // 4 B
    float screenW;      // 4 B
    float screenH;      // 4 B
    vec4 sunDirExp;     // 16 B: xyz = sunDirENU, w = skyExposure()
    vec4 params;        // 16 B: x = mode (0=vent, 1=shards, 2=plumeCone, 3=plumeParticles), y = count, z = manualDepth, w = animTimeSec
    vec4 aux;           // 16 B: x = plumeMieOn, y = dayness, z = 1: the plume bricks drew, w = 0
} pc;

layout(set = 0, binding = 2, std430) readonly buffer OrbitalFxSSBO {
    GpuOrbitalVent  vents[16];
    GpuOrbitalColl  colls[16];
    GpuOrbitalPlume plumes[16];
#ifdef OFX_TILE
    vec4 tile[2];   // a phone's small picture (SatelliteSimPhoneFx.cpp): the screen pixel at its corner (xy), its texels a pixel (z); its size (xy), the distance the others are told by (z, m)
#endif
} ofx;

#endif
