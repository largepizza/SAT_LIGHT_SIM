#version 450
#extension GL_EXT_control_flow_attributes : require // [[dont_unroll]] in terrain_detail.glsl
// SKY_ENV (-DSKY_ENV -> sat_sky_env.frag.spv, 2026-09-24): the same renderer seen from a SATELLITE —
// the mesh reflection probes (SatEnvProbes: six cube faces per probe) and the model viewer's
// background. The observer (pc.obsECEFDir, w = altitude) is the satellite; everything the frame
// shares with the main view in SCREEN space is cut (the half-res cloud / depth / mesh targets, the
// satellite sky-glow bins, ocean glints, beam ground spots), the flat cloud layers stand in for the
// volumetric ones at full weight (what the main renderer draws from orbit anyway), the aurora gets
// its own short march along the ray, the sun disc and lens flare are left out (a mesh's GGX sun lobe
// is the glint), and the output is PRE-exposure HDR radiance: the post-tonemap terms (Milky Way,
// zodiacal light, moon glow, stars) are divided back by the exposure of whoever LOOKS at the result —
// the main view's for the scene probes, the model viewer's for its own — and gated by that viewer's
// sun glare (2026-09-25; they used the probe position's exposure and no glare, so a mirror showed the
// full Milky Way next to a Sun that had dimmed it everywhere else). pc.sunDirENU.w carries those two
// (w = floor(exposure·100) + glare visibility); the fragment rebuilds sin(elevation) from .z.
//
// SKY_REFL (-DSKY_ENV -DSKY_REFL -> sat_sky_refl.frag.spv, 2026-09-25): the env renderer along the
// reflected rays of one mesh instance's mirror-smooth pixels, at screen resolution — the reflection of
// a flat mirror is exact, not a cube texel stretched over many pixels. The scene mesh pass writes, per
// such pixel, the reflected direction, its weight (Fresnel × tint × fade) and the instance
// (SatMeshRenderer's reflection G-buffer, binding 25); SatMeshRenderer::recordReflections draws this
// once per qualifying instance with the instance's position as the observer and its slot + 1 in
// pc.aspect (unused by an env fragment), and adds the result into the mesh radiance.

// ── Camera + sun push constants (same layout as C++ SatDrawPC, 128 bytes) ─────
// The pipeline layout declares VK_SHADER_STAGE_VERTEX_BIT|FRAGMENT_BIT so both
// stages share one push constant range.  The fragment uses skyView/fovYRad to
// project glowBuf ENU directions into screen UV for the lens flare pass.
//
// Trimmed to 128 bytes (the maxPushConstantsSize floor). The fields that used to trail past
// offset 128 (debugDisableMask, screenSizePx, skyGlareVisibility, beamMaxRangeM, beamSkyGlowGain,
// beamGlowBleedGain, beamProximityGlow, mwSuppressEased) are all per-frame-uniform and now live
// in the CloudParams UBO this shader already binds — read below as cloud.dbgDisableMask,
// vec2(cloud.skyScreenW, cloud.skyScreenH), cloud.skyGlareVisibility, cloud.beamMaxRangeM, etc.
layout(push_constant) uniform PC {
    mat4  skyView;     // ENU -> camera space (rotation, no translation)
    float fovYRad;     // vertical field of view in radians
    float aspect;      // viewport width / height
    float gmst;        // Greenwich Mean Sidereal Time (radians)
    float waveTime;    // sim seconds for wave animation
    vec4  sunDirENU;   // xyz = sun dir in ENU, w = sin(sun elevation)
    vec4  moonDirENU;  // xyz = moon dir in ENU, w = illuminated fraction
    vec4  obsECEFDir;  // xyz = observer ECEF unit vector; w = obsHeightOffset (m)
} pc;

layout(location = 0) in  vec3 enuDir;           // interpolated ENU view ray (not normalised)
#if defined(SKY_ENV) || defined(SKY_SENSOR)
layout(location = 1) in flat vec4 sunDirENUIn;  // w: the viewer's exposure and glare (header note); SKY_SENSOR: flags + G
vec4 sunDirENU;                                  // xyz, w = sin(elevation) = z — set first in main()
#else
layout(location = 1) in flat vec4 sunDirENU;    // passed through from vertex (same as pc.sunDirENU)
#endif
layout(location = 2) in flat vec4 moonDirENU;   // moon dir + phase pass-through

// Sky glow histogram, written by sat_flare.comp each frame. Must match GpuGlowBuf exactly.
// (flareCount/flareEntries[kFlareMax] lived here — the per-pixel corona loop that read them was
// deleted in the flare architecture overhaul; see FlareSourcePC's comment in SatelliteSim.h. The
// satellite corona/godray effect now comes from a render-to-texture + blur/streak pipeline
// composited once per frame in flare_composite.frag instead.)
layout(std430, set = 0, binding = 0) readonly buffer GlowBuf {
    uint  bins[64]; // sky glow: the summed effectFlare of the bin's bright flares (uint)
    uint  peak;
} glowBuf;

// Ocean-glint list (flare architecture overhaul) — matches GpuOceanGlintBuf exactly. Same buffer
// sat_flare.comp's binding 8 writes; read here via skyDescSet's own binding 20.
const uint kOceanGlintMax = 512; // must match kMaxOceanGlints in SatelliteSim.h and
                                  // OCEAN_GLINT_MAX in sat_flare.comp exactly.
layout(std430, set = 0, binding = 20) readonly buffer OceanGlintBuf {
    uint oceanGlintCount;
    uint oceanGlintPad[3];
    vec4 oceanGlintEntries[kOceanGlintMax]; // xyz=ENU dir, w=effectFlare
} oceanGlintBuf;

// RGBA noise texture (binding 1): tiled REPEAT sampler, used for angular corona
// variation in lensFlare().  Replaces the original ShaderToy's iChannel0 lookup.
layout(set = 0, binding = 1) uniform sampler2D noiseTex;

// Moon surface texture (binding 2): near-side face disc image.
// Sampled with an orthographic projection of the surface normal onto the moon's
// local face frame — maps the near hemisphere to the full [0,1] UV range.
layout(set = 0, binding = 2) uniform sampler2D moonTex;

// Earth textures (bindings 3-6): 8K equirectangular maps.
// UV derived from ENU hit point → ECEF → geographic lat/lon.
// earthDayTex:   SRGB colour map (auto-linearised on read).
// earthNightTex: SRGB city-light map.
// earthElevTex:  R8_UNORM land elevation. Ocean baseline = 15/255; land = (p - 15/255) * 8848 m.
// earthSpecTex:  R8_UNORM ocean mask (white=ocean, black=land). Used for wave material.
layout(set = 0, binding = 3) uniform sampler2D earthDayTex;
layout(set = 0, binding = 4) uniform sampler2D earthNightTex;
layout(set = 0, binding = 5) uniform sampler2D earthElevTex;
layout(set = 0, binding = 6) uniform sampler2D earthSpecTex;
// The clouds v2 WEATHER CUBE (cloud_v2_weather.comp; r = the map's brightness, evolved over sim time),
// in the map's drifted frame: the flat layers (the mirrors' and probes' clouds, the fallback tiers) show
// the same, evolving map the volumetric clouds are built from. It was the static 8K equirect map.
layout(set = 0, binding = 7) uniform samplerCube earthCloudsCube;

// City day/night detail textures (bindings 14/15): small tileable maps, REPEAT in both U and V.
// Blended onto dayColor/nightColor near cities (bright earthNightTex pixels) within a fixed
// distance of the observer — see the terrain block in main() below.
layout(set = 0, binding = 14) uniform sampler2D cityDayDetailTex;
#ifndef SKY_LITE   // (Planetarium draws the night map alone under the city light sprites, 2026-11-22)
layout(set = 0, binding = 15) uniform sampler2D cityNightDetailTex;
#endif

// Aurora 3D noise volume (binding 16): 1024x16x256 RGBA8, baked by aurora_noise.comp at init.
// R = curtain fold base, G/B = column-window colA/colB. See that file's header comment for the
// exact UVW layout/frequencies — the sampling code near auroraCurtainNoise/auroraSampleAt below
// must stay in sync with it.
layout(set = 0, binding = 16) uniform sampler3D auroraNoiseTex;

// ── Reflect-Orbital ground beams (C12) — written by sat_orbit.comp, read here for the
// ground-spot direct-lighting term. Capped atomic-append, no site keying/arbitration — see the
// ReflectBeamsBuf comment in sat_orbit.comp for the full history/rationale.
// Struct must match GpuReflectBeam/GpuReflectBeams in SatelliteSim.h and sat_orbit.comp exactly.
#include "reflect_beam.glsl"   // ReflectBeam + BEAM_MAX_ACTIVE
layout(std430, set = 0, binding = 17) readonly buffer ReflectBeamsBuf {
    uint         beamCount;
    uint         beamPad0, beamPad1, beamPad2;
    ReflectBeam  beams[BEAM_MAX_ACTIVE];
};

// Ground-beam compaction (perf follow-up): CPU-built every frame from a fresh readback of
// ReflectBeamsBuf above, filtered to just the entries within cloud.beamMaxRangeM of the observer —
// the exact test the ground-spot loop below used to redo, unconditionally, against the FULL raw
// list (up to BEAM_MAX_ACTIVE=2048 entries) for every ground-hit pixel. Consuming this instead
// bounds that loop's trip count to however many beams are actually close enough to matter, capped
// at GROUND_BEAM_MAX. See the CPU aggregation next to lastActiveBeamCount/beamProximityGlow in
// SatelliteSim.cpp, and GpuGroundBeams in SatelliteSim.h.
//
// 2026-08-10: these are no longer raw ReflectBeam records. Everything in the old loop body that did
// not vary per pixel — the range fade, the elevation fade, the shadow attenuation, and the
// obsPos+satENU / raySphere solve for the beam's real ray/ground intersection — is now folded on
// the CPU into `weight` plus a few reciprocals, once per beam instead of once per ground-hit pixel
// at full resolution. Must match GpuGroundBeam in SatelliteSim.h exactly (hand-mirrored).
struct GroundBeam {
    vec2  groundHitXY;    // observer-relative ENU horizontal position of the REAL landing spot
    float invFootprintSq; // 1 / footprintR^2
    float invCoreSq;      // 1 / coreR^2
    float cutoffSq;       // (footprintR * 1.1)^2 — the loop's first and cheapest reject (the spot is a disk)
    float weight;         // intensity * rangeFade * elevFade * shadowAtten
    float intensity;      // CPU-side top-K ranking only; deliberately unread here
    uint  dirOct;         // ground -> satellite (observer ENU), octahedral snorm16 x2: the solar panels' glint
    float dispK;          // the eye's display scale of the beam's site (beam_vol_warp.glsl bvSiteScale; 2026-12-16)
    float eTop;           // the beam's own irradiance, Suns, normal to it, before the air, the cloud and the fades
};
// Solar PV parks (2026-10-02, the reflector targets of kind "solar"): the nearest few, solved on the CPU
// (SatelliteSim::fillSolarSites) in the observer's ENU frame from its SEA-LEVEL point, terrainQ's frame.
// Must match GpuSolarSite in SatelliteSim.h exactly (hand-mirrored).
#define SOLAR_SITE_MAX 8
#define REFR_N 512   // refr::kTableN
#define SUN_GROUP_MAX 16   // GpuRefraction::spots / 2
struct SolarSite {
    vec4 centerQ;  // xyz site centre, w = outline radius (m)
    vec4 across;   // xyz the row-spacing axis, w = seed
    vec4 along;    // xyz the row axis, w = row pitch (m)
    vec4 normal;   // xyz panel normal (this frame's tracker angle), w = panel width (m)
    vec4 params;   // x = block fill, y = 1 tracker / 0 fixed, z = projected panel width (m), w = segment length (m)
};
layout(std430, set = 0, binding = 21) readonly buffer GroundBeamsBuf {
    uint        groundBeamCount;
    uint        solarSiteCount;
    uint        groundBeamPad1, groundBeamPad2;   // pad1 (2026-11-24): the entries before the light volume's sites' beams
    GroundBeam  groundBeams[GROUND_BEAM_MAX];
    SolarSite   solarSites[SOLAR_SITE_MAX];
#if !defined(SKY_LITE) && !defined(SKY_ENV)
    // The refraction table (2026-10-26, SatelliteSimRefraction.cpp / Refraction.h; GpuRefraction): for REFR_N apparent
    // elevations round the horizon, the refraction per channel (>= 1 = the ray ends on the surface), the angle-of-arrival
    // jitter and the air columns along the bent path.
    vec4 refrMap;     // e(u) = x + y sinh(z (u - w)), u = i / (N - 1)
    vec4 refrInfo;    // x = N (0 = none), y = above the table: x Saemundsson, z = 1 refraction on, w = Sun disc gain
    vec4 refrSun;     // x = the Sun centre's refraction (rad), y = its visible share, z = shimmer gain, w = aoa there
    vec4 refrSunCol;  // the columns at the Sun's centre: Rayleigh, Mie, ozone, haze (m)
    vec4 refrSpotInfo;   // sunspot groups (GpuRefraction::spotInfo / spots, fillSunspots): x = count, y = cycle activity, z = the Moon centre's refraction (rad)
    vec4 refrSpots[2 * SUN_GROUP_MAX];
    vec4 refrE[REFR_N * 2];   // entry i: [2i] = (R, G, B refraction, aoa), [2i + 1] = (colR, colM, colO3, colH)
    // The corona's structure (GpuRefraction::cor*, SatelliteSimCorona.cpp fillCorona; solarCoronaDyn).
    vec4 corInfo;    // x activity 0..1, y fine-structure phase, z streamers, w 1 = the occulter (coronagraph)
    vec4 corInfo2;   // x CMEs, y / z the neutral line's apparent latitude east / west (rad), w coronagraph display lift
    vec4 corStr[2 * 12];
    vec4 corCme[2 * 6];
#endif
};

// (binding 18 was cloudShadowTex, cloud_shadow.comp's 128x128 grid. That whole pass is gone —
//  cloud_march.comp now writes a per-pixel shadow into cloudB.a. Bindings 19/20 were compacted
//  down into 18/19 rather than leaving a hole, since the C++ side fills its binding array
//  contiguously.)

// Cloud 3D noise volume (binding 8): 128³ RGBA, baked by cloud_noise.comp at init.
// R = presence (Perlin-Worley), G = pre-summed erosion FBM, B/A = presence at +54/+108 texels
// in Z. See common.glsl's channel-layout block — this packing changed in T2.1, and the only
// reader left in THIS file is the CLOUD_DEBUG==6 visualization below.
layout(set = 0, binding = 8) uniform sampler3D cloudNoiseTex;

// CloudParams UBO + CloudLayer come from the shared header. This block used to be
// hand-copied here; see cloud_params.glsl for why that was a standing hazard.
#define CLOUD_PARAMS_BINDING 9
#include "cloud_params.glsl"
// The NIGHT KEY light (2026-10-28, issue 20261028_222111): the Moon, or the Moon + the 2041 supernova as one directional
// source (CloudParams.nightKeyENU, w 0 = no supernova up). Everything the Moon LIGHTS reads it (terrain, the sea's glint
// and foam, the flat clouds, the moonlit sky, the Milky Way's / zodiacal light's dimming); the Moon's disc, corona and
// halo stay on moonDirENU. Not in SKY_ENV (another ENU frame) or SKY_LITE (its size budget): the Moon alone there.
// NK_DECL(n) declares the local n, NK(n) reads it; in SKY_ENV / SKY_LITE both fold to moonDirENU (no new code there).
#if defined(SKY_ENV) || defined(SKY_LITE)
#define NK_DECL(n)
#define NK(n) moonDirENU
#else
#define NK_DECL(n) vec4 n = (cloud.nightKeyENU.w > 0.0 ? cloud.nightKeyENU : moonDirENU);
#define NK(n) n
#endif
// NK_TINT (2026-11-24, issue_20261124_190627 "Moonlight during blood moons"): the night key's colour at luminance 1, a
// lunar eclipse's red (CloudParams.moonTint; its brightness is already in moonDirENU.w / nightKeyENU.w). Every moonlit
// term's colour takes it, as the disc's eclipse shading does. SKY_LITE (its size budget): white.
#ifdef SKY_LITE
#define NK_TINT vec3(1.0)
#else
#define NK_TINT cloud.moonTint.rgb
#endif
// AURORA_LIGHT (2026-11-25, issue_20261124_232008): the aurora's light from above (CloudParams.auroraLight, the host's
// integral over the oval; RGB, a share of the full Moon overhead like "Night sky light"), added to the ground's night
// sky light. 0 on ordinary nights. SKY_LITE (no aurora there): none.
#ifdef SKY_LITE
#define AURORA_LIGHT vec3(0.0)
#else
#define AURORA_LIGHT cloud.auroraLight.rgb
#endif
#include "aurora_oval.glsl"

// ── Perf knockout toggles (profiling-only) ──────────────────────────────────────
// Lets the Display settings tab measure the isolated GPU cost of individual blocks of this shader
// via gpuMsSmoothed deltas (App::drawFrame's timestamp query), without a GPU capture tool. Default
// (mask 0) is bit-identical to normal rendering. The mask moved from the push constant into the
// CloudParams UBO (cloud.dbgDisableMask) so this shader's push-constant range fits 128 bytes —
// hence these helpers sit after the #include above, where `cloud` is in scope.
// SKY_LITE (Planetarium until 2026-12-23) is the flat textured Earth: the terrain march and the sea's sky reflection
// are compiled out. "Planetarium" in the comments of its #ifdefs below means this variant, which that tier no longer draws.
#ifdef SKY_LITE
bool dbgSkipTerrain()    { return true; }
#else
bool dbgSkipTerrain()    { return (cloud.dbgDisableMask & 1u) != 0u; }
#endif
bool dbgSkipAtmosphere() { return (cloud.dbgDisableMask & 2u) != 0u; }
bool dbgSkipSunOD()      { return (cloud.dbgDisableMask & 4u) != 0u; }
#ifdef SKY_LITE
bool dbgSkipOceanRefl()  { return true; }
#else
bool dbgSkipOceanRefl()  { return (cloud.dbgDisableMask & 8u) != 0u; }
#endif

// Half-resolution cloud march output (written by cloud_march.comp, see the "velvet-rolling-
// squirrel" plan / TERRAIN_PLAN.md session 23 log). Replaces the old inline cirrusMarch()/
// cloudMarch() calls in main() below — those functions moved to that compute shader.
// Target A: rgb = combined additive radiance (B_total), a = tCloudOcclude (m, -1 = none).
// Target B: rgb = combined multiplicative attenuation (A_total), a = cloudBlock (sun-dim scalar).
layout(set = 0, binding = 10) uniform sampler2D cloudTargetA;
layout(set = 0, binding = 11) uniform sampler2D cloudTargetB;

// Light pollution dome (binding 12): same buffer as sat_flare.comp's binding 3, CPU-written each
// frame, TWO halves of 16 azimuth sectors each (see SatelliteSim::uploadLightDome).
//   lightDome[]      — the legacy point-source wash-out (satellites, planets, comets, meteors dim by it).
//   lightDomeEased[] + skyglowInfo — the skyglow model (artificial / natural sky, eased): per sector the directional
//                      excess, x the zenith. Feeds darkSkySkyMag() (darksky.glsl) for the Milky Way and zodiacal
//                      light below, and for the aurora in cloud_march.comp.
// sat_flare.comp declares only the first half and is unaffected by the growth.
layout(std430, set = 0, binding = 12) readonly buffer LightDomeBuf {
    float lightDome[16];
    float lightDomeEased[16];
    vec4  skyglowInfo;         // x = the skyglow model\'s zenith ratio (artificial / natural), eased x gain
};

// Milky Way skybox (binding 13): 8K equirectangular galactic panorama. Sampled against the
// CPU-computed ENU->galactic basis in cloud.mwBasisRow0/1/2 (see updatePositions() in
// SatelliteSim.cpp for how the fixed orientation, including the longitude mirror, is built).
layout(set = 0, binding = 13) uniform sampler2D milkyWayTex;

// Beam-driven sky-glow suppression dome (binding 19, C12 follow-up #31): same buffer as
// sat_orbit.comp's binding 5 / sat_flare.comp's binding 4 — a SECOND, independent 16-sector dome,
// populated by active Reflect-Orbital beams instead of a static night-lights texture. Stored as
// raw atomicMax'd uint bit-patterns (floatBitsToUint on the write side) — reinterpret via
// uintBitsToFloat, NOT a direct float read like LightDomeBuf above.
layout(std430, set = 0, binding = 18) readonly buffer BeamGlowDomeBuf {
    uint beamGlowDome[16];
};

// Shared scene depth (binding 19) — linear metres to the first terrain/ocean surface along each
// view ray, or kNoSurfaceT for rays that reach space. Written by scene_depth.comp earlier in the
// same recordCompute; this binding was already wired on the C++ side (layout/pool/onResize) but
// never actually declared/sampled here until now (2026-07-29) — used below to test whether
// terrain blocks a lens-flare source's own direction, not this fragment's view ray.
layout(set = 0, binding = 19) uniform sampler2D sceneDepthTex;
// x = the observer's eye ground height with terrain detail, computed once per frame by
// scene_depth.comp (terrain_detail.glsl observerEffHeightDetailed).
layout(set = 0, binding = 26, std430) readonly buffer TerrainFrame { vec4 terrainFrame; };
// Phase 4c — satellite meshes (SatMeshRenderer's scene pass, full swap extent). Storage images, not
// samplers: this shader is one binding from the 16 sampled-image floor (CLAUDE.md, hardware table).
// (Binding 22 was the satellite meshes' radiance until 2026-12-08. Meshes are no longer drawn by this pass:
// mesh_deferred_light.comp lights and resolves them at the swapchain's resolution and mesh_composite.frag blends them
// over this pass's output, whatever scale it rendered at. Binding 23, their distance at the swapchain's resolution
// (|t|, 0 = no mesh), is read only at the Sun's own place on screen: a mesh in front of the Sun hides its glare and
// its lens flare, as terrain does.)
layout(set = 0, binding = 23, r32f)    uniform readonly image2D meshDistImg;
#ifdef SKY_ENV
// The star catalogue for the env renderer (2026-09-25; the main view draws stars as points, which a
// probe or a mirror never saw): SatelliteSim::createStarEnvBuffer. starHdr0 = the point model
// (point_style.glsl: refMag, gamma, limitMag, sigmaPx), starHdr1 = x the main view's pixel angle (rad),
// y the widest sigma drawn here (px), z the grid size, w unused. starRec[2i] = ECI direction + visual
// magnitude, [2i+1] = colour. starCells = per cube cell (6·G·G, ECI, cubeCell below) the first entry,
// then one past the last (so 6·G·G + 1 offsets), then the star indices; each star is listed in every
// cell within the widest PSF's reach, so a lookup reads one cell and no seam can cut a star.
#define STAR_ENV_COUNT 8404 // = the catalogue (static_assert in SatelliteSim.cpp)
layout(std430, set = 0, binding = 24) readonly buffer StarEnvBuf {
    vec4 starHdr0;
    vec4 starHdr1;
    vec4 starRec[STAR_ENV_COUNT * 2];
    uint starCells[];
};
#endif
#ifdef SKY_REFL
layout(set = 0, binding = 25, rgba32ui) uniform readonly uimage2D reflGbuf;     // SatMeshRenderer
layout(set = 0, binding = 34, rgba32ui) uniform readonly uimage2D reflCloudImg; // cloud_refl.comp (Tier 2)
#endif

layout(location = 0) out vec4 outColor;
// SKY_SENSOR (-DSKY_SENSOR -> sat_sky_sensor.frag.spv, + -DTD_CLIPMAP -> sat_sky_sensor_clip.frag.spv; 2026-12-12,
// SatelliteSimPhotoScene.cpp, docs/subsystems/photo-mode.md "The extended scene"): photo mode's scene, as LINEAR
// RADIANCE in u (1 u = a white diffuser under the Sun above the air = E_sun / pi = 1.075 mag/arcsec^2 in V) into a
// float32 target. It taps `color` right after the half-res cloud composite, divides the pre-gain G out (the night
// gains arrive as physical ratios x G through CloudParams, so the half-float cloud targets hold them), and adds the
// sky's background as radiance from the same model the faint stars' limit uses (darkSkySkyMag + the Moon + the
// beams: SatelliteSim::starSkyLum's twin), the Milky Way and the zodiacal light from their magnitude anchors with
// every eye gate off. No exposure, white balance, tonemap, grade, night floor, Sun disc, glare or lens flare.
// pc.sunDirENU.w = flags + log10(G) / 16 (G = 10^(k/4)): 1 the eye's gains (the eye's own HDR at the tap, for the
// radiance probe), 2 no background, 4 no Milky Way, 8 no zodiacal light, 16 the airglow is rendered (half the natural sky). Alpha: the surface's distance (m) where the
// ray ends on terrain or sea (its 6 lowest mantissa bits: the clouds' transmittance in front of it, 0..63), else minus
// the clouds' transmittance (-1 = clear sky, 0 = opaque cloud).
// The two macros below are the eye's compiled constants in every other variant (same tokens, same SPIR-V).
#ifdef SKY_SENSOR
int   gSensorFlags = 0;
float gSensorPixA  = 1e-5;   // the angle of one pixel; set at the top of main: a derivative inside a branch only some pixels of a quad take is garbage
bool  gSensorLive  = false;         // flag 64: live viewfinder running on eye-gain cloud/sunlut inputs (no camera hijack)
float gSensorG     = 1.0;
float gSensorCityK = 0.12;          // city light on the ground per unit of the night map (the eye's 0.12, or physical x G)
float gSensorGlowK = 0.0;           // the city in-scatter dome (the eye's kNightGlowScale, or 0: the model's skyglow has it)
const float kSensorUMag  = 1.075;   // 1 u in mag/arcsec^2 (V): -26.74 + 2.5 log10(pi x 206264.8^2)
const float kSensorCityU = 1.25e-5; // night map 1.0 = 0.5 cd/m^2 seen from above (a bright urban core), in u (4.0e4 cd/m^2)
// (City light on the clouds is the march's own since issue_20261215_202659: cloud_v2_march.comp "CITY LIGHT FROM
// BELOW" and include/cv2_far_lit.glsl hold its numbers: a thick base returns 0.6 of the light from an extended city
// below, 0.25 reaches its top, the map's residue under 0.0005 is cut.)
// The Moon's disc as radiance: the eye's disc value x kSensorMoonFlux / (kSensorMoonEyeMean x kMoonAngR^2) = u. The
// disc's mean radiance is the Moon's illuminance over its solid angle: 2.5e-6 of the Sun's at full (kMoonOverSun,
// SatelliteSimPhotoScene.cpp: the light the sensor's gain set puts on the ground) x pi / (pi x kMoonAngR^2) = 0.122 u
// = 4900 cd/m^2 above the air at the mean distance. The eye's disc has a mean of 0.195 x the phase law (measured:
// 0.1671 at a phase angle of 6.5 degrees, phase law 0.858, `sensorscene render gains=eye` from 30 km); the disc's
// total follows Allen's law in both, as the Moon's light on the ground does.
const float kSensorMoonFlux    = 2.5e-6;
const float kSensorMoonEyeMean = 0.195;
const float kSensorHazeTau   = 0.10;   // the fog / dust layer at its default amount: 0.080 at Phoenix, 0.023 at Death Valley
#define SKY_CITY_GROUND_K gSensorCityK
#define SKY_NIGHT_GLOW_K  gSensorGlowK
#else
#define SKY_CITY_GROUND_K 0.12
#define SKY_NIGHT_GLOW_K  kNightGlowScale
#endif
// The eye's night sky in photo mode's colours (2026-12-12, photo/eyelook; sky-bodies.md "The eye's night colours"): the
// eye's own variants (not SKY_LITE, whose SPIR-V budget is spent; not a probe / mirror) and the sensor's tap with the
// eye's gains (`sensorscene render gains=eye`, gSensorFlags & 1: the eye's linear value; never the physical render).
#if !defined(SKY_LITE) && !defined(SKY_ENV)
#define SKY_EYE_PHOTO_COLOURS 1
#endif
// The eye's natural night sky (2026-12-16, issue_20261215_203134; sky-bodies.md "The eye's natural night sky"): the
// natural sky's own light as a veil behind the clouds, the airglow bands and the tonemap in its colour. The eye's
// own variants only: not a probe / mirror, and not the sensor's (photo mode's render and its `gains=eye` probe are as
// they were, byte for byte). SKY_LITE too since 2026-12-22 (Planetarium's night was olive where Low's is grey), without
// the shares that belong to eye_photo_colours, which it has not got.
#if (defined(SKY_EYE_PHOTO_COLOURS) && !defined(SKY_SENSOR)) || defined(SKY_LITE)
#define SKY_NIGHT_VEIL 1
#endif
// The debug views (harness `debugview`, cloud.terrainDebugView) are compiled out of the sky TAA variant, the one players
// run: kept live by the final `if (terrainDebugActive)`, their code held the shader at 168 registers and ~0.4 ms of a
// 1920x1009 frame (2026-10-26, perf-storm). With a debug view on, SatelliteSim::skyTaaWanted() is false and the inline /
// low-res variants, which keep them, draw the sky.
#if defined(SKY_TAA) || defined(SKY_ONLY) || defined(SKY_OCEAN_ONLY)
#define SKY_NO_DEBUG_VIEWS 1
#endif
// A surface whose cloud transmittance in front is under this is not shaded (the composite multiplies it by it).
#ifndef SKY_SURF_HIDDEN_T
#define SKY_SURF_HIDDEN_T 1e-3
#endif
#ifdef SKY_TAA
// Sky TAA (sky_taa.comp): the unified depth as a colour, for the resolve's reprojection and the main
// pass's depth restore (the offscreen pass has no depth attachment).
// SKY_TAA never writes gl_FragDepth or discards, so early_fragment_tests guarantees hardware
// Coarse Stencil / Early-Stencil rejection for Phase 2 stencil-masked fullscreen sky buckets.
layout(early_fragment_tests) in;
layout(location = 1) out float outDepthCopy;
#endif

// PI, R_EARTH, R_ATMOS, BETA_R/H_R, BETA_M/H_M/G_MIE, SUN_INTENSITY, kCloudHorizFreq/kCloudColFreq,
// raySphere, rotateZ, remap, phaseR/phaseM/phaseCloud and the scene-depth sentinels all live in
// the shared header now. terrain.glsl brings the DEM decode + observer-frame helpers.
#include "common.glsl"
#include "terrain.glsl"
#if defined(SKY_TAA) && !defined(SKY_ENV)
#define TD_EDGE_AA   // a near crest's coverage of this pixel, for sky_taa.comp (terrain_detail.glsl tdEdgeCoverage)
#endif
#include "terrain_detail.glsl" // procedural 3D terrain detail + the shared march
// The rasterized terrain (render rework Phase 3, SatelliteSimTerrainRaster.cpp): the distance along THIS pixel's ray
// (same projection and jitter) to a mesh lifted above the surface, kNoSurfaceT where it misses; valid when tcAxE.w is 1.
#if defined(TD_CLIPMAP) && !defined(SKY_ENV) && !defined(SKY_LITE) && !defined(SKY_ONLY) && !defined(SKY_OCEAN_ONLY)
#define SKY_TERRAIN_RASTER
layout(set = TD_CLIP_SET, binding = 3, r32f) uniform readonly image2D tdRasterT;
#ifdef TD_STREAM
#define SKY_IMAGERY   // satellite pictures of the ground round the observer, over the day map
// -DSKY_NO_PLANS (the browser's): without our own street plans, fields and city textures, which stand in where the pictures and
// the real streets have not arrived. A sixth of the shader, and so of what a first visit waits for.
#include "ground_imagery.glsl"
#include "ground_streets.glsl"
#endif
#endif
#include "atmosphere.glsl" // line-of-sight extinction (atmExtinctionMag)
#include "darksky.glsl"   // dark-sky exposure gate (Milky Way / zodiacal)
#include "depth.glsl"
// The clouds' shadows on the AIR (god rays), from the same Sun transmittance volume the cloud march lights its samples
// by (cloud_lightning.glsl cv2Stv, S3). Not in the light tiers or the probes (their eye is a satellite's).
#if !defined(SKY_LITE) && !defined(SKY_ENV)
#define SKY_SUN_SHADOW
#define CV2_PARAMS_BINDING 31
#define CV2_PARAMS_ONLY
#include "clouds_v2.glsl"
#include "cv2_sunlut.glsl"   // the Sun table's column mapping (cv2GroundSkyAt)
#define CV2_FLASH_BINDING 30
#define CV2_SUN_CASC_FN
#include "cloud_lightning.glsl"
// The Reflect-Orbital beams' light on the ground (2026-11-24): the beam light volume (cloud_v2_beamvol.comp) at the terrain's
// height, per busy site's box (cv2BvGround / cv2BvHdr, kMode 4), bilinear: the irradiance (Suns) with every beam's own
// cloud shadow, and the direction toward the satellites (observer ENU). rel = the point - the eye. Box: 128 x 128
// asinh-warped columns (beam_vol_warp.glsl: +-200 km, 0.58 km at the site).
#include "beam_vol_warp.glsl"
// E is the volume's value as baked: display Suns in the eye's frames (each site x its bvSiteScale), physical Suns in the
// sensor's physical render. Ep is the PHYSICAL irradiance in either (2026-12-16, issue_20261215_194909): each box's light
// over the display scale its header names (cv2BvHdr[s * 4 + 1].w, cloud_v2_beamvol.comp kMode 4; 1 in the physical
// render). Live View draws in the eye's frames and lights the ground with Ep.
bool bvGroundLight(vec3 rel, out float E, out float Ep, out vec3 L)
{
    E = 0.0; Ep = 0.0; L = vec3(0.0, 0.0, 1.0);
#ifdef SKY_NO_CLOUDS   // (the beams' light volume belongs to the clouds' march)
    return false;
#else
    // Every box holding the point, summed: each holds only its own site's beams, and close sites' +-200 km boxes overlap
    // (the first box alone lit a site's ground with a neighbour's light: issue_20261203_192945, the Mojave's sites).
    vec3 dS = vec3(0.0);
    for (int s = 0; s < 4; ++s) {
        vec4 o = cv2BvHdr[s * 4];
        if (o.w < 0.5) continue;
        vec3 v = rel - o.xyz;
        vec2 f = bvColF(vec2(dot(v, cv2BvHdr[s * 4 + 1].xyz), dot(v, cv2BvHdr[s * 4 + 2].xyz))) - 0.5;
        if (any(lessThan(f, vec2(0.0))) || any(greaterThan(f, vec2(126.99)))) continue;
        ivec2 i0 = ivec2(floor(f));
        vec2  w  = f - vec2(i0);
        int   b  = s * 16384 + i0.y * 128 + i0.x;
        uvec2 g00 = cv2BvGround[b], g10 = cv2BvGround[b + 1], g01 = cv2BvGround[b + 128], g11 = cv2BvGround[b + 129];
        vec2  a00 = unpackHalf2x16(g00.x), a10 = unpackHalf2x16(g10.x), a01 = unpackHalf2x16(g01.x), a11 = unpackHalf2x16(g11.x);
        float y00 = unpackHalf2x16(g00.y).x, y10 = unpackHalf2x16(g10.y).x, y01 = unpackHalf2x16(g01.y).x, y11 = unpackHalf2x16(g11.y).x;
        vec2  ex = mix(mix(a00, a10, w.x), mix(a01, a11, w.x), w.y);       // (E, oct x)
        float oy = mix(mix(y00, y10, w.x), mix(y01, y11, w.x), w.y);
        float e  = ex.x * (1.0 / 1024.0);
        if (e <= 0.0) continue;
        vec3 dB = normalize(vec3(ex.y, oy, max(1.0 - abs(ex.y) - abs(oy), 0.0) + 1e-4));
        dS += e * (cv2BvHdr[s * 4 + 1].xyz * dB.x + cv2BvHdr[s * 4 + 2].xyz * dB.y + cv2BvHdr[s * 4 + 3].xyz * dB.z);
        E += e;
        float kS = cv2BvHdr[s * 4 + 1].w;
        Ep += (kS > 0.0) ? e / kS : e;
    }
    if (E <= 0.0) return false;
    L = normalize(dS);
    return true;
#endif
}
#ifdef SKY_NO_CLOUDS
bool bvAnySite() { return false; }
#else
bool bvAnySite() { return cv2BvHdr[0].w > 0.5 || cv2BvHdr[4].w > 0.5 || cv2BvHdr[8].w > 0.5 || cv2BvHdr[12].w > 0.5; }
#endif
#include "sky_agx.glsl"   // skyAgX: the tonemap (AgX)
// Phase 4: Hardware-filtered 3D RGBA16F aerial-perspective + orbital-limb LUT (tcSet binding 4).
#if defined(SKY_SUN_SHADOW) && defined(SKY_AP_TEX)
#define SKY_AP_SET 1
#define SKY_AP_BINDING 4
#include "sky_ap.glsl"
#endif
// The engine / floodlight lights (2026-10-20, SatelliteSim::engineLightAdd): the dust list's tail after its 1024 entries,
// header word 1 = their count (layout: include/lightning_draw.glsl). The sea mirrors each one from where it really is
// (seaPointLightGlint): a nearby light's glitter path is not the infinite-distance one the reflected cloud composite gives.
struct SkyEngineLight { vec4 c; vec4 ia; vec4 ib; vec4 col; vec4 cone; };
layout(std430, set = 0, binding = 32) readonly buffer SkyEngineLightBuf {
    uint selDustCount; uint selCount; uint selPad0, selPad1; SkyEngineLight selList[]; };
#include "smoke.glsl"
// == SatelliteSim kMaxDustClouds + kMaxEngineLights + kDustSideSlots: the smoke layer's shadow-only palls (static_assert there)
const uint kSkySmokePallBase = 2048u + 32u + 410u;
// The Sun's light at a point under wildfire smoke (2026-10-23): the smoke Gaussians' columns toward the Sun, spectral.
// p and the Gaussians' centres are relative to the eye (the list's frame). The first 96 of the range (the CPU lists the
// nearest fires first).
vec3 smokeSunTransmit(vec3 pRel, vec3 sunDir, float muS)
{
    uint f = smokeFirst(selCount), n = min(smokeCount(selCount), 96u);
    float tau = 0.0;
    for (uint i = f; i < f + n; ++i) {
        SkyEngineLight d = selList[i];
        vec3 x = pRel - d.c.xyz;
        // a cheap reject: the Sun ray's closest approach farther than ~5 of its largest sigma (from the trace bound)
        float tcl = -dot(x, sunDir);
        vec3  cx  = x + max(tcl, 0.0) * sunDir;
        float s2  = 2.0 / max(min(d.ia.x, min(d.ia.y, d.ia.z)), 1e-30);
        if (dot(cx, cx) > 12.5 * s2) continue;
        tau += smokeColumn(x, sunDir, d.ia, d.ib, d.ia.w * d.c.w);
    }
    // the smoke layer's pieces (2026-11-17, SatelliteSimSmokeLayer.cpp): not in the drawn list, after its side slots;
    // the first slot's c.x is their count
    float tauL = 0.0;
    uint np = min(uint(selList[kSkySmokePallBase].c.x), 31u);
    for (uint i = 1u; i <= np; ++i) {
        SkyEngineLight d = selList[kSkySmokePallBase + i];
        vec3 x = pRel - d.c.xyz;
        float tcl = -dot(x, sunDir);
        vec3  cx  = x + max(tcl, 0.0) * sunDir;
        float s2  = 2.0 / max(min(d.ia.x, min(d.ia.y, d.ia.z)), 1e-30);
        if (dot(cx, cx) > 12.5 * s2) continue;
        tauL += smokeColumn(x, sunDir, d.ia, d.ib, d.ia.w * d.c.w);
    }
#ifdef SKY_SUN_SHADOW
    vec3 Ts = exp(-tau * smokeSpecK(cv2.gnd.y));
#else
    vec3 Ts = exp(-tau * kSmokeSpec);
#endif
    // The layer: its direct beam at the physical Angstrom exponent (smoke_layer.comp) + the light it scatters on down to
    // the ground: what it took out of the beam x the albedo (aged smoke, blue absorbed: 0.93 / 0.90 / 0.86) x a two-stream
    // diffuse transmission 1 / (1 + 0.75 (1 - g) tau) (g 0.6; tau between the vertical column and the slant one, their
    // geometric mean: a low Sun's light is scattered up more). The direct beam alone took a low Sun out of every field
    // under a haze of ~0.5: black ground at dusk under a grey sky.
    vec3  tLs = tauL * kSmokeSpec;
    vec3  dir0 = exp(-tLs);
    float tauD = tauL * sqrt(max(muS, 0.05));
    vec3  Tl = dir0 + (vec3(1.0) - dir0) * vec3(0.93, 0.90, 0.86) / (1.0 + 0.3 * tauD);
    return Ts * Tl;
}
const uint kSkyEngineLightBase = 1024u;   // == SatelliteSim::kMaxDustClouds
const uint kSkyEngineLightMax  = 32u;     // == SatelliteSim::kMaxEngineLights
#include "cloud_occlusion.glsl"           // cloudAlphaIsEmit, cloudPointVisibilityAt
#endif
#ifdef SKY_LITE
// Planetarium takes the full sky's tonemap and its twilight (2026-11-21, issue_20261121_160405): AgX, the Sun's exact
// path with ozone, the air's multiple scattering and the ground's sky light. It reads one member of the clouds v2 UBO
// and two tables of the flash buffer, declared here by OFFSET alone: the whole blocks' declarations cost ~11 KB of the
// tier's SPIR-V budget (names and decorations), these ~0.7 KB. The offsets are static_asserted in SatelliteSim.h
// (GpuCloudV2Params tone, kCv2SkyPsiOffset, kCv2GroundSkyOffset); the host fills them on this tier too
// (fillCloudsV2Params; the Sun table's bake in recordCloudsV2).
layout(std140, set = 0, binding = 31) uniform CloudsV2Lite { layout(offset = 1776) vec4 tone; } cv2;
layout(std430, set = 0, binding = 30) readonly buffer CV2FlashLite {
    layout(offset = 27607344) vec4 cv2SkyPsi[32 * 32];
    layout(offset = 27623728) vec4 cv2GroundSky[64];   // (its sea-level row: Planetarium's Earth is flat)
};
// (cloud_lightning.glsl cv2SkyPsiAt, kCv2SkyPsiN 32: the multiple-scattering function Psi at a point)
vec3 cv2SkyPsiAt(float mu, float h)
{
    // (cloud_lightning.glsl cv2PsiX: 24 columns on mu -0.4 .. 0.2; the table holds ln Psi, 2026-12-12)
    float cx = mu < -0.4 ? (mu + 1.0) * (2.0 / 0.6) : (mu < 0.2 ? 2.0 + (mu + 0.4) * 40.0 : 26.0 + (mu - 0.2) * 7.5);
    vec2  xy = clamp(vec2(cx, sqrt(clamp(h / (R_ATMOS - R_EARTH), 0.0, 1.0)) * 32.0) - 0.5, 0.0, 31.0);
    ivec2 i0 = ivec2(floor(xy));
    ivec2 i1 = min(i0 + 1, ivec2(31));
    vec2  f  = xy - vec2(i0);
    return exp(mix(mix(cv2SkyPsi[i0.y * 32 + i0.x].rgb, cv2SkyPsi[i0.y * 32 + i1.x].rgb, f.x),
                   mix(cv2SkyPsi[i1.y * 32 + i0.x].rgb, cv2SkyPsi[i1.y * 32 + i1.x].rgb, f.x), f.y));
}
#include "sky_agx.glsl"
#endif
#ifdef SKY_REFL
// Sharp mirror reflection atmosphere & beam ground-spot parity (Tier 1 + Tier 3):
// reuse the main sky's multiple-scattering LUT (cv2SkyPsi / cv2GroundSky) and beam ground irradiance
// (cv2BvGround / cv2BvHdr) in binding 30, plus cv2.beam & cv2.amb in binding 31, by offset.
layout(std140, set = 0, binding = 31) uniform CloudsV2Refl {
    layout(offset = 688)  vec4 beam;
    layout(offset = 1760) vec4 amb;
} cv2Refl;
layout(std430, set = 0, binding = 30) readonly buffer CV2FlashRefl {
    layout(offset = 27607344) vec4  cv2SkyPsi[32 * 32];
    layout(offset = 27623728) vec4  cv2GroundSky[64];
    layout(offset = 27824752) uvec2 cv2BvGround[4 * 128 * 128];
    layout(offset = 28349040) vec4  cv2BvHdr[4 * 4];
};
vec3 cv2SkyPsiAt(float mu, float h)
{
    // (cloud_lightning.glsl cv2PsiX: 24 columns on mu -0.4 .. 0.2; the table holds ln Psi, 2026-12-12)
    float cx = mu < -0.4 ? (mu + 1.0) * (2.0 / 0.6) : (mu < 0.2 ? 2.0 + (mu + 0.4) * 40.0 : 26.0 + (mu - 0.2) * 7.5);
    vec2  xy = clamp(vec2(cx, sqrt(clamp(h / (R_ATMOS - R_EARTH), 0.0, 1.0)) * 32.0) - 0.5, 0.0, 31.0);
    ivec2 i0 = ivec2(floor(xy));
    ivec2 i1 = min(i0 + 1, ivec2(31));
    vec2  f  = xy - vec2(i0);
    return exp(mix(mix(cv2SkyPsi[i0.y * 32 + i0.x].rgb, cv2SkyPsi[i0.y * 32 + i1.x].rgb, f.x),
                   mix(cv2SkyPsi[i1.y * 32 + i0.x].rgb, cv2SkyPsi[i1.y * 32 + i1.x].rgb, f.x), f.y));
}
#include "beam_vol_warp.glsl"
bool bvGroundLightRefl(vec3 relMain, out float E, out vec3 L)
{
    E = 0.0; L = vec3(0.0, 0.0, 1.0);
#ifdef SKY_NO_CLOUDS
    return false;
#else
    // Every box holding the point, summed: each holds only its own site's beams, and close sites' +-200 km boxes overlap
    // (the first box alone lit a site's ground with a neighbour's light: issue_20261203_192945, the Mojave's sites).
    vec3 dS = vec3(0.0);
    for (int s = 0; s < 4; ++s) {
        vec4 o = cv2BvHdr[s * 4];
        if (o.w < 0.5) continue;
        vec3 v = relMain - o.xyz;
        vec2 f = bvColF(vec2(dot(v, cv2BvHdr[s * 4 + 1].xyz), dot(v, cv2BvHdr[s * 4 + 2].xyz))) - 0.5;
        if (any(lessThan(f, vec2(0.0))) || any(greaterThan(f, vec2(126.99)))) continue;
        ivec2 i0 = ivec2(floor(f));
        vec2  w  = f - vec2(i0);
        int   b  = s * 16384 + i0.y * 128 + i0.x;
        uvec2 g00 = cv2BvGround[b], g10 = cv2BvGround[b + 1], g01 = cv2BvGround[b + 128], g11 = cv2BvGround[b + 129];
        vec2  a00 = unpackHalf2x16(g00.x), a10 = unpackHalf2x16(g10.x), a01 = unpackHalf2x16(g01.x), a11 = unpackHalf2x16(g11.x);
        float y00 = unpackHalf2x16(g00.y).x, y10 = unpackHalf2x16(g10.y).x, y01 = unpackHalf2x16(g01.y).x, y11 = unpackHalf2x16(g11.y).x;
        vec2  ex = mix(mix(a00, a10, w.x), mix(a01, a11, w.x), w.y);
        float oy = mix(mix(y00, y10, w.x), mix(y01, y11, w.x), w.y);
        float e  = ex.x * (1.0 / 1024.0);
        if (e <= 0.0) continue;
        vec3 dB = normalize(vec3(ex.y, oy, max(1.0 - abs(ex.y) - abs(oy), 0.0) + 1e-4));
        dS += e * (cv2BvHdr[s * 4 + 1].xyz * dB.x + cv2BvHdr[s * 4 + 2].xyz * dB.y + cv2BvHdr[s * 4 + 3].xyz * dB.z);
        E += e;
    }
    if (E <= 0.0) return false;
    L = normalize(dS);
    return true;
#endif
}
#ifdef SKY_NO_CLOUDS
bool bvAnySiteRefl() { return false; }
#else
bool bvAnySiteRefl() { return cv2BvHdr[0].w > 0.5 || cv2BvHdr[4].w > 0.5 || cv2BvHdr[8].w > 0.5 || cv2BvHdr[12].w > 0.5; }
#endif
#endif
#include "eclipse.glsl"  // the Moon's shadow per point (solar eclipses)     // unified scene depth (gl_FragDepth)

// ── Close-up terrain materials (terrain v2 P3, binding 27) ─────────────────────────────────────
// tools/make_terrain_materials.py: two layers per material — 2m: albedo as a linear RATIO to the
// material's own mean x 0.4 (the day map stays the colour, the texture adds its structure) + height;
// 2m+1: normal XY (GL) + roughness + AO. Order = kTmGrass .. kTmDirt (keep in step with the tool).
// The 16th and last sampled image of this stage (the guaranteed floor).
layout(set = 0, binding = 27) uniform sampler2DArray terrainMatTex;
const int kTmGrass = 0, kTmForest = 1, kTmRock = 2, kTmSnow = 3, kTmSand = 4, kTmDirt = 5;
const float kTmTileM = 4.0;   // metres per texture repeat; divides the 2048-m anchor cell (world-fixed)

// One material, biplanar in ECEF on the anchored lattice (p = anchorRel + the ECEF offset, in tiles):
// the two projections along n's two largest axes, weighted by |n| on them. Explicit LOD from the
// footprint (derivatives are undefined in this divergent branch). out: ratio rgb + height (a),
// and the normal's tangential perturbation in ECEF (xyz) + AO (w).
void tmSample(int m, vec3 p, vec3 n, float lod, out vec4 alb, out vec4 nrm) {
    vec3  an = abs(n);
    ivec3 ma = (an.x > an.y && an.x > an.z) ? ivec3(0, 1, 2) : (an.y > an.z) ? ivec3(1, 2, 0) : ivec3(2, 0, 1);
    ivec3 mi = (an.x < an.y && an.x < an.z) ? ivec3(0, 1, 2) : (an.y < an.z) ? ivec3(1, 2, 0) : ivec3(2, 0, 1);
    ivec3 me = ivec3(3) - mi - ma;
    vec2  uvA = vec2(p[ma.y], p[ma.z]), uvB = vec2(p[me.y], p[me.z]);
    // The +0.02 floor: near the cube diagonal (|n.x| ~ |n.y| ~ |n.z| ~ 0.58, e.g. central Japan) both
    // weights were ~0 and the clamped normalisation returned ~0: black material blobs and flat, oddly
    // lit relief (user snapshot 7). With the floor they tend to an even blend there.
    vec2  w   = clamp((vec2(an[ma.x], an[me.x]) - 0.5773) / (1.0 - 0.5773), 0.0, 1.0) + 0.02;
    w = w * w * w * w;
    w /= (w.x + w.y);
    float la = float(2 * m), ln = float(2 * m + 1);
    vec4  aA = textureLod(terrainMatTex, vec3(uvA, la), lod), aB = textureLod(terrainMatTex, vec3(uvB, la), lod);
    vec4  nA = textureLod(terrainMatTex, vec3(uvA, ln), lod), nB = textureLod(terrainMatTex, vec3(uvB, ln), lod);
    alb = aA * w.x + aB * w.y;
    alb.rgb *= 2.5;                                   // ratio x 0.4 -> ratio
    // Tangent normal -> ECEF: the texture's x/y run along the projection's two axes; mirrored faces
    // (n negative on the projection axis) flip x so the relief keeps its handedness.
    vec2  tA = nA.xy * 2.0 - 1.0, tB = nB.xy * 2.0 - 1.0;
    tA.x *= sign(n[ma.x] + 1e-6);
    tB.x *= sign(n[me.x] + 1e-6);
    vec3  dA = vec3(0.0), dB = vec3(0.0);
    dA[ma.y] = tA.x; dA[ma.z] = tA.y;
    dB[me.y] = tB.x; dB[me.z] = tB.y;
    nrm = vec4(dA * w.x + dB * w.y, nA.w * w.x + nB.w * w.y);
}

// ── Procedural city lights (.plans/CITIES_PLAN.md, phase 1) ────────────────────────────────────
// The night map (5 km texels) says WHERE the lights are and how bright; this says how they are laid
// out: a street grid per district, lamps along the streets, arterials on the district borders, and
// the real major roads (Natural Earth, binding 28). The result is a MULTIPLIER with mean 1 over any
// area much larger than a block, so from orbit the night map is unchanged, and every feature is
// filtered analytically to the pixel footprint (lamps merge into lines, lines into a uniform glow):
// no aliasing, and no cost once it is uniform.
layout(std430, set = 0, binding = 28) readonly buffer CityRoadsBuf { uint roadWords[]; };
#ifndef SKY_ENV
// Review 18: the far cloud layer (cloud_v2_far.comp, full swap resolution): rgb radiance, a transmittance.
layout(set = 0, binding = 29, rgba16f) uniform readonly image2D cloudFarImg;
#endif

const float kStShareFar    = 0.25;     // of a far city's light, what lies along its real streets (the rest stands in points)
const float kStShareFine   = 0.6;      // ... with "Fine city lights", in a town
const float kStPointsFine  = 0.75;     // of that, what stands in points along the streets,
const float kStPointsMain  = 0.25;     // and along a street three times brighter than the place's mean (main roads read as lines)
const float kCityDistrictM = 2048.0;   // the anchor cell (world-fixed, exact); districts are two of them
// Street lighting is lamp posts, not glowing streets (the user, 2026-09-29): each post lights a pool on
// the road (kCityPoolM) with a small bright head (kCityHeadM, kCityHeadShare of its light); posts every
// kCityPostM along a street (kCityPostArtM on arterials). Lamps stay separate until the pixel cannot
// resolve them, and only then merge into lines, then into a uniform glow.
const float kCityPoolM     = 6.0;
#ifdef SKY_SENSOR
// A sensor resolves a luminaire, not the eye's 1.2-m glow disc (a 3-m soft blob on the ground from 30 m): its own
// size. The head's light is the same (the Gaussian is normalised); past a ~0.5-m footprint nothing changes.
const float kCityHeadM     = 0.25;
#else
const float kCityHeadM     = 1.2;
#endif
const float kCityHeadShare = 0.3;
const float kCityPostM     = 35.0;
const float kCityPostArtM  = 30.0;
const float kCityArtBoost  = 3.5;      // an arterial's light per metre vs a residential street's (5 saturated
                                       // into solid lines: the posts merged in the tonemap)

float cityG1(float d, float sg) { return exp(-0.5 * d * d / (sg * sg)) * (0.39894228 / sg); }

// The pixel's footprint is an ELLIPSE on the ground (2026-12-02, issue_20261202_183246): `foot` (the caller's,
// its slope clamped at |cos| 0.2 for the LOD choices) across the view, and gCityFootA x gCityUpK along the view's
// ground direction gCityVA3 (ECEF, horizontal at the hit) — the slope NOT clamped, so 5-50x `foot` toward a
// grazing horizon. gCityUpK = the input / output pixel ratio where the pattern is evaluated at the JITTERED sample
// (|cos| < 0.2: the sky TAA's jitter moves it a whole input pixel along the view), 1 where it is unjittered.
// Filtered by `foot` alone, a road or a street running across the view and every glitter point were a tenth of a
// pixel tall at 420 m over Lille: hit or missed by each jitter phase, and the resolve's clip showed it raw — whole
// roadways flashing with time paused. Lines and points are now filtered by the ellipse's width across THEM.
// Not in SKY_LITE (Planetarium: no TAA jitter, and its SPIR-V budget): there the footprint stays round.
#ifndef SKY_LITE
float gCityFootA = 0.0;
float gCityUpK   = 1.0;
vec3  gCityVA3   = vec3(1.0, 0.0, 0.0);
// The footprint across a feature whose normal makes cosine nA with the view's ground direction.
float cityFootN(float foot, float nA) {
    float fa = max(foot, gCityFootA * gCityUpK);
    return sqrt(foot * foot + (fa * fa - foot * foot) * nA * nA);
}
#else
const float gCityFootA = 0.0;
const vec3  gCityVA3   = vec3(1.0, 0.0, 0.0);
float cityFootN(float foot, float nA) { return foot; }
#endif

// Distance (metres) from pC to the major roads near uv, as the summed filtered line light.
// Everything is taken in the anchor CELL's frame: a stored float ECEF endpoint minus the cell origin
// (a multiple of 2048 m, exact in float) is exact, so the lines are world-fixed.
float cityRoadLight(vec2 uv, vec3 pC, float foot) {
    uint W = roadWords[1], H = roadWords[2];
    if (W == 0u) return 0.0;
    uvec2 c   = uvec2(clamp(uv * vec2(float(W), float(H)), vec2(0.0), vec2(float(W) - 1.0, float(H) - 1.0)));
    uint cell = c.y * W + c.x;
    uint offBase = 4u, idxBase = 4u + W * H + 1u, segBase = idxBase + roadWords[4u + W * H];
    uint i0 = roadWords[offBase + cell], i1 = min(roadWords[offBase + cell + 1u], i0 + 64u);
    vec3  org = vec3(cloud.terrainAnchorCell.xyz) * kTdBaseCellM;
    float e = 0.0;
    for (uint i = i0; i < i1; ++i) {
        uint  sg = segBase + roadWords[idxBase + i] * 8u;
        vec3  a  = vec3(uintBitsToFloat(roadWords[sg]), uintBitsToFloat(roadWords[sg + 1u]),
                        uintBitsToFloat(roadWords[sg + 2u])) - org;
        vec3  b  = vec3(uintBitsToFloat(roadWords[sg + 4u]), uintBitsToFloat(roadWords[sg + 5u]),
                        uintBitsToFloat(roadWords[sg + 6u])) - org;
        float cls = uintBitsToFloat(roadWords[sg + 3u]);
        float wid = uintBitsToFloat(roadWords[sg + 7u]);
        vec3  ab = b - a;
        float len = max(length(ab), 1.0);
        float t  = clamp(dot(pC - a, ab) / (len * len), 0.0, 1.0);
        float d  = length(pC - (a + t * ab));
        // The pixel's footprint across the road (fN) and along it (fT): a road across the view is filtered by
        // the long axis of the footprint ellipse, one along it by the short one.
        float ca  = dot(ab, gCityVA3) / len;
        float fN  = cityFootN(foot, sqrt(max(1.0 - ca * ca, 0.0)));
        float fT  = cityFootN(foot, ca);
        float sgm = sqrt(0.25 * wid * wid + 0.25 * fN * fN);
        if (d > 4.0 * sgm) continue;
        // Light per metre of road, in "area units" (x the metres over which it counts as the city's
        // mean): major highways the brightest. Lit by posts every 40 m (dotted until the pixel cannot
        // resolve them), as the streets are.
        float k   = (cls > 1.5) ? 700.0 : (cls > 0.5 ? 450.0 : 250.0);
        float eLn = k * cityG1(d, sgm);
        float sgP = sqrt(kCityPoolM * kCityPoolM + 0.25 * fN * fN);
        float sgQ = sqrt(kCityPoolM * kCityPoolM + 0.25 * fT * fT);
        float tLn = smoothstep(0.3 * 40.0, 0.55 * 40.0, sgQ);
        float ePt = 0.0;
        if (tLn < 1.0) {
            float al = t * len, m = floor(al / 40.0 + 0.5) * 40.0;
            for (int j = -1; j <= 1; ++j) {
                float da = al - m - float(j) * 40.0;
                ePt += exp(-0.5 * (d * d / (sgP * sgP) + da * da / (sgQ * sgQ)));
            }
            ePt *= k * 40.0 * 0.15915494 / (sgP * sgQ);
        }
        e = max(e, mix(ePt, eLn, tLn));
    }
    return e;
}

// Lamp colours (luminance ~1): high-pressure sodium, warm-white LED (4000 K), cool LED (5000 K) and
// metal halide, in the sky's city-dome colours (city_lamps.glsl: one lamp-mix model with the dome and the clouds);
// neon for the rare commercial signs.
#include "city_lamps.glsl"
// gCityCool: the cool-white share of the LEDs, gCitySign: the coloured-sign multiplier — the pixel's city
// style (set by cityLightPattern / cityLightFar before any lamp is drawn; 2026-09-30 regional styles).
float gCityCool = 0.3;
float gCitySign = 1.0;
// ledP is the style's LED share; the light's is cityLedShare of it (city_lamps.glsl), at the style's mean luminance.
vec3 cityLampColor(float h, float ledP) {
    float wS = 0.85 * (1.0 - gCityCool);
    float k  = cityLedHold(ledP, wS, kLampLum);
    float l  = cityLedShare(ledP);
    if (h < 1.0 - l) return kLampSodium * k;
    float t = (h - (1.0 - l)) / max(l, 1e-3);
    return (t < wS ? kLampLedW : (t < 0.85 ? kLampLedC : kLampHalide)) * k;
}
vec3 cityLampMean(float ledP) {
    float wS = 0.85 * (1.0 - gCityCool);
    vec4  w  = cityLampShares(ledP, wS) * cityLedHold(ledP, wS, kLampLum);
    return w.x * kLampSodium + w.y * kLampLedW + w.z * kLampLedC + w.w * kLampHalide;
}

// The lamps of a neighbourhood: h in [0, 1] as in cityLampColor, sodium and LED parted by a street's width, not a line.
vec3 cityLampZone(float h, float ledP) {
    float wS = 0.85 * (1.0 - gCityCool);
    float l  = cityLedShare(ledP);
    return mix(kLampSodium, mix(kLampLedC, kLampLedW, wS / 0.85), smoothstep(-0.03, 0.03, h - (1.0 - l))) * cityLedHold(ledP, wS, kLampLum);
}

// One street direction at coordinate x (base spacing 1; an even line exists with probability keepE, an
// odd one keepO — both fall continuously with density, so streets thin out gradually instead of the
// grid switching stride at a density contour; every artN-th line an arterial that always exists),
// along-coordinate y. Returns the coloured lamp light (resolved posts) mixed toward
// lines by tL, in "weight x 1/m^2 per base-unit^2" before the caller's normalisation. sgPoolU / sgHeadU:
// sigmas in base units; postU / postArtU: post spacing in base units. ledP: the share of LED posts
// (cores and arterials whiter — the user, 2026-09-29); signP: neon signs among arterial posts.
// sgPoolU / sgHeadU: across the street (x), sgPoolV / sgHeadV: along it (y) — the pixel footprint's width across
// and along this street direction (2026-12-02: the footprint is an ellipse, cityFootN).
vec3 cityStreetDir(float x, float y, float sgPoolU, float sgHeadU, float sgPoolV, float sgHeadV, float postU, float postArtU,
                   float keepE, float keepO, float artN, int salt, float tL, float ledP, float signP,
                   inout vec3 poolOut) {
    float n0 = floor(x + 0.5);
    vec3  e  = vec3(0.0);
    vec3  pS = vec3(0.0);
    for (int j = -1; j <= 1; ++j) {
        float ni  = n0 + float(j);
        bool  art = mod(ni, artN) < 0.5;
        if (!art && tdRand3(ivec3(int(ni), salt, 0)).x * 0.5 + 0.5 > (mod(ni, 2.0) > 0.5 ? keepO : keepE)) continue;
        float w   = art ? kCityArtBoost : 1.0;
        float ps  = art ? postArtU : postU;
        float lp  = art ? min(1.0, ledP + 0.25) : ledP;
        float dx  = x - ni;
        // Lines: light per unit length w / ps, spread over the pool sigma, in the street's mean colour.
        vec3  eL  = (w / ps) * cityG1(dx, sgPoolU) * cityLampMean(lp);
        vec3  eP  = vec3(0.0);
        if (tL < 1.0) {
            float m  = floor(y / ps + 0.5) * ps;
            float mi = floor(y / ps + 0.5);
            vec3  pool = vec3(0.0), head = vec3(0.0);
            for (int k = -2; k <= 2; ++k) {
                float dy = y - m - float(k) * ps;
                // Each post its own: 0.5-1.5x, one in ten dark (mean 1: / 0.9), its own lamp type;
                // on arterials, now and then a neon sign.
                vec3  ph = tdRand3(ivec3(int(ni), int(mi) + k, salt + 17));
                vec3  ph2 = tdRand3(ivec3(int(ni), int(mi) + k, salt + 29)) * 0.5 + 0.5;
                float pw = (ph.x > -0.8) ? (1.0 + 0.5 * ph.y) / 0.9 : 0.0;
                vec3  c  = cityLampColor(ph2.x, lp);
                if (art && ph2.y < signP)
                    c = (ph2.z < 0.33) ? vec3(2.2, 0.35, 0.45) : (ph2.z < 0.66 ? vec3(0.35, 0.8, 2.1) : vec3(0.6, 1.8, 0.8));
#ifdef SKY_SENSOR
                // A neon sign is a head, not a street lamp: its post's pool is the lamp's (the sign's colour on the
                // pool flooded 40 m of ground saturated blue in a sensor frame from 5 m above a Phoenix street).
                pool += pw * cityLampColor(ph2.x, lp) * exp(-0.5 * (dx * dx / (sgPoolU * sgPoolU) + dy * dy / (sgPoolV * sgPoolV)));
#else
                pool += pw * c * exp(-0.5 * (dx * dx / (sgPoolU * sgPoolU) + dy * dy / (sgPoolV * sgPoolV)));
#endif
                head += pw * c * exp(-0.5 * (dx * dx / (sgHeadU * sgHeadU) + dy * dy / (sgHeadV * sgHeadV)));
            }
            // The heads are the lights seen; the pools are light ON the ground (the caller lights the
            // albedo with them, so the street and its texture show in each pool).
            eP = w * 0.15915494 * kCityHeadShare * head / (sgHeadU * sgHeadV);
            pS += (1.0 - tL) * w * 0.15915494 * (1.0 - kCityHeadShare) * pool / (sgPoolU * sgPoolV);
        }
        e += mix(eP, eL, tL);
    }
    // Three lines are summed: once the footprint across them nears half the spacing (a street across a grazing view,
    // 2026-12-02) the ones further out carry light too. There the lines give way to their expected mean (an
    // arterial every artN-th line, the others kept at (keepE + keepO) / 2), heads and pools in their shares.
#ifndef SKY_LITE
    float mW = smoothstep(0.4, 0.7, sgPoolU);
    if (mW > 0.0) {
        float pA = 1.0 / artN;
        vec3  lM = pA * (kCityArtBoost / postArtU) * cityLampMean(min(1.0, ledP + 0.25))
                 + (1.0 - pA) * 0.5 * (keepE + keepO) / postU * cityLampMean(ledP);
        e  = mix(e, mix(kCityHeadShare, 1.0, tL) * lM, mW);
        pS = mix(pS, (1.0 - tL) * (1.0 - kCityHeadShare) * lM, mW);
    }
#endif
    poolOut += pS;
    return e;
}

// World-fixed 2D value noise on a lattice of `cellM` metres (a divisor of the 4096-m district, so the
// lattice index is exact from the district anchor): C1-smooth bilinear of hashed corners, in [-1, 1].
float cityValue2(vec2 p2, ivec2 dAnc, float cellM, int salt) {
    int   per = int(4096.0 / cellM + 0.5);
    vec2  x   = p2 / cellM;
    vec2  fl  = floor(x), fr = x - fl;
    ivec2 i   = dAnc * per + ivec2(fl);
    vec2  w   = fr * fr * (3.0 - 2.0 * fr);
    float a = tdRand3(ivec3(i, salt)).x, b = tdRand3(ivec3(i + ivec2(1, 0), salt)).x;
    float c = tdRand3(ivec3(i + ivec2(0, 1), salt)).x, d = tdRand3(ivec3(i + ivec2(1, 1), salt)).x;
    return mix(mix(a, b, w.x), mix(c, d, w.x), w.y);
}

// ── The city layout, shared by the night lights and the day albedo ──────────────────────────────
// One district's street grid.
// ── Regional city styles (2026-09-30, the user: "procedural regional variants for cities") ─────────
// Nine styles, weighted by where on Earth a point is (soft continental boxes, their borders wobbled by a
// few degrees so they never run along a parallel): 0 North America + Oceania, 1 Latin America,
// 2 Mediterranean Europe, 3 Northern Europe, 4 Middle East / North Africa / Central Asia, 5 Sub-Saharan
// Africa, 6 South + Southeast Asia, 7 East Asia, 8 Russia / post-Soviet.
// GEOMETRY (street spacing, block aspect, alignment to north, organic warp, patchwork, lots, block
// shapes) is one style per 16-km REGION, drawn from the weights at the region's centre, so a grid never
// changes inside a region (the region borders are already where grids change). COLOUR and LIGHTING
// (roofs, yards, trees, lamps, signs) blend continuously per pixel from the weights there.
const int kCityStyleN = 9;
// geo:  x base street spacing (m), y its random range (m), z block aspect (y spacing / x), w P(grid on N)
// geo2: x organic warp, y P(independent district grid), z lots per block side (base), w P(perimeter block)
// geo3: x P(slab rows, dense), y large-commercial multiplier, zw unused
// roof: x terracotta, y light flat (whitewash / beige concrete), z blue-green metal, w slate / dark tile
//       (shares; the rest is the generic mix: concrete, membrane, white, shingle, metal)
// grnd: x bare-earth redness, y P(bare yard), z paved bias, w tree multiplier
// lamp: x LED share bias, y cool share of the LEDs, z coloured-sign multiplier, w unused
const vec4 kCsGeo[9]  = vec4[9](vec4(115.0, 45.0, 1.8, 0.85), vec4(95.0, 20.0, 1.0, 0.5),  vec4(70.0, 30.0, 1.2, 0.05),
                                vec4(85.0, 35.0, 1.3, 0.05),  vec4(80.0, 35.0, 1.1, 0.2),  vec4(60.0, 25.0, 1.1, 0.2),
                                vec4(55.0, 20.0, 1.0, 0.1),   vec4(75.0, 25.0, 1.2, 0.55), vec4(190.0, 70.0, 1.3, 0.3));
const vec4 kCsGeo2[9] = vec4[9](vec4(0.05, 0.3, 2.0, 0.0),   vec4(0.1, 0.35, 3.0, 0.1),   vec4(0.55, 0.75, 3.0, 0.55),
                                vec4(0.35, 0.6, 2.0, 0.45),  vec4(0.45, 0.6, 3.0, 0.3),   vec4(0.7, 0.8, 3.0, 0.0),
                                vec4(0.8, 0.85, 3.0, 0.05),  vec4(0.15, 0.4, 3.0, 0.1),   vec4(0.1, 0.3, 1.0, 0.1));
const vec4 kCsGeo3[9] = vec4[9](vec4(0.0, 1.0, 0.0, 0.0),    vec4(0.0, 0.8, 0.0, 0.0),    vec4(0.05, 0.7, 0.0, 0.0),
                                vec4(0.15, 0.9, 0.0, 0.0),   vec4(0.05, 0.8, 0.0, 0.0),   vec4(0.0, 0.5, 0.0, 0.0),
                                vec4(0.05, 0.7, 0.0, 0.0),   vec4(0.35, 1.1, 0.0, 0.0),   vec4(0.7, 0.8, 0.0, 0.0));
const vec4 kCsRoof[9] = vec4[9](vec4(0.03, 0.02, 0.02, 0.05), vec4(0.45, 0.2, 0.05, 0.0),  vec4(0.6, 0.15, 0.0, 0.0),
                                vec4(0.2, 0.0, 0.05, 0.4),    vec4(0.05, 0.7, 0.0, 0.0),   vec4(0.15, 0.2, 0.05, 0.0),
                                vec4(0.1, 0.5, 0.1, 0.05),    vec4(0.02, 0.35, 0.3, 0.15), vec4(0.02, 0.15, 0.1, 0.2));
const vec4 kCsGrnd[9] = vec4[9](vec4(0.0, 0.05, -0.05, 1.2), vec4(0.3, 0.2, 0.1, 0.8),    vec4(0.2, 0.25, 0.25, 0.6),
                                vec4(0.0, 0.03, 0.0, 1.1),    vec4(0.1, 0.55, 0.2, 0.2),   vec4(1.0, 0.6, -0.05, 0.8),
                                vec4(0.6, 0.45, 0.05, 0.7),   vec4(0.0, 0.1, 0.35, 0.5),   vec4(0.0, 0.1, 0.05, 1.0));
const vec4 kCsLamp[9] = vec4[9](vec4(0.05, 0.3, 1.0, 0.0),   vec4(-0.25, 0.3, 0.8, 0.0),  vec4(0.0, 0.25, 0.7, 0.0),
                                vec4(0.1, 0.4, 0.6, 0.0),    vec4(0.0, 0.5, 1.2, 0.0),    vec4(-0.2, 0.3, 0.6, 0.0),
                                vec4(0.0, 0.5, 1.3, 0.0),    vec4(0.2, 0.75, 2.5, 0.0),   vec4(-0.2, 0.3, 0.5, 0.0));

// A soft lat/lon box (degrees): b = (lat0, lat1, lon0, lon1), s = edge half-width.
float cityBox(float lat, float lon, vec4 b, float s) {
    return smoothstep(b.x - s, b.x + s, lat) * (1.0 - smoothstep(b.y - s, b.y + s, lat))
         * smoothstep(b.z - s, b.z + s, lon) * (1.0 - smoothstep(b.w - s, b.w + s, lon));
}
// The style weights at an ECEF up direction (sum 1).
void cityStyleWeights(vec3 upE, out float w[9]) {
    // A few degrees of wobble so no border runs along a parallel or meridian.
    float lat = degrees(asin(clamp(upE.z, -1.0, 1.0)))
              + 2.5 * sin(3.1 * upE.x + 4.3 * upE.y + 1.1) + 1.5 * sin(7.9 * upE.y - 5.3 * upE.z);
    float lon = degrees(atan(upE.y, upE.x))
              + 3.0 * sin(2.7 * upE.z + 5.1 * upE.x + 0.4) + 1.5 * sin(8.3 * upE.x + 6.1 * upE.z);
    const float s = 3.0;
    w[0] = cityBox(lat, lon, vec4(24.0, 72.0, -170.0, -52.0), s) + cityBox(lat, lon, vec4(-48.0, -9.0, 112.0, 180.0), s);
    w[1] = cityBox(lat, lon, vec4(-56.0, 24.0, -118.0, -34.0), s);
    w[2] = cityBox(lat, lon, vec4(34.0, 46.5, -10.0, 42.0), s);
    w[3] = cityBox(lat, lon, vec4(46.5, 72.0, -25.0, 30.0), s) + 0.5 * cityBox(lat, lon, vec4(46.5, 60.0, 30.0, 42.0), s);
    w[4] = cityBox(lat, lon, vec4(12.0, 34.0, -18.0, 62.0), s) + cityBox(lat, lon, vec4(34.0, 46.0, 42.0, 75.0), s);
    w[5] = cityBox(lat, lon, vec4(-36.0, 12.0, -20.0, 52.0), s);
    w[6] = cityBox(lat, lon, vec4(5.0, 34.0, 62.0, 97.0), s) + 0.6 * cityBox(lat, lon, vec4(-11.0, 21.0, 95.0, 130.0), s);
    w[7] = cityBox(lat, lon, vec4(21.0, 46.0, 97.0, 146.0), s) + 0.4 * cityBox(lat, lon, vec4(-11.0, 21.0, 95.0, 130.0), s);
    w[8] = cityBox(lat, lon, vec4(46.0, 75.0, 42.0, 180.0), s) + 0.5 * cityBox(lat, lon, vec4(46.5, 60.0, 30.0, 42.0), s);
    float sum = 0.0;
    for (int i = 0; i < kCityStyleN; ++i) sum += w[i];
    if (sum < 1e-3) {   // elsewhere (islands, the far north): a neutral mix
        for (int i = 0; i < kCityStyleN; ++i) w[i] = 1.0 / float(kCityStyleN);
        return;
    }
    for (int i = 0; i < kCityStyleN; ++i) w[i] /= sum;
}
// One style for a whole region: drawn from its centre's weights by the region's hash u in [0, 1).
int cityStylePick(float w[9], float u) {
    float a = 0.0;
    for (int i = 0; i < kCityStyleN; ++i) { a += w[i]; if (u < a) return i; }
    return kCityStyleN - 1;
}
// The up direction at the centre of region regId on face f (sgn = the sign of the face axis): the face
// frame's absolute coordinates are dAnc x 4096 + p2, and a region is 4 x 4 districts of 4096 m.
vec3 cityRegionUp(ivec2 regId, int f, float sgn) {
    ivec2 ax = tdFaceAxes(f);
    vec2  A  = (vec2(regId * 4) + 2.0) * 4096.0;
    vec3  c  = vec3(0.0);
    c[ax.x] = A.x;
    c[ax.y] = A.y;
    c[f]    = sgn * sqrt(max(R_EARTH * R_EARTH - dot(A, A), 0.0));
    return normalize(c);
}

struct CityGrid {
    vec2  u;        // street-grid coordinates (base spacing 1)
    vec2  cs;       // the x lines' normal in the face frame (cos, sin of the grid angle; before the organic warp)
    float sp;       // base street spacing (m)
    float artN;     // every artN-th base line is an arterial
    int   saltX, saltY;
    // The region's style (2026-09-30): the odd lines kept in x / y (rectangular blocks: the y odd lines go),
    // lots per block side, and the shares of perimeter blocks, slab rows and large commercial buildings.
    float oddX, oddY, lots, perimP, slabP, bigM;
};

struct CityLayout {
    CityGrid g;     // the pixel's own district's grid
    CityGrid g2;    // the neighbour's, when it differs and the pixel is within kCityBlendM of the border
    float w2;       // g2's weight (0 .. 0.5 at the border): the two cross-fade, nothing clips (night)
    float db;       // metres to the district border
    bool  differ;   // the two districts' grids differ (another region, or independent)
    float keepE, keepO;  // street existence (even / odd base lines), from the density
    float dens;     // 0 suburb .. 1 core: the night map's light AT THE PIXEL (continuous)
    vec2  p2;       // metres in the district-anchored face frame
    ivec2 dAnc;
    int   f;
    float dSeam;    // metres to the projection's face seam
    float voidN;    // < ~-0.45: a dark void / park
    float lum;      // the night map's light (base removed) at the pixel
    vec3  rel;      // metres from the anchor cell origin (ECEF)
    vec4  roof, grnd, lamp;   // the style's colours at the pixel (kCsRoof / kCsGrnd / kCsLamp, blended)
    float distH;              // the district's hash in [0, 1): whole districts share a block shape
};
const float kCityBlendM = 80.0;

// Does base line ni exist: 0 no, 1 street, 2 arterial.
int cityLineKind(float ni, float keepE, float keepO, float artN, int salt) {
    if (mod(ni, artN) < 0.5) return 2;
    return tdRand3(ivec3(int(ni), salt, 0)).x * 0.5 + 0.5 > (mod(ni, 2.0) > 0.5 ? keepO : keepE) ? 0 : 1;
}

// The world-fixed 2D frame the city and farm layouts live in: the erosion's face projection (drop the
// dominant axis of up), anchored in 4096-m cells (2 anchor cells: the index is (anchor + offset) / 2,
// formed as integers — the anchor's low bit carried into the float part — so it stays world-fixed). p2
// = metres from the district-anchor origin dAnc * 4096. Any lattice whose cell divides 4096 m is exact.
void cityFrame(vec3 q, vec3 enuX, vec3 enuY, vec3 enuZ, out vec2 p2, out ivec2 dAnc, out int f,
               out vec3 rel, out vec3 aup) {
    ivec3 anchor = ivec3(cloud.terrainAnchorCell.xyz);
#ifdef SKY_REFL
    // SKY_REFL traces from the satellite's ENU origin, which differs from the main observer's
    // sea-level anchor (cloud.terrainAnchorRel). Compute rel directly from world ECEF so reflected
    // city lights stay world-locked at any camera-to-satellite distance.
    vec3  upE  = tdUpECEF(q, enuX, enuY, enuZ);
    rel  = upE * R_EARTH - vec3(anchor) * kCityDistrictM;
    aup  = abs(upE);
#else
    vec3  offS = tdSphereOffset(q);
    rel  = cloud.terrainAnchorRel.xyz + offS.x * enuX + offS.y * enuY + offS.z * enuZ;
    aup  = abs(tdUpECEF(q, enuX, enuY, enuZ));
#endif
    f    = (aup.x > aup.y && aup.x > aup.z) ? 0 : (aup.y > aup.z ? 1 : 2);
    ivec2 ax   = tdFaceAxes(f);
    ivec2 anc2 = ivec2(anchor[ax.x], anchor[ax.y]);
    p2   = vec2(rel[ax.x], rel[ax.y]) + vec2(anc2 & 1) * kCityDistrictM;
    dAnc = anc2 >> 1;
}

// The grid of district `id` (centre cc, hashes r / rB): ONE grid per region of 4x4 districts (16 km)
// measured from the region's origin, so streets run straight through district borders; a fifth of the
// districts lay out their own (independent) grid. Street existence is hashed per REGION (per district
// for independent ones), so it does not change at a border.
CityGrid cityGridOf(ivec2 id, vec2 cc, vec3 r, vec3 rB, vec2 p2, ivec2 dAnc, int f, float sgn, float dens,
                    out bool indep, out ivec2 regId) {
    const float kD = 2.0 * kCityDistrictM;
    regId = id >> 2;
    vec3  rReg  = tdRand3(ivec3(regId, 6089 + f));
    vec3  rReg2 = tdRand3(ivec3(regId, 6091 + f));
    vec3  rReg3 = tdRand3(ivec3(regId, 6101 + f)) * 0.5 + 0.5;
    // The region's style, from the weights at its centre (constant over the region).
    vec3  upC = cityRegionUp(regId, f, sgn);
    float wR[9];
    cityStyleWeights(upC, wR);
    int   st  = cityStylePick(wR, rReg3.x);
    vec4  geo = kCsGeo[st], geo2 = kCsGeo2[st], geo3 = kCsGeo3[st];
    indep = (rB.z * 0.5 + 0.5) < geo2.y;
    float ang   = (rReg.x * 0.5 + 0.5) * 1.5708;
    // Surveyed grids run north-south (the American survey system, many Chinese and colonial plans): the
    // angle of north at the region's centre in the face frame, +-3 degrees.
    if (rReg3.y < geo.w) {
        vec3  nC = normalize(vec3(0.0, 0.0, 1.0) - upC * upC.z);
        ivec2 ax = tdFaceAxes(f);
        ang = atan(nC[ax.y], nC[ax.x]) + (rReg3.z - 0.5) * 0.1;
    }
    float sp    = geo.x + geo.y * (rReg.y * 0.5 + 0.5);                  // base street spacing (m)
    vec2  org   = vec2(regId * 4 - dAnc) * kD;                          // region origin, p2 frame (exact)
    vec2  phase = rReg2.xy * 13.7;
    float artN  = 6.0 + floor(3.0 * (rReg.z * 0.5 + 0.5));              // every 6th-8th base line
    if (indep) {
        ang   = (r.x * 0.5 + 0.5) * 1.5708;
        sp    = geo.x + (geo.y + 10.0) * (r.z * 0.5 + 0.5);
        org   = cc;
        phase = rB.xy * 17.3;
        artN  = 6.0 + floor(3.0 * (rB.x * 0.5 + 0.5));
    }
    vec2  cs = vec2(cos(ang), sin(ang));
    vec2  dp = p2 - org;
    CityGrid g;
    g.u  = vec2(dot(dp, cs), dot(dp, vec2(-cs.y, cs.x))) / sp + phase;
    // Organic layouts bend (old towns, informal settlements; independent suburbs everywhere a little).
    float warp = max(geo2.x * mix(1.0, 0.5, dens), (indep && dens < 0.6) ? 0.35 : 0.0);
    if (warp > 0.0)
        g.u += warp * vec2(sin(g.u.y * 0.21 + rB.x * 6.0), sin(g.u.x * 0.17 + rB.y * 6.0));
    g.sp = sp; g.artN = artN; g.cs = cs;
    g.oddX = 1.0;
    g.oddY = 1.0 - smoothstep(1.3, 1.7, geo.z);        // long blocks: the odd y lines go
    g.lots = geo2.z; g.perimP = geo2.w; g.slabP = geo3.x; g.bigM = geo3.y;
    g.saltX = 101 + (indep ? id.x * 7 + id.y * 131 : regId.x * 7 + regId.y * 131);
    g.saltY = 202 + (indep ? id.x * 13 + id.y * 71 : regId.x * 13 + regId.y * 71);
    return g;
}

// The layout at a terrain hit: q (terrain_detail.glsl's q) and the night map's light there (base
// removed: the density, per pixel — per district it jumped at every border).
CityLayout cityLayout(vec3 q, vec3 enuX, vec3 enuY, vec3 enuZ, float lum, bool needBorder) {
    CityLayout L;
    vec2  p2;
    ivec2 dAnc;
    int   f;
    vec3  rel, aup;
    cityFrame(q, enuX, enuY, enuZ, p2, dAnc, f, rel, aup);
    const float kD = 2.0 * kCityDistrictM;
    float dens = smoothstep(0.004, 0.12, lum);
    vec3  upS  = tdUpECEF(q, enuX, enuY, enuZ);
    float sgn  = upS[f] < 0.0 ? -1.0 : 1.0;
    {
        float wP[9];
        cityStyleWeights(normalize(upS), wP);
        L.roof = vec4(0.0); L.grnd = vec4(0.0); L.lamp = vec4(0.0);
        for (int i = 0; i < kCityStyleN; ++i) {
            L.roof += wP[i] * kCsRoof[i]; L.grnd += wP[i] * kCsGrnd[i]; L.lamp += wP[i] * kCsLamp[i];
        }
    }

    // Districts: jittered Voronoi, the nearest two.
    vec2  cf = floor(p2 / kD);
    float d1 = 1e9, d2 = 1e9;
    vec2  c1 = vec2(0.0), c2 = vec2(0.0);
    vec3  r1 = vec3(0.0), r2 = vec3(0.0);
    ivec2 id1 = ivec2(0), id2 = ivec2(0);
    for (int k = 0; k < 9; ++k) {
        vec2  o  = vec2(float(k % 3 - 1), float(k / 3 - 1));
        ivec2 id = dAnc + ivec2(cf + o);
        vec3  r  = tdRand3(ivec3(id, 7717 + f));
        vec2  cc = (cf + o + 0.5 + 0.38 * r.xy) * kD;
        float d  = dot(p2 - cc, p2 - cc);
        if (d < d1) { d2 = d1; c2 = c1; r2 = r1; id2 = id1; d1 = d; c1 = cc; r1 = r; id1 = id; }
        else if (d < d2) { d2 = d; c2 = cc; r2 = r; id2 = id; }
    }
    bool  ind1, ind2;
    ivec2 reg1, reg2;
    L.g  = cityGridOf(id1, c1, r1, tdRand3(ivec3(id1, 3301 + f)), p2, dAnc, f, sgn, dens, ind1, reg1);
    L.distH = tdRand3(ivec3(id1, 3307 + f)).x * 0.5 + 0.5;
    L.w2 = 0.0;
    L.g2 = L.g;
    L.differ = false;
    float db = abs(dot(p2 - 0.5 * (c1 + c2), normalize(c2 - c1)));
    L.db = db;
    // The neighbour's grid is only needed for the day's border road, which only shows close up.
    if (needBorder && db < kCityBlendM) {
        CityGrid g2 = cityGridOf(id2, c2, r2, tdRand3(ivec3(id2, 3301 + f)), p2, dAnc, f, sgn, dens, ind2, reg2);
        if (ind1 || ind2 || reg1 != reg2) {
            L.g2 = g2;
            L.w2 = 0.5 * (1.0 - smoothstep(0.0, kCityBlendM, db));
            L.differ = true;
        }
    }
    float a2 = (f == 0) ? max(aup.y, aup.z) : (f == 1 ? max(aup.x, aup.z) : max(aup.x, aup.y));
    L.dSeam = (aup[f] - a2) * R_EARTH * 0.7071;
    // Streets thin out with density: fewer odd lines first (a coarser grid), then gaps in all of them.
    float drop = mix(0.65, 0.05, dens);
    L.keepE = 1.0 - drop;
    L.keepO = (1.0 - drop) * smoothstep(0.15, 0.45, dens);
    L.dens = dens; L.p2 = p2; L.dAnc = dAnc; L.f = f; L.rel = rel; L.lum = lum;
    // Dark voids (parks, hillsides, rail yards): soft irregular patches over ~15% of the area.
    // (256/512-m cells with a narrow edge read as ink spots.)
    L.voidN = cityValue2(p2, dAnc, 1024.0, 4441 + f);
    return L;
}

// The share of low-density blocks that are FIELDS (the city thins into farmland: patches between the
// houses, not a hard edge — the user, 2026-09-29).
float cityFieldP(float dens) { return 0.8 * (1.0 - smoothstep(0.03, 0.4, dens)); }

// ── Night v2 (the user's reference photos, 2026-09-29): points, not lines ────────────────────────
// A city at night is a field of bright POINTS. Averaging an unresolved light over its pixel is right in
// energy but wrong on screen: a real light is a tiny, very bright source that saturates its own pixel
// while its neighbours stay dark, so a distant city glitters. The first night pattern merged posts into
// lines and then a uniform glow — far cities read as flat yellow and the street grids were too distinct.
// Now every light is represented by GLITTER: a world-fixed lattice whose cell tracks the footprint (8 m x
// 2^k, the two nearest levels cross-faded); each occupied cell holds ONE point carrying the light of the
// cell (lognormal weight: a few bright), drawn at about a pixel. Energy is kept (mean 1), the look is
// points. Street posts exist only close up (sparser grids); from ~10 m a pixel only the arterials remain,
// as faint lines of posts (the reference shows main roads as streaks).

// Glitter colours: mostly sodium and white LED, a share of coloured signage / lit windows / traffic
// lights. colP (0..1) scales that share: close up only — at a distance each point stands for a whole
// cell of lights, and a coloured one became a giant green or red beacon (user review, 2026-09-29).
vec3 cityGlitterColor(float h, float ledP, float colP) {
    float cs = min(0.14 * colP * gCitySign, 0.4);
    float lampEnd = 1.0 - cs;
    if (h < lampEnd) return cityLampColor(h / max(lampEnd, 1e-3), ledP);
    float c = (h - lampEnd) / max(cs, 1e-4);
    if (c < 0.25) return vec3(0.45, 1.75, 0.95);       // green
    if (c < 0.50) return vec3(0.55, 0.85, 2.00);       // blue
    if (c < 0.75) return vec3(2.10, 0.50, 0.45);       // red
    return vec3(1.55, 0.60, 1.70);                     // violet
}

// One glitter level: cells of C = 8 * 2^k m (a divisor of the 4096-m anchor: world-fixed), a point in a
// share `kGlitP` of them.
const float kGlitP = 0.4;
const float kGlitAMax = 4.0;   // the most a glitter point is stretched along the view before the level coarsens
// The view for the glitter's point shape (set by the caller): the ray in ECEF and the pixel's footprint
// ACROSS the view (m, unstretched). A pixel's ground footprint is long along the view's ground direction
// and ~pixAngle x t across it; a round point of the stretched size drew as a wide horizontal smear on
// screen at grazing angles — the "gigantic yellow blobs" of distant towns (user review 2, snapshot 3).
vec3  gCityViewE  = vec3(0.0, 0.0, 1.0);
float gCityFootX  = 1e9;
// The share of a city's light that is drawn (it is mostly dark between its lamps close up) went by the PIXEL's footprint, so zooming out from
// 7 to 120 degrees at 400 km made every city 3.7 times brighter. With "Fine city lights" it goes by the footprint a pixel of a
// kCityRefPix view would have there: by the distance alone. gCityRefK = that over the pixel's (1 = the old rule).
const float kCityRefPix = 1.131e-3;   // rad: 70 degrees (the start view) over 1080 lines
float gCityRefK   = 1.0;
float gCityRefMax = 1e9;              // from orbit, at most what it is 1.5 heights away: or the towns at a wide view's rim outshine those below 5 times
float cityLitShare(float foot) { return mix(0.12, 1.0, smoothstep(0.1 * cloud.cityLod.w, 0.875 * cloud.cityLod.w, min(foot * gCityRefK, gCityRefMax))); }
vec3  gDirTaa0    = vec3(0.0, 0.0, 1.0);   // the unjittered view ray (ENU), SKY_TAA: the city pattern's point
// Rooftop PV (2026-10-03): where a solar park's outline overlaps a city, its panels go on the city's
// roofs instead of in ground rows. The caller sets gCityPvK (the park's rooftop density at the pixel,
// 0..1) before the day pattern; cityDayGrid writes the panels' share of the pixel (gCityPvCov, already
// footprint-filtered: its expectation kCityPvMean x gCityPvK once the roofs are unresolved), a per-roof
// tilt jitter (gCityPvJit, -1..1) and how resolved the roofs are (gCityPvRes).
const float kCityPvMean = 0.12;   // panel share of the ground at full rooftop density (roofs ~0.35 x ~0.6 x ~0.55)
float gCityPvK   = 0.0;
float gCityPvCov = 0.0;
vec2  gCityPvJit = vec2(0.0);
float gCityPvRes = 0.0;
float solarPulseCover(float x, float h, float P, float w);
// The view's ground direction in face frame f (the street grid's frame).
vec2 cityViewA2(int f) {
    ivec2 fax = tdFaceAxes(f);
    vec2  v2  = vec2(gCityVA3[fax.x], gCityVA3[fax.y]);
    float lv2 = length(v2);
    return lv2 > 1e-3 ? v2 / lv2 : vec2(1.0, 0.0);
}
// The glitter's source size squared (m^2): the eye's 0.3 m (with its halo, a 2.5-m soft blob from 30 m); a sensor
// resolves the lamp itself, 0.1 m. The point's light is the same (normalised); past a ~1-m footprint nothing changes.
#ifdef SKY_SENSOR
const float kGlitSrc2 = 0.01;
#else
const float kGlitSrc2 = 0.09;
#endif
// footA: the footprint along the view (>= foot); footL: the one the level was chosen by (foot <= footL <= footA).
vec3 cityGlitterLevel(vec2 p2, ivec2 dAnc, int f, int k, float foot, float footA, float footL, float ledP, float twinkle,
                      float pres) {
    float C   = 8.0 * float(1 << k);
    int   per = 512 >> k;
    vec2  x   = p2 / C;
    vec2  xi  = floor(x);
    // A small source (0.3 m: porch lights, windows, signs) drawn at ~a pixel (0.6 footprint), in cells.
    // 1 m made bokeh discs close up. Anisotropic: sgA along the view's ground direction vA (the stretched
    // footprint), sgX across it (the unstretched one), so a far point is a dot on screen, not a smear.
    ivec2 fax = tdFaceAxes(f);
    vec2  v2  = vec2(gCityViewE[fax.x], gCityViewE[fax.y]);
    float lv2 = length(v2);
    vec2  vA  = lv2 > 1e-3 ? v2 / lv2 : vec2(1.0, 0.0);
    // Along the view: the footprint ellipse's long axis (footA, 2026-12-02), projected into face
    // coordinates (lv2: moving 1 m along the view in 3D moves lv2 m in p2, ~0.65 near cube corners),
    // so a point at a grazing view is about an input pixel tall on screen, not stretched vertically
    // near cube-face corners (issue_20261203_193906).
    float fA2  = max(foot, footA * clamp(lv2, 0.5, 1.0));
    float sgA  = sqrt(kGlitSrc2 + 0.36 * fA2 * fA2) / C;
    float sgA0 = sqrt(kGlitSrc2 + 0.36 * footL * footL) / C;
    float fX  = min(gCityFootX, foot);
    float sgX = sqrt(kGlitSrc2 + 0.36 * fX * fX) / C;
    vec3  e   = vec3(0.0);
    // The cells whose point (at 0.05..0.95 of its cell) can fall inside the window Q(d) < 0.55^2,
    // Q(d) = (d.vA)^2 / a^2 + (d.vX)^2: column by column, the window's span over the column's d.x range.
    // a = 1: the 2x2 cells nearest x (a point is at most ~0.3 cell wide at the chosen level; performance
    // matters: the night pattern is on every city pixel); a few more along the view at a grazing one.
#ifndef SKY_LITE
    float ia2 = (sgA0 * sgA0) / (sgA * sgA);                         // 1 / a^2 (the form's determinant)
    float qA  = vA.x * vA.x * ia2 + vA.y * vA.y;
    float qB  = vA.x * vA.y * (ia2 - 1.0);
    float qC  = vA.y * vA.y * ia2 + vA.x * vA.x;
    float ex  = sqrt(0.3025 * qC / ia2);
    int   i0  = int(ceil(x.x - ex - 0.95)) - int(xi.x), i1 = int(floor(x.x + ex - 0.05)) - int(xi.x);
    int   nC  = 0;
    for (int oi = i0; oi <= i1; ++oi) {
      float dx0 = x.x - (xi.x + float(oi) + 0.95), dx1 = dx0 + 0.9;  // d.x over the column's points
      float dxc = clamp(0.0, dx0, dx1);
      float hw  = sqrt(max(0.0, (0.3025 - ia2 / qC * dxc * dxc) / qC));
      float cA  = -qB / qC * dx0, cB = -qB / qC * dx1;
      int   j0  = int(ceil(x.y - max(cA, cB) - hw - 0.95)) - int(xi.y);
      int   j1  = int(floor(x.y - min(cA, cB) + hw - 0.05)) - int(xi.y);
      for (int oj = j0; oj <= j1 && nC < 24; ++oj, ++nC) {
        ivec2 o  = ivec2(oi, oj);
#else   // SKY_LITE: round, the 2x2 cells nearest x
    const float ia2 = 1.0;
    ivec2 o0 = ivec2(step(vec2(0.5), x - xi)) - 1;
    {
      for (int n = 0; n < 4; ++n) {
        ivec2 o  = o0 + ivec2(n & 1, n >> 1);
#endif
        ivec2 ci = dAnc * per + ivec2(xi) + o;
        vec3  r  = tdRand3(ivec3(ci, 3701 + 17 * k + f));
        // Presence ramps in over a band of the hash (same expectation as the hard cut): pres follows the
        // night map at the JITTERED sample, and a hard threshold switched points near it on and off frame
        // to frame (still views from orbit, 0.27% of pixels flickering even at 100%).
        float pw = clamp((pres - (r.z * 0.5 + 0.5)) * 25.0 + 0.5, 0.0, 1.0);
        if (pw <= 0.0) continue;
        vec3  r2 = tdRand3(ivec3(ci, 3703 + 17 * k + f)) * 0.5 + 0.5;
        vec2  d  = x - (xi + vec2(o) + 0.5 + 0.45 * r.xy);
        float w  = exp(1.3 * (r2.x * 2.0 - 1.0)) / 1.45;             // lognormal-ish, mean ~1
        // Scintillation at a distance (each point its own rate and phase; mean 1).
        // cloud.cityParams.x = "City light twinkle rate" (1 = 0.5-1 rad/s: a period of 6-12 s; the first cut
        // ran 10x that and read as flicker).
        w *= 1.0 + twinkle * 0.45 * sin(pc.waveTime * cloud.cityParams.x * (0.5 + 0.5 * r2.y) + 6.2832 * r2.z);
        // A point-spread like the stars' and satellites': a tight core plus a halo (twice as wide) whose
        // share grows with the point's brightness, so the brightest pop instead of every point being the
        // same flat disc (the user: "look good, but are flat").
#ifdef SKY_SENSOR
        const float hs = 0.0;                                        // no halo: the eye's point-spread, not the lamp
#else
        float hs  = 0.08 + 0.3 * smoothstep(0.8, 3.0, w);
#endif
        vec2  dv  = vec2(dot(d, vA), dot(d, vec2(-vA.y, vA.x)));
        float r2d = dv.x * dv.x * ia2 + dv.y * dv.y;
        float q2  = dv.x * dv.x / (sgA * sgA) + dv.y * dv.y / (sgX * sgX);
        // Windowed to zero at 0.55 cells (along the view, 0.55 a): a point outside the cells chosen is at least that
        // far, so nothing is cut where the choice switches. Unwindowed, the halos' tails ended on the cells'
        // centre lines: a crosshatch over sparse cities seen from orbit (user snapshot 5).
        float g   = ((1.0 - hs) * exp(-0.5 * q2) + hs * 0.25 * exp(-0.125 * q2)) / (sgA * sgX)
                  * (1.0 - smoothstep(0.1225, 0.3025, r2d));
        e += pw * w * cityGlitterColor(fract(r2.y * 7.31 + r2.z * 3.17), ledP, 1.0 - smoothstep(4.0, 16.0, foot))
           * g * 0.15915494;
      }
    }
    return e / kGlitP;
}

#ifndef SKY_LITE
// ── Fine city lights (2026-12-29, issue_20261228_210457; cloud.cityLightDetail) ──────────────────────────────────────────
// From afar cityGlitterLevel's points were 3-4 pixels wide, one to 4 x 4 footprints, half of them white and half yellow, and every
// octave of a zoom changed them all for others. Here the light is shared out down a tree: a cell of 8 m x 2^K hands ALL its light to its
// four quarters in uneven shares (cityShares), each of them to its own four, and so on. A level's point is therefore exactly the sum of
// the finer level's, and it stands where its brightest quarter's stands (two steps down, slid over the octave: s2), so a zoom splits a
// point into itself and three fainter ones, and nothing is exchanged. The points are finer (~2 footprints apart, 0.42 footprint sigma)
// and no light is lost: the window's cut is given back (cityGlitterLevel lost 15-25 % by it, with the zoom's octave).
// In a thin place the shares are more uneven and reach further up the tree: clusters with dark between them, as towns are.
vec4 cityShares(vec3 r, float p) {   // the quarters (i + 2 j); their sum is 1
    vec3 e = 1.0 / (1.0 + exp(-p * r));
    return vec4((1.0 - e.x) * (1.0 - e.y), e.x * (1.0 - e.z), (1.0 - e.x) * e.y, e.x * e.z);
}
ivec2 cityTopQuarter(vec4 q) {
    bool r = max(q.y, q.w) > max(q.x, q.z);
    return ivec2(r ? 1 : 0, (r ? q.w > q.y : q.z > q.x) ? 1 : 0);
}
vec3 cityCellRand(ivec2 id, int K, int f) { return tdRand3(ivec3(id, 6131 + 17 * K + f)); }
vec2 cityCellJitter(vec3 r) { return 0.32 * (fract((r.xy * 0.5 + 0.5) * vec2(61.7, 47.3)) - 0.5); }

// foot = the input pixel's footprint, footA along the view, footOut = the output pixel's. Mean 1, as cityGlitter's.
vec3 cityGlitterFine(vec2 p2, ivec2 dAnc, int f, float foot, float footA, float footOut, float ledP, float sd) {
    float footL = foot * max(1.0, footA / (foot * 2.5));               // (the stretch before the level coarsens)
    float lvl  = clamp(log2(max(footL * mix(4.0, 2.2, smoothstep(5.0, 30.0, footL)), 8.0) / 8.0), 0.0, 11.99);
    int   k0   = int(lvl), K = k0 + 1;                                  // the quarters' level and their parent's
    float fr   = lvl - float(k0);
    float t    = 1.0 - smoothstep(0.0, 1.0, fr), s2 = 1.0 - fr;
    // x = the place in the parent's cells, base + floor(x) its number (world-fixed: past 4096 m, whole district anchors).
    float C  = 8.0 * float(1 << K);
    int   sh = max(K - 9, 0);
    ivec2 dB = dAnc >> sh, base = K <= 9 ? dAnc * (512 >> K) : dB;
    vec2  x  = p2 / C + vec2(dAnc - (dB << sh)) / float(1 << sh);
    vec2  xi = floor(x);
    ivec2 fax = tdFaceAxes(f);
    vec2  v2  = vec2(gCityViewE[fax.x], gCityViewE[fax.y]);
    float lv2 = length(v2);
    vec2  vA  = lv2 > 1e-3 ? v2 / lv2 : vec2(1.0, 0.0);
    float fA2  = max(foot, footA * clamp(lv2, 0.5, 1.0));               // (cityGlitterLevel's ellipse)
    float sgA  = sqrt(kGlitSrc2 + 0.1764 * fA2 * fA2) / C;
    float sgA0 = sqrt(kGlitSrc2 + 0.1764 * footL * footL) / C;
    float fX   = min(gCityFootX, foot);
    float sgX  = sqrt(kGlitSrc2 + 0.1764 * fX * fX) / C;
    float ia2  = (sgA0 * sgA0) / (sgA * sgA);
    float qA   = vA.x * vA.x * ia2 + vA.y * vA.y;
    float qB   = vA.x * vA.y * (ia2 - 1.0);
    float qC   = vA.y * vA.y * ia2 + vA.x * vA.x;
    // The window: 0.55 of a parent's cell, less where the point is small in it (3.3 sigma hold all but 0.4 % of it).
    float wR2  = min(0.3025, 10.9 * sgA0 * max(sgA0, sgX)), wK = 0.3025 / wR2;
    float ex   = sqrt(wR2 * qC / ia2);
    float rjR  = (sqrt(wR2) + 0.27) * (sqrt(wR2) + 0.27);
    // What the window leaves of a point (a fit to its integral, within 0.002), given back.
    float gN   = 0.15915494 / (sgA * sgX * (1.0 - exp(-pow(0.32238 / sqrt(sgA0 * sgX * wK), 1.96))));
    float thin = 1.0 - sqrt(sd);
    float p    = mix(1.8, 5.0, thin), nA = 1.0 + 3.0 * thin + fr;       // (how uneven; how many levels up)
    float colP = 1.0 - smoothstep(4.0, 16.0, footOut);
    float kc   = mix(1.0, 0.35, smoothstep(4.0, 40.0, footOut));        // a far point is many lamps: near their mean colour
    float tw   = 0.2 * smoothstep(15.0, 80.0, footOut);
    vec3  meanC = cityLampMean(ledP), e = vec3(0.0);
    int   i0   = int(ceil(x.x - ex - 0.95)) - int(xi.x), i1 = int(floor(x.x + ex - 0.05)) - int(xi.x), nC = 0;
    for (int oi = i0; oi <= i1; ++oi) {
        float dx0 = x.x - (xi.x + float(oi) + 0.95), dx1 = dx0 + 0.9;
        float dxc = clamp(0.0, dx0, dx1);
        float hw  = sqrt(max(0.0, (wR2 - ia2 / qC * dxc * dxc) / qC));
        float cA  = -qB / qC * dx0, cB = -qB / qC * dx1;
        int   j0  = int(ceil(x.y - max(cA, cB) - hw - 0.95)) - int(xi.y);
        int   j1  = int(floor(x.y - min(cA, cB) + hw - 0.05)) - int(xi.y);
        for (int oj = j0; oj <= j1 && nC < 16; ++oj, ++nC) {
            vec2  cell = xi + vec2(oi, oj);
            ivec2 id   = base + ivec2(cell);
            vec4  q    = cityShares(cityCellRand(id, K, f), p);
            ivec2 top  = cityTopQuarter(q);
            float W    = -1.0;                                          // (its own light, from the levels above: only once a quarter is near)
            for (int n = 0; n < 4; ++n) {
                ivec2 c   = ivec2(n & 1, n >> 1);
                float A   = t * q[n] + (c == top ? 1.0 - t : 0.0);
                if (A < 1e-4) continue;
                vec3  h   = cityCellRand(2 * id + c, k0, f);
                ivec2 g1  = cityTopQuarter(cityShares(h, p));
                vec2  p1  = 0.25 + 0.5 * vec2(g1) + cityCellJitter(h);
                vec2  d   = x - cell - 0.5 * (vec2(c) + p1);
                vec2  dv  = vec2(dot(d, vA), dot(d, vec2(-vA.y, vA.x)));
                if (dv.x * dv.x * ia2 + dv.y * dv.y > rjR) continue;    // (the slide moves it by 0.27 at most)
                vec3  h2  = cityCellRand(2 * (2 * id + c) + g1, k0 - 1, f);
                vec2  p3  = 0.5 * (vec2(g1) + 0.25 + 0.5 * vec2(cityTopQuarter(cityShares(h2, p))) + cityCellJitter(h2));
                d   = x - cell - 0.5 * (vec2(c) + mix(p1, p3, s2));
                dv  = vec2(dot(d, vA), dot(d, vec2(-vA.y, vA.x)));
                float r2d = (dv.x * dv.x * ia2 + dv.y * dv.y) * wK;
                if (r2d >= 0.3025) continue;
                if (W < 0.0) {
                    W = 1.0;
                    [[dont_unroll]] for (int a = 0; a < 5 && nA > float(a); ++a) {
                        ivec2 up = (id >> a) & 1;
                        W *= 4.0 * cityShares(cityCellRand(id >> (a + 1), K + 1 + a, f), p * min(nA - float(a), 1.0))[up.x + 2 * up.y];
                    }
                }
                float w = W * A * (1.0 + tw * sin(pc.waveTime * cloud.cityParams.x * (0.75 + 0.25 * h.y) + 3.1416 * h.z));
                float g = exp(-0.5 * (dv.x * dv.x / (sgA * sgA) + dv.y * dv.y / (sgX * sgX))) * (1.0 - smoothstep(0.1225, 0.3025, r2d));
                e += (w * g) * mix(meanC, cityGlitterColor(fract((h.z * 0.5 + 0.5) * 33.1), ledP, colP), kc);
            }
        }
    }
    return e * gN;
}
#endif

// dens01 = the map's light as a fraction of a full core: it sets how many cells hold a point (a sparse
// suburb is fewer points at the same brightness, not dimmer ones — the edges of a city stay crisp instead
// of the map's 5-km blobs). The result is normalised to mean 1 for the caller's map multiply.
vec3 cityGlitter(vec2 p2, ivec2 dAnc, int f, float foot, float ledP, float dens01) {
    // Points at least a RENDERED pixel wide: under the temporal upscale the footprint is the output
    // pixel's (skyLodScreenH), and a 0.6-footprint point was ~0.4 of an input sample, hit or missed by
    // each frame's jitter — far cities from orbit flickered (user snapshots 33-34, 2026-10-04; zoomed
    // in, where a light spans many pixels, they did not). Sized to the input sample, every jitter phase
    // sees each point and the resolve converges. 1 when not upscaling.
    float upS  = max(1.0, cloud.skyLodScreenH / max(cloud.skyScreenH, 1.0));
    foot *= upS;
    // Along the view, the footprint ellipse's long axis (cityFootN): a point is stretched to it, and the level is
    // coarsened only past kGlitAMax of stretch, which bounds the cells read along the view (~2a + 2).
    float footA = max(foot, gCityFootA * upS);
#ifndef SKY_LITE
    // Close up (a pixel under 5 m) the points are single lights, as they were.
    float fine = cloud.cityLightDetail * smoothstep(5.0, 10.0, foot / upS);
    vec3  eF   = fine > 0.0 ? cityGlitterFine(p2, dAnc, f, foot, footA, foot / upS, ledP, clamp(dens01, 0.04, 1.0)) : vec3(0.0);
    if (fine >= 1.0) return eF;
#else
    const float fine = 0.0;
    const vec3  eF   = vec3(0.0);
#endif
    float footL = foot * max(1.0, footA / (foot * kGlitAMax));
    float lvl  = clamp(log2(max(footL * 4.0, 8.0) / 8.0), 0.0, 8.99);  // cell ~4 footprints, up to 4 km
    int   k0   = int(floor(lvl));
    float fr   = lvl - float(k0);
    float tw   = smoothstep(15.0, 80.0, foot);
    float sd   = clamp(dens01, 0.04, 1.0);
    float pres = kGlitP * sd;
    vec3  a    = cityGlitterLevel(p2, dAnc, f, k0, foot, footA, footL, ledP, tw, pres);
    if (fr > 0.02)
        a = mix(a, cityGlitterLevel(p2, dAnc, f, k0 + 1, foot, footA, footL, ledP, tw, pres), smoothstep(0.0, 1.0, fr));
    return mix(a / sd, eF, fine);
}

// The street posts of one grid (close up: all streets that exist; far: arterials only), normalised to
// mean 1, and the commercial-strip macro of that grid.
vec3 cityNightGrid(CityGrid g, CityLayout L, float foot, float ledP, vec3 meanC, bool artOnly, out float strip,
                   out vec3 poolG) {
    vec2  u = g.u;
    float sp = g.sp, artN = g.artN;
    float fh     = 0.25 * foot * foot;
    float sgPool = sqrt(kCityPoolM * kCityPoolM + fh) / sp;
    float sgHead = sqrt(kCityHeadM * kCityHeadM + fh) / sp;
    float postU  = kCityPostM / sp, postArtU = kCityPostArtM / sp;
    float tL     = smoothstep(0.3 * postU, 0.55 * postU, sgPool);       // posts -> lines (the traffic lights)
    // The footprint ellipse across the x lines (their normal is g.cs in the face frame) and across the y lines.
    vec2  vA     = cityViewA2(L.f);
    float fX     = cityFootN(foot, dot(g.cs, vA));
    float fY     = cityFootN(foot, dot(vec2(-g.cs.y, g.cs.x), vA));
    float sgPX   = sqrt(kCityPoolM * kCityPoolM + 0.25 * fX * fX) / sp, sgPY = sqrt(kCityPoolM * kCityPoolM + 0.25 * fY * fY) / sp;
    float sgHX   = sqrt(kCityHeadM * kCityHeadM + 0.25 * fX * fX) / sp, sgHY = sqrt(kCityHeadM * kCityHeadM + 0.25 * fY * fY) / sp;
    float tLX    = smoothstep(0.3 * postU, 0.55 * postU, sgPY);         // posts along an x line resolve by fY
    float tLY    = smoothstep(0.3 * postU, 0.55 * postU, sgPX);
    float kE = artOnly ? 0.0 : L.keepE, kO = artOnly ? 0.0 : L.keepO;
    float linesW = kCityArtBoost / (artN * postArtU)
                 + (1.0 - 1.0 / artN) * 0.5 * (kE + kO) / postU;
    vec3 pl = vec3(0.0);
    vec3 eg = cityStreetDir(u.x, u.y, sgPX, sgHX, sgPY, sgHY, postU, postArtU, kE, kO * g.oddX, artN, g.saltX, tLX, ledP, 0.04 * gCitySign, pl)
            + cityStreetDir(u.y, u.x, sgPY, sgHY, sgPX, sgHX, postU, postArtU, kE, kO * g.oddY, artN, g.saltY, tLY, ledP, 0.04 * gCitySign, pl);
    vec3 eG = eg / (2.0 * linesW);
    poolG   = pl / (2.0 * linesW);
    // Traffic lights where two arterials cross, cycling with sim time. Close up only.
    vec2 ni = floor(u + 0.5);
    if (tL < 1.0 && mod(ni.x, artN) < 0.5 && mod(ni.y, artN) < 0.5) {
        float ph  = fract(pc.waveTime / 60.0 + tdRand3(ivec3(ivec2(ni), 5003 + L.f)).x);
        vec3  sig = ph < 0.45 ? vec3(0.2, 2.4, 0.9) : (ph < 0.5 ? vec3(2.2, 1.4, 0.1) : vec3(2.6, 0.15, 0.1));
        vec3  sigX = ph < 0.45 ? vec3(2.6, 0.15, 0.1) : (ph < 0.5 ? vec3(2.6, 0.15, 0.1) : vec3(0.2, 2.4, 0.9));
        for (int c = 0; c < 4; ++c) {
            vec2  cr = vec2((c & 1) == 0 ? -1.0 : 1.0, (c & 2) == 0 ? -1.0 : 1.0) * (14.0 / sp);
            vec2  d  = u - ni - cr;
            float gg = exp(-0.5 * dot(d, d) / (sgHead * sgHead)) * 0.15915494 / (sgHead * sgHead);
            eG += ((c == 0 || c == 3) ? sig : sigX) * gg * (0.004 / (2.0 * linesW));
        }
    }
    vec2  artD = abs(u - artN * floor(u / artN + 0.5)) * sp;           // metres to the nearest arterial
    strip = exp(-0.5 * pow(min(artD.x, artD.y) / 220.0, 2.0));
    return eG;
}

// Cloud in front of the ground (set by main before the pattern): 1 = the lights as their local mean, no points.
float gCityFlat = 0.0;
// The night pattern: the lights at the layout, the pixel footprint (m) and the ground's up-facing
// (nUp). Returns an RGB multiplier for the night map's lights (mean ~1 in luminance).
vec3 cityLightPattern(CityLayout L, vec2 uv, float foot, float nUp, out vec3 poolM) {
    // Lamp types: white LED dominates city cores, sodium the suburbs; a regional bias from a 4-km
    // value noise (continuous).
    gCityCool = clamp(L.lamp.y, 0.0, 1.0);
    gCitySign = L.lamp.z;
    float ledP  = clamp(mix(0.25, 0.85, L.dens) + L.lamp.x + 0.35 * cityValue2(L.p2, L.dAnc, 4096.0, 4129 + L.f), 0.05, 0.95);
    vec3  meanC = cityLampMean(ledP);
    // Street posts only close up; from ~10 m a pixel, the arterials alone (faint streaks). One grid —
    // the night no longer cross-fades two at a border (it doubled its cost there, and with the streets
    // this faint the borders do not read).
    bool  artOnly = foot > cloud.cityLod.y;   // review 12: all streets to 150 m a pixel (was 10: a ring where the grid stopped)
    float strip;
    vec3  pS;
    vec3  eS = cityNightGrid(L.g, L, foot, ledP, meanC, artOnly, strip, pS);
    vec3  eG = cityGlitter(L.p2, L.dAnc, L.f, foot, ledP, L.lum / 0.25);
    // Close: posts 55% (heads here, their pools lit onto the ground below), glitter (porch lights, windows,
    // lots) 45%. Far: arterials 15%, glitter 85%.
    float near = 1.0 - smoothstep(0.4 * cloud.cityLod.x, cloud.cityLod.x, foot);
    // Review 12: the streets' share falls GRADUALLY — 0.7 at 4 m a pixel, 0.15 by 60 m, 0 by 150 m — and every
    // street stays in the grid until then. It was posts 70% -> arterials only 15% over 4-10 m: the street grid
    // stopped on a ring around the observer (user snapshot). Past ~40 m their posts merge into lines, then a
    // glow, faded out by 150 m (a milky veil over the glitter from orbit, user snapshot 5).
    float artS = mix(cloud.cityLod2.x, cloud.cityLod2.y, smoothstep(0.4 * cloud.cityLod.x, 0.4 * cloud.cityLod.y, foot))
               * (1.0 - smoothstep(0.4 * cloud.cityLod.y, cloud.cityLod.y, foot));
    vec3  eCityC = artS * eS + (1.0 - artS) * eG;
    poolM = 0.7 * pS * near;
    // No farmstead lights (user review 2): a scatter of lit farms read as everyone running floodlights
    // at once; the countryside is dark, and the glitter thins out by itself at a town's fringe.
    // The real major roads (dotted) and the projection's face seam.
    float fh   = 0.25 * foot * foot;
    float sgA  = sqrt(25.0 + fh);
    float eArt = mix(1860.0 * cityG1(L.dSeam, sgA), 1.0, smoothstep(300.0, 700.0, sgA));
    vec3  eC   = mix(eCityC, vec3(eArt) * meanC, 0.015);
    float roadsEnd = min(cloud.cityLod.z, cloud.cityLod.w);   // the layout ends them in any case
    if (cloud.cityRoadsStrength > 0.0 && foot < roadsEnd) {
        // The major roads' lamps: the arterials' mix (LED share + 0.25) at the warm LED's luminance (0.994) they had
        // when they were all warm LED, so a sodium region's highways are not the one white-blue line in it.
        vec3 roadC = cityLampMean(min(1.0, ledP + 0.25));
        roadC *= 0.994 / max(dot(roadC, vec3(0.2126, 0.7152, 0.0722)), 1e-3);
        eC += cloud.cityRoadsStrength * cityRoadLight(uv, L.rel, foot) * (1.0 - smoothstep(0.43 * roadsEnd, roadsEnd, foot)) * roadC;
    }
    // Steep ground carries almost no lights: the night map's 5-km blur spreads a city's light over the
    // mountains beside it (the Sandias glowed like a suburb).
    // It gives way as the pixel passes the DEM's ~2.7-km texel (as in cityLightFar): the normal there is read
    // at the jittered sample within a texel, and on slopes in the 0.86-0.96 band a light swung 25x between
    // frames under the TAA. That far out the terrain contour limit keeps the lights off the mountains.
    float e = mix(mix(0.04, 1.0, smoothstep(0.86, 0.96, nUp)), 1.0, smoothstep(400.0, 1200.0, foot));
    // Macro: commercial strips along the arterials, dark voids, a mild 2-km variation.
    float lit   = mix(0.12, 1.0, smoothstep(-0.65, -0.25, L.voidN));
    float macro = (0.25 + 2.6 * strip) / 1.55 * lit / 0.88 * exp(0.7 * cityValue2(L.p2, L.dAnc, 2048.0, 5557 + L.f)) / 1.1;
    e *= mix(macro, 1.0, smoothstep(0.625 * cloud.cityLod.w, 0.95 * cloud.cityLod.w, foot));
    // Close up a city is mostly dark between its lights (the old detail texture averaged ~0.1 of the map
    // in cores); the mean ramps to 1 by the footprint the caller stops at (400 m: complete below a LEO
    // pixel, ~470 m, or orbit views changed).
    e *= cityLitShare(foot);
    // No fade to the map any more: the glitter continues at every distance (cityLightFar past 400 m).
    poolM *= e * (1.0 - gCityFlat);
    return e * mix(eC, meanC, gCityFlat);
}

// Past a 400-m footprint (high altitude, orbit): the glitter alone on the frame — no street layout —
// so a city is a field of points to the horizon and from orbit, not the map's 5-km blobs.
vec3 cityLightFar(vec3 q, vec3 enuX, vec3 enuY, vec3 enuZ, float foot, float lum, float nUp) {
    vec2  p2;
    ivec2 dAnc;
    int   f;
    vec3  rel, aup;
    cityFrame(q, enuX, enuY, enuZ, p2, dAnc, f, rel, aup);
    float dens = smoothstep(0.004, 0.12, lum);
    float wP[9];
    cityStyleWeights(normalize(tdUpECEF(q, enuX, enuY, enuZ)), wP);
    vec4  lampS = vec4(0.0);
    for (int i = 0; i < kCityStyleN; ++i) lampS += wP[i] * kCsLamp[i];
    gCityCool = clamp(lampS.y, 0.0, 1.0);
    gCitySign = lampS.z;
    float ledP = clamp(mix(0.25, 0.85, dens) + lampS.x + 0.35 * cityValue2(p2, dAnc, 4096.0, 4129 + f), 0.05, 0.95);
    // The steep-ground cut gives way as the pixel passes the DEM's ~2.7-km texel: there the normal is read
    // at the jittered sample within a texel, its slope sat in the 0.86-0.96 band over the SoCal ranges, and
    // a light swung 25x between frames (still views from orbit, user snapshots 33-34, 2026-10-04). That far
    // out the terrain contour limit (cityTerrainLimit) keeps the lights off the mountains.
    float steepK = mix(0.04, 1.0, smoothstep(0.86, 0.96, nUp));
    steepK = mix(steepK, 1.0, smoothstep(400.0, 1200.0, foot));
    if (cloud.cityLightDetail > 0.0) steepK *= cityLitShare(foot);       // (the old rule's share is 1 out here)
    return mix(cityGlitter(p2, dAnc, f, foot, ledP, lum / 0.25), cityLampMean(ledP), gCityFlat) * steepK;
}

#ifdef SKY_IMAGERY
// ── A city on its real streets (ground_streets.glsl) ──
// Its light at q, the glitter and the lamps standing along the streets there; no layout of ours, no night-map texels and no
// terrain rule: where there is no street there is no light. L = stLight(m, 1); m and the footprints are the unjittered
// pixel's. poolC = the lamps' light ON the ground. Close up (~4 m a pixel and less) every lamp stands beside its street;
// from there to orbit a share of the light lies along the streets and the rest stands in points on them.
vec3 cityLightStreets(vec3 q, vec3 enuX, vec3 enuY, vec3 enuZ, GiMap m, vec4 L, float foot, out vec3 poolC) {
    vec2  p2;
    ivec2 dAnc;
    int   f;
    vec3  rel, aup;
    cityFrame(q, enuX, enuY, enuZ, p2, dAnc, f, rel, aup);
    float wP[9];
    cityStyleWeights(normalize(tdUpECEF(q, enuX, enuY, enuZ)), wP);
    vec4  lampS = vec4(0.0);
    for (int i = 0; i < kCityStyleN; ++i) lampS += wP[i] * kCsLamp[i];
    gCityCool = clamp(lampS.y, 0.0, 1.0);
    gCitySign = lampS.z;
    float dens = smoothstep(0.004, 0.12, L.y);
    float ledP = clamp(mix(0.25, 0.85, dens) + lampS.x + 0.35 * cityValue2(p2, dAnc, 4096.0, 4129 + f), 0.05, 0.95);
    vec3  meanC = cityLampMean(ledP);
    // The points: the light of the streets round each (a cell is ~4 footprints).
    // Fine: 2, and most of the light of a town lies along its streets, as an astronaut's photograph has it; a thin place stays points.
    float fine = cloud.cityLightDetail * smoothstep(5.0, 10.0, foot);
    float Lp  = stLight(m, mix(4.0, 2.0, fine)).x;
    vec3  gl  = max(Lp, L.x) > 5e-4 * L.y || fine <= 0.0 ? cityGlitter(p2, dAnc, f, foot, ledP, Lp / 0.25) : vec3(0.0);   // (the dark between the streets)
    vec3  eG  = Lp * gl;
    float art = mix(cloud.cityLod2.x, kStShareFar, smoothstep(8.0, 120.0, foot));
    art = mix(art, mix(kStShareFar, kStShareFine, smoothstep(0.0, 0.125, L.y)), fine);
    // (fine: the streets' light stands in points along them too, or a dense town whose streets the pixel cannot part is a flat field)
    vec3  eS  = L.x * mix(meanC, gl, fine * mix(kStPointsFine, kStPointsMain, smoothstep(1.2, 3.0, L.x / max(L.y, 1e-4))));
    poolC = vec3(0.0);
    float wN;
    vec2  pN = stNearAt(m, wN);
    float la = length(m.ga), lb = length(m.gb), lA = max(max(la, lb), 1e-3), lX = min(la, lb);
    wN *= (1.0 - smoothstep(6.0, 14.0, foot)) * (1.0 - smoothstep(40.0, 120.0, lA));
    if (stPar.y > 0.5) {                                            // (the lamps in rows, clouds.city_road_lamps: no points among them)
        eG  *= 1.0 - wN;
        art  = mix(art, 0.45, wN);
    }
    if (wN > 0.0) {
        float mT = m.cosR / (2.0 * giPx[0].z);                      // m a texel
        vec2  nA = (la > lb ? m.ga : m.gb) / lA;                    // along the footprint
        float E  = 100.0 * L.z * kStLampM * 0.15915494;
        // Which lamps stand here goes by the neighbourhood (a town changes them street by street, not post by post).
        float zone = 0.5 + clamp(0.8 * cityValue2(p2, dAnc, 256.0, 4143 + f), -0.5, 0.5);
        float lp   = min(1.0, ledP + 0.1);
        // Their pools: a texture (every lamp near is in it), a few along a long pixel; coarser than its texels they are the
        // street's own light.
        float wP = (1.0 - smoothstep(3.0, 8.0, lX)) * (1.0 - smoothstep(30.0, 80.0, lA));
        float po = 0.0;
        if (wP > 0.0) {
            int nP = lA > 24.0 ? 2 : (lA > 6.0 ? 1 : 0);
            for (int i = -nP; i <= nP; ++i) po += stPool(pN + nA * (float(i) * lA / (float(2 * nP + 1) * mT)));
            po /= float(2 * nP + 1);
        }
        bool rows = stPar.y > 0.5;
        // (rows: each block's own colour, and from afar the city's; never at once where the near texture ends)
        float own = 1.0 - 0.75 * max(smoothstep(1.0, 5.0, lX), smoothstep(1000.0, 3200.0, length(q.xy)));
        vec3 poC = rows ? mix(meanC, stLampNear(pN), own) : cityLampZone(zone, lp);
        poolC    = poC * (po * E * (1.0 - kStHeadShare) / (kStPoolM * kStPoolM) * wN * wP * art);
        // Their heads.
        vec2  s2 = 0.25 * vec2(lA * lA, lX * lX);
        vec2  hd2 = s2 + kCityHeadM * kCityHeadM;
        vec3  hd  = vec3(0.0);
        vec2  last = vec2(-1e6);
        int   n   = lA > 12.0 ? 1 : 0;                              // (a long pixel sees the lamps before and behind too)
        for (int i = -n; i <= n; ++i) {
            ivec2 T = ivec2(floor(pN + nA * (float(i) * 0.4 * lA / mT)));
            vec2  s = floor(texelFetch(stNearTex, T & 2047, 0).xy * 255.0 + 0.5);
            if (s.x < 0.5) continue;
            vec2  at = vec2(T) + 0.5 + (s - 128.0) / 16.0;
            if (dot(at - last, at - last) < 0.01) continue;
            last = at;
            vec2  d = (at - pN) * mT;
            float a = dot(d, nA), b = dot(d, vec2(-nA.y, nA.x));
            ivec2 id = ivec2(floor(at * 16.0 + 0.5)) & 32767;
            hd += (rows ? mix(meanC, stLampAt(at), own) : cityLampZone(clamp(zone + 0.12 * tdRand3(ivec3(id, 91)).x, 0.0, 1.0), lp)) * (stPool(at) * exp(-0.5 * (a * a / hd2.x + b * b / hd2.y)));
        }
        eS = mix(eS, hd * (E * kStHeadShare / sqrt(hd2.x * hd2.y)) + eS * ((1.0 - kStHeadShare) * (1.0 - wP)), wN);
        if (rows) {
            vec2 c = floor(pN / 4.0);
            eS += (E * wN) * stWindows(pN, c, tdRand3(ivec3(ivec2(c) & 511, 92)) * 0.5 + 0.5, mT, nA, lA, lX, 0.25, L.y);
        }
    }
    // Close up a city is mostly dark between its lights (cityLightPattern's ramp).
    float e = cityLitShare(foot);
    poolC *= e * (1.0 - gCityFlat);
    return e * mix(art * eS + (1.0 - art) * eG, L.x * meanC, gCityFlat);
}
#endif

// Review 7: the DAY side past the street layout (the user: "night lights reach the horizon, the day
// texture cuts off early"). Everything in the near layout averages to the map by a ~400-m footprint, so
// past it a city was the map's 5-km texels. This keeps what a city looks like from far away: parks where
// the near layout's voids are (the same field, so they line up), large bright roof zones (warehouses,
// industry), and a mottle whose finest octave follows the footprint (the grain of unresolved blocks).
// A RATIO with mean ~1 over a city, each octave faded out before it aliases.
vec3 cityDayFar(vec3 q, vec3 enuX, vec3 enuY, vec3 enuZ, float foot, float lum, float grey) {
    vec2  p2;
    ivec2 dAnc;
    int   f;
    vec3  rel, aup;
    cityFrame(q, enuX, enuY, enuZ, p2, dAnc, f, rel, aup);
    float dens = smoothstep(0.004, 0.12, lum);
    // Octave weight: full while the cell spans > 2 pixels, gone at 1.
    #define CDF_W(cell) (1.0 - smoothstep(1.0, 2.0, foot * 2.0 / (cell)))
    float wPark = CDF_W(1024.0);
    float park  = (1.0 - smoothstep(-0.65, -0.25, cityValue2(p2, dAnc, 1024.0, 4441 + f))) * wPark;
    float wInd  = CDF_W(2048.0);
    float ind   = smoothstep(0.35, 0.6, cityValue2(p2, dAnc, 2048.0, 5881 + f)) * mix(0.4, 1.0, dens) * wInd;
    // Mottle: 4-km .. 512-m octaves, then two levels at the footprint (64 m x 2^k, cross-faded).
    float m = 0.20 * cityValue2(p2, dAnc, 4096.0, 5903 + f) * CDF_W(4096.0)
            + 0.20 * cityValue2(p2, dAnc, 2048.0, 5907 + f) * wInd
            + 0.18 * cityValue2(p2, dAnc, 1024.0, 5911 + f) * wPark
            + 0.16 * cityValue2(p2, dAnc, 512.0, 5913 + f) * CDF_W(512.0);
    float lk  = clamp(log2(max(foot, 32.0) * 3.0 / 64.0), 0.0, 5.0);
    float k0  = floor(lk), kf = lk - k0;
    float c0  = 64.0 * exp2(k0);
    float g0  = cityValue2(p2, dAnc, c0, 5921 + f + int(k0));
    float g1  = cityValue2(p2, dAnc, c0 * 2.0, 5921 + f + int(k0) + 1);
    m += 0.22 * mix(g0, g1, kf) * CDF_W(c0);
    #undef CDF_W
    float bright = exp(m) / 1.03;                                      // E[exp(m)] ~ 1.03
    vec3  parkR  = vec3(0.42, 0.58, 0.36);                             // lawn and trees against the city grey (darker: 2026-09-30)
    vec3  indR   = vec3(1.55, 1.55, 1.50);                             // large flat roofs
    vec3  r      = mix(mix(vec3(1.0), indR, ind), parkR, park) * bright;
    // Divide by the pattern's expected mean (park share ~0.18, industrial ~0.08 at full density).
    vec3  meanR  = 1.0 + 0.18 * wPark * (parkR - 1.0) + 0.08 * mix(0.4, 1.0, dens) * wInd * (indR - 1.0);
    return r / mix(meanR, vec3(dot(meanR, vec3(0.2126, 0.7152, 0.0722))), clamp(grey, 0.0, 1.0));   // see cityDayAlbedo
}

// ── Day: the same layout as albedo (cities phase 2) ────────────────────────────────────────────
// Box-filter overlap of the interval [-w/2, w/2] with a box of width F centred at x: the exact
// coverage of a stripe (a street) by a pixel, continuous at any footprint.
float cityBoxCover(float x, float w, float F) {
    F = max(F, 1e-4);
    return max(0.0, min(x + 0.5 * F, 0.5 * w) - max(x - 0.5 * F, -0.5 * w)) / F;
}

// Roof palette by style share (2026-09-30): rm = (terracotta, light flat, blue-green metal, slate) shares,
// the rest the generic mix below. Terracotta varies per roof in hue.
const vec3 kRoofTerra = vec3(0.26, 0.15, 0.10), kRoofLight = vec3(0.40, 0.37, 0.31);
const vec3 kRoofBlue  = vec3(0.09, 0.16, 0.21), kRoofSlate = vec3(0.065, 0.07, 0.08);
vec3 cityRoof(float h, float warm);
vec3 cityRoofMean(float warm);
vec3 cityRoofS(float h, vec4 rm) {
    float a = rm.x;
    if (h < a) return kRoofTerra * mix(0.85, 1.2, fract(h * 37.0));
    a += rm.y; if (h < a) return kRoofLight * mix(0.85, 1.1, fract(h * 29.0));
    a += rm.z; if (h < a) return mix(kRoofBlue, vec3(0.08, 0.17, 0.12), step(0.6, fract(h * 23.0)));
    a += rm.w; if (h < a) return kRoofSlate;
    return cityRoof((h - a) / max(1.0 - a, 1e-3), 0.0);
}
vec3 cityRoofSMean(vec4 rm) {
    float rest = max(1.0 - rm.x - rm.y - rm.z - rm.w, 0.0);
    return rm.x * kRoofTerra * 1.025 + rm.y * kRoofLight * 0.975 + rm.z * (0.6 * kRoofBlue + 0.4 * vec3(0.08, 0.17, 0.12))
         + rm.w * kRoofSlate + rest * cityRoofMean(0.0);
}
// Roof palette (linear albedo), in the order of the hash thresholds below.
vec3 cityRoof(float h, float warm) {
    if (h < 0.24) return vec3(0.19, 0.19, 0.185);                      // concrete / gravel
    if (h < 0.42) return vec3(0.09, 0.09, 0.10);                       // dark membrane / tar
    if (h < 0.52) return vec3(0.45, 0.45, 0.43);                       // white / cool roof
    if (h < 0.52 + 0.2 * warm) return vec3(0.26, 0.15, 0.10);          // terracotta (muted)
    if (h < 0.84) return vec3(0.13, 0.11, 0.09);                       // shingle
    return vec3(0.30, 0.31, 0.33);                                     // metal
}
vec3 cityRoofMean(float warm) {
    return 0.24 * vec3(0.19, 0.19, 0.185) + 0.18 * vec3(0.09, 0.09, 0.10) + 0.10 * vec3(0.45, 0.45, 0.43)
         + 0.2 * warm * vec3(0.26, 0.15, 0.10) + (0.32 - 0.2 * warm) * vec3(0.13, 0.11, 0.09)
         + 0.16 * vec3(0.30, 0.31, 0.33);
}
// A field block's crop (the farm palette, farmCrop, declared below).
vec3 farmCrop(float h, float green);
vec3 farmCropMean(float green);

// One grid's day albedo and its expected mean (the caller cross-fades two grids at a border and takes
// the ratio). Streets are asphalt (arterials wider); each base block is split into 2-4 lots per side
// (large commercial buildings along the arterials), each a roof of its own size and offset in a yard
// (lawn, paved or bare) under individual tree crowns; the voids are parks; at low density many blocks
// are fields. Every part is box-filtered to the footprint and replaced by its expected value once it
// cannot be resolved. (The first cut — equal lots, centred square roofs, grey yards, no trees — read as
// a board game; value-noise canopy repeated visibly.)
void cityDayGrid(CityGrid g, CityLayout L, float foot, float warm, out vec3 albO, out vec3 meanO) {
    vec2  u = g.u;
    float Fu = foot / g.sp;                                  // footprint in base units
    const vec3 kAsphalt = vec3(0.065, 0.065, 0.07);
    float wRes = 12.0 / g.sp, wArt = 24.0 / g.sp;
    // Street coverage, both directions.
    float cov[2];
    for (int d = 0; d < 2; ++d) {
        float x = u[d], n0 = floor(x + 0.5), c = 0.0;
        int   salt = d == 0 ? g.saltX : g.saltY;
        for (int j = -1; j <= 1; ++j) {
            float ni = n0 + float(j);
            int   k  = cityLineKind(ni, L.keepE, L.keepO * (d == 0 ? g.oddX : g.oddY), g.artN, salt);
            if (k == 0) continue;
            c = max(c, cityBoxCover(x - ni, k == 2 ? wArt : wRes, Fu));
        }
        cov[d] = c;
    }
    float road = 1.0 - (1.0 - cov[0]) * (1.0 - cov[1]);
    float fr1 = wArt / g.artN + (1.0 - 1.0 / g.artN) * 0.5 * (L.keepE + L.keepO) * wRes;
    float roadMean = 1.0 - (1.0 - fr1) * (1.0 - fr1);

    float dens  = L.dens;
    // Lots: per base block 2-4 per side (each axis its own); along the arterials often 1-2 (large).
    vec2  bi   = floor(u + 0.5 * vec2(wRes));                  // base block (offset past the street)
    vec3  bh   = tdRand3(ivec3(ivec2(bi), 7337 + L.f)) * 0.5 + 0.5;
    vec2  artD = abs(bi + 0.5 - g.artN * floor((bi + 0.5) / g.artN + 0.5));   // blocks to the nearest arterial
    float pBig = (min(artD.x, artD.y) < 1.0 ? mix(0.35, 0.8, dens) : 0.06 * dens) * g.bigM;
    bool  big  = bh.z < pBig;
    // Block shapes by style (2026-09-30): a PERIMETER block (European courtyard block: one building
    // around the block edge, a court inside) or SLAB rows (post-Soviet microdistricts: long parallel
    // slabs in open ground), in the denser parts; else lots.
    // By DISTRICT (whole neighbourhoods of courtyard blocks or of slabs; scattered single rings read as
    // picture frames), one block in six an exception.
    float bs    = tdRand3(ivec3(ivec2(bi), 7339 + L.f)).x * 0.5 + 0.5;
    float pPer  = big ? 0.0 : g.perimP * smoothstep(0.25, 0.75, dens);
    float pSlab = big ? 0.0 : g.slabP * smoothstep(0.15, 0.6, dens);
    int   bMode = L.distH < pPer ? 1 : (L.distH < pPer + pSlab ? 2 : 0);
    if (bs < 0.16) bMode = 0;
    float lb    = g.lots;
    vec2  nLot = big ? vec2(1.0 + floor(bh.x * 1.99), 1.0 + floor(bh.y * 1.99))
                     : vec2(lb + floor(bh.x * 2.99), lb + floor(bh.y * 2.99));
    if (bMode != 0) nLot = vec2(1.0);
    vec2  lu   = (u - bi) * nLot;
    vec2  li   = floor(lu), lf = lu - li;
    vec3  lh   = tdRand3(ivec3(ivec2(bi * 4.0 + li), 7331 + L.f)) * 0.5 + 0.5;
    vec3  lh2  = tdRand3(ivec3(ivec2(bi * 4.0 + li), 7333 + L.f)) * 0.5 + 0.5;
    float mBase = big ? 0.06 : mix(0.30, 0.12, dens);
    vec2  mar  = mBase + vec2(0.12, 0.12) * vec2(lh.y, lh2.x) * (big ? 0.3 : 1.0);
    vec2  off  = (vec2(lh2.y, lh.z) - 0.5) * 0.2 * (1.0 - 2.0 * mar);
    vec2  Fl   = Fu * nLot;                                     // footprint in lot units
    float roofCov = cityBoxCover(lf.x - 0.5 - off.x, 1.0 - 2.0 * mar.x, Fl.x)
                  * cityBoxCover(lf.y - 0.5 - off.y, 1.0 - 2.0 * mar.y, Fl.y);
    if (bMode == 1) {
        // A ring of building ~14 m deep inside a 4% setback; the court is paved or green.
        float dep = clamp(14.0 / g.sp, 0.08, 0.3);
        float outer = cityBoxCover(lf.x - 0.5, 0.92, Fl.x) * cityBoxCover(lf.y - 0.5, 0.92, Fl.y);
        float inner = cityBoxCover(lf.x - 0.5, 0.92 - 2.0 * dep, Fl.x) * cityBoxCover(lf.y - 0.5, 0.92 - 2.0 * dep, Fl.y);
        roofCov = max(outer - inner, 0.0);
    } else if (bMode == 2) {
        // 2-3 slabs ~14 m thick along the block's longer side, 80% of its length.
        float ns = 2.0 + floor(bh.x * 1.99);
        float th = clamp(14.0 / g.sp, 0.04, 0.3);
        float xs = lf.x * ns;
        roofCov = cityBoxCover((fract(xs) - 0.5) / ns, th, Fl.x) * cityBoxCover(lf.y - 0.5, 0.8, Fl.y);
    }
    // Large buildings are flat commercial roofs (concrete, membrane, white, metal): never terracotta.
    vec4  rmS   = L.roof * vec4(mix(0.4, 1.6, warm), 1.0, 1.0, 1.0);
    vec3  roofC = big ? cityRoof(lh.x < 0.5 ? lh.x * 1.04 : 0.84 + 0.16 * lh.x, 0.0) : cityRoofS(lh.x, rmS);
    vec3  lawn = vec3(0.065, 0.095, 0.042), paved = vec3(0.15, 0.15, 0.14);
    // Bare ground: grey-brown, redder in the tropics' laterite (style grnd.x).
    vec3  bare = mix(vec3(0.19, 0.15, 0.11), vec3(0.24, 0.13, 0.08), clamp(L.grnd.x, 0.0, 1.0));
    float pPaved = clamp(mix(0.1, 0.5, dens) + L.grnd.z, 0.0, 0.8), pBare = clamp(L.grnd.y, 0.0, 0.9 - pPaved);
    vec3  yard = (lh2.z < pPaved) ? paved : (lh2.z < pPaved + pBare ? bare : lawn);
    vec3  yardMean = pPaved * paved + pBare * bare + (1.0 - pPaved - pBare) * lawn;
    // Trees: individual crowns (a jittered tree per 8-m cell, radius 2.5-6.5 m, each its own shade,
    // darker toward its edge), clustered by a 64-m field. Expected cover past a ~4-m footprint.
    vec3  treeC = vec3(0.035, 0.06, 0.025);
    float pTree = clamp(mix(0.55, 0.22, dens) * L.grnd.w, 0.0, 0.95);
    float tFrac = clamp(pTree * 0.95, 0.0, 1.0);
    float tTree = smoothstep(3.0, 8.0, foot);
    float canopy = tFrac;
    vec3  crownC = treeC;
    if (tTree < 1.0) {
        float clus = smoothstep(-0.45, 0.35, cityValue2(L.p2, L.dAnc, 64.0, 9155 + L.f)) * 1.6;
        vec2  tc = L.p2 / 8.0;
        vec2  ti = floor(tc);
        float cv = 0.0, shade = 0.0;
        for (int k = 0; k < 9; ++k) {
            ivec2 o = ivec2(k % 3 - 1, k / 3 - 1);
            vec3  r = tdRand3(ivec3(L.dAnc * 512 + ivec2(ti) + o, 9151 + L.f));
            vec3  r2 = tdRand3(ivec3(L.dAnc * 512 + ivec2(ti) + o, 9153 + L.f)) * 0.5 + 0.5;
            if (r2.x > pTree * clus) continue;
            vec2  pp  = (ti + vec2(o) + 0.5 + 0.45 * r.xy) * 8.0;
            float rad = 2.5 + 4.0 * r2.y;
            float d   = length(L.p2 - pp);
            float c   = clamp((rad - d) / max(foot, 0.3) + 0.5, 0.0, 1.0);
            if (c > cv) { cv = c; shade = (0.7 + 0.6 * r2.z) * (0.72 + 0.28 * sqrt(max(0.0, 1.0 - (d / rad) * (d / rad)))); }
        }
        canopy = mix(cv, tFrac, tTree);
        crownC = mix(treeC * shade, treeC, tTree);
    }
    float roofShareS = (1.0 - 2.0 * (mix(0.30, 0.12, dens) + 0.06));
    float roofShareB = (1.0 - 2.0 * (0.06 + 0.018));
    float roofShare  = mix(roofShareS * roofShareS, roofShareB * roofShareB, 0.25 * dens);
    {   // the block shapes' shares (their mean coverage: a ring ~0.57, slabs ~2.5 x the thickness x 0.8)
        float dep = clamp(14.0 / g.sp, 0.08, 0.3), th = clamp(14.0 / g.sp, 0.04, 0.3);
        float cPer = 0.8464 - (0.92 - 2.0 * dep) * (0.92 - 2.0 * dep), cSlab = 2.5 * th * 0.8;
        float qPer = g.perimP * smoothstep(0.25, 0.75, dens), qSlab = g.slabP * smoothstep(0.15, 0.6, dens);
        roofShare = mix(roofShare, cPer, qPer) * (1.0 - qSlab) + cSlab * qSlab;
    }
    vec3  roofMean   = mix(cityRoofSMean(L.roof * vec4(1.0, 1.0, 1.0, 1.0)), cityRoofMean(0.0), 0.08 * dens);
    vec3  groundMean = mix(yardMean, treeC, tFrac);
    vec3  lotMean    = mix(groundMean, roofMean, roofShare);
    float tLot = smoothstep(0.25, 0.6, max(Fl.x, Fl.y));
    vec3  ground = mix(yard, crownC, canopy);
    vec3  lot  = mix(mix(ground, roofC, roofCov), lotMean, tLot);
    // Rooftop PV (gCityPvK): commercial flat roofs mostly carry rows of tilted panels (~2.2-m pitch) over
    // most of the roof; houses one array on part of the roof (one slope), off-centre. Per lot by hash, so
    // the density shows as some roofs dark and some not; unresolved, its expectation (kCityPvMean x K).
    if (gCityPvK > 0.0) {
        vec3  ph   = tdRand3(ivec3(ivec2(bi * 4.0 + li), 7351 + L.f)) * 0.5 + 0.5;
        float pLot = gCityPvK * (big || bMode != 0 ? 0.9 : 0.6);
        float pv   = 0.0;
        if (ph.x < pLot) {
            vec2  lotM = vec2(g.sp) / nLot;                       // the lot's size (m)
            vec2  rW   = 1.0 - 2.0 * mar;                         // the roof's size (lot units)
            if (big || bMode != 0) {
                float rows = solarPulseCover(lf.y * lotM.y, 0.5 * Fl.y * lotM.y, 2.2, 1.3);
                pv = roofCov * rows * cityBoxCover(lf.x - 0.5 - off.x, 0.85 * rW.x, Fl.x)
                               * cityBoxCover(lf.y - 0.5 - off.y, 0.85 * rW.y, Fl.y) / max(roofCov, 1e-3);
                pv = min(pv, roofCov);
            } else {
                float side = ph.y < 0.5 ? -1.0 : 1.0;             // which slope of the roof
                float w    = rW.y * (0.35 + 0.15 * ph.z);
                pv = cityBoxCover(lf.x - 0.5 - off.x, 0.75 * rW.x, Fl.x)
                   * cityBoxCover(lf.y - 0.5 - off.y - side * 0.25 * rW.y, w, Fl.y);
                pv = min(pv, roofCov);
            }
            gCityPvJit = ph.yz * 2.0 - 1.0;
        }
        float pvMean = kCityPvMean * gCityPvK;
        gCityPvRes = 1.0 - tLot;
        gCityPvCov = mix(pv, pvMean, tLot);
    }
    // Field blocks (low density): a crop, its own shade per block.
    float pField = cityFieldP(dens);
    vec3  fieldM = farmCropMean(0.5);
    if (pField > 0.0) {
        float fh = tdRand3(ivec3(ivec2(bi), 919 + L.f)).x * 0.5 + 0.5;
        if (fh < pField)
            lot = mix(farmCrop(tdRand3(ivec3(ivec2(bi), 923 + L.f)).y * 0.5 + 0.5, 0.5), lotMean, 0.0);
        lot = mix(lot, mix(lotMean, fieldM, pField), smoothstep(0.35, 0.7, Fu));
    }
    lotMean = mix(lotMean, fieldM, pField);
    // Parks where the voids are: lawn and trees.
    float park  = 1.0 - smoothstep(-0.65, -0.25, L.voidN);
    vec3  parkC = mix(lawn, crownC, mix(canopy, tFrac, tLot));
    vec3  parkM = mix(lawn, treeC, tFrac);
    lot = mix(lot, parkC, park);
    vec3  lotAvg = mix(lotMean, parkM, park);
    // Street trees overhang the residential streets a little (not arterials).
    vec3  alb  = mix(lot, kAsphalt, road * (1.0 - 0.35 * canopy * (1.0 - dens)));
    vec3  mean = mix(lotAvg, kAsphalt, roadMean * (1.0 - 0.35 * tFrac * (1.0 - dens)));
    // Past the street spacing everything is its mean: ratio exactly 1.
    float coarse = mix(2.0, 1.0, L.keepO / max(L.keepE, 1e-3));
    float tU = smoothstep(0.35 * coarse, 0.7 * coarse, Fu);
    albO  = mix(alb, mean, tU);
    meanO = mean;
    if (gCityPvK > 0.0) {
        gCityPvCov = mix(gCityPvCov * (1.0 - road), kCityPvMean * gCityPvK, tU);
        gCityPvRes *= 1.0 - tU;
    }
}

// The day albedo at the layout as a RATIO to the pattern's own mean (so it multiplies the day map and
// converges to exactly it as the footprint grows: a seamless hand-off, orbit unchanged).
// The day map's sea blue (2026-11-03, issue_20261030_204632): blue over luminance (linear), 0 on green or grey land
// and snow, 1 on open sea (0.5-1.7 there). Its 5-km texels paint narrow fjords and the slopes round them sea blue.
float daySeaBlue(vec3 c) {
    float lum = dot(c, vec3(0.2126, 0.7152, 0.0722));
    return smoothstep(0.12, 0.30, (c.b - 0.5 * (c.r + c.g)) / max(lum, 0.02));
}

// Ground at the sea's level (h0, the march's own height) that the coastline calls land but the day map paints as
// sea: the DEM's sea and the photo agree against the coastline (the sub-texel fringe of narrow fjords the water map's
// bake cannot dunk). The user: "dunk the blue terrain". It is already flat at the sea's level: drawn as the sea.
// Green deltas and polders at 0 m stay land, and so does any flat coast (hM3 below).
bool seaLevelDayDunk(float h0, float hM3, vec3 q, vec3 enuX, vec3 enuY, vec3 enuZ) {
    // Only amid relief (hM3, the DEM ~20 km mean, above 150 m: a fjord, a sound between mountains). A flat coast
    // at the sea byte (Zandvoort, the polders, deltas) has a sea-blue day map along its shore too: it stays land.
    if (h0 > 0.5 || hM3 < 150.0) return false;
    vec3 pE = q.x * enuX + q.y * enuY + (R_EARTH + q.z) * enuZ;
    return daySeaBlue(textureLod(earthDayTex, posToUV(pE), 0.0).rgb) > 0.5;
}

vec3 cityDayAlbedo(CityLayout L, float foot, float grey) {
    // Terracotta varies by a 4-km value noise around the style's share (continuous across region borders).
    float warm = smoothstep(-0.6, 0.6, cityValue2(L.p2, L.dAnc, 4096.0, 8123 + L.f));
    vec3  a1, m1;
    cityDayGrid(L.g, L, foot, warm, a1, m1);
    // Where two different grids meet, a road runs along the border (surfaces cannot cross-fade: an
    // 80-m blend of two street grids read as a ghosted double exposure; the night's lights can).
    if (L.differ) {
        float road = cityBoxCover(L.db, 14.0, foot) * (1.0 - smoothstep(0.4 * cloud.cityLod.y, cloud.cityLod.y, foot));
        a1 = mix(a1, vec3(0.065, 0.065, 0.07), road);
    }
    // grey: the share of the caller's base that was turned to the map's brightness. There the pattern keeps
    // its own colours (a ratio to its mean's LUMINANCE): per channel, the lawn-green mean turned neutral
    // asphalt magenta on the grey base (purple streets, 2026-09-30). Where the base keeps the map's hue,
    // per channel, so it converges to exactly the map.
    float lm = dot(m1, vec3(0.2126, 0.7152, 0.0722));
    return a1 / max(mix(m1, vec3(lm), clamp(grey, 0.0, 1.0)), vec3(1e-3));
}

// Beaches (terrain v2 P3 follow-up): sand along LOW, GENTLE shores, 40-140 m wide, varying along the
// coast. The shoreline is the height function's own (the water map filtered by hand near the observer
// as tdDemAt does, plus the coves of tdShoreOffset), so the sand meets the water exactly. h = the ground
// height (DEM part), nUp = its up-facing. out dLand = metres inland from the waterline.
// Signed distance to the height function's own shoreline (m, > 0 in water), 1e9 = not near a baked shore.
// The water map filtered by hand near the observer (as tdDemAt does) plus tdShoreOffset's coves.
#if !defined(SKY_LITE) && !defined(SKY_ENV)
float gShoreSurgeShift = 0.0;   // how far the last shoreSignedDist's shore was moved inland by a storm surge (m)
#endif
float gSurfOpen = 1.0;          // 0 .. 1: how squarely the swell runs onto the shore last found from the sea (shoreSignedDist)
float shoreSignedDist(vec3 q, vec3 enuX, vec3 enuY, vec3 enuZ, vec2 uv, out vec2 wm) {
#if defined(TD_CLIPMAP) && defined(TD_STREAM)
    // The streamed coast is not the water map's (tdSurfAt): the distance to it from the ground round the point, eight
    // bearings at three distances, the nearest that lies on the other side; 1e9 = none within 150 m, or a lake.
    wm = textureLod(earthSpecTex, uv, 0.0).rg;
    gShoreSurgeShift = 0.0;
    if (wm.r <= 0.0 || wm.r >= 1.0 || wm.g < 14.5 / 255.0 || wm.g > 15.5 / 255.0) return 1e9;
    float hS = tsGround(earthElevTex, earthSpecTex, q, enuX, enuY, enuZ, 1.0);
    if (hS > 12.0) return 1e9;
    // (One level holds the point and all of its neighbours: plain lookups in the anchor's plane.)
    vec3  offS = tdSphereOffset(q);
    vec2  dS   = tcPlane(offS.x * enuX + offS.y * enuY + offS.z * enuZ);
    float fadeS;
    int   jS   = tcLevelAt(dS + mix(vec2(-150.0), vec2(150.0), greaterThan(dS, vec2(0.0))), 1.0, fadeS);
    if (jS >= kTcLevels) return 1e9;
    float best = 1e9;
    uint  met  = 0u;                                                      // the samples on the other side
    [[dont_unroll]] for (int i = 0; i < 24; ++i) {
        float r = 150.0 / float(1 << (2 * (i >> 3)));                     // 150, 37.5, 9.4 m
        float a = 0.7853982 * (float(i & 7) + 0.33 * float(i >> 3));
        float hN = tcHeightAt(jS, dS + r * vec2(cos(a), sin(a)));
        if ((hN > 0.0) == (hS > 0.0)) continue;
        met |= 1u << i;
        if (hS > 0.0) best = min(best, r * clamp(hS / max(hS + abs(hN), 1e-3), 0.1, 1.0));
    }
    if (hS > 0.0) return best > 1e8 ? 1e9 : -best;
    if (met == 0u) return 1e9;
    // THE SEA'S SIDE. Where the swell comes from: the open side of the water map over ~30 km, and the belt's wind (the westerlies, the trades).
    gSurfOpen = 0.0;
    vec3  upE = normalize(q.x * enuX + q.y * enuY + (R_EARTH + q.z) * enuZ);
    vec3  eaE = normalize(vec3(-upE.y, upE.x, 0.0) + vec3(1e-7, 0.0, 0.0)), noE = cross(upE, eaE);
    float cL  = max(sqrt(1.0 - upE.z * upE.z), 0.05), aL = abs(upE.z);
    vec2  du  = vec2(15000.0 / (2.0 * PI * R_EARTH * cL), 0.0), dv = vec2(0.0, 15000.0 / (PI * R_EARTH));
    vec2  g   = vec2(textureLod(earthSpecTex, uv + du, 2.5).r - textureLod(earthSpecTex, uv - du, 2.5).r,
                     textureLod(earthSpecTex, uv - dv, 2.5).r - textureLod(earthSpecTex, uv + dv, 2.5).r);
    g = 1.3 * g / max(length(g), 0.12);
    g.x += 0.5 * (1.0 - smoothstep(0.35, 0.45, aL) - smoothstep(0.42, 0.6, aL) * (1.0 - smoothstep(0.87, 0.94, aL)));
    vec3  fE  = g.x * eaE + g.y * noE;
    vec2  fr  = vec2(dot(fE, tcAxE.xyz), dot(fE, tcAxN.xyz));
    fr /= max(length(fr), 1e-3);
    // The shore on the nearest ring that meets it, looked for along the bearing (halved, then interpolated). Not by the two heights at its
    // ends: the sea is a metre deep and the land tens of metres high, so half of the sea within reach read 15 m whatever its distance
    // (31 to 116 m at Nuuk), and the breakers there were the contours of their own noise: loops and crosses in open water
    // (issue_20261229_190028).
    int   ring = (met & 0xFF0000u) != 0u ? 2 : (met & 0xFF00u) != 0u ? 1 : 0;
    uint  hits = (met >> uint(8 * ring)) & 255u, all8 = (met | (met >> 8) | (met >> 16)) & 255u;
    bool  narrow = ((all8 >> 4) & all8 & 15u) != 0u;                      // land on opposite bearings: no swell gets in
    float r8 = 150.0 / float(1 << (2 * ring));
    vec2  toS = vec2(0.0);
    [[dont_unroll]] for (int i = 0; i < 8; ++i) {
        if ((hits >> i & 1u) == 0u) continue;
        float a = 0.7853982 * (float(i) + 0.33 * float(ring));
        vec2  b = vec2(cos(a), sin(a));
        float r0 = 0.0, r1 = r8, h0 = hS, h1 = 1e3;
        // (To 0.6, 2.3 and 5 m; 9 m on the far ring where no breaker can stand: the waves' damping alone reads it.)
        int   nH = ring > 0 ? 4 : narrow || dot(b, fr) > 0.3 ? 4 : 5;
        [[dont_unroll]] for (int k = 0; k < nH; ++k) {
            float rm = 0.5 * (r0 + r1), hm = tcHeightAt(jS, dS + rm * b);
            if (hm > 0.0) { r1 = rm; h1 = hm; }
            else          { r0 = rm; h0 = hm; }
        }
        if (h1 > 999.0) h1 = tcHeightAt(jS, dS + r8 * b);
        float d = mix(r0, r1, clamp(h0 / min(h0 - h1, -1e-3), 0.0, 1.0));
        best = min(best, d);
        d = max(d, 2.0);
        toS += b / (d * d * d);
    }
    // How squarely the swell runs onto it, and whether land upwind takes it away (four points out to 5 km, the direction wandering
    // over ~250 m so that a shelter has no straight edge).
    float open = narrow || best > 100.0 ? 0.0 : smoothstep(0.05, 0.55, -dot(toS, fr) / max(length(toS), 1e-12));
    if (open > 0.0) {
        vec3  rel = cloud.terrainAnchorRel.xyz + offS.x * enuX + offS.y * enuY + offS.z * enuZ;
        float an  = 0.35 * tdNoised(rel / 256.0, ivec3(cloud.terrainAnchorCell.xyz) * 8 + ivec3(577, 91, 233)).x;
        vec2  fw  = fr * cos(an) + vec2(-fr.y, fr.x) * sin(an);
        const vec2 kReach[4] = vec2[4](vec2(300.0, 1.0), vec2(800.0, 0.95), vec2(2000.0, 0.8), vec2(5000.0, 0.5));
        [[dont_unroll]] for (int k = 0; k < 4 && open > 0.0; ++k) {
            vec2  pf = dS + kReach[k].x * fw;
            float fdF;
            int   jF = tcLevelAt(pf, 0.05 * kReach[k].x, fdF);
            if (jF < kTcLevels && tcHeightAt(jF, pf) > 0.0) open *= 1.0 - kReach[k].y;
        }
    }
    gSurfOpen = open;
    return best;
#else
    if (tdExactNear(q)) {
        ivec2 wsz = textureSize(earthSpecTex, 0);
        vec2  tw  = uv * vec2(wsz) - 0.5;
        vec2  fl  = floor(tw), fr = tw - fl;
        int   x0  = ((int(fl.x) % wsz.x) + wsz.x) % wsz.x, x1 = (x0 + 1) % wsz.x;
        int   y0  = clamp(int(fl.y), 0, wsz.y - 1), y1 = clamp(int(fl.y) + 1, 0, wsz.y - 1);
        wm = mix(mix(texelFetch(earthSpecTex, ivec2(x0, y0), 0).rg, texelFetch(earthSpecTex, ivec2(x1, y0), 0).rg, fr.x),
                 mix(texelFetch(earthSpecTex, ivec2(x0, y1), 0).rg, texelFetch(earthSpecTex, ivec2(x1, y1), 0).rg, fr.x), fr.y);
    } else {
        wm = textureLod(earthSpecTex, uv, 0.0).rg;
    }
    float cK = 0.0;
#if !defined(SKY_LITE) && !defined(SKY_ENV)
    if (cloud.coastInfo.x > 0.5) {   // a coast patch's shore (terrain_detail.glsl tdCoastPatch, as tdDemAt)
        int   cI;
        vec2  cP;
        float cD = tdCoastPatch(q, cK, cI, cP);
        wm = tdCoastWm(wm, cK, cD);
    }
#endif
    if (wm.g < 14.5 / 255.0) return 1e9;
    float d = (wm.r - 0.5) * 2.0 * kShoreSdfMaxM;
#if !defined(SKY_LITE) && !defined(SKY_ENV)
    gShoreSurgeShift = 0.0;
    if (cloud.surgeInfo.x > 0.5 && wm.g < 15.5 / 255.0) {   // a storm surge moved the sea's shore (tdDemAt's rule)
        float sDs, hD = max(0.0, textureLod(earthElevTex, uv, 0.0).r * kElevRange - kElevOffset);
        if (tdSurgeAt(earthElevTex, q, enuX, enuY, enuZ, uv, hD, sDs) > 0.0) {
            d  += sDs;
            wm.r += sDs * (0.5 / kShoreSdfMaxM);
            gShoreSurgeShift = sDs;
        }
    }
#endif
    if (d < -1500.0 || d > 1500.0) return 1e9;
    return d + tdShoreOffset(q, enuX, enuY, enuZ, wm) * (1.0 - 0.7 * cK);
#endif
}

float beachAt(vec3 q, vec3 enuX, vec3 enuY, vec3 enuZ, vec2 uv, float h, float nUp, out float dLand) {
    dLand = 1e9;
    if (!tdEnabled()) return 0.0;
    vec2  wm;
    float d = shoreSignedDist(q, enuX, enuY, enuZ, uv, wm);
    if (d > 1e8) return 0.0;
    if (d > 0.0) return 0.0;
    dLand = -d;
    float level = max(0.0, wm.g * kElevRange - kElevOffset);
    // Width varies along the coast (a 600-m value noise on the anchored lattice).
    vec3  offS = tdSphereOffset(q);
    vec3  rel  = cloud.terrainAnchorRel.xyz + offS.x * enuX + offS.y * enuY + offS.z * enuZ;
    float wn   = tdNoised(rel / 512.0, ivec3(cloud.terrainAnchorCell.xyz) * 4 + ivec3(911, 377, 53)).x;
    float width = 40.0 + 100.0 * (wn * 0.5 + 0.5);
    float b = 1.0 - smoothstep(0.6 * width, width, dLand);
    b *= 1.0 - smoothstep(3.0, 9.0, h - level);       // low: a beach, not a cliff top
    b *= smoothstep(0.93, 0.985, nUp);                  // gentle
#if !defined(SKY_LITE) && !defined(SKY_ENV)
    b *= 1.0 - smoothstep(30.0, 150.0, gShoreSurgeShift);  // a storm surge's flood line is not a beach
#endif
    return b;
}

// ── Farmland (cities phase 2 follow-up, the user: rural areas should be more farmy) ──────────────
// Fields as a RATIO to their own expected mean x the day map, like the city albedo (seamless, orbit
// unchanged). Two regional styles: a surveyed GRID (the Americas: 1024-m sections split into 1-4 fields,
// gravel roads on the section lines, centre-pivot circles in dry regions) and a PATCHWORK (elsewhere:
// warped Voronoi fields of ~256 m with hedgerows where it is green). The crop palette leans green or
// dry with the day map.
vec3 farmCrop(float h, float green) {
    // green crop, dark green, fallow grass, yellow grain, stubble, bare soil
    float g = 0.25 + 0.35 * green;
    if (h < g * 0.6)  return vec3(0.060, 0.100, 0.035);
    if (h < g)        return vec3(0.040, 0.070, 0.030);
    if (h < g + 0.12) return vec3(0.090, 0.100, 0.050);
    if (h < g + 0.12 + 0.35 * (1.0 - g)) return vec3(0.220, 0.190, 0.090);
    if (h < 0.90)     return vec3(0.260, 0.230, 0.150);
    return vec3(0.130, 0.100, 0.070);
}
vec3 farmCropMean(float green) {
    float g = 0.25 + 0.35 * green;
    float y = 0.35 * (1.0 - g);
    return g * 0.6 * vec3(0.060, 0.100, 0.035) + g * 0.4 * vec3(0.040, 0.070, 0.030) + 0.12 * vec3(0.090, 0.100, 0.050)
         + y * vec3(0.220, 0.190, 0.090) + max(0.90 - g - 0.12 - y, 0.0) * vec3(0.260, 0.230, 0.150)
         + 0.10 * vec3(0.130, 0.100, 0.070);
}

// Review 8 (the user: "most places farm in grids or rows, not Voronoi"): fields are RECTANGLES from a
// recursive split of a block. Each level cuts the current rectangle across one axis at 30-70%, the
// longer axis with probability pLong (high: strips), stopping with probability pStop or below minM. A
// pure function of the block and the node's path, so it is world-fixed. Out: the leaf's hash, size (m),
// position in it (0..1) and distance to its nearest edge (m).
void farmRects(vec2 u, vec2 blockM, float pLong, float pStop, float minM, int salt, ivec2 seed,
               out vec3 leafH, out vec2 leafSz, out vec2 lf, out float edge) {
    vec2 bi = floor(u / blockM);
    vec2 lo = bi * blockM, sz = blockM;
    int  id = 1;
    for (int k = 0; k < 5; ++k) {
        vec3 h = tdRand3(ivec3(ivec2(bi) + seed, salt + id)) * 0.5 + 0.5;
        if (k > 0 && h.z < pStop) break;
        bool splitX = (sz.x > sz.y) == (h.x < pLong);
        if ((splitX ? sz.x : sz.y) < 2.0 * minM) splitX = !splitX;
        float sd = splitX ? sz.x : sz.y;
        if (sd < 2.0 * minM) break;
        float cut = sd * mix(0.3, 0.7, h.y);
        bool  sec = (splitX ? u.x - lo.x : u.y - lo.y) >= cut;
        if (splitX) { if (sec) { lo.x += cut; sz.x -= cut; } else sz.x = cut; }
        else        { if (sec) { lo.y += cut; sz.y -= cut; } else sz.y = cut; }
        id = id * 2 + (sec ? 1 : 0);
    }
    leafH  = tdRand3(ivec3(ivec2(bi) + seed, salt + 7919 + id)) * 0.5 + 0.5;
    leafSz = sz;
    lf     = (u - lo) / sz;
    vec2 dE = min(u - lo, lo + sz - u);
    edge   = min(dE.x, dE.y);
}

// Crop rows along a field's long axis (pitch in metres), mean 1, averaged away past a few metres a pixel.
float farmRows(vec2 lf, vec2 sz, float pitch, float foot) {
    float x = (sz.x > sz.y ? lf.y * sz.y : lf.x * sz.x) / pitch;
    float r = 1.0 - 0.18 * cityBoxCover(fract(x) - 0.5, 0.45, foot / pitch);
    return r / (1.0 - 0.18 * 0.45);
}

// Farmland day albedo (a RATIO to its own expected mean x the day map, like the city albedo) and, out,
// how much of the pixel is open water (flooded paddies: the caller adds a sky reflection and sun glint).
// Styles, chosen per ~130-km area from the region:
//   GRID (the Americas, Australia, some of the steppe): mile sections split into quarters / halves,
//     gravel section roads, centre pivots where it is dry, crop rows;
//   STRIPS (Europe, Africa, the Middle East, dry Asia): blocks of 300-700 m split into long strips and
//     smaller plots, the orientation changing every ~2 km with a track along each change;
//   PADDIES (monsoon Asia where the map is green): 120-260-m blocks of small bunded plots, a share of them
//     flooded (the share varies by region: planting season).
// It replaced a stretched Voronoi patchwork, which from the air read as pentagons, not fields.
#include "solar_parks.glsl"   // solarSiteAt, solarGlint, solarOctDecode

// ── Launch pads (2026-10-19, SatelliteSimLaunches.cpp launchFillPadParams) ───────────────────────────────────────
// The flat parts of the launch sites near the observer (cloud.padQ/U/Aux, the nearest PAD_MAX): graded ground,
// the concrete apron with its expansion joints, the mount's deflector and the scorched concrete around it (Starship)
// or the flame trench (Falcon / other pads), the tower's base, the tank slabs, the access roads with their lamps, a
// landing zone (Falcon pads: a concrete disc with its painted ring and cross, ~2.4 km off), and the tower's and the
// mount's shadows. Everything is an exact box filter of the pixel's ground footprint (the city pattern's
// cityBoxCover, the solar parks' pulse trains), so a pad averages out into its graded patch with the footprint: from
// orbit a pale speck, never a blob. Lamps are Gaussians of the footprint carrying a fixed light (their energy is the
// same at any distance). The towers, masts, mount and tanks stand on it as a mesh (data/satellite_models/pad_*.json:
// the layout must agree), its floodlights and beacons as point sprites. Inside a pad's exclusion radius no city grid,
// glitter, farms or city sprites (main: nightColor is cut to the map's base there; city_sprites.comp).
#if !defined(SKY_ENV) && !defined(SKY_LITE)   // the pad list is in the MAIN observer's frame; not in Planetarium
struct PadGround {
    float excl;   // the city lights' exclusion (0..1)
    float core;   // the graded ground: flat, no natural textures or beaches
    vec4  alb;    // rgb albedo, a its cover (mixed over the day colour)
    vec3  glow;   // ground-level lamps (the night map's units, like cityLights)
    float pool;   // the floodlit share of the ground (x its albedo)
    float shadow; // the tower's and the mount's shadow (0..1)
};
const float kPadTowerV  = -32.0;    // == SatelliteSimLaunches.cpp kPadTowerV
const float kPadLzDistM = 2300.0;   // == kLzDistM (the landing zone's distance; its angle in padAux.w)
float padDisk(vec2 p, vec2 c, float r, float s) {
    float rr = max(r, s);
    return clamp((rr - length(p - c)) / (2.0 * s) + 0.5, 0.0, 1.0) * (r * r) / (rr * rr);
}
float padRect(vec2 p, vec2 c, vec2 hs, vec2 fh) {
    vec2 d = p - c;
    return cityBoxCover(d.x, 2.0 * hs.x, 2.0 * fh.x) * cityBoxCover(d.y, 2.0 * hs.y, 2.0 * fh.y);
}
// A straight strip a -> b of half-width w (roads, the shadows).
float padStrip(vec2 p, vec2 a, vec2 b, float w, float s) {
    vec2  ab = b - a;
    float L  = max(length(ab), 1e-3);
    vec2  e  = ab / L;
    vec2  d  = p - a;
    return cityBoxCover(dot(d, e) - 0.5 * L, L, 2.0 * s) * cityBoxCover(dot(d, vec2(-e.y, e.x)), 2.0 * w, 2.0 * s);
}
// A lamp: a normalised Gaussian of the footprint (sg along / across the view's horizontal direction va).
float padLamp(vec2 p, vec2 c, vec2 va, vec2 sg) {
    vec2  d = p - c;
    float x = dot(d, va), y = dot(d, vec2(-va.y, va.x));
    return exp(-0.5 * (x * x / (sg.x * sg.x) + y * y / (sg.y * sg.y))) / (6.2831853 * sg.x * sg.y);
}
// Lamps every sp metres along the line v = v0 from u = u0 down to u1 (u1 < u0): the nearest few, becoming a line
// of the same mean light where the footprint passes their spacing.
float padLampRow(vec2 p, float u0, float u1, float v0, float sp, vec2 va, vec2 sg) {
    if (p.x > u0 + 4.0 * max(sg.x, sg.y) || p.x < u1 - 4.0 * max(sg.x, sg.y)) return 0.0;
    float sgM = max(sg.x, sg.y);
    float k   = clamp(floor((u0 - p.x) / sp + 0.5), 0.0, floor((u0 - u1) / sp));
    float e   = 0.0;
    for (int j = -1; j <= 1; ++j) {
        float kj = k + float(j);
        if (kj < 0.0 || kj > floor((u0 - u1) / sp)) continue;
        e += padLamp(p, vec2(u0 - kj * sp, v0), va, sg);
    }
    float sgY  = mix(sg.y, sg.x, va.y * va.y);   // the spread across the row (v)
    float line = exp(-0.5 * (p.y - v0) * (p.y - v0) / (sgY * sgY)) / (2.5066283 * sgY * sp)
               * (1.0 - smoothstep(u0, u0 + 2.0 * sgM, p.x)) * smoothstep(u1 - 2.0 * sgM, u1, p.x);
    return mix(e, line, smoothstep(0.3 * sp, 0.6 * sp, sgM));
}

// Smooth value noise (0..1) on a unit lattice: the coast patches' ground colour, the floodlit apron's stains.
float padValueNoise(vec2 x) {
    vec2  i = floor(x), f = x - i;
    f = f * f * (3.0 - 2.0 * f);
    ivec2 c0 = ivec2(i);
    float a = tdRand(ivec3(c0, 7713)), b = tdRand(ivec3(c0 + ivec2(1, 0), 7713));
    float c = tdRand(ivec3(c0 + ivec2(0, 1), 7713)), d = tdRand(ivec3(c0 + ivec2(1, 1), 7713));
    return 0.5 + 0.5 * mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
}

#if !defined(SKY_ENV) && !defined(SKY_LITE)
// Wildfire burn scars (2026-10-24; SatelliteSimWildfire.cpp weatherFillFireParams, cloud.fire*): how burnt the ground at
// q is (0..1) and its share of pale ash, over the nearest FIRE_MAX fires' burnt ellipses with their fingers (the same
// radial factor the front's points stand on, 64 angles, Wildfire.cpp fireFrontRadiusK). The active arc burns at the
// scar's edge; behind it the ground is black with grey-white ash and a few unburnt islands. footM: the pixel's
// footprint (the edge never sharper than it, the islands averaged away past it).
float fireScarAt(vec3 q, float footM, out float ash) {
    ash = 0.0;
    float scar = 0.0;
    int n = min(int(cloud.fireInfo.x + 0.5), FIRE_MAX);
    for (int i = 0; i < n; ++i) {
        vec3  d  = q - cloud.fireC[i].xyz;
        float sm = cloud.fireC[i].w, hw = cloud.fireU[i].w;
        float u  = dot(d, cloud.fireU[i].xyz), v = dot(d, cloud.fireV[i].xyz);
        if (abs(u) > 1.5 * sm + footM || abs(v) > 1.5 * hw + footM) continue;
        vec2  e  = vec2(u / sm, v / hw);
        float r  = length(e);
        float a  = atan(e.y, e.x);
        float x  = (a < 0.0 ? a + 6.2831853 : a) * (64.0 / 6.2831853);
        int   j0 = int(floor(x)) & 63, j1 = (j0 + 1) & 63;
        float k0 = float((cloud.fireK[i * 4 + (j0 >> 4)][(j0 >> 2) & 3] >> uint(8 * (j0 & 3))) & 255u);
        float k1 = float((cloud.fireK[i * 4 + (j1 >> 4)][(j1 >> 2) & 3] >> uint(8 * (j1 & 3))) & 255u);
        float k  = 0.6 + mix(k0, k1, fract(x)) * (0.8 / 255.0);
        float rM = length(vec2(u, v)) / max(r, 1e-4);              // the ellipse's radius at this angle (m)
        float wR = (1.0 / cloud.fireAux[i].y + footM) / max(rM, 1.0);
        float in0 = 1.0 - smoothstep(k - wR, k + wR, r);
        if (in0 <= 0.0) continue;
        float sd = cloud.fireV[i].w;
        float fine = 1.0 - smoothstep(60.0, 400.0, footM);
        float isl  = mix(0.08, smoothstep(0.7, 0.8, padValueNoise(vec2(u, v) / 300.0 + sd)), fine);
        float s    = in0 * cloud.fireAux[i].x * (1.0 - isl);
        if (s > scar) {
            scar = s;
            ash  = mix(0.3, smoothstep(0.5, 0.8, padValueNoise(vec2(u, v) / 110.0 + 1.7 * sd)), fine);
        }
    }
    return scar;
}
#endif

// The floodlights' light on a pad's ground (2026-10-20), relative to the pad's centre: the masts' and the tower's
// floods of SatelliteSimLaunches.cpp padLightsOf (keep in step), each aimed at the centre in a cos^6 lobe, Lambert on
// the ground, 1 / d^2. A uniform floodlit apron read as a pale blank slab at night (the user); now bright under the
// masts' aim and toward the mount, falling off to the apron's corners and dark beyond it.
float padFloodOne(vec2 p, vec3 c) {
    vec3  L = vec3(p, 0.0) - c, A = vec3(0.0, 0.0, 0.0) - c;
    float d2 = dot(L, L) + 900.0;    // (a flood is a bank of lamps metres across)
    float cA = max(dot(L, normalize(A)) * inversesqrt(d2), 0.0);
    float c2 = cA * cA;
    return c2 * c2 * c2 * (c.z * inversesqrt(d2)) / d2;   // (cos^6: cos^3 lit the apron nearly evenly)
}
float padFloodSum(int kind, vec2 p) {
    float e = 0.0;
    if (kind == 2) {
        for (int i = 0; i < 4; ++i)
            e += padFloodOne(p, vec3((i & 1) != 0 ? 105.0 : -105.0, (i & 2) != 0 ? 105.0 : -105.0, 45.0));
        for (int lv = 0; lv < 3; ++lv)
            for (int sd = 0; sd < 2; ++sd)
                e += 0.2 * padFloodOne(p, vec3(sd != 0 ? 7.0 : -7.0, kPadTowerV + 6.5, 40.0 + 40.0 * float(lv)));
    } else {
        float tv = kind == 1 ? -25.0 : -22.0, th = kind == 1 ? 80.0 : 70.0;
        e += padFloodOne(p, vec3(60.0, 60.0, 35.0)) + padFloodOne(p, vec3(60.0, -60.0, 35.0))
           + padFloodOne(p, vec3(-60.0, 55.0, 35.0));
        e += 0.2 * (padFloodOne(p, vec3(5.0, tv + 6.0, 0.4 * th)) + padFloodOne(p, vec3(-5.0, tv + 6.0, 0.75 * th)));
    }
    return e;
}
float padFlood(int kind, vec2 p) { return padFloodSum(kind, p) / max(padFloodSum(kind, vec2(0.0, 1.0)), 1e-12); }

// One pad at the terrain point q (observer ENU from its sea-level point), seen along dir with a pixel of pixAngle at t.
void padGroundOne(int i, vec3 q, vec3 dir, vec3 sunD, float pixAngle, float t, inout PadGround G) {
    vec3  d   = q - cloud.padQ[i].xyz;
    float rEx = cloud.padQ[i].w;
    if (dot(d, d) > rEx * rEx * 1.1 + 2.5e7) return;
    vec3  up  = normalize(cloud.padQ[i].xyz + vec3(0.0, 0.0, R_EARTH));
    vec3  U   = cloud.padU[i].xyz;
    vec3  V   = cross(up, U);
    vec2  p   = vec2(dot(d, U), dot(d, V));
    float r   = length(p);
    if (r > rEx) return;
    G.excl = max(G.excl, 1.0 - smoothstep(0.75 * rEx, rEx, r));
    int   kind = int(cloud.padU[i].w + 0.5);
    // The footprint (half-width) along u and v: the pixel stretched along the horizontal view direction.
    float dz  = dot(dir, up);
    float du  = max(abs(dz), 0.04);
    float fp  = pixAngle * t;
    vec3  dh  = dir - up * dz;
    float dh2 = max(dot(dh, dh), 1e-6);
    vec2  vh  = vec2(dot(dh, U), dot(dh, V));
    vec2  fh  = 0.5 * fp * mix(vec2(1.0), vec2(1.0 / du), vh * vh / dh2);
    float s   = max(fh.x, fh.y);
    vec2  va  = vh / sqrt(dh2);
    vec2  sg  = max(vec2(0.5 * fp / du, 0.5 * fp), vec2(0.2));   // a lamp's head: ~0.4 m, or the footprint
    bool  lz  = cloud.padAux[i].w > 0.5;
    float lzA = (cloud.padAux[i].w - 1.0) * 6.2831853;
    vec2  lzC = kPadLzDistM * vec2(cos(lzA), sin(lzA));
    // Out there only the access road (along -u) and the landing zone with its road.
    if (r > 520.0 + 2.0 * s && abs(p.y) > 40.0 + 2.0 * s && !(lz && length(p - lzC) < 300.0 + 2.0 * s)
        && !(lz && abs(dot(p, vec2(-lzC.y, lzC.x)) / kPadLzDistM) < 40.0 + 2.0 * s)) return;

    const vec3 kGravel = vec3(0.30, 0.28, 0.24), kConcrete = vec3(0.50, 0.49, 0.47), kAsphalt = vec3(0.07, 0.07, 0.075);
    const vec3 kSteel = vec3(0.20, 0.20, 0.21), kPaint = vec3(0.72, 0.72, 0.70);
    vec3  alb = kGravel;
    float cov = 0.0;
    float glow = 0.0, pool = 0.0, shadow = 0.0;
    // Graded ground: an irregular patch around the pad (cleared, compacted sand and gravel; a light tint of the
    // ground, not a paint: from the air a big clean disc read as a blob).
    float rG   = kind == 2 ? 330.0 : 240.0;
    float ang  = atan(p.y, p.x);
    float wob  = 1.0 + 0.10 * sin(3.0 * ang + cloud.padAux[i].y) + 0.06 * sin(5.0 * ang + 1.7 * cloud.padAux[i].y)
                     + 0.12 * pow(abs(cos(2.0 * ang)), 4.0);   // squarer than a disc
    float grad = padDisk(p, vec2(0.0), rG * wob, s);
    cov = 0.55 * grad;
    G.core = max(G.core, 1.0 - smoothstep(rG * wob, rG * wob + 40.0, r));
    // The access road out along -u (to the exclusion edge) with lamps every 40 m.
    float ap   = kind == 2 ? 85.0 : 60.0;
    float road = padStrip(p, vec2(-ap, 0.0), vec2(-rEx, 0.0), 5.0, s);
    alb = mix(alb, kAsphalt, road);
    cov = max(cov, road);
    glow += 60.0 * padLampRow(p, -ap - 20.0, -min(rEx, 2600.0), 8.0, 40.0, va, sg);
    // ... and their light on the road: a lit band along it (the pools of the 40-m spacing, merged).
    pool += 0.35 * exp(-0.5 * (p.y - 4.0) * (p.y - 4.0) / 64.0) * step(p.x, -ap - 10.0) * step(-min(rEx, 2600.0), p.x);
    // The apron: concrete with 10-m expansion joints.
    float apron = padRect(p, vec2(0.0), vec2(ap), fh);
    float joint = 1.0 - solarPulseCover(p.x, fh.x, 10.0, 9.6) * solarPulseCover(p.y, fh.y, 10.0, 9.6);
    // Each 10-m slab its own shade (+-8%) and a weathered mottle (stains, tyre and blast marks), both fading into their
    // mean once the footprint passes them (2026-10-20: a clean slab read as a blank sheet).
    float slabV = 1.0 + 0.08 * tdRand(ivec3(ivec2(floor(p / 10.0)), 991)) * (1.0 - smoothstep(3.0, 10.0, s));
    float mott  = mix(0.82 + 0.36 * padValueNoise(p / 7.0 + float(int(cloud.padAux[i].y) & 255)), 1.0, smoothstep(2.0, 8.0, s));
    vec3  conc  = kConcrete * (1.0 - 0.3 * joint) * slabV * mott;
    alb = mix(alb, conc, apron);
    // The floods: the masts' and the tower's light pooled toward the mount (padFlood), not a uniform sheet.
    float flood = padFlood(kind, p);
    pool += min(flood, 2.2) * apron;
    if (kind == 2) {
        // The mount's deflector (water-cooled steel), the soot around it, the tower's base, the tank farm's slab
        // and its road.
        float scorch = (1.0 - smoothstep(12.0, 48.0, r)) * apron;
        alb = mix(alb, alb * 0.45, scorch);
        alb = mix(alb, kSteel, padRect(p, vec2(0.0), vec2(11.0), fh));
        alb = mix(alb, kConcrete * 0.6, padRect(p, vec2(0.0, kPadTowerV), vec2(9.0), fh));
        float slab = padRect(p, vec2(-225.0, 145.0), vec2(48.0, 42.0), fh);
        alb = mix(alb, kConcrete * 0.95, slab);
        pool += 0.6 * slab * smoothstep(0.0, 0.25, flood);
        float r2 = padStrip(p, vec2(-120.0, 0.0), vec2(-200.0, 105.0), 4.0, s);
        alb = mix(alb, kAsphalt, r2);
        glow += 300.0 * (padLamp(p, vec2(-273.0, 103.0), va, sg) + padLamp(p, vec2(-177.0, 187.0), va, sg));
    } else {
        // The flame trench (a dark channel out along -u) and its deflector, the service structure's base, the tanks'
        // slab and its road.
        float tr = padRect(p, vec2(-55.0, 0.0), vec2(45.0, 7.0), fh);
        alb = mix(alb, vec3(0.035, 0.033, 0.03), tr);
        pool -= 0.8 * tr;
        alb = mix(alb, kSteel, padRect(p, vec2(0.0), vec2(8.0), fh));
        float tv = kind == 1 ? -25.0 : -22.0;
        alb = mix(alb, kConcrete * 0.6, padRect(p, vec2(0.0, tv), vec2(7.0), fh));
        float slab = padRect(p, vec2(-40.0, 112.0), vec2(48.0, 26.0), fh);
        alb = mix(alb, kConcrete * 0.95, slab);
        alb = mix(alb, kAsphalt, padStrip(p, vec2(-62.0, 30.0), vec2(-62.0, 86.0), 4.0, s));
        glow += 250.0 * (padLamp(p, vec2(-88.0, 112.0), va, sg) + padLamp(p, vec2(8.0, 112.0), va, sg));
        if (lz) {
            // The landing zone: graded, a concrete disc (86 m) with a painted ring and cross, its road to the main one.
            vec2  pz = p - lzC;
            float zg = padDisk(pz, vec2(0.0), 140.0, s);
            alb = mix(alb, kGravel, zg);
            cov = max(cov, 0.55 * zg);
            G.core = max(G.core, 1.0 - smoothstep(140.0, 180.0, length(pz)));
            float zc = padDisk(pz, vec2(0.0), 43.0, s);
            alb = mix(alb, kConcrete, zc);
            float ring = max(padDisk(pz, vec2(0.0), 38.5, s) - padDisk(pz, vec2(0.0), 36.0, s), 0.0);
            vec2  pr = vec2(pz.x + pz.y, pz.y - pz.x) * 0.70710678;
            float xmark = max(padRect(pr, vec2(0.0), vec2(22.0, 1.4), fh), padRect(pr, vec2(0.0), vec2(1.4, 22.0), fh));
            alb = mix(alb, kPaint, max(ring, xmark) * zc);
            vec2  ze = lzC / kPadLzDistM;
            float zr = padStrip(p, lzC - ze * 43.0, ze * (ap + 5.0), 4.0, s);   // its road to the pad
            alb = mix(alb, kAsphalt, zr);
            cov = max(cov, zr);
            pool += 0.8 * zc;
        }
    }
    // Shadows on the ground (the Sun's horizontal offset per metre of height): the tower (a lattice: partly through)
    // and the mount.
    float sz = dot(sunD, up);
    if (sz > 0.03) {
        vec2  so = -vec2(dot(sunD, U), dot(sunD, V)) / sz;
        vec2  tb = vec2(0.0, kind == 2 ? kPadTowerV : (kind == 1 ? -25.0 : -22.0));
        float H  = kind == 2 ? 146.0 : (kind == 1 ? 80.0 : 70.0);
        float sh = 0.5 * padStrip(p, tb, tb + so * H, kind == 2 ? 6.0 : 5.0, s);
        if (kind == 2) sh = max(sh, 0.85 * padStrip(p, vec2(0.0), so * 20.0, 10.0, s));
        shadow = max(shadow, sh * smoothstep(0.03, 0.1, sz));
    }
    if (cov > G.alb.a) G.alb = vec4(alb, cov);
    G.glow  += vec3(1.0, 0.86, 0.62) * glow;   // sodium-warm road lamps
    G.pool   = max(G.pool, clamp(pool, 0.0, 2.2) * grad);
    G.shadow = max(G.shadow, shadow);
}

PadGround padGroundAt(vec3 q, vec3 dir, vec3 sunD, float pixAngle, float t) {
    PadGround G;
    G.excl = 0.0; G.core = 0.0; G.alb = vec4(0.0); G.glow = vec3(0.0); G.pool = 0.0; G.shadow = 0.0;
    int n = int(cloud.padInfo.x + 0.5);
    [[dont_unroll]] for (int i = 0; i < n; ++i)
        padGroundOne(i, q, dir, sunD, pixAngle, t, G);
    return G;
}
// The graded share alone (the close-up materials and the micro relief step aside on it).
float padCoreAt(vec3 q) {
    float k = 0.0;
    int n = int(cloud.padInfo.x + 0.5);
    [[dont_unroll]] for (int i = 0; i < n; ++i) {
        vec3 d = q - cloud.padQ[i].xyz;
        if (dot(d, d) > 2.5e7 + 7.0e6) continue;
        vec3  up = normalize(cloud.padQ[i].xyz + vec3(0.0, 0.0, R_EARTH));
        float r  = length(d - up * dot(d, up));
        float rG = int(cloud.padU[i].w + 0.5) == 2 ? 330.0 : 240.0;
        k = max(k, 1.0 - smoothstep(rG, rG + 40.0, r));
    }
    return k;
}

#endif

vec3 farmDayAlbedo(vec3 q, vec3 enuX, vec3 enuY, vec3 enuZ, float lonDeg, float latDeg, float green, float dry,
                   float foot, out float wet) {
    wet = 0.0;
    vec2  p2;
    ivec2 dAnc;
    int   f;
    vec3  rel, aup;
    cityFrame(q, enuX, enuY, enuZ, p2, dAnc, f, rel, aup);
    ivec2 big  = dAnc >> 5;                                           // ~130-km areas share a style
    vec3  rA   = tdRand3(ivec3(big, 7101 + f));
    float hs   = rA.z * 0.5 + 0.5;
    float amer = (lonDeg < -30.0) ? 1.0 : 0.0;
    float aus  = (lonDeg > 110.0 && lonDeg < 156.0 && latDeg < -10.0) ? 1.0 : 0.0;
    float stp  = (latDeg > 44.0 && lonDeg > 25.0 && lonDeg < 90.0) ? 1.0 : 0.0;
    float pGrid = max(max(0.85 * amer, 0.75 * aus), max(0.35 * stp, 0.04));
    float mons  = smoothstep(66.0, 70.0, lonDeg) * (1.0 - smoothstep(122.0, 126.0, lonDeg))
                * smoothstep(-12.0, -8.0, latDeg) * (1.0 - smoothstep(30.0, 34.0, latDeg));
    float pPad  = mons * smoothstep(0.15, 0.6, green);
    int   style = hs < pGrid ? 0 : ((hs - pGrid) / max(1.0 - pGrid, 1e-3) < pPad ? 2 : 1);
    vec2  dpA   = p2 - vec2(big * 32 - dAnc) * 4096.0;                // metres from the area's fixed origin
    const vec3 kGravel = vec3(0.20, 0.18, 0.15), kHedge = vec3(0.03, 0.055, 0.025);
    vec3  meanC = farmCropMean(green);
    vec3  alb, mean;
    vec3  lh;
    vec2  lsz, lf;
    float edge;
    if (style == 0) {
        float ang = rA.x * 0.3;
        vec2  cs  = vec2(cos(ang), sin(ang));
        vec2  u   = vec2(dot(dpA, cs), dot(dpA, vec2(-cs.y, cs.x))) + 2.0e5;
        const float kSec = 1609.34;
        farmRects(u, vec2(kSec), 0.5, 0.3, 380.0, 7111, big * 64, lh, lsz, lf, edge);
        vec3  crop = farmCrop(lh.x, green) * farmRows(lf, lsz, 7.0, foot);
        // Centre pivots on square fields where it is dry: a green disc, the corners fallow.
        float sq = min(lsz.x, lsz.y) / max(lsz.x, lsz.y);
        if (sq > 0.8 && lh.y < 0.15 + 0.7 * dry * dry) {
            float r   = 0.48 * min(lsz.x, lsz.y);
            float d   = length((lf - 0.5) * lsz);
            float inC = clamp((r - d) / max(foot, 0.3) + 0.5, 0.0, 1.0);
            crop = mix(vec3(0.15, 0.12, 0.085), farmCrop(lh.z, max(green, 0.6)), inC);
        }
        vec2  sf   = fract(u / kSec);
        vec2  eS   = min(sf, 1.0 - sf) * kSec;
        float road = max(cityBoxCover(eS.x, 20.0, foot), cityBoxCover(eS.y, 20.0, foot));   // 10 m each side of the line
        float tF   = smoothstep(0.35, 0.9, foot / min(lsz.x, lsz.y));
        float bnd  = cityBoxCover(edge, 4.0, foot) * (1.0 - tF);
        alb  = mix(mix(mix(crop, meanC, tF), kGravel * 0.8, 0.5 * bnd), kGravel, road);
        mean = mix(meanC, kGravel, 2.0 * 10.0 / kSec);
    } else {
        bool  pad  = style == 2;
        float mC   = pad ? 1024.0 : 2048.0;                            // orientation cells (divide 4096)
        vec2  mi   = floor(dpA / mC);
        vec3  hm   = tdRand3(ivec3(ivec2(mi) + big * 128, 7121 + f)) * 0.5 + 0.5;
        float ang  = hm.x * 3.1416;
        vec2  cs   = vec2(cos(ang), sin(ang));
        vec2  dl   = dpA - (mi + 0.5) * mC;
        vec2  u    = vec2(dot(dl, cs), dot(dl, vec2(-cs.y, cs.x))) + 1.0e4;
        vec2  mf   = fract(dpA / mC);
        float eM   = min(min(mf.x, 1.0 - mf.x), min(mf.y, 1.0 - mf.y)) * mC;   // to the orientation cell's edge
        ivec2 seed = ivec2(mi) * 97 + big * 131;
        if (!pad) {
            vec2 blk = vec2(mix(300.0, 700.0, hm.y), mix(250.0, 600.0, hm.z));
            farmRects(u, blk, 0.75, 0.12, 35.0, 7131, seed, lh, lsz, lf, edge);
            vec3  crop = farmCrop(lh.x, green) * farmRows(lf, lsz, 5.0, foot);
            float tF   = smoothstep(0.35, 0.9, foot / min(lsz.x, lsz.y));
            float hw   = mix(1.5, 3.5, green);                          // hedge / baulk width (m)
            vec3  bndC = mix(kGravel, kHedge, green);
            float bnd  = cityBoxCover(edge, 2.0 * hw, foot) * (1.0 - tF);
            float trk  = cityBoxCover(eM, 8.0, foot);
            alb  = mix(mix(mix(crop, meanC, tF), bndC, bnd), kGravel, trk);
            mean = mix(meanC, bndC, 2.0 * hw / 120.0);
        } else {
            // Paddies: small plots behind earth bunds; flooded in part of the region (planting season), the
            // rest young rice (bright green) or ripening (yellow-green).
            vec2 blk = vec2(mix(150.0, 260.0, hm.y), mix(120.0, 220.0, hm.z));
            farmRects(u, blk, 0.55, 0.05, 14.0, 7141, seed, lh, lsz, lf, edge);
            float flood = clamp(0.8 * cityValue2(p2, dAnc, 4096.0, 7151 + f) + 0.45, 0.0, 0.9);
            vec3  water = vec3(0.030, 0.042, 0.040), young = vec3(0.050, 0.115, 0.030), ripe = vec3(0.12, 0.13, 0.05);
            bool  isWet = lh.y < flood;
            vec3  rice  = mix(young, ripe, smoothstep(0.6, 0.9, lh.z)) * mix(0.85, 1.15, lh.x);
            vec3  plot  = isWet ? mix(water, young, 0.25 * lh.z) : rice * farmRows(lf, lsz, 0.6, foot);
            vec3  pMean = mix(0.7 * young + 0.3 * ripe, water + 0.1 * young, flood);
            float tF    = smoothstep(0.35, 0.9, foot / min(lsz.x, lsz.y));
            vec3  bund  = vec3(0.11, 0.095, 0.065);
            float bnd   = cityBoxCover(edge, 2.4, foot) * (1.0 - tF);
            float trk   = cityBoxCover(eM, 5.0, foot);
            alb  = mix(mix(mix(plot, pMean, tF), bund, bnd), kGravel, trk);
            mean = mix(pMean, bund, 2.4 / 45.0);
            wet  = mix(isWet ? 0.9 : 0.0, 0.9 * flood, tF) * (1.0 - bnd) * (1.0 - trk);
        }
    }
    return alb / max(mean, vec3(1e-3));
}

// ── Milky Way surface-brightness anchors ─────────────────────────────────────────────────────
// File scope, not block-local, because TWO places gate this panorama on them: the direct sky view
// and the ocean sky-reflection. Two copies would be free to drift and the symptom — a reflection
// fading at a different sky brightness than the sky it reflects — would be subtle and confusing.
//
// Measured, not guessed. The panorama is VK_FORMAT_R8G8B8A8_SRGB, so what the sampler delivers is
// linear; its luminance histogram runs ~0.0006 for empty sky between stars, ~0.003 faint band,
// ~0.015 mid-band, 0.05-0.115 for the galactic core. Anchoring 0.05 -> 21.0 mag/arcsec^2 puts the
// core at the real Milky Way core's surface brightness.
//
// kMwMagSpread is well under the physical 2.5 mag/decade because this is a stretched photograph:
// its faint regions sit relatively brighter than the real sky. It is also half of the gate's
// contrast-stretch control (kVisSharpness is the other half) — at the original 1.6 the band's own
// 1.2-decade range covered essentially the whole response window, so the gate doubled as a hard
// contrast stretch and the Milky Way got SHARPER as it faded. See darksky.glsl before retuning.
const float kMwRefLum    = 0.05;
const float kMwRefMag    = 21.0;
const float kMwMagSpread = 0.85;

// ── The Milky Way at a narrow field of view (2026-10-28) ─────────────────────────────────────
// The panorama is 4096 x 2048 (0.088 deg a texel), from an 8-bit JPEG: below ~25 deg of field its texels were
// magnified into squares and its 8-bit / JPEG noise into grain. When a pixel is under ~0.6 texel the band is drawn
// from three things instead, all keyed to the texture so they never contradict it:
//   * the smooth glow — the baked texture's A channel (tools/make_milky_way.py: a denoised luminance) through a C1
//     fetch (the texel fraction smoothstep-remapped: no bilinear diamonds), the colour from a blurred mip;
//   * the dust's sub-texel structure — two octaves of value noise whose contrast is the local dust depth
//     (ln of the broad glow over the local one): dark lanes break into ragged filaments, open star clouds stay smooth;
//   * star clouds — a share of the light ("Milky Way star clouds") carried by unresolved points on an
//     iso-latitude lattice in galactic coordinates whose cell follows the pixel (4 input pixels, two levels
//     cross-faded), each a ~0.6-pixel Gaussian with a power-law weight (most faint, a few bright) and a stellar
//     tint, present in 90% of cells. Their mean is the glow (the city glitter's construction, cityGlitter;
//     measured within ~1.5% in-app), so the light is conserved at every zoom. Not in the faint sky between the
//     star clouds nor on the magenta emission nebulae (those stay a smooth glow). At the default field of view
//     the share is 0 and the old single fetch is all.
// Not in SKY_LITE (cut) or SKY_ENV probes (probes are coarser than a texel; SKY_REFL sharp mirrors keep it for parity).
#if !defined(SKY_LITE) && (!defined(SKY_ENV) || defined(SKY_REFL))
// The tunables are settings since 2026-10-28 (issue 20261028_191142, cloud.mwStar0-2, Photometry tab): the share of cells
// holding a point (0.9), a point's sigma in input pixels (0.9: 0.6 shimmered under the sky TAA's jitter in a pan,
// frame-to-frame registered 0.41 -> 0.36 mean, p99.9 7.8 -> 4.9 levels), the cell (4 input px), the brightness exponent
// (0.65), the faint-sky gate (0.003 -> 0.02), the nebula exclusion (1) and the zoom fade-in (0.6 -> 0.3 texel a pixel).
#define kMwStarP (cloud.mwStar0.z)
float mwVNoise(vec3 p, int salt) {
    vec3 i = floor(p), f = p - i;
    f = f * f * (3.0 - 2.0 * f);
    ivec3 c = ivec3(i);
    float n000 = tdRand3(ivec3(c.x, c.y, c.z * 977 + salt)).x;
    float n100 = tdRand3(ivec3(c.x + 1, c.y, c.z * 977 + salt)).x;
    float n010 = tdRand3(ivec3(c.x, c.y + 1, c.z * 977 + salt)).x;
    float n110 = tdRand3(ivec3(c.x + 1, c.y + 1, c.z * 977 + salt)).x;
    float n001 = tdRand3(ivec3(c.x, c.y, (c.z + 1) * 977 + salt)).x;
    float n101 = tdRand3(ivec3(c.x + 1, c.y, (c.z + 1) * 977 + salt)).x;
    float n011 = tdRand3(ivec3(c.x, c.y + 1, (c.z + 1) * 977 + salt)).x;
    float n111 = tdRand3(ivec3(c.x + 1, c.y + 1, (c.z + 1) * 977 + salt)).x;
    return mix(mix(mix(n000, n100, f.x), mix(n010, n110, f.x), f.y),
               mix(mix(n001, n101, f.x), mix(n011, n111, f.x), f.y), f.z);
}
// The star-cloud points of lattice level k (cell c0 x 2^k rad) at galactic (lon, lat), sigma in rad. Returns the
// points' light as a tinted multiplier of mean 1.
vec3 mwStarLevel(float lon, float lat, int k, float c0, float sigma) {
    float c   = c0 * float(1 << k);
    float y   = lat / c;
    int   j0  = int(floor(y - 0.5));
    float cl  = cos(lat);
    float sg  = sigma / c;
    vec3  e   = vec3(0.0);
    [[dont_unroll]] for (int n = 0; n < 4; ++n) {
        int   j    = j0 + (n >> 1);
        float bj   = (float(j) + 0.5) * c;
        int   nLon = max(1, int(6.2831853 * max(cos(bj), 0.0) / c));
        float cw   = 6.2831853 / float(nLon);
        float x    = (lon + 3.14159265) / cw;
        int   i0   = int(floor(x - 0.5)) + (n & 1);
        int   iw   = ((i0 % nLon) + nLon) % nLon;
        vec3  r    = tdRand3(ivec3(iw, j, 7919 + 31 * k));
        if (r.z * 0.5 + 0.5 > kMwStarP) continue;
        vec3  r2   = tdRand3(ivec3(iw, j, 7927 + 31 * k)) * 0.5 + 0.5;
        float pLon = (float(i0) + 0.5 + 0.45 * r.x) * cw - 3.14159265;
        float pLat = (float(j) + 0.5 + 0.45 * r.y) * c;
        vec2  d    = vec2((lon - pLon) * cl, lat - pLat) / c;
        float r2d  = dot(d, d);
        // A power-law luminosity function, mean 1: most points faint, a few carry much of the light (a star field,
        // not even salt). (1 - a) u^-a, a 0.65 by default; the hash's 11 bits cap the brightest at ~50x the mean.
        float w    = (1.0 - cloud.mwStar1.z) * pow(max(r2.x, 1.0 / 2047.0), -cloud.mwStar1.z);
        float g    = exp(-0.5 * r2d / (sg * sg)) / (6.2831853 * sg * sg) * (1.0 - smoothstep(0.1225, 0.3025, r2d));
        // A stellar tint, luminance 1: K giants to B stars, most near white.
        float t    = r2.y * 2.0 - 1.0;
        float t3   = abs(t * t * t);
        vec3  tint = mix(vec3(1.0), t < 0.0 ? vec3(1.22, 0.96, 0.70) : vec3(0.84, 1.00, 1.38), t3);
        e += w * g * tint;
    }
    // The window (0.35-0.55 cells) cuts the Gaussian's tail: divide by what it keeps (1 - e^(-0.1035 / sg^2) fits
    // the integral to 1% for sg 0.1-0.3), so the points' light is the glow's.
    return e / (kMwStarP * (1.0 - exp(-0.1035 / (sg * sg))));
}
// The zoomed Milky Way at galactic dir g (lon, lat) / uv: returns the colour (the panorama's units) and, in lumOut,
// the smooth glow's luminance (the dark-sky gate's input). pixA = an input pixel's angle (rad).
vec3 mwZoomDetail(vec2 uv, float lon, float lat, vec3 dirGal, float pixA, out float lumOut) {
    vec2  ts   = vec2(textureSize(milkyWayTex, 0));
    float texA = 6.2831853 / ts.x;
    vec2  tc   = uv * ts - 0.5;
    vec2  ti   = floor(tc);
    vec2  tf   = tc - ti;
    tf         = tf * tf * (3.0 - 2.0 * tf);
    float gl   = max(textureLod(milkyWayTex, (ti + tf + 0.5) / ts, 0.0).a, 0.0);
    float glB  = max(textureLod(milkyWayTex, uv, 3.0).a, 1e-7);
    vec3  col  = textureLod(milkyWayTex, uv, 1.5).rgb;
    col       /= max(dot(col, vec3(0.2126, 0.7152, 0.0722)), 1e-7);
    // Dust: where this texel is darker than its ~8-texel surroundings, ragged sub-texel structure.
    float dust = clamp(log(glB / max(gl, 1e-7)), 0.0, 2.5);
    float fine = clamp(texA / max(6.0 * pixA, 1e-9), 0.0, 1.0);    // the octaves fade in as they resolve
    float fine2 = clamp(texA / max(18.0 * pixA, 1e-9), 0.0, 1.0);
    float nz   = mwVNoise(dirGal * (3.0 / texA), 11) + 0.5 * fine * mwVNoise(dirGal * (9.0 / texA), 23)
               + 0.25 * fine2 * mwVNoise(dirGal * (27.0 / texA), 37);
    float a    = cloud.mwLook2.z * (0.35 + dust);
    // Local contrast about the ~8-texel mean (lanes deeper, star clouds brighter): the texel-scale structure the
    // bilinear fetch blurred reads crisp again. Geometric about glB, so the light over a region is ~kept.
    float cz   = 0.4 * cloud.mwLook2.z;
    float det  = pow(max(gl, 1e-7) / glB, cz) * exp(a * nz) * exp(-0.11 * a * a);
    lumOut     = gl;
    // Star clouds: cells of ~4 input pixels, between texel / 64 and one texel.
    float c0   = texA / 64.0;
    float lvl  = clamp(log2(cloud.mwStar1.w * pixA / c0), 0.0, 5.99);
    int   k0   = int(floor(lvl));
    float fr   = lvl - float(k0);
    float sig  = cloud.mwStar0.w * pixA;
    // The two levels through ONE call site (a second inlined copy is ~10 KB of the pass's binary).
    float fw   = smoothstep(0.0, 1.0, fr);
    vec3  M    = vec3(0.0);
    [[dont_unroll]] for (int li = 0; li < 2; ++li) {
        float wl = li == 0 ? 1.0 - fw : fw;
        if (wl > 0.01)
            M += wl * mwStarLevel(lon, lat, k0 + li, c0, sig);
    }
    M /= max((fw > 0.99 ? 0.0 : 1.0 - fw) + (fw > 0.01 ? fw : 0.0), 1e-3);
    // The faint sky between the band's star clouds stays a smooth glow (points there read as static), and so does an
    // emission nebula (Carina, North America, the Cygnus clouds: gas, not stars). The panorama's nebulae are MAGENTA
    // (H-alpha + H-beta: red and blue over green; min(r, b) - g of the chroma, p99 of the band 0.16), where the
    // dust-reddened star clouds round the bulge are red-orange (blue low) and keep their points.
    float mag  = min(col.r, col.b) - col.g;
    float S    = cloud.mwLook2.x * smoothstep(cloud.mwStar1.x, cloud.mwStar1.y, gl) * (1.0 - cloud.mwStar2.x * smoothstep(0.06, 0.2, mag));
    return col * gl * det * ((1.0 - S) + S * M);
}
#endif

// ── Cloud noise domain frequencies ─────────────────────────────────────────────
// Cloud procedural noise (cloudNoiseTex) is sampled by TRUE 3D unit-sphere position
// (dirECEF = normalize(pECEF)), not by lat/lon UV. A sphere embedded in R^3 carries its
// natural induced metric, so this has no pole singularity and no latitude-dependent scale
// distortion — unlike an equirectangular UV, whose atan2/asin derivatives blow up at the
// poles (causing both the visible polar noise compression and a real perf hit, since the
// raymarch's empty-air skip gets defeated by aliased density near the poles).
// dirECEF is also altitude-invariant by construction (same value straight up/down at a
// given lat/lon), so cloud "presence" shape naturally has no unwanted Z-sweep with no hack
// needed. Frequencies are ~(old UV-space tile count)/(2*PI), since dirECEF isn't normalized
// to a 0-1 globe fraction the way pUV was — retune visually, these are starting points.
// (kCloudHorizFreq / kCloudColFreq are defined in common.glsl — same values, same rationale.)

// ── Domain warp / city upwelling constants: MOVED, not deleted ────────────────────────────
// kWarpFreq/kWarpStrength/kWarpDriftRate/kWarpEvolveRate and kCityUpwellStrength used to live
// here alongside this file's own cloudWarpOffset()/cloudDensity()/cloudMarch(). Those marches
// moved to cloud_march.comp (session 23); the constants and functions were left behind and had
// zero call sites in this file ever since. Removed in the pipeline-unification pass. The live
// definitions — including the full rationale comments this block used to carry — are in
// cloud_march.comp; anything shared migrates to shaders/include/ from there, not from here.

#include "sky_atmos.glsl"   // city brightness, airglow constants, atmHalfAvg3, optDepth, the Earth's shadow, skyZenithSky, warpPerlin3

// ── 3D volumetric ↔ flat 2D crossfade band ─────────────────────────────────────
// cloudMarch (expensive per-sample 3D shell march) and evalCloudLayer (cheap flat-texture
// paste at layers[0]/[1]'s shellAltM, i.e. the same physical cloud base/top) render the SAME
// shell at two different fidelities. Below kCloud3DFadeStart: pure 3D. Above kCloud3DFadeEnd:
// pure flat 2D (cheap enough for orbit). Both sides read this same pair of constants so the
// crossfade is symmetric — previously the flat paste used a hard `obsEffH < 8000` boolean while
// the volumetric fade didn't reach zero until 180 km, so 8-180 km altitude showed both the flat
// shell AND the still-near-full-strength 3D volume composited at once (visible as the flat
// texture "shell" intersecting the volumetric clouds).
const float kCloud3DFadeStart = 800000.0;
const float kCloud3DFadeEnd   = 3000000.0;

// ── View-march step count vs. altitude ──────────────────────────────────────────
// Step count needed for a glitchless march scales with the shell's ANGULAR size on screen,
// which shrinks with observer altitude — LEO (400-600 km) can look correct with far fewer
// steps than ground level needs. This band is intentionally separate from kCloud3DFadeStart
// (800 km): that constant now sits above typical LEO, so opacity fading alone doesn't reduce
// cost anywhere satellites actually orbit — the reported "LEO cloud perf is awful" case sits
// entirely inside the always-full-3D zone below kCloud3DFadeStart. This band supplies the
// actual LEO-perf lever: steps ramp from full ground quality down to a floor well before 800 km.

const float kMarchStepsAltStart = 2000.0;    // below this: full cloud.marchSteps (ground/aircraft)
const float kMarchStepsAltEnd   = 200000.0;   // at/above this: kMarchStepsFloor (LEO and up)
const float kMarchStepsFloor    = 12.0;       // minimum steps once the shell is angularly tiny

// ── Rayleigh scattering (wavelength-dependent: R=650nm, G=510nm, B=440nm) ─────
// (BETA_R / H_R are defined in common.glsl.)

// ── Mie scattering (aerosols, wavelength-independent) ─────────────────────────
// (BETA_M / H_M / G_MIE are defined in common.glsl.)

// ── Lighting / tone mapping ────────────────────────────────────────────────────
// (SUN_INTENSITY is defined in common.glsl.)
const float EXPOSURE_DAY   =  1.8;   // sun at zenith -- prevents white washout
const float EXPOSURE_NIGHT = 20.0;   // below horizon -- +1.0 EV over pre-AgX baseline (matches AgX toe & twilight)

// ── Ray march quality ──────────────────────────────────────────────────────────
// Was fixed const (124/12) — perf follow-up (session 24): the main atmosphere loop runs
// unconditionally on every pixel (terrain, ocean, cloud, satellite, or empty space) before any
// surface-specific work, so this is the single most-paid-for cost in the whole shader. Now
// UBO-tunable ("View samples"/"Light samples" sliders) so the user can empirically test how much
// of the ground-level frame budget this actually costs before investing in a transmittance LUT.
// Defaults (124/12) preserve prior behavior exactly.

// (phaseR / phaseM are defined in common.glsl.)
#if defined(SKY_SENSOR) && !defined(SKY_NO_CLOUDS)
// A Reflect beam's light scattered by the air along the stretch [t0, t0 + len] of a view ray, per unit irradiance
// (== cloud_v2_beamvol.comp bvColumnLight, keep in step): aD as the eye's volume holds it, aP with the real upper air's
// Rayleigh scattering (atmRayScatK), as the sensor's physical render has it. b = the cosine to the beam, sEl = the sine of
// its elevation at the landing point.
void liveBeamAir(vec3 eye, vec3 dir, float t0, float len, float b, float sEl, vec3 bR, float bM, inout vec3 aD, inout vec3 aP)
{
    float h0 = max(length(eye + dir * t0) - R_EARTH, 0.0), h1 = max(length(eye + dir * (t0 + len)) - R_EARTH, 0.0);
    float tq = t0 + 0.5 * len, hM = 0.5 * (h0 + h1);
    float dR = (h1 - h0) / H_R, dM = (h1 - h0) / H_M;
    float a0 = exp(-h0 / H_R), a1 = exp(-h1 / H_R), m0 = exp(-h0 / H_M), m1 = exp(-h1 / H_M);
    float cR = len * (abs(dR) < 1e-3 ? 0.5 * (a0 + a1) : (a0 - a1) / dR);
    float cM = len * (abs(dM) < 1e-3 ? 0.5 * (m0 + m1) : (m0 - m1) / dM);
    float fC = clamp(1.0 - hM * (1.0 / 612000.0), 0.7, 1.0);
    vec3  tr = bvAirTint(sEl, hM, cloud.atmosRayleighGain)
             * (bvAirTransmit(sEl, hM, cloud.atmosRayleighGain, cloud.atmosMieGain) / (fC * fC))
             * exp(-(bR * (H_R * atmColumn(eye, dir, tq, H_R)) + vec3(bM * 1.1 * H_M * atmColumn(eye, dir, tq, H_M))));
    vec3  sR = bR * (cR * phaseR(b)), sM = vec3(bM * cv2.beam.y * cM * phaseM(b));
    aD += (sR + sM) * tr;
    aP += (sR * atmRayScatK(hM) + sM) * tr;
}
#endif
// (phaseCloud lived here — dead since the cloud march moved to cloud_march.comp, removed in the
// pipeline-unification pass. The live copy is cloud_march.comp's.)
// (raySphere, with its full planetary-scale precision rationale, is in common.glsl.)

// (rotateZ lived here — dead since the cloud march moved to cloud_march.comp, removed in the
// pipeline-unification pass. The live copy is cloud_march.comp's.)

// (remap is defined in common.glsl — still used here by the aurora shell/fold code.)


// (cloudWarpOffset lived here — dead since the cloud march moved to cloud_march.comp, removed in
// the pipeline-unification pass. Worth knowing if you go looking for it: this copy still used
// THREE LIVE warpPerlin3 evaluations, while cloud_march.comp's live version reads the baked
// cloudWarpNoiseTex instead (session 31). They were genuinely different algorithms producing
// different values — the drift was invisible only because this copy was already unreachable.)

// cirrusWindAngleAt/cirrusDomainWarp moved to shaders/cloud_march.comp (C15-perf, half-res cloud
// pass) — they were exclusive to cirrusMarch, which moved there too.

// ── Aurora (C16, TERRAIN_PLAN.md Phase E) ──────────────────────────────────────
// Emissive-only "curtain primitive" centered on the geomagnetic pole (NOT the geographic pole —
// see TERRAIN_PLAN.md C16 for why this matters). Geomagnetic poles are antipodal under a dipole
// model, so one ECEF constant covers both hemispheres (negate for south). Derived with the same
// cos(lat)cos(lon)/cos(lat)sin(lon)/sin(lat) formula the fixed observer ECEF constant in
// CLAUDE.md uses. North geomagnetic pole ≈ 80.7°N, 72.7°W (current epoch; drift ~0.05-0.1°/yr is
// negligible at sim epoch 2036).
const vec3  kGeomagPoleECEF      = vec3(0.0481, -0.1543, 0.9868);
const float kAuroraShellInnerM   = 95000.0;  // curtain base altitude (m)
const float kAuroraShellOuterM   = 300000.0; // red-fringe top altitude (m)
const vec3  kAuroraBaseColor     = vec3(0.15, 1.0, 0.35);  // green O I 557.7nm — matches airglow green family
const vec3  kAuroraTopColor      = vec3(0.65, 0.15, 0.45); // red/magenta upper fringe
const float kAuroraRingWarpFreq  = 3.0;   // oval-edge ripple spatial frequency (around the ring)
const float kAuroraOvalDriftRate = 0.003; // wall-clock rad/s ripple drift (pc.waveTime) — 10x slower
                                           // than first pass per user feedback (evolution read as
                                           // too fast/frantic for something the size of a continent)
// These three frequencies are NOT comparable as raw numbers — colat/az are RADIANS multiplied by
// Earth's radius (~6.57e6 m) to get physical arc length, while altitude is already METERS. A colat
// frequency of 6 looks "low" next to altitude's 0.00001, but 1/6 radian × 6.57e6 m ≈ 1100 km — a
// physically enormous cell, ~10x longer than altitude's own ~100km cell at the time this was first
// (wrongly) tuned. That's why swapping which noise-space SLOT held colat vs altitude didn't fix
// the "streaks point at the pole" bug: colat was still the physically longest axis by a wide
// margin. Values below are chosen so all three land in the same physical ballpark (~50-170km per
// noise cell) with altitude deliberately the largest (long vertical streaks), tangent/radial both
// short (many separate folds, no unwanted radial elongation).
const float kAuroraTangentFreq   = 40.0;     // ~2π/40 rad cell × R·sin(colat)(~2.2e6 m) ≈ 55 km
const float kAuroraRadialFreq    = 70.0;     // ~1/70 rad cell × R (~6.57e6 m) ≈ 94 km
const float kAuroraAltFreq       = 0.000006; // ~1/0.000006 m cell ≈ 167 km — the long/coherent axis
// Evolution speed is user-tunable — see cloud.auroraShimmerRate (settings window "Fold shimmer
// rate"), mixed into the tangent/azimuthal axis in auroraCurtainNoise below, not here.
// Raw accumulation → visible range, same convention as kAirglowScale. Same order of magnitude as
// kAirglowScale (5e-7) despite aurora being a much brighter phenomenon than nightglow — the segLen
// (meters) × sample-count accumulation this multiplies is the same order for both, so the
// brightness difference belongs on cloud.auroraGain (a much higher default than airglowGain), not
// here. First pass used 0.02 (1e4× too large) and blew out to solid white even at auroraGain=0.01 —
// EXPOSURE_NIGHT (10x) compounds the error further downstream, and once any channel's post-exposure
// value is large the Reinhard-style tonemap saturates every channel to 1.0 together, which reads as
// white instead of an overbright green/red.
const float kAuroraScale         = 0.000001;

// Colatitude + azimuth of a direction relative to a geomagnetic pole, plus the local
// tangent (azimuthal, "around the ring") and radial (colatitude, "toward/away from pole")
// basis vectors so the curtain noise can be stretched anisotropically along each axis.
void auroraFrame(vec3 dirECEF, vec3 poleDir, out float colat, out float az,
                  out vec3 radialT, out vec3 tangentT) {
    colat = acos(clamp(dot(dirECEF, poleDir), -1.0, 1.0));
    vec3 ref = abs(poleDir.z) < 0.99 ? vec3(0.0, 0.0, 1.0) : vec3(1.0, 0.0, 0.0);
    tangentT = normalize(cross(poleDir, ref));
    radialT  = normalize(cross(tangentT, poleDir));
    vec3 localDir = dirECEF - poleDir * dot(dirECEF, poleDir);
    az = atan(dot(localDir, tangentT), dot(localDir, radialT));
}

// Large-scale "coverage" gate — breaks the oval into discrete arcs/patches instead of a solid,
// uniformly lit ring. MUCH lower frequency than auroraCurtainNoise's fold texture (which only
// varies the brightness WITHIN an already-lit patch); this decides whether a whole multi-degree
// stretch of the ring has any aurora at all, which is what actually reads as "twisty curves that
// come and go" rather than fine internal ray structure. storm strength lowers the threshold (fills
// in gaps) — a strong substorm brightens/fills the whole oval, a quiet aurora is patchy — matching
// real auroral behavior (calm-period aurora genuinely does look like broken arcs, not a full ring).
//
// Varies PRIMARILY with COLATITUDE, only mildly with azimuth — a first version did the opposite
// (noise sampled purely as a function of az, constant across colat) and that was backwards: a
// field that's constant along colat and varies with az has its threshold CROSSINGS at fixed-az
// contours, and constant-azimuth lines are meridians — they point straight at the geomagnetic
// pole by definition. At any real frequency that reads as "cranking up frequency, lines tracing up
// to the pole" — exactly the reported bug. Swapping which coordinate dominates makes the threshold
// crossings fall on near-constant-colatitude contours instead, which run parallel to latitude
// circles — "large tracks... parallel with latitude lines", the explicit ask. The azimuthal term
// is kept small purely to keep the boundary from being a perfect circle (a gentle wave instead).
// kAuroraCoverageSoftness stays a fixed constant (edge softness isn't worth its own slider);
// frequency/az-frequency/drift-rate are user-tunable — see cloud.auroraCoverageFreq/AzFreq/
// DriftRate below (settings window "Coverage freq"/"Coverage az freq"/"Coverage drift").
const float kAuroraCoverageSoftness  = 0.45;  // smoothstep width of each patch's edge
float auroraCoverage(float colat, float az, float t, float storm) {
    // Time is mixed into the AZIMUTHAL embedding (x,y), NOT the colatitude axis (z) — an earlier
    // version added t directly to the colat coordinate, which made the whole pattern visibly
    // TRANSLATE toward/away from the pole over time (reported as "waves marching to the poles").
    // colat here is a pure, time-independent spatial axis. (cos(az)+t·rate, sin(az)+t·rate) is no
    // longer on the unit circle once translated, but that's fine — x,y are just an embedding of az
    // chosen to avoid a seam at az=±π, not a meaningful physical direction, so drifting them
    // doesn't create a directionally-biased slide the way drifting colat did; the noise value at
    // any fixed (az,colat) point instead evolves/shimmers over time.
    vec2  azWarp = vec2(cos(az), sin(az)) * cloud.auroraCoverageAzFreq + t * cloud.auroraCoverageDriftRate;
    float n = warpPerlin3(vec3(azWarp, degrees(colat) * cloud.auroraCoverageFreq));
    float threshold = mix(0.2, mix(-0.6, -0.1, clamp(cloud.auroraStorm.z, 0.0, 1.0)), clamp(storm, 0.0, 1.0)); // = cloud_march.comp
    return smoothstep(threshold, threshold + kAuroraCoverageSoftness, n);
}

// The oval (include/aurora_oval.glsl, 2026-10-03): a RING fixed relative to the Sun — widest and furthest
// equatorward near magnetic midnight, thin near noon, a dark polar cap inside — whose edges follow the
// activity index and a substorm's bulge (src/simulations/SpaceWeather.cpp). Its edges are rippled by a slow
// noise around the ring (cloud.auroraOval2.z degrees), and the coverage gate breaks it into arcs; a
// substorm's bulge fills in (a lower threshold). Same as cloud_march.comp's copy.
// It replaced a band at 20 deg colatitude (+8 deg x storm) that faded out over twice its width: at the
// default storm level it was lit from ~5 deg off the pole outward, a cap rather than a ring.
float auroraOvalMask(AuroraGeom g, float colat, float az, float t, float storm) {
    float cd = degrees(colat);
    float rip = 1.5 * cloud.auroraOval2.z;  // the ripple's reach (warpPerlin3 stays well inside +-1.5)
    if (cd > cloud.auroraOval2.y || cd < g.polDeg - 0.8 - rip || cd > g.eqDeg + 3.5 + rip)
        return 0.0;
    vec2  ringP  = vec2(cos(az), sin(az)) * kAuroraRingWarpFreq;
    float ripple = warpPerlin3(vec3(ringP, t * kAuroraOvalDriftRate)) * cloud.auroraOval2.z;
    float band = auroraOvalBand(g, cd, ripple);
    if (band <= 0.0) return 0.0;
    return band * auroraCoverage(colat, az, t, clamp(storm + 0.6 * g.boost, 0.0, 1.0));
}

// Curtain fold structure: many thin vertical sheets standing up off the surface, distributed
// around the ring — NOT rays radiating toward/away from the pole (two earlier attempts produced
// exactly that "spokes pointing at the pole" look: first by anisotropically stretching the wrong
// pair of axes, then by picking a colat frequency that LOOKED small as a raw number but was still
// physically enormous once multiplied by Earth's radius — see the frequency constants' comment
// above for the physical-cell-size reasoning that fixed it for real). Built from two anisotropic
// warpPerlin3 samples: HIGH frequency along the tangent (azimuthal) axis gives many separate folds
// distributed around the ring; comparably HIGH frequency along colatitude keeps the band's
// cross-section from adding unwanted radial coherence; LOW frequency along ALTITUDE is the one
// genuinely long axis, keeping each fold an unbroken streak running vertically. storm increases
// fold frequency (more chaotic structure).
//
// Time (cloud.auroraShimmerRate) drives the TANGENT/azimuthal axis, NOT altitude — a first version
// added it directly to the altitude coordinate, which made every fold visibly scroll monotonically
// top-to-bottom (reported as "columns flicker from top to bottom" — the same axis-conflation
// mistake auroraCoverage's colat/time bug was, one layer down). Altitude is a real physical
// direction (up), so translating it with time reads as a directional slide.
//
// It's mixed in via a WARP PHASE (a separate warpPerlin3 evaluation with t as one of its inputs),
// NOT added directly as `+ t*rate` — a second version did the direct-add version, which fixed the
// top-to-bottom slide but was reported as looking like "a spinning texture moving east to west":
// still a rigid, linear translation, just along a different (harmless-direction) axis instead of a
// wrong one. A pure additive shift is mechanical regardless of which axis it's on — real curtains
// don't slide sideways at constant velocity, they morph. Routing time through its own noise
// evaluation first (same technique cloudWarpOffset already uses for cloud shape) means the phase
// itself changes non-monotonically over time, and — since colat/altM feed the SAME warp evaluation
// — varies smoothly across the curtain instead of shifting every fold by an identical amount in
// lockstep, so it reads as evolving structure rather than the whole pattern sliding as one rigid
// sheet.
float auroraCurtainNoise(float colat, float az, float altM, float t, float storm) {
    float shimmerPhase = warpPerlin3(vec3(colat * kAuroraRadialFreq * 0.3,
                                           altM * kAuroraAltFreq * 0.3,
                                           t * cloud.auroraShimmerRate)) * 2.5;
    vec3 p = vec3(az * kAuroraTangentFreq * (1.0 + storm * 0.8) + shimmerPhase,
                  altM * kAuroraAltFreq,
                  colat * kAuroraRadialFreq);
    // Perf (this session): "base" is now a texture read against auroraNoiseTex's R channel
    // (baked once by aurora_noise.comp) instead of a live warpPerlin3 call — the biggest single
    // piece of "why is aurora so much more expensive than clouds, which look more complex"
    // (clouds' noise was already baked in a prior session; aurora's never was). shimmerPhase above
    // stays LIVE and cheap (1 call) — it's the animation driver, offsetting the sample coordinate
    // into the static baked texture, same "warp the lookup, bake the detail" split cloudWarpOffset
    // already uses for clouds. (Also dropped the "detail" octave earlier this session — one fewer
    // call — before this replaced the remaining "base" call entirely.)
    //
    // U wraps at the TRUE physical period (kAuroraTangentFreq*2*PI≈251.3), independent of the
    // bake's own internal resolution (256 cells/loop — a power-of-2 approximation of that period,
    // required for correct tiling, see aurora_noise.comp). fract() here handles both the wrap AND
    // storm's frequency-scaling of p.x correctly: a p.x that completes more physical cycles per
    // loop (storm scales the az term) just wraps U more times, which reads as "more folds" — the
    // same visual effect storm produced before, now via repetition of the baked pattern rather
    // than genuinely new higher-frequency noise (an accepted approximation).
    // V/W are clamped to the bake's fixed ranges (see aurora_noise.comp): p.y in [0.24, 2.46]
    // (= [kAuroraMarchInnerM, kAuroraMarchOuterM] * kAuroraAltFreq), p.z in [0, 91.6]
    // (= [0, 75deg] * kAuroraRadialFreq).
    const float kAuroraCurtainPeriod = kAuroraTangentFreq * 2.0 * PI;
    float texU = fract(p.x / kAuroraCurtainPeriod);
    float texV = clamp((p.y - 0.24) / (2.46 - 0.24), 0.0, 1.0);
    float texW = clamp(p.z / 91.6, 0.0, 1.0);
    float base = texture(auroraNoiseTex, vec3(texU, texV, texW)).r * 2.0 - 1.0;
    return remap(base, -0.3, 0.9, 0.0, 1.0); // bias toward bright folds over dark gaps
}

// Combined density + color sample at a point given in the observer's local ENU-scaled frame
// (rp; same frame obsPos/dir/main()'s march points use), converted to a true ECEF direction via
// the enuX/enuY/enuZ basis — mirrors the rDirECEF idiom the airglowRed march already uses.
// Picks whichever geomagnetic pole (north or south) the point is nearer to, so one code path
// covers both hemispheres.
//
// Day-gated per-SAMPLE on that point's own geographic day/night state (same twilight window
// airglowRed's rDayness/rNight uses), NOT on the observer's local sky brightness as originally
// planned. The observer-based gate (a single smoothstep on pc.sunDirENU.w, applied once outside
// the march) was wrong for an orbital view near the terminator: an observer whose own local sun
// angle reads "daylight" can still be looking at a geographically dark limb with a large visible
// night-side portion, and the old gate blacked out the aurora there entirely instead of letting
// it fade in over the genuinely dark samples along that same ray.
vec3 auroraSampleAt(vec3 rp, vec3 enuX, vec3 enuY, vec3 enuZ, vec3 sunDirECEF, float t, float storm) {
    vec3 pDirECEF = normalize(rp.x * enuX + rp.y * enuY + rp.z * enuZ);
    float dayness = clamp((dot(pDirECEF, sunDirECEF) + 0.15) / 0.3, 0.0, 1.0);
    float night   = 1.0 - dayness;
    if (night <= 0.001) return vec3(0.0); // cheapest test first: this patch of sky is in daylight
    vec3 poleDir  = (dot(pDirECEF, kGeomagPoleECEF) > 0.0) ? kGeomagPoleECEF : -kGeomagPoleECEF;
    float colat, az; vec3 radialT, tangentT;
    auroraFrame(pDirECEF, poleDir, colat, az, radialT, tangentT);
    float oval = auroraOvalMask(auroraOvalGeom(pDirECEF), colat, az, t, storm);
    if (oval <= 0.001) return vec3(0.0); // cheap early-out before the pricier fold noise below
    float altM = length(rp) - R_EARTH;
    // Inner/outer edges kept as SEPARATE terms (not pre-multiplied into one `vert`) so both the
    // fold-contrast fade and the color blend below can use each edge's own weight independently —
    // innerVert also does double duty as the early-out gate via the combined `vert` product.
    // SIGMOID falloff, not smoothstep — smoothstep(edge0,edge1,x) is EXACTLY zero at and below
    // edge0 no matter how far apart edge0/edge1 are; widening the transition just moves where that
    // hard floor sits; it can never remove it. That's why the previous fix (widening to 80-110km)
    // just relocated the visible cut from 95km to exactly 80km instead of eliminating it. A sigmoid
    // asymptotically approaches 0/1 without ever exactly reaching either — no floor to hit at any
    // altitude, so there's nothing left to read as a hard edge. `kAuroraInnerFalloffM`/
    // `kAuroraOuterFalloffM` set the transition's rough WIDTH (effective ~4x this value from ~12%
    // to ~88%), analogous to smoothstep's old span but without the hard endpoint. The march's own
    // bounds (main()) were extended further to match — a sigmoid's tail is still finite in practice
    // (the vert<=0.001 early-out below still culls it eventually), but that cull point needs to
    // actually be reachable by the march, not clipped off before the tail gets sampled at all.
    const float kAuroraInnerFalloffM = 7500.0;
    const float kAuroraOuterFalloffM = 15000.0;
    float innerVert = 1.0 / (1.0 + exp(-(altM - kAuroraShellInnerM) / kAuroraInnerFalloffM));
    float outerVert = 1.0 / (1.0 + exp((altM - kAuroraShellOuterM) / kAuroraOuterFalloffM));
    float vert = innerVert * outerVert;
    if (vert <= 0.001) return vec3(0.0);
    // Fold contrast is blended toward a flat 1.0 as `vert` approaches its edges (mix(1.0,fold,vert),
    // NOT raw fold) — softening `vert` alone (the earlier fix) made the DENSITY/ALPHA transition
    // gradual, but the fold NOISE's own structure stayed at full contrast right up until vert hit
    // zero, so the curtain's sharply-textured folds still snapped straight to airglow's smooth,
    // uniform glow at the boundary — a texture/character discontinuity, not a brightness one, and
    // exactly why softening the density alone didn't read as a real blend. Fading the structure
    // itself alongside the density means the curtain smooths out into a uniform glow BEFORE it
    // fades away, so it hands off to airglow's own uniform character instead of cutting to it.
    // Per-column elevation window: without this, every column spans the FULL inner-to-outer shell
    // (vert/innerVert/outerVert above are the same at every colat/az), so every fold shows the same
    // complete base->top gradient — reads as suspiciously uniform. Real curtains vary in height: some
    // barely lift off the ~95km base, others tower to the full ~300km extent. Sampled as a function of
    // (colat, az) ONLY — no altitude, no time — so it's constant all the way up a given column (that's
    // the definition of "this column's own height range") and stable frame to frame rather than
    // flickering. Low frequency (kAuroraColumnFreq, well below the fold texture's own tangent/radial
    // frequencies) so one "column" here bundles many individual fold-noise folds together, matching
    // the real scale where dozens of thin folds share one taller or shorter structure.
    //
    // Deliberately kept SEPARATE from vert/innerVert/outerVert rather than replacing them — those two
    // still drive the color blend and the airglow hand-off at the TRUE shell bounds (kAuroraShellInnerM/
    // OuterM), which must stay physically anchored there regardless of any one column's random window.
    // This only gates final visibility/opacity on top.
    const float kAuroraColumnFreq = 9.0;
    // Perf (this session): colA/colB are now a single texture read against auroraNoiseTex's G/B
    // channels (baked by aurora_noise.comp) instead of 2 separate live warpPerlin3 calls — no
    // per-frame animation here to preserve (the live version had none either: no altitude, no
    // time — constant all the way up a given column, see the comment above), so this is a
    // straightforward bake with no runtime coordinate warp needed. az's column-specific frequency
    // (kAuroraColumnFreq) cancels out of the wrap-period division below (az*freq / (freq*2*PI) =
    // az/(2*PI)), so the U mapping is independent of it; W reuses the exact same colatitude-
    // fraction formula as the curtain sample above (colat / radians(75)) — both channels were
    // baked over the identical [0,75deg] colatitude range, just at different internal frequencies.
    float colTexU = fract(az / (2.0 * PI));
    float colTexW = clamp(colat / radians(75.0), 0.0, 1.0);
    vec2  colSample = texture(auroraNoiseTex, vec3(colTexU, 0.5, colTexW)).gb;
    float colA = colSample.x;
    float colB = colSample.y;
    // Sorting two decorrelated samples into lo/hi (instead of deriving lo/hi from one center+halfwidth)
    // naturally produces the full requested spread: when colA/colB land close together the window is
    // narrow (low OR high depending on where), when they land far apart (near 0 and near 1) the window
    // covers nearly the whole shell — "some just low, some just high, others span the full distance"
    // falls out of this without needing separate special cases.
    float colLoFrac = clamp(min(colA, colB) - 0.08, 0.0, 1.0);
    float colHiFrac = clamp(max(colA, colB) + 0.08, 0.0, 1.0);
    float colLoM = mix(kAuroraShellInnerM, kAuroraShellOuterM, colLoFrac);
    float colHiM = mix(kAuroraShellInnerM, kAuroraShellOuterM, colHiFrac);
    const float kAuroraColumnFalloffM = 12000.0;
    float columnWindow = (1.0 / (1.0 + exp(-(altM - colLoM) / kAuroraColumnFalloffM)))
                        * (1.0 / (1.0 + exp((altM - colHiM) / kAuroraColumnFalloffM)));
    if (columnWindow <= 0.001) return vec3(0.0);
    float fold = mix(1.0, auroraCurtainNoise(colat, az, altM, t, storm), vert);
    vec3  col  = mix(kAuroraBaseColor, kAuroraTopColor,
                      clamp(remap(altM, kAuroraShellInnerM, kAuroraShellOuterM, 0.0, 1.0), 0.0, 1.0));
    // Hue also blends toward the nearby airglow band's own color in each edge zone — green/sodium
    // near the inner edge (matching their real 83-105km presence), red near the outer edge (matching
    // its real 200-350km presence) — instead of aurora's own base/top gradient just stopping short
    // and handing off to a completely differently-colored airglow with no shared transition at all.
    vec3 innerAirglowCol = mix(kAirglowSodiumColor, kAirglowGreenColor, 0.5);
    col = mix(innerAirglowCol, col, innerVert);
    col = mix(kAirglowRedColor, col, outerVert);
    return col * (oval * fold * vert * columnWindow * night);
}

// Representative altitude for auroraGlowAt's fold-noise texture — the ground-glow term doesn't
// march a real altitude, it just needs *a* fixed altitude to sample the curtain's horizontal
// structure at (mid-shell, roughly where the green base is brightest).
const float kAuroraGroundGlowAltM = 150000.0;

// Local aurora ambient light AT A GIVEN GEOGRAPHIC POINT (terrain/ocean hit point, ocean-reflection
// sample, etc.) — evaluates the SAME oval mask + curtain-fold noise the sky curtain itself uses,
// but keyed on that point's own geographic location instead of the observer's. This is what makes
// aurora ground-lighting properly local, the same way moonlight is: a patch of ground directly
// under an active curtain lights up regardless of where the observer is standing, and moving the
// observer somewhere else doesn't turn it off. (The first implementation computed a single CPU-side
// value from the OBSERVER's position and applied it to everything in view — from LEO that lit the
// entire visible Earth uniformly green whenever the observer's orbit passed over the oval, and shut
// off instantly the moment it didn't, regardless of what was actually under the curtain. See
// TERRAIN_PLAN.md session 28 follow-up #5.)
vec3 auroraGlowAt(vec3 posDirECEF, vec3 sunDirECEF, float t, float storm) {
    float dayness = clamp((dot(posDirECEF, sunDirECEF) + 0.15) / 0.3, 0.0, 1.0);
    float night   = 1.0 - dayness;
    if (night <= 0.001) return vec3(0.0);
    vec3 poleDir  = (dot(posDirECEF, kGeomagPoleECEF) > 0.0) ? kGeomagPoleECEF : -kGeomagPoleECEF;
    float colat, az; vec3 radialT, tangentT;
    auroraFrame(posDirECEF, poleDir, colat, az, radialT, tangentT);
    float oval = auroraOvalMask(auroraOvalGeom(posDirECEF), colat, az, t, storm);
    if (oval <= 0.001) return vec3(0.0);
    float fold = auroraCurtainNoise(colat, az, kAuroraGroundGlowAltM, t, storm);
    return kAuroraBaseColor * oval * fold * night;
}

// ── Lens flare (adapted from "Lens Flare Example" by peterekepeter, public domain)
// ─────────────────────────────────────────────────────────────────────────────
// Produces the visible corona/bloom around the source AND the reflected ghost
// artifacts that appear along the flare axis (source -> screen centre -> beyond).
// Diffraction spikes are intentionally omitted; instead the irregular corona
// shape (human-eye / dirty-lens airy-disk pattern) is produced entirely by the
// noise texture lookup on f0.
//
// Coordinate space: ShaderToy-style UV.
//   x in [-0.5*aspect, +0.5*aspect],  y in [-0.5, +0.5].
//
// Parameters:
//   uv     -- current fragment position in flare UV space
//   pos    -- source (satellite / sun) position in flare UV space
//   intens -- normalised brightness [0,1]; controls f0 scale and ghost strength
//
// Returns an HDR additive RGB contribution.
// The call site multiplies by a tint and an overall scale factor.
// ─────────────────────────────────────────────────────────────────────────────
// bokehMult: independent brightness scalar for the ghost/bokeh elements (f2–f6).
// Use a small value (e.g. 0.3) for satellites, larger (e.g. 2.0) for the sun.
// Separates corona brightness (intens) from artifact brightness (bokehMult).
#include "lens_flare.glsl" // vec3 lensFlare(uv, pos, intens, bokehMult), shared with mesh_deferred_light.comp
#ifndef SKY_ENV
#include "sun_disc_taps.glsl"
// The share of the Sun's drawn disc (centre uvC, radius rUv in uv-y units) seen past the surfaces in front: the
// veil's (glare lobes + corona) and the lens flare's, identical in mesh_deferred_light.comp's sunDiscSeen. A tap is
// hidden by a satellite mesh (any of its pixel's four samples: the distance target != 0) or by the scene depth's
// surface: for the veil only one nearer than the sea-level sphere (its visible share already holds the horizon), taps
// off screen skipped; for the flare any surface, taps clamped to the screen (its centre test did both).
float sunDiscSeen(vec2 uvC, float rUv, vec3 obsPos, bool flare)
{
    float tHFs = tan(pc.fovYRad * 0.5);
    ivec2 msz  = imageSize(meshDistImg);
    float ss = 0.0, ns = 0.0;
    for (int k = 0; k < SUN_DISC_TAPS; ++k) {
        vec2 uk = uvC + rUv * vec2(kSunDiscTap[k].x / pc.aspect, kSunDiscTap[k].y);
        if (flare) uk = clamp(uk, vec2(0.0), vec2(0.99999));
        else if (any(lessThan(uk, vec2(0.0))) || any(greaterThanEqual(uk, vec2(1.0)))) continue;
        bool  hid = imageLoad(meshDistImg, ivec2(uk * vec2(msz))).r != 0.0;
        float dk  = texture(sceneDepthTex, uk).r;
        if (!hid && dk < kNoSurfaceT * 0.5) {
            if (flare) hid = true;
            else {
                vec3  ck3 = normalize(vec3((uk.x - 0.5) * pc.aspect * 2.0 * tHFs, -(uk.y - 0.5) * 2.0 * tHFs, -1.0));
                float tSk = raySphere(obsPos, transpose(mat3(pc.skyView)) * ck3, R_EARTH).x;
                hid = tSk <= 0.0 || dk < 0.98 * tSk;
            }
        }
        ss += hid ? 0.0 : 1.0;
        ns += 1.0;
    }
    return ns > 0.0 ? ss / ns : 1.0;
}
#endif

// ── Ocean wave functions (adapted from "Seascape" by Alexander Alekseev aka TDM, 2014)
// License: CC-BY-NC-SA 3.0 — tdmaav@gmail.com
// posM = ENU East/North metres + the world offset (cloud.oceanState.xy, wrapped on the CPU in double);
// pHeight = metres above the water level; seaTime = 1.0 + pc.waveTime * kSeaSpeed.
//
// 2026-09-30: the field is EXACTLY PERIODIC over (kSeaPeriodX, kSeaPeriodY) metres, so the CPU can wrap the
// observer's cumulative world offset into one period with no jump. Review 9 fed the waves the unbounded
// offset (a float of the observer's whole travel): after a long flight the octave arguments (up to ~12 x
// the offset) lost every fractional digit and the texture broke up. Periodicity: the noise lattice is
// hashed mod kSeaCells, the ridges run at 6 cells (kSeaCells is a multiple), the octave matrix is INTEGER
// ([2 1; -1 2], x2.24 and a 26.6 deg turn, where the original [1.6 1.2; -1.2 1.6] was x2 at 36.9 deg) and
// each octave's extra scale is an integer (kSeaOctA), so every octave's argument moves by a whole number of
// kSeaCells when the world point moves by one period. Arguments are reduced mod kSeaCells per octave.
const float kSeaFreq       = 0.056;
const float kSeaHeight     = 2;
const float kSeaChoppy     = 3.0;   // 4.0 → 2.0: rounder crests, less plateau cliffs
// Review 16: 0.75 (was 1.5). The longest ridges are 6 cells of 17.9 m, ~107 m: a real 107-m wave runs at
// sqrt(g L / 2 pi) ~ 13 m/s; 1.5 moved it at ~27 m/s ("the waves move a tad fast").
const float kSeaSpeed      = 0.75;
const vec3  kSeaBase = vec3(0.01, 0.04, 0.08);   // dark, desaturated blue
const vec3  kSeaWaterColor = vec3(0.2, 0.50, 0.85) * 0.1;
const float kSeaCells      = 1200.0;                        // noise period, in octave-0 cells
const float kSeaPeriodY    = kSeaCells / kSeaFreq;          // 21428.6 m (C++: kSeaPeriodYM)
const float kSeaPeriodX    = kSeaCells / (0.75 * kSeaFreq); // 28571.4 m (x is stretched 0.75)
const float kSeaOctA[8]    = float[8](1.0, 2.0, 3.0, 5.0, 8.0, 14.0, 24.0, 41.0);
// Sea state (set per pixel before the wave calls): amplitude and choppiness scale from the weather.
float gSeaAmp    = 1.0;
float gSeaChoppy = 0.0;
#ifndef SKY_LITE
// Storm surge (2026-10-23): 0..1 = how much of this water is the surge over flooded land (shallow, muddy).
float gSeaFlood  = 0.0;
#endif
// Sky TAA (2026-10-04): -1 off the sea; on it the share of the history sky_taa.comp keeps UNCLIPPED ("Storm sea
// trails" x the sea state's storm share), written to the TAA colour's alpha. Any sea pixel also opts out of the
// resolve's still-camera no-clip rule: the waves move while the camera does not, and the crests smeared.
float gTaaSeaTrail = -1.0;
// 1 = this pixel shows a Sun-glint SPARKLE (2026-10-27): the sky TAA takes it at once (alpha 0.6) instead of averaging
// it into the history, where a lone flash came out ~10x dimmer.
float gSeaSpark = 0.0;
// Review 14: the pixel footprint (m) the wave NORMAL is filtered to (0 = none). Octaves whose cells fall
// below ~2 footprints fade out: grazing views of a rough sea under a low Sun aliased into glittering pixel
// noise that crawled whenever the camera moved (user snapshot 4, the South Atlantic at 630 m).
float gSeaFootM  = 0.0;
// LAKES ARE CALM AT NIGHT (2026-12-21): 0 = a sheltered lake on a still night .. 1 = the open sea's waves (every sea;
// a lake by day 0.15, kLakeDayBreeze). oceanSeaState is an open-sea wind sea (~7 m/s, slope sd ~0.2 with this field's steep crests): on a mountain
// lake it scattered the mirrored sky over +-25 deg, so a night lake mirrored nothing. Over land the wind drops at dusk, and
// under ~1 m/s water carries no capillary waves at all. gSeaBreeze scales the waves' amplitude (seaAmpK) and the
// unresolved ripples' slope variance (seaVarK): slope sd ~0.1 deg an axis on a still night, so a mirrored point is a
// column of ~0.5 deg. (At 0.3 deg and up the satellites' trails over a lake merged into one glow.)
#ifndef SKY_LITE
float gSeaBreeze = 1.0;
float gSeaLandE = 0.0;  // the elevation of the land's skyline seen from this water, rad (waterLandAt; the mirrored points read it)
const float kLakeDayBreeze = 0.15;   // a lake by day: a light breeze over a short fetch (== SatelliteSimWaterPoints.cpp)
#if !defined(SKY_LITE) && !defined(SKY_ENV)
// ── The land mirrored in water (2026-12-22, water_land.comp; terrain.md "Land mirrored in water") ──
// The pass's grid is the scene depth's, in the far cloud layer's image (== water_land.comp wlTexel).
vec2 wlUV(vec3 d)   // where direction d is on that grid (0..1)
{
#ifdef SKY_SENSOR
    if (gSensorLive) {   // (the pass ran on the eye's frame)
        float z = max(dot(d, cloud.eyeCamZ.xyz), 1e-3);
        return vec2(0.5 + 0.5 * dot(d, cloud.eyeCamX.xyz) / (z * cloud.eyeCamX.w),
                    0.5 - 0.5 * dot(d, cloud.eyeCamY.xyz) / (z * cloud.eyeCamY.w));
    }
#endif
    vec3  c = mat3(pc.skyView) * d;
    float k = 0.5 / (max(-c.z, 1e-3) * tan(pc.fovYRad * 0.5));
    return vec2(0.5 + c.x * k / pc.aspect, 0.5 - c.y * k);
}
// rgb the land's light (premultiplied), a its weight; E the skyline's elevation there (rad; 0 none), -1 = no water texel.
vec4 wlRead(vec2 uv, out float E)
{
    ivec2 hs = textureSize(sceneDepthTex, 0), full = imageSize(cloudFarImg);
    int   qy = (full.y * 3 + 7) / 8, y0 = qy + (qy + 1) / 2, nR = full.y - y0;
    vec2  q  = clamp(uv, vec2(0.0), vec2(1.0)) * vec2(hs) - 0.5;
    ivec2 q0 = ivec2(floor(q));
    vec2  f  = q - vec2(q0);
    vec4  c  = vec4(0.0);
    vec2  e  = vec2(0.0);
    for (int k = 0; k < 4; ++k) {
        ivec2 o = ivec2(k & 1, k >> 1);
        ivec2 p = clamp(q0 + o, ivec2(0), hs - 1);
        vec4  s = imageLoad(cloudFarImg, ivec2(p.x + (p.y / nR) * hs.x, y0 + p.y % nR));
        float w = (o.x == 1 ? f.x : 1.0 - f.x) * (o.y == 1 ? f.y : 1.0 - f.y) + 1e-4;
        if (s.a != 0.0) e += vec2(max(s.a, 0.0), 1.0) * w;
        if (s.a > 0.0 && s.r >= 0.0) c += vec4(s.rgb, 1.0) * w;   // (half the texels are shaded)
    }
    E = e.y > 0.0 ? e.x / e.y : -1.0;
    return c;
}
float wlPhi(float x) { return 1.0 / (1.0 + exp(-x * (1.5976 + 0.07056 * x * x))); }   // the normal distribution's integral
// The share of a pixel's facets that mirror land, times the light they mirror: rgb premultiplied, a the share. n the wave
// normal drawn, s2 the slope variance (both axes) below it. The facets seen at view elevation th mirror elevation e with
// weight (e + th) x a Gaussian about the drawn facet's own (their projected area): integrated in closed form below the skyline.
vec4 waterLandAt(vec3 dir, vec3 n, vec3 up, float s2, float dist)
{
    float K = cv2.ciHu.z * (1.0 - smoothstep(100000.0, 180000.0, dist)), E;
    if (K <= 0.0) return vec4(0.0);
    vec4  c0 = wlRead(wlUV(dir), E);
#ifdef SKY_SENSOR
    gSeaLandE = max(E, 0.0);
#endif
    if (E <= 0.0) return vec4(0.0);
    vec3  r   = reflect(dir, n);
    float th  = max(asin(clamp(-dot(dir, up), -1.0, 1.0)), 1e-4);
    float e0  = asin(clamp(dot(r, up), -1.0, 1.0));
    float sg  = max(sqrt(2.0 * s2), 0.5 * pc.fovYRad / float(textureSize(sceneDepthTex, 0).y * 2));
    e0 = max(e0, -1.5 * sg);
    float a = -e0 / sg, b = (E - e0) / sg, m = max(e0 + th, 0.0);
    float pa = 0.3989423 * exp(-0.5 * a * a), pb = 0.3989423 * exp(-0.5 * b * b), Pa = wlPhi(a);
    float C = clamp((m * (wlPhi(b) - Pa) + sg * (pa - pb)) / max(m * (1.0 - Pa) + sg * pa, 1e-6), 0.0, 1.0) * K;
    if (C <= 0.0) return vec4(0.0);
    // Its light: where the facets' directions are mirrored by flat water, about the drawn one's.
    vec3  h  = normalize(r - up * dot(r, up));
    vec4  s  = vec4(0.0);
    int   nT = sg > 0.01 ? 2 : 1;
    for (int j = 0; j < nT; ++j) {
        float ej = clamp(e0 + (nT == 1 ? 0.0 : (float(j) - 0.5) * 2.0 * sg), 0.04 * E, 0.98 * E), eo;
        s += wlRead(wlUV(h * cos(ej) - up * sin(ej)), eo);
    }
    if (s.a <= 0.0) s = c0;
    if (s.a <= 0.0) {   // the edge of the land, between two shaded texels
        float eo;
        s = wlRead(wlUV(dir) + vec2(1.6 / float(textureSize(sceneDepthTex, 0).x), 0.0), eo)
          + wlRead(wlUV(dir) - vec2(1.6 / float(textureSize(sceneDepthTex, 0).x), 0.0), eo);
    }
    return s.a > 0.0 ? vec4(s.rgb * (C / s.a), C) : vec4(0.0);
}
#endif
#define seaAmpK mix(0.005, 1.0, gSeaBreeze)
#define seaVarK mix(0.00015, 1.0, gSeaBreeze * gSeaBreeze)
#else
#define seaAmpK 1.0
#define seaVarK 1.0
#endif
#ifdef SKY_SENSOR
float gSeaS2 = -1.0;    // >= 0: a water pixel, the total slope variance there (the tap's alpha: the mirrored points read it)
#endif

// Hash without Sine (Dave Hoskins, MIT) on the lattice cell reduced mod kSeaCells.
float seaHash(vec2 p) {
    p = mod(p, kSeaCells);
    vec3 q = fract(vec3(p.xyx) * vec3(0.1031, 0.1030, 0.0973) * 0.1);
    q += dot(q, q.yzx + 33.33);
    return fract((q.x + q.y) * q.z);
}
float seaNoise(vec2 p) {
    vec2 i = floor(p);
    vec2 f = p - i;
    vec2 u = f * f * (3.0 - 2.0 * f);
    return -1.0 + 2.0 * mix(
        mix(seaHash(i + vec2(0.0, 0.0)), seaHash(i + vec2(1.0, 0.0)), u.x),
        mix(seaHash(i + vec2(0.0, 1.0)), seaHash(i + vec2(1.0, 1.0)), u.x),
        u.y);
}

#ifndef SKY_LITE
// The swell breaking on a shore: d = metres to it, open = gSurfOpen, foot = the pixel along the view (m); the share of foam. Each wave (its number
// n goes with it) runs in at ~3 m/s, whitens as it nears the shore and in pieces of 30-150 m, other ones for every wave; the sea state says
// how far out (30-75 m) and how wide. Everything drawn hangs on d, posM and n: no line can stand where the shore is not near.
float seaBreakers(vec2 posM, float d, float open, float foot, float seaState) {
    float sw = smoothstep(0.6, 2.6, seaState), W = 30.0 + 46.0 * sw, L = 24.0 + 8.0 * sw;
    if (open <= 0.0 || d >= 1.25 * W) return 0.0;
    float p  = (d + 9.0 * seaNoise(posM * 0.013)) / L + pc.waveTime * 0.125, n = floor(p);
    float r1 = seaHash(vec2(n, 17.0)), r2 = seaHash(vec2(n, 41.0));
    float u  = (p - n - 0.35 - 0.3 * r1) * L;                              // metres behind the front (seaward)
    float piece = seaNoise(posM * 0.016 + floor(vec2(r1 * 97.0, r2 * 89.0)))
                + 0.45 * seaNoise(posM * 0.05 + floor(vec2(r2 * 61.0, r1 * 71.0)));
    float dW  = d / W, thr = -0.05 - 0.4 * sw + 0.8 * dW * dW + 0.5 * (r2 - 0.5);
    float on  = smoothstep(thr, thr + 0.35, piece);
    if (on <= 0.0) return 0.0;
    float wl  = 1.6 + 2.2 * sw, a = 0.5 * foot;
    float front = smoothstep(-1.0 - a, 0.3 * a, u) * (1.0 - smoothstep(wl, 2.2 * wl + a, u)) * (1.8 * wl / (1.8 * wl + 0.6 * foot));
    float trail = 0.4 * smoothstep(0.0, 2.0, u) * exp(-max(u, 0.0) / (4.0 + 5.0 * sw)) * (0.5 + 0.5 * seaNoise(posM * 0.3));
    return clamp(front + trail, 0.0, 1.0) * on * open * (1.0 - smoothstep(0.75 * W, 1.25 * W, d)) * smoothstep(0.0, 3.0, d);
}
#endif

// Review 23: 2-component value noise whose lattice repeats every `period` cells (period divides kSeaCells x the caller's scale,
// so the field stays periodic) — for the large-scale warp below.
vec2 seaHash2P(vec2 p, float period) {
    p = mod(p, period);
    vec3 q = fract(vec3(p.xyx) * vec3(0.1031, 0.1030, 0.0973) * 0.1);
    q += dot(q, q.yzx + 33.33);
    return fract((q.xx + q.yz) * q.zy);
}
vec2 seaNoise2P(vec2 p, float period) {
    vec2 i = floor(p);
    vec2 f = p - i;
    vec2 u = f * f * (3.0 - 2.0 * f);
    return -1.0 + 2.0 * mix(
        mix(seaHash2P(i + vec2(0.0, 0.0), period), seaHash2P(i + vec2(1.0, 0.0), period), u.x),
        mix(seaHash2P(i + vec2(0.0, 1.0), period), seaHash2P(i + vec2(1.0, 1.0), period), u.x),
        u.y);
}

// Review 25/27: one level of the far-sea ripple (sat_sky.frag's ocean branch): cells of kRipT[k] octave-0 cells, on the
// wave lattice and on it turned 45 deg (integer [1 1; -1 1]), so the blobs lose one lattice's axis-aligned edges. A
// function of k alone: the blend between two levels must see the SAME pattern for a level on either side of it.
const float kRipT[11] = float[11](1.0, 2.0, 4.0, 8.0, 16.0, 30.0, 60.0, 120.0, 240.0, 600.0, 1200.0);
vec2 seaRippleLevel(int k, vec2 v0, float dr)
{
    float t = kRipT[k], P = kSeaCells / t;
    vec2  o = vec2(3.7, 1.9) * float(k);
    vec2  n = seaNoise2P(v0 / t + vec2(mod(dr / t, P), 0.0) + o, P);
    vec2  vR = mod(vec2(v0.x + v0.y, v0.y - v0.x), kSeaCells);
    vec2  r = seaNoise2P(vR / t + vec2(0.0, mod(dr / t, P)) + o.yx + vec2(7.1, 2.3), P);
    return 0.65 * n + 0.55 * r;
}

float seaOctave(vec2 uv, float choppy) {
    uv += seaNoise(uv);
    const float kW = 2.0 * PI / 6.0;     // ridge period 6 cells (the original 2 pi, made commensurate)
    vec2 a   = mod(uv, 6.0) * kW;
    vec2 wv  = 1.0 - abs(sin(a));
    vec2 swv = abs(cos(a));
    wv = mix(wv, swv, wv);
    return pow(1.0 - pow(wv.x * wv.y, 0.65), choppy);
}

float seaHeight(vec2 posM, float seaTime, int nOct) {
    // Octave 0's argument, reduced into one period (posM is small: |hitPt.xy| + one wrapped period).
    vec2  v   = mod(vec2(posM.x * 0.75, posM.y) * kSeaFreq, kSeaCells);
    // Review 23: a smooth 2D warp of the whole field over several ridge lengths (24 and 8 cells: ~430 / ~140 m), so the
    // ridges meander. The octaves' own warp (seaOctave) adds ONE scalar to both axes, a shift along the diagonal only,
    // and the ridge lattice read as a square grid (user snap 2). Its lattices repeat every 50 / 150 cells, i.e. once
    // per kSeaCells, so the field stays exactly periodic; the integer octave matrix carries the warp to every octave
    // (local shear ~0.6 < 1: no folds).
    v += cloud.seaTune.y * seaNoise2P(v / 24.0, 50.0) + cloud.seaTune.z * seaNoise2P(v / 8.0 + vec2(5.0, 41.0), 150.0);   // "Sea warp" / "detail" (review 24)
    float amp = kSeaHeight * gSeaAmp, choppy = kSeaChoppy + gSeaChoppy, tf = 1.0;
    float h   = 0.0;
    [[dont_unroll]] for (int i = 0; i < nOct; i++) {
        vec2  arg = mod(v * kSeaOctA[i], kSeaCells);
        float ts  = mod(seaTime * tf, kSeaCells);
        // The octave's cell: 1/kSeaFreq shrunk by |[2 1; -1 2]|^i = sqrt(5)^i and its integer scale.
        float lodW = (gSeaFootM > 0.0)
                   ? clamp((1.0 / kSeaFreq) / (pow(2.2360680, float(i)) * kSeaOctA[i]) / gSeaFootM - 1.0, 0.0, 1.0) : 1.0;
        if (lodW <= 0.0) break;   // finer octaves are smaller still
        float d   = seaOctave(arg + ts, choppy);
        // Review 23: the second component on a lattice turned 45 degrees (the integer [1 1; -1 1], x1.41, so still
        // periodic): on the same axes the two stacked into a square grid of ridges (user snap 2).
              d  += seaOctave(mod(vec2(arg.x + arg.y, arg.y - arg.x), kSeaCells) - ts, choppy);
        h  += d * amp * lodW;
        v   = mod(vec2(2.0 * v.x + v.y, 2.0 * v.y - v.x), kSeaCells);   // integer [2 1; -1 2]
        tf *= 1.9; amp *= 0.22;
        choppy = mix(choppy, 1.0, 0.2);
    }
    return h;
}

// Geometry pass (3 octaves default): used in height-map trace. Octave count is UBO-tunable
// (cloud.oceanSeaOctaves, perf session 24) — this is called up to 10x per ocean pixel by
// heightMapTracing's secant refinement, so it's a direct multiplicative cost lever.
float seaMap(vec2 posM, float pHeight, float seaTime) {
    return pHeight - seaHeight(posM, seaTime, clamp(int(cloud.oceanSeaOctaves), 1, 8));
}

// Fragment pass (5 octaves default): used for high-quality normal computation. Octave count is
// UBO-tunable (cloud.oceanDetailOctaves, perf session 24).
float seaMapDetail(vec2 posM, float pHeight, float seaTime) {
    return pHeight - seaHeight(posM, seaTime, clamp(int(cloud.oceanDetailOctaves), 1, 8));
}

#if !defined(SKY_LITE) && !defined(SKY_ENV) && !defined(SKY_SENSOR) && !defined(SKY_NO_CLOUDS) && !defined(SKY_TERRAIN_ONLY)
#define SEA_GLITTER
#include "sea_glitter.glsl"
// The slope variance (both axes) the wave normal drawn here lacks: seaHeight's octaves as the footprint filter (foot, m),
// the normal's own step (eps, m) and the wave range's fade (blend) leave them. Measured on the function
// (qa evidence issue_20261229_201906, offline/ref.py): 0.168 x amplitude^2 in all, within 12% at every footprint.
float seaLostVar(float foot, float eps, float blend)
{
    vec3  w = clamp(vec3(17.857, 3.993, 1.190) / max(foot, 1e-3) - 1.0, 0.0, 1.0);   // seaHeight's lodW, octaves 0-2
    vec3  e = eps * vec3(0.137, 0.654, 1.82);
    float kept = dot(vec3(0.0625, 0.0543, 0.0262), w * w / (1.0 + e * e)) * (1.0 - blend) * (1.0 - blend);
    return gSeaAmp * gSeaAmp * max(0.1677 - kept, 0.0) * (1.0 + 0.2 * gSeaChoppy);
}
// The satellites' glitter (terrain.md "The satellites' glitter"): eight facets of this pixel's patch of sea, of slopes round
// the drawn normal n's with the variance s2 it lacks, each mirroring the map of the sources (sea_glitter.comp). The facets
// stand on the Sun sparkles' lattices (posC the unjittered sea point; footX / footA the pixel across and along the view, m)
// and lean round with time. pe = the sea point from the eye's foot. x the beams' light for a unit of irradiance, yzw the
// flares', both in this pass's units.
vec4 seaGlitter(vec3 dir, vec3 n, vec3 up, vec2 pe, vec2 posC, float footX, float footA, float s2, int N)
{
    ivec2 org = glitOrg(imageSize(cloudFarImg), N);
    vec3  e1  = normalize(vec3(up.z, 0.0, -up.x)), e2 = cross(up, e1);
    float nu  = max(dot(n, up), 0.05);
    vec2  s0  = -vec2(dot(n, e1), dot(n, e2)) / nu;
    float sg2 = max(s2 - 0.5 * kGlitBlur * kGlitBlur, 1e-5);
    float hl  = length(dir.xy);
    vec2  hz  = hl > 1e-6 ? dir.xy / hl : vec2(1.0, 0.0);
    float azS = atan(hz.y, hz.x) / 0.39269908, o0 = floor(azS), frO = azS - o0;
    vec4  sum = vec4(0.0);
    [[dont_unroll]] for (int j = 0; j < 4; ++j) {
        float oj = o0 + float(j & 1), th = oj * 0.39269908;
        vec2  ax = vec2(cos(th), sin(th));
        float cd = abs(dot(ax, hz)), sd = sqrt(max(1.0 - cd * cd, 0.0));
        float lu = log2(max(8.0 * sqrt(footA * footA * cd * cd + footX * footX * sd * sd), 0.03125));   // (2 footprints / 0.25 m)
        float lv = log2(max(8.0 * sqrt(footA * footA * sd * sd + footX * footX * cd * cd), 0.03125));
        float fl = 0.5 * (fract(lu) + fract(lv));
        float ku = floor(lu) + float(j >> 1), kv = floor(lv) + float(j >> 1);
        ivec2 cid = ivec2(floor(vec2(dot(posC, ax), dot(posC, vec2(-ax.y, ax.x))) / (0.25 * exp2(vec2(ku, kv)))));
        uint  hh = uint(cid.x) * 0x8da6b343u ^ uint(cid.y) * 0xd8163841u
                 ^ (uint(ku + 7.0) * 0xcb1ab31fu + uint(kv + 7.0) * 0x165667b1u + uint(int(oj) & 15) * 0x27d4eb2du);
        hh ^= hh >> 16; hh *= 0x7feb352du; hh ^= hh >> 15; hh *= 0x846ca68bu; hh ^= hh >> 16;
        uint  h2 = hh * 0x9e3779b9u + 0x632be5abu;
        h2 ^= h2 >> 15; h2 *= 0x2c1b3c6du; h2 ^= h2 >> 12;
        vec4  u  = (vec4(float(hh & 0xFFFFu), float(hh >> 16), float(h2 & 0xFFFFu), float(h2 >> 16)) + 0.5) / 65536.0;
        // Two of the cell's facets: their slope's size (a Beckmann radius, one from each half of its distribution) stays, its
        // direction turns.
        float ph = 6.2831853 * u.y + (0.4 + 1.0 * u.z) * (u.w < 0.5 ? -1.0 : 1.0) * mod(pc.waveTime, 6283.1853);
        vec4  acc = vec4(0.0);
        for (int k = 0; k < 2; ++k) {
            float a = ph + 3.1415927 * float(k) + 2.0 * fract(u.w * 2.0);
            vec2  t = s0 + sqrt(-sg2 * log(1.0 - 0.5 * (float(k) + u.x) * 0.99999)) * vec2(cos(a), sin(a));
            float ln = sqrt(1.0 + dot(t, t));
            vec3  f = (up - e1 * t.x - e2 * t.y) / ln;
            float c = -dot(f, dir);
            if (c <= 0.0) continue;                          // turned away from the eye
            vec3  w = dir + f * (2.0 * c);
            if (dot(w, up) <= 0.0) continue;                 // into the next wave
            w = normalize(w + vec3(pe * (max(w.z, 0.0) / kGlitSatM), 0.0));
            w.z = max(w.z, 0.0);
            float sc = 1.0 - c, sc2 = sc * sc;
            ivec2 px = clamp(ivec2((glitDisc(w) * 0.5 + 0.5) * float(N)), ivec2(0), ivec2(N - 1));
            acc += imageLoad(cloudFarImg, org + px) * ((0.02 + 0.98 * sc2 * sc2 * sc) * c * ln);
        }
        sum += acc * (((j & 1) == 0 ? 1.0 - frO : frO) * ((j >> 1) == 0 ? 1.0 - fl : fl) * 0.5);
    }
    // What of the patch the eye sees: the facets hide each other (Smith, about the drawn normal; 1.2 = this sea's peaked
    // crests hide more than a Gaussian field of the same variance: the ray-traced reference, 2.5 .. 50 deg within 8%).
    float nv = max(dot(n, -dir), 0.03), av = nv / sqrt(max(1.2 * s2 * (1.0 - nv * nv), 1e-8));
    float gv = av < 1.6 ? (3.535 * av + 2.181 * av * av) / (1.0 + 2.276 * av + 2.577 * av * av) : 1.0;
    return sum * (PI * gv * nu / nv);
}
#endif

// Sea state (2026-09-30): the wave amplitude as a multiple of the old fixed sea (~1 on an average day), from
// the weather cube over ~40 km (storms: cover x convective type, and rain), the westerly belts (the roaring
// forties/fifties) and a slow regional wind. dE = the point's ECEF direction. Scaled by "Sea state from
// weather" (cloud.oceanState.z: 0 = always 1).
// The map's rain over this point of the sea (~40 km, the march's own rain rule): the sky TAA's storm trails.
float gSeaRain = 0.0;
float oceanSeaState(vec3 dE) {
    float g = cloud.oceanState.z;
    gSeaRain = 0.0;
    if (g <= 0.0) return 1.0;
    float dph  = cloud.cloudPhase * cloud.layers[0].driftMult;
    vec3  dMap = vec3(dE.x * cos(dph) - dE.y * sin(dph), dE.x * sin(dph) + dE.y * cos(dph), dE.z);
    vec4  w    = textureLod(earthCloudsCube, dMap, 4.0);
    float storm = smoothstep(0.45, 0.85, w.r) * (0.35 + 0.65 * smoothstep(0.35, 0.8, w.g)) + 0.6 * w.b;
    gSeaRain = max(w.b, smoothstep(0.75, 1.0, w.r) * (0.3 + 0.7 * smoothstep(0.55, 0.9, w.g)));
    float latA  = abs(dE.z);                                   // sin |lat|
    float belt  = smoothstep(0.5, 0.71, latA) * (1.0 - smoothstep(0.87, 0.94, latA));   // ~30-45 .. 60-70 deg
    float wind  = 0.5 + 0.28 * sin(3.1 * dE.x + 5.0 * dE.y + 1.3) + 0.22 * sin(4.7 * dE.z - 2.3 * dE.x + 0.4);
    float s     = (0.3 + 0.35 * wind + 0.35 * belt + 0.9 * storm) / 0.65;
    // A tropical cyclone's wind (2026-10-23, cloud.seaCyc*: the two nearest): rising to vmax at the radius of maximum
    // wind, (rmw / r)^0.6 beyond (surfaceWindAt's profile), calm in the eye. The sea state ~ (U / 9 m/s)^1.3 (a wind sea's
    // height goes with U^2, its slopes less), up to 5x (~10 m waves by a Category 3 eyewall): the waves, whitecaps and the surf on a coast it makes landfall on.
    for (int k = 0; k < 2; ++k) {
        float rmw = cloud.seaCycA[k].w;
        if (rmw <= 0.0) continue;
        float r = acos(clamp(dot(dE, cloud.seaCycA[k].xyz), -1.0, 1.0)) * R_EARTH;
        float reach = cloud.seaCycB[k].y;
        if (r >= reach) continue;
        float U = cloud.seaCycB[k].x * (r < rmw ? smoothstep(0.2, 1.0, r / rmw) : pow(rmw / r, 0.6))
                * (1.0 - smoothstep(0.6 * reach, reach, r));
        s = max(s, min(pow(U / 9.0, 1.3), 5.0));
        gSeaRain = max(gSeaRain, 0.6 * smoothstep(20.0, 40.0, U));
    }
    return max(0.25, 1.0 + (s - 1.0) * g);
}

// ── Thin-shell cloud layer evaluator ─────────────────────────────────────────
// Intersects a sphere shell at R_EARTH + shellAltM, samples earthCloudsTex at the
// hit point's geographic lat/lon (Earth-fixed UV + per-layer longitude drift), and
// blends the result into `color`.
//
// Lighting uses dot(normalize(cloudPointECEF), sunDirECEF) — the sun angle at the
// cloud's own geographic location, NOT the observer's sun elevation.  This ensures
// clouds on the dark side of Earth are dark regardless of where the observer is.
// Not in SKY_LITE (2026-11-22, issue_20261121_160405: "There aren't any clouds in planetarium mode by design"): the
// preset's coverage is 0, so the flat stand-in drew nothing there and cost 21.7 KB of its SPIR-V budget
// (render-pipeline.md). A Planetarium user who raises the coverage by hand gets no cloud.
#ifndef SKY_LITE
void evalCloudLayer(
    vec3  obsPos,  vec3 dir,  float tSurface,
    vec3  enuX,    vec3 enuY, vec3  enuZ,
    vec3  sunDirECEF,
    float odRcam,  float odMcam,
    float coverage, float density, float sunGain, float sunGainZenith,
    float shellAltM, float driftMult, float alphaMax, float mipLod,
    float cloudPhase,
    float obsEffH, float volumetricPair,
    vec3  skyOnlyColor,
    inout vec3 color)
{
    // Runtime-tunable scattering strength — shadows the physical base constants (common.glsl)
    // with the user-facing "Rayleigh gain"/"Mie/haze gain" sliders. See cloud_params.glsl's
    // atmosRayleighGain/atmosMieGain comment for what each one does perceptually.
    //
    // flatRayleighGain ("2D Rayleigh gain") stacks on top of the global Rayleigh gain and applies
    // to THIS function only — the flat 2D paste — so the 3D->2D crossfade can be matched without
    // moving the sky/volumetric look. It lands on both uses of BETA_R below, which is the point:
    // sunColorFlat (the sun's own colour arriving AT the cloud) and attn/airlight (the
    // camera->cloud path) together are what set how red and how washed-out the flat layer reads
    // relative to the volumetric shell it fades into. 1.0 = the previous coupled behaviour
    // exactly. See cloud_params.glsl's flatRayleighGain comment.
    vec3  BETA_R = BETA_R_BASE * cloud.atmosRayleighGain * cloud.flatRayleighGain;
    float BETA_M = BETA_M_BASE * cloud.atmosMieGain;

    vec2  tc = raySphere(obsPos, dir, R_EARTH + shellAltM);
    float t  = (tc.x > 0.001) ? tc.x : tc.y;
    if (t <= 0.001) return;
    if (tSurface > 0.0 && t >= tSurface) return;

    // Crossfade against the volumetric pass, for the two layers it also renders (0 and 1). This
    // has to be computed HERE rather than at the call site, because it depends on t — the
    // distance to the shell along THIS ray — and the call site does not have it. That is the whole
    // point of moving to a distance-keyed fade: it varies across the screen, so near clouds can be
    // volumetric while horizon clouds on the same frame are flat. The weight is the exact
    // complement of cloudMarchCS's, so the two always sum to one.
    if (volumetricPair > 0.5) {
        float altFade  = 1.0 - smoothstep(kCloud3DFadeStart, kCloud3DFadeEnd, obsEffH);
        float distFade = 1.0 - smoothstep(cloud.cloudDistFadeStartM, cloud.cloudDistFadeEndM, t);
        alphaMax *= 1.0 - min(altFade, distFade);
        if (alphaMax < 0.001) return;
    }

    // Hit point in ENU → convert to ECEF for geographic UV and sun-dot
    vec3  hitENU = obsPos + t * dir;
    vec3  cECEF  = hitENU.x * enuX + hitENU.y * enuY + hitENU.z * enuZ;
    float cL     = length(cECEF);
    float cLon   = atan(cECEF.y, cECEF.x);
    float cLat   = asin(clamp(cECEF.z / cL, -1.0, 1.0));

    // The map at this Earth-fixed direction, turned by the per-layer longitude drift into the weather
    // cube's (drifted) frame. The cube's mip 0 is the equirect map's mip 1 (5 km texels).
    float dph   = cloudPhase * driftMult;
    vec3  dE    = cECEF / cL;
    vec3  dMap  = vec3(dE.x * cos(dph) - dE.y * sin(dph), dE.x * sin(dph) + dE.y * cos(dph), dE.z);
    float raw   = textureLod(earthCloudsCube, dMap, max(mipLod, 1.0)).r;   // (the cube's level 0 is 2048: one finer than this was written for)
    float alpha = clamp((raw - (1.0 - coverage)) * density, 0.0, alphaMax);
    if (alpha <= 0.0) return;

    // Sun angle at the cloud's geographic position — independent of observer location
    float cloudSunDot  = dot(normalize(cECEF), sunDirECEF);
    float cloudDayFrac = smoothstep(-0.1, 0.15, cloudSunDot);
    // See cloud_march.comp's cloudMarchCS sunGainCurve comment — same horizon/zenith blend.
    float sunGainCurve = mix(sunGain, sunGainZenith,
                             smoothstep(0.0, max(cloud.sunGainElevBand, 0.02),
                                        clamp(cloudSunDot, 0.0, 1.0)));
    // Soft-compressed rather than the old raw product. This term fed straight into the composite
    // unbounded, so a sunGain tuned to give the VOLUMETRIC path good sunsets drove the flat layer
    // hard into pure white — the two paths respond to the same slider completely differently,
    // because the volumetric accumulates through transmittance while this is a single multiply.
    // 1-exp(-x) is ~x for small x (dim clouds unchanged) and asymptotes to 1 instead of clipping,
    // which is also about right physically: a fully lit cloud's albedo is ~0.7-0.9, not unbounded.
    // Spectral sun colour at the CLOUD's own geographic position. This term used to be a pure
    // white vec3, which is precisely why raising sun gain only ever made 2D clouds BRIGHTER and
    // never orange: the flat path had no wavelength-dependent factor anywhere in it, while the
    // volumetric path multiplies by sunColorCloud — its own optDepth-derived sun transmittance at
    // shell entry. This is the same integral, evaluated in ECEF from the cloud point toward the
    // sun, so at a grazing sun the long air path extinguishes blue and green and what actually
    // reaches the cloud is genuinely orange/red rather than white scaled up.
    //
    // The soft 1-exp(-x) compression below then works per channel, so at high gain red saturates
    // first and the colour survives instead of washing to white the way a scaled grey did.
    //
    // dbgSkipSunOD() makes optDepth return 0, hence vec3(1.0) — exactly the old white behaviour —
    // so the existing sun-OD knockout bit isolates this cleanly at zero extra plumbing.
    // Two details here are copied deliberately from cloudMarchCS's sunColorCloud block rather
    // than reinvented, because getting either one wrong shifts the HUE relative to the volumetric
    // path — which is exactly what the first version of this did (2D read distinctly redder):
    //
    //   * BETA_M * 1.1, not BETA_M. Mie extinction is wavelength-neutral, so it is the term that
    //     dilutes Rayleigh's red with grey. Using a 10% weaker Mie coefficient than the volumetric
    //     leaves proportionally less grey in the mix, i.e. a MORE saturated red, for the same
    //     geometry.
    //   * The Earth-shadow gate. raySphere against R_EARTH first: if the sun ray from this cloud
    //     point enters the planet, the cloud is in Earth's shadow and gets no sunlight at all.
    //     Without it, optDepth happily integrates a chord that passes underground — where its
    //     max(0, length-R_EARTH) altitude clamp reads maximum air density the whole way — yielding
    //     an enormous, extremely red-shifted colour just past the terminator. The volumetric has
    //     already gone to zero there, so that band was the "dark red" tail with no 3D counterpart.
    //     cloudDayFrac's smoothstep only fades this out by cloudSunDot = -0.1, leaving the whole
    //     sunset band running on the ungated value.
    //
    // SUN_INTENSITY is deliberately NOT copied — the flat path's magnitude calibration lives in
    // sunGain * flatSunGainScale instead, and folding in a second large constant would just move
    // where those sit. Only the wavelength RATIO has to match, and it now does.
    vec3  sunColorFlat = vec3(0.0);
    vec2  tSunEarth    = raySphere(cECEF, sunDirECEF, R_EARTH);
    if (!(tSunEarth.x > 0.0 && tSunEarth.y > 0.0)) {
        vec2 tSunAtm = raySphere(cECEF, sunDirECEF, R_ATMOS);
        if (tSunAtm.y > 0.0) {
            vec2 odSun = optDepth(cECEF, sunDirECEF, tSunAtm.y);
            sunColorFlat = exp(-(BETA_R * odSun.x + BETA_M * 1.1 * odSun.y));
        }
    }
    vec3  cloudLit     = sunColorFlat * (max(0.0, cloudSunDot + 0.1) * sunGainCurve) * cloudDayFrac;

    // Moonlight — this flat path had no night-side light source at all (cloudDayFrac zeroes
    // cloudLit once the sun sets), unlike the volumetric shell's moonContrib (cloud_march.comp)
    // or terrain's own moonContribTerrain. Same geographic-dot gate as those, and reuses
    // cloud.moonGain so all three stay calibrated to the same brightness.
    NK_DECL(nkF)
    vec3  moonDir3     = normalize(NK(nkF).xyz);
    vec3  moonDirECEF  = moonDir3.x * enuX + moonDir3.y * enuY + moonDir3.z * enuZ;
    float cloudMoonDot = dot(normalize(cECEF), moonDirECEF);
    float moonLit      = max(0.0, cloudMoonDot) * NK(nkF).w;
    vec3  moonContrib  = vec3(0.92, 0.95, 1.0) * NK_TINT * moonLit * cloud.moonGain;

    // ── Twilight sky ambient (flat 2D path) ──────────────────────────────────────────────────
    // Until this was added the flat layer had NO ambient term of any kind — its only light
    // sources were direct sun (cloudLit, which cloudDayFrac drives to zero at the terminator) and
    // moonlight. The volumetric shell has had a twilight ambient since session 28: sky-lit cloud
    // at dusk/dawn, so clouds read consistently against the sky-lit TERRAIN beside them instead
    // of dropping dark while the ground is still visibly blue. Across the 3D->2D crossfade that
    // asymmetry read as flat clouds going black through twilight while the volumetric ones next
    // to them stayed blue — the airlight term below is NOT a substitute, since that is light
    // scattered in FRONT of the cloud (so it grows with distance and vanishes on near clouds),
    // not downwelling sky light falling ON it.
    //
    // Deliberately a near-verbatim copy of cloudMarchCS's twilightAmbient + skyAmbientBase blocks
    // (same bell, same fixed widths, same UBO edges, same 6-step zenith integral, same
    // cloud-anchored p0) — matching the crossfade is the entire purpose of this term, so anything
    // reinvented here would just have to be re-matched by hand afterwards. Keep the two in sync;
    // same standing rule as the rest of the duplicated cloud code in this file.
    //
    // Three deliberate differences from the volumetric copy:
    //   * The volumetric's `mix(0.3, 0.9, hNorm)` becomes the constant kFlatAmbientHeightMix.
    //     That factor is its vertical shading ramp across a cloud COLUMN, and a flat shell has no
    //     column — 0.6 is that ramp's own midpoint, i.e. what a full column averages to.
    //   * The anchor is this layer's own shell hit point rather than a march entry point, and
    //     needs no altitude clamp: a cloud shell sits at 2-11 km by construction, decades inside
    //     R_ATMOS, so the guard the volumetric keeps has nothing to guard against here.
    //   * The whole block is gated on twilightWeight > 0. That is EXACT, not an approximation —
    //     the weight is a bell, zero in full daylight and zero deep into night — and it keeps six
    //     optDepth calls off every daylit cloud pixel, which at full resolution matters.
    //
    // BETA_R here is the flat-scaled one (flatRayleighGain), so this term's colour tracks the 2D
    // Rayleigh slider the same way sunColorFlat and attn do. That is intended: all three are "how
    // this path sees the atmosphere", and splitting them would make the 2D slider shift hue.
    vec3 twilightAmbient = vec3(0.0);
    {
        // Widths are fixed; only the edges move. Both constants match cloudMarchCS exactly.
        const float kTwilightRiseWidth = 0.2;
        const float kTwilightFallWidth = 0.3;
        const float kFlatAmbientHeightMix = 0.6;
        float twiHi = cloud.twilightBandHi;
        float twiLo = cloud.twilightBandLo;
        float twilightRise = 1.0 - smoothstep(twiHi - kTwilightRiseWidth, twiHi, cloudSunDot);
        float twilightFall = smoothstep(twiLo, twiLo + kTwilightFallWidth, cloudSunDot);
        float twilightWeight = twilightRise * twilightFall;
        float twiGain = cloud.cloudTwilightAmbientGain * cloud.flatTwilightAmbientGain;

        if (twilightWeight > 0.0 && twiGain > 0.0) {
            // Downwelling sky light AT the cloud: a short zenith-ray single-scattering integral
            // anchored on the cloud point itself, not on the observer. Anchoring at the observer
            // is only equivalent when the two are co-located (true from the ground, badly false
            // from orbit, where you can be over the night side looking at a cloud that is still
            // in full twilight) — see the long note on this in cloud_march.comp.
            vec3 skyAmbientBase = vec3(0.0);
            vec3 p0     = cECEF;
            vec3 zenith = normalize(p0);
            vec2 tSA    = raySphere(p0, zenith, R_ATMOS);
            if (tSA.y > 0.0) {
                const int N_Z = 6;
                float zSeg   = tSA.y / float(N_Z);
                float cosAUp = dot(zenith, sunDirECEF);
                float pR_up  = 0.75 * (1.0 + cosAUp * cosAUp);
                float odR_z = 0.0, odM_z = 0.0;
                float skyAmbientBaseM = 0.0;
                vec2  shZ = earthShadowSpan(p0, zenith, sunDirECEF);
                for (int zi = 0; zi < N_Z; ++zi) {
                    vec3  sp = p0 + zenith * ((float(zi) + 0.5) * zSeg);
                    float h  = max(0.0, length(sp) - R_EARTH);
                    float dR = exp(-h / H_R) * zSeg;
                    float dM = exp(-h / H_M) * zSeg;
                    odR_z += dR;  odM_z += dM;
                    // The step's sunlit share (earthShadowLit; it was the midpoint's all-or-nothing test).
                    vec2 lit = earthShadowLit(shZ, float(zi) * zSeg, float(zi + 1) * zSeg);
                    if (lit.x <= 0.0) continue;   // this step is in Earth's shadow
                    if (lit.x < 1.0) {
                        sp = p0 + zenith * lit.y;
                        float hl = max(0.0, length(sp) - R_EARTH);
                        dR = exp(-hl / H_R) * zSeg * lit.x; dM = exp(-hl / H_M) * zSeg * lit.x;
                    }
                    vec2 tSun  = raySphere(sp, sunDirECEF, R_ATMOS);
                    vec2 sunOD = (tSun.y > 0.0) ? optDepth(sp, sunDirECEF, tSun.y) : vec2(0.0);
                    vec3 tau      = BETA_R * (odR_z + sunOD.x) + BETA_M * 1.1 * (odM_z + sunOD.y);
                    vec3 attnStep = exp(-tau);
                    skyAmbientBase  += attnStep * dR;
                    skyAmbientBaseM += dot(attnStep, vec3(1.0 / 3.0)) * dM;
                }
                float pM_up = phaseM(cosAUp);
                skyAmbientBase = SUN_INTENSITY * (pR_up * BETA_R * skyAmbientBase
                                                + vec3(pM_up * BETA_M * skyAmbientBaseM));
            }
            twilightAmbient = skyAmbientBase * kFlatAmbientHeightMix * twilightWeight * twiGain;
        }
    }

    // Compression applied to LUMINANCE, then scaled back onto the original colour, rather than
    // per channel. This is what caused the reported yellow -> orange -> red -> dark red march
    // across a single sunset while the volumetric only went orange -> dark orange.
    //
    // Per-channel 1-exp(-x) is a saturating curve, so it compresses BRIGHT channels harder than
    // dim ones. On a sunset colour like (1.0, 0.5, 0.2) it lifts green and blue relative to red —
    // it DESATURATES. How much depends on absolute magnitude: near x=0 the curve is the identity
    // (no desaturation at all, full sunset red), and at large x every channel pins near 1 (heavy
    // desaturation, toward yellow/white). So as the sun sets and cloudLit's magnitude falls, the
    // flat layer slides continuously from the compressed end of that curve to the linear end,
    // traversing the whole hue range on the way down. The volumetric never does this because it
    // has no per-channel compressor at all — it accumulates linearly through transmittance.
    // flatSunGainScale (~4x) put this path even deeper into the compressed regime to begin with,
    // which is why its bright end read as yellow rather than orange.
    //
    // Compressing the luminance and rescaling preserves chromaticity exactly, so the hue is now
    // whatever sunColorFlat says it is at every brightness — the same thing the volumetric does.
    // The magnitude roll-off (the reason this compressor exists: an unbounded product drove the
    // flat layer to pure white at volumetric-tuned sun gains) is unchanged.
    //
    // Note this can leave an individual channel above 1.0 for a strongly tinted colour, where the
    // per-channel form could not. That is correct for an HDR value feeding the tone map below, but
    // it is a real change in what this function can return.
    vec3  litSum       = cloudLit + moonContrib + twilightAmbient;
    float litLum       = dot(litSum, vec3(0.2126, 0.7152, 0.0722));
    vec3  cloudColor   = litSum * ((1.0 - exp(-litLum)) / max(litLum, 1e-4));

    // Aerial perspective. `color` at this point already holds the atmosphere's own inscattered
    // light along this ray (the N_VIEW loop that ran before this function), the same value the
    // terrain/ocean surfAttn path adds its own lit color on top of. Without this, a straight
    // mix() to cloudColor*attn at high alpha throws that inscattered light away and replaces it
    // with a plain Beer-Lambert-dimmed cloud color, which trends to black/dark-red at grazing
    // angles (attn shrinks, and BETA_R/BETA_M dim blue harder than red) instead of fading into
    // the horizon haze the way the volumetric clouds do via their additive cloudA/cloudB
    // composite. Blending toward `color` by (1-attn) — the fraction of light scattered INTO the
    // path between the cloud and the camera — fixes that.
    //
    // BUT `color` here is the FULL accumulated ray color, not just sky inscatter — over a terrain
    // hit it already has the ground's own lit surface (including night-lights, `surfColor *
    // surfAttn`, added earlier in main()) folded in. Blending toward it by a flat `(1-attn)`
    // therefore leaked ground light through this layer via a path that has nothing to do with
    // `alpha`/`alphaMax` at all — reported as "opacity scale has zero effect once alpha already
    // saturates," and worst from orbital altitude specifically because `attn` (camera-to-cloud
    // atmosphere) is naturally lower over that much longer path, so the leaked fraction is larger
    // exactly where this layer is doing the most work (the 3D->2D crossfade's flat regime).
    // Gating the leak by `(1-alpha)` fixed THAT leak, but it over-corrected: `(1-alpha)` also
    // zeroes out the airlight (atmosphere-scattered sunlight added INTO the camera-to-cloud
    // segment) for exactly the fully-opaque case, which is the one case that most needs it — a
    // solid horizon-hugging deck at real distance (this is the common case at the true horizon:
    // the shell's own curvature-limited entry point is already 100+ km out at ground level) has
    // `attn` crushed toward zero by BETA_R/BETA_M over that path, so with no airlight term
    // `cloudColor * attn` alone collapses toward black and, because BETA_R/BETA_M extinguish
    // blue/green harder than red, does so through an increasingly saturated yellow/red before
    // going dark — reported as horizon clouds rendering "too yellow, red, and dark" instead of
    // fading into the same orange sunset glow the sky around them already correctly shows.
    //
    // Fix: split `color` into its sky-only part (`skyOnlyColor`, captured in main() right after
    // the N_VIEW atmosphere loop and before any ground/surface light is added) and whatever
    // ground contributed on top (`groundLeak = color - skyOnlyColor`). Airlight drawn from the
    // sky-only part is legitimate regardless of alpha — it represents light scattered in FRONT of
    // the cloud, not whatever is behind it — so it is weighted only by `(1-attn)` and, to match
    // the volumetric shell's own airlight (cloud_march.comp's `airlight`, weighted by how opaque
    // the cloud itself is), by `alpha`: a fully opaque cloud gets the full sky-glow substitute for
    // its own extinguished light, a clear pixel gets none. `groundLeak` keeps exactly the previous
    // `(1-alpha)`-gated treatment, so the original leak fix is untouched.
    vec3 attn       = exp(-(BETA_R * odRcam + BETA_M * 1.1 * odMcam));
    vec3 groundLeak = color - skyOnlyColor;
    vec3 airlight   = skyOnlyColor * (1.0 - attn) * alpha;
    vec3 cloudSeen  = cloudColor * attn + airlight + groundLeak * (1.0 - attn) * (1.0 - alpha);
    color = mix(color, cloudSeen, alpha);
}
#endif // !SKY_LITE

// (cloudDensity lived here — dead since the cloud march moved to cloud_march.comp, removed in
//  the pipeline-unification pass. Worth knowing if you go looking for it: this copy blended only
//  TWO fixed Z-slices (0.0 / 0.5) and used a fixed 0.2*erosion floor, while cloud_march.comp's
//  live version blends THREE (0.0 / 0.28 / 0.56) piecewise and takes its erosion floor from the
//  UBO. Another genuine drift that stayed invisible because this copy was already unreachable.)

// ── Cloud raymarch diagnostics ────────────────────────────────────────────────
// Set CLOUD_DEBUG to 1-5 to replace cloud output with a diagnostic overlay.
// Set to 0 for normal rendering.
//
//  1 = 2D coverage at column entry — white=overcast, black=clear.
//      Question: Is the coverage map causing a solid overcast everywhere?
//
//  2 = hNorm of FIRST cloud hit — red=hit near base, green=hit near top, dark-blue=no hit.
//      Question: Are all clouds at the same altitude (should show varying colour if 3D)?
//
//  3 = Fraction of march steps where d>0 — white=solid cloud in this column, black=clear.
//      Question: Is the march mostly in cloud (overcast) or mostly clear (scattered)?
//
//  4 = noiseUVW at march midpoint — R=X, G=Y, B=Z noise coords.
//      Question: Is the noise actually varying in 3D, or is one axis stuck constant?
//
//  5 = posZ value at first cloud hit — greyscale [0,1].
//      Question: Is posZ (the Z anti-banding offset) actually varying across the image?
//      UNIFORM GREY = posZ is constant for all visible pixels = geographic UV barely changes
//      within the visible cloud footprint from ground level. This confirms the Z-layer
//      banding is caused by posZ not spanning enough geographic range from the surface.
#define CLOUD_DEBUG 0

// NOTE: the description below is HISTORY. cloud_shadow.comp no longer exists — the shadow is now
// marched per pixel inside cloud_march.comp from this pixel's own terrain hit point (see
// cloudGroundShadow there) and arrives in cloudTargetB.a. Kept because the reasoning about why
// full-res per-pixel shadowing was too expensive in session 23 still explains why the current
// version runs at half resolution rather than here.
//
// cloudShadowFactor() removed (C15-perf follow-up, session 23) — it was the dominant
// remaining surface-level cloud cost (full-res, ~every terrain/ocean pixel, up to 64
// steps each). Its CloudParams UBO slot reverted to `pad0`, and the CLOUD_ISOLATE_COLH/SHADOW
// debug switches that existed only to isolate this function's seam bugs went with it.
// Cloud shadowing on terrain/ocean is BACK as of C12 (session 32+) via a different mechanism:
// cloud_shadow.comp precomputes the same shadow transmittance once per low-res grid texel
// (128x128) instead of once per screen pixel, sampled here as an O(1) texture read — see
// directSun below.

// cloudMarch()/cirrusMarch() moved to shaders/cloud_march.comp (half-res compute pass —
// C15-perf). main() below now samples cloudTargetA/cloudTargetB (bindings 10/11) instead
// of calling these directly. See TERRAIN_PLAN.md session 23 log for the design.

#ifdef SKY_ENV
// The aurora along this ray: the main renderer marches it in cloud_march.comp (screen space), so the
// env variant runs its own short march through the curtain shell with the same auroraSampleAt(),
// the ocean reflection's recipe with more steps. Handles an observer above, inside or below the shell.
vec3 envAurora(vec3 obsPos, vec3 dir, float tSurface, vec3 enuX, vec3 enuY, vec3 enuZ, vec3 sunDirECEF)
{
    if (cloud.auroraGain <= 0.0) return vec3(0.0);
    vec2 tOut = raySphere(obsPos, dir, R_EARTH + kAuroraShellOuterM);
    if (tOut.y <= 0.0) return vec3(0.0);
    vec2 tIn = raySphere(obsPos, dir, R_EARTH + kAuroraShellInnerM);
    float obsR = length(obsPos);
    float t0 = max(tOut.x, 0.0), t1 = tOut.y;
    if (obsR > R_EARTH + kAuroraShellInnerM) {
        if (tIn.x > 0.0) t1 = tIn.x;              // from above or inside: stop at the curtain base
    } else if (tIn.y > 0.0) {
        t0 = max(t0, tIn.y);                       // from below: start where the ray leaves the base
    }
    if (tSurface > 0.0) t1 = min(t1, tSurface);
    if (t1 <= t0) return vec3(0.0);
    const int N = 16;
    float seg = (t1 - t0) / float(N);
    vec3 acc = vec3(0.0);
    for (int i = 0; i < N; ++i) {
        vec3 rp = obsPos + dir * (t0 + (float(i) + 0.5) * seg);
        acc += auroraSampleAt(rp, enuX, enuY, enuZ, sunDirECEF, pc.waveTime, cloud.stormStrength);
    }
    float ext = pow(10.0, -0.4 * atmExtinctionMag(obsPos, dir, 0.0, cloud.extinctionCoeff));
    return acc * seg * kAuroraScale * cloud.auroraGain * ext;
}

// Cell of a unit direction on the star grid's cube (SatelliteSim::starEnvCell mirrors it).
uint starEnvCell(vec3 d, uint G)
{
    vec3 a = abs(d);
    uint face;
    vec2 uv;
    if (a.x >= a.y && a.x >= a.z) { face = d.x > 0.0 ? 0u : 1u; uv = d.yz / a.x; }
    else if (a.y >= a.z)         { face = d.y > 0.0 ? 2u : 3u; uv = d.xz / a.y; }
    else                         { face = d.z > 0.0 ? 4u : 5u; uv = d.xy / a.z; }
    uvec2 ij = uvec2(clamp(ivec2((uv * 0.5 + 0.5) * float(G)), ivec2(0), ivec2(int(G) - 1)));
    return (face * G + ij.y) * G + ij.x;
}

// The stars along ECEF direction dEcef, as the main view draws them (point_style.glsl: the same
// display flux D per magnitude), at a pixel angle pAng: each a Gaussian of the main view's PSF width in
// pixels of THIS render, carrying the energy it has on the main screen — so in a probe texel a faint
// star averages away as it would, and in a mirror (pixels the size of the screen's) it is the star.
// Display units (the caller divides by the viewer's exposure).
vec3 envStars(vec3 dEcef, float pAng)
{
    float th = pc.gmst; // ECEF → ECI (the sim's Earth rotation angle)
    vec3 d = vec3(cos(th) * dEcef.x - sin(th) * dEcef.y, sin(th) * dEcef.x + cos(th) * dEcef.y, dEcef.z);
    uint G = uint(starHdr1.z + 0.5);
    uint cell = starEnvCell(d, G);
    uint a = starCells[cell], b = starCells[cell + 1u];
    const float k = 1.3287712; // 0.4 · log2(10)
    float dl = exp2(-k * starHdr0.y * (starHdr0.z - starHdr0.x));
    float s0 = starHdr0.w, pRef = starHdr1.x;
    vec3 acc = vec3(0.0);
    for (uint n = a; n < b; ++n) {
        uint i = starCells[n];
        vec4 r0 = starRec[2u * i];
        vec3 e = d - r0.xyz;
        float th2 = dot(e, e); // chord² ≈ angle² at these sizes
        float D = max(exp2(-k * starHdr0.y * (r0.w - starHdr0.x)) - dl, 0.0);
        float sPx = clamp(s0 * sqrt(max(D, 1.0)), s0, starHdr1.y);
        float sig = sPx * max(pAng, 1e-6);
        if (D <= 0.0 || th2 > 9.0 * sig * sig) continue;
        // Energy D·2π(s0·pRef)² spread over this Gaussian.
        float peak = D * (s0 * pRef) * (s0 * pRef) / (sig * sig);
        acc += starRec[2u * i + 1u].rgb * peak * exp(-0.5 * th2 / (sig * sig));
    }
    return acc;
}

// A direction in this (satellite's) ENU frame, in the MAIN observer's ENU frame — the frame of the
// Milky Way and zodiacal bases (cloud.envMainObsDir).
vec3 envMainEnuDir(vec3 d, vec3 enuX, vec3 enuY, vec3 enuZ)
{
    vec3 e = d.x * enuX + d.y * enuY + d.z * enuZ;
    vec3 mX, mY, mZ;
    enuBasis(cloud.envMainObsDir.xyz, mX, mY, mZ);
    return vec3(dot(e, mX), dot(e, mY), dot(e, mZ));
}
#endif

// ── The Moon as a body (2026-09-30) ───────────────────────────────────────────────────────────────
// Fraction of a disc of angular radius a covered by one of radius b at separation d (radians).
float discOverlapFrac(float a, float b, float d) {
    if (d >= a + b) return 0.0;
    if (d <= abs(b - a)) return b >= a ? 1.0 : (b * b) / (a * a);
    float c1 = clamp((d * d + a * a - b * b) / (2.0 * d * a), -1.0, 1.0);
    float c2 = clamp((d * d + b * b - a * a) / (2.0 * d * b), -1.0, 1.0);
    float k  = max((-d + a + b) * (d + a - b) * (d - a + b) * (d + a + b), 0.0);
    return (a * a * acos(c1) + b * b * acos(c2) - 0.5 * sqrt(k)) / (PI * a * a);
}
// The Sun's true angular radius (rad): from its distance, ~0.2624 deg in July .. 0.2711 in January, which
// decides total vs annular (CPU sunAngRTrue).
#define kSunAngR (cloud.taaJitter.w)
const float kMoonRkm  = 1737.4;
// The Moon's map (binding 2, 2026-10-27, tools/make_moon_maps.py): equirectangular in selenographic longitude /
// latitude, RGB the LROC WAC albedo, A the LOLA height (km). b = a direction in the Moon's body frame (x 0 deg lon on
// the equator, y 90 E, z the north pole: cloud.moonPrime / moonPole on the CPU's IAU rotation model).
vec2 moonMapUV(vec3 b) {
    return vec2(atan(b.y, b.x) * (0.5 / PI) + 0.5, 0.5 - asin(clamp(b.z, -1.0, 1.0)) * (1.0 / PI));
}
#if !defined(SKY_LITE) && !defined(SKY_ENV)
// The share of the Sun's disc a point of the Moon sees over the heightfield (crater and mountain shadows near the
// terminator): a march toward the Sun in the body frame, the least elevation margin (rad) over the terrain against the
// Sun's angular radius. p0 = the point (km from the Moon's centre, body frame), s = the Sun (body frame), lod0 = the
// pixel's level, relief = x the heights. Steps grow geometrically from 1.5 texels of that level to dMax (km).
float moonTerrainSunVis(vec3 p0, vec3 s, float lod0, float relief, float dMax, float texH) {
    const int kSteps = 14;
    float texKm0 = PI * kMoonRkm / texH;                        // a level-0 texel (km)
    float dMin = max(1.5 * texKm0 * exp2(lod0), 1.0);
    dMax = max(dMax, dMin * 2.0);
    float ratio = pow(dMax / dMin, 1.0 / float(kSteps - 1));
    float d = dMin, minA = 1.0;
    for (int k = 0; k < kSteps; ++k) {
        vec3  q  = p0 + s * d;
        float r  = length(q);
        float lodK = max(lod0, log2(d / (4.0 * texKm0)));     // coarser as the step grows: no aliasing far out
        float hT = textureLod(moonTex, moonMapUV(q / r), lodK).a * relief;
        minA = min(minA, (r - kMoonRkm - hT - 0.03) / d);
        if (minA < -2.0 * kSunAngR) break;
        d *= ratio;
    }
    return clamp(0.5 + 0.5 * minA / max(kSunAngR, 1e-4), 0.0, 1.0);
}
#endif
// The fraction of the Sun a point sees past the Moon (a solar eclipse): p = Earth-centred ENU, metres.
float moonSunVisible(vec3 p, vec3 sunD) {
    if (cloud.moonMisc.y < 0.5) return 1.0;
    return eclipseSunVis(p * 1e-3, sunD, 0.0);                  // eclipse.glsl: the same shadow the clouds take
}
// Second-order light inside the Moon's shadow: the share of the sky light it keeps there, scattered in from the
// sunlit air around it (the dark blue zenith of totality; single scattering alone left it black).
#ifdef SKY_SENSOR
const float kEclipseMultiScatter = 2.0 * kEclipseSensorFar;   // photometric (eclipse.glsl, kEclipseSensorFar)
#else
const float kEclipseMultiScatter = 2.0;
#endif
const float kCoronaGain = 0.4;   // the corona's radiance per unit of solarCoronaAt (relative to the drawn disc)


// ── The solar corona at totality (2026-10-03) ──────────────────────────────────────────────────────────────────
// Radiance relative to the drawn Sun disc's, around the Moon's black disc. Evaluated only near totality and within
// kCoronaMaxR solar radii of the Sun (main's caller), so it costs nothing the rest of the time.
//  - Fibres follow a DIPOLE's field lines (sin^2(theta)/r constant) out to the source surface (kCoronaRss, ~2.5 R),
//    radial beyond: each point is mapped to its line's footpoint angle on the limb, and the fibres are the legacy
//    cirrus noise volume (cloudNoiseTex) read on a circle of footpoints — fine across the lines, stretched ~20x along
//    them. Polar plumes fan out, low-latitude lines arch toward the equator.
//  - Streamers: the same volume, coarse, so a few broad bright bundles follow the same lines and taper into cusps.
//  - Brightness: Baumbach's K-corona profile (r^-7, r^-17 inner, r^-2.5 outer), the outer term carried by streamers.
//  - Prominences and the chromosphere: H-alpha pink at the limb, above the Moon's edge where it is narrower than the
//    Sun's chromosphere (near second and third contact) or where a prominence stands taller.
// The Sun's rotation axis is taken as the ecliptic pole (7 deg off), projected on the sky.
const float kCoronaMaxR = 9.0;     // solar radii
const float kCoronaRss  = 2.5;     // source surface: closed field below, radial above
#ifndef SKY_SUN_SHADOW   // (the full variants draw solarCoronaDyn)
vec3 solarCoronaAt(vec3 dir, vec3 sunD)
{
    vec3  q  = dir - sunD * dot(dir, sunD);
    float lq = length(q);
    float rS = lq / kSunAngR;                                     // solar radii from the centre (sin: exact here)
    if (rS < 1.0 || rS > kCoronaMaxR) return vec3(0.0);
    vec3  pole = normalize(cloud.eclipticPoleENU.xyz - sunD * dot(cloud.eclipticPoleENU.xyz, sunD));
    vec3  e2   = cross(sunD, pole);
    float cP = dot(q, pole) / lq, sP = dot(q, e2) / lq;          // position angle from the pole (cos, sin)
    // The footpoint of the field line through here: sin(theta0) = sin(theta) / sqrt(r), r held at the source surface.
    float s0 = abs(sP) / sqrt(min(rS, kCoronaRss));
    // Mirrored about the solar equator: the two hemispheres' lines meet there (the current sheet), and a footpoint taken
    // from either side made the fibres jump along it — a straight seam out of the limb.
    vec2  foot = vec2(sqrt(max(1.0 - s0 * s0, 0.0)), sign(sP) * s0);
    float lr = log(rS);
    float nF = texture(cloudNoiseTex, vec3(foot * 2.6, 0.37 + lr * 0.12)).r;            // fibres
    float nE = texture(cloudNoiseTex, vec3(foot * 6.3, 0.11 + lr * 0.25)).g;            // finer filaments
    float nS = texture(cloudNoiseTex, vec3(foot * 0.42 + 0.5, 0.71 + lr * 0.02)).r;     // streamers
    float fib  = smoothstep(0.2, 0.85, 0.65 * nF + 0.35 * nE);
    float strm = smoothstep(0.42, 0.72, nS);
    float inner = 1.425 * pow(rS, -7.0) + 2.565 * pow(rS, -17.0);
    float outer = 0.0532 * pow(rS, -2.2);
    // The streamers' stalks: a narrow sheet along the solar equator past ~1.5 R, where the lines from both poles meet.
    float stalk = exp(-(cP * cP) / (0.012 + 0.004 * rS)) * smoothstep(1.2, 2.2, rS) * (0.4 + 0.9 * strm);
    float B = inner * (0.45 + 1.1 * fib) + outer * (0.4 + 6.0 * strm + 4.0 * stalk) * (0.35 + 1.3 * fib);
    B *= 1.0 - smoothstep(0.55 * kCoronaMaxR, kCoronaMaxR, rS);         // no edge at the cut-off radius
    // Pearl white, a touch warmer at the limb.
    vec3  col = B * mix(vec3(0.86, 0.92, 1.0), vec3(1.0, 0.95, 0.86), exp(-(rS - 1.0) * 6.0));
    // Prominences: a few arches/tufts on the limb, up to ~0.1 R; the chromosphere a thin rim (~0.015 R).
    float nP   = texture(cloudNoiseTex, vec3(vec2(cP, sP) * 1.9 + 0.3, 0.83 + (rS - 1.0) * 0.9)).r;
    float hP   = 0.14 * smoothstep(0.55, 0.8, nP);
    float prom = smoothstep(0.0, 0.004, rS - 1.0) * (1.0 - smoothstep(0.6 * hP, hP + 1e-4, rS - 1.0));
    float chrom = 1.0 - smoothstep(0.008, 0.02, rS - 1.0);
    col += vec3(1.0, 0.16, 0.38) * (4.0 * prom * smoothstep(0.55, 0.7, nP) + 2.0 * chrom);
    return col;
}
#endif

#ifdef SKY_SUN_SHADOW
// ── The dynamic corona (2026-10-28, issue 20261028_220320 "Sun corona work"; reworked 2026-10-30, issue 20261030_141422
// "Corona graphics") ─────────────────────────────────────────────────────────────────────────────────────────────────
// solarCoronaAt's corona with its structure from the CPU (SatelliteSimCorona.cpp fillCorona, a pure function of sim time):
//  - the field lines are a dipole about each limb's NEUTRAL LINE (the warped current sheet where it crosses that limb,
//    corInfo2.yz), the warp fading toward the poles so the two limbs meet there without a seam; the fibres are read at
//    each line's own footpoint, north and south of the sheet apart, cross-faded over a narrow band at the sheet where the
//    stalk is drawn; near maximum the field is weaker (closer to radial, a lower source surface);
//  - the fibres are BAND-LIMITED to the pixel (corFib's footprint weights): the noise volume has no mips, and at the
//    usual field of view the fine fibres were several texels a pixel, so each frame's sky-TAA jitter sampled other
//    fibres: rays that jumped from frame to frame instead of flowing (the report's "extremely choppy"); the fibres now
//    take a coarser octave where the fine one is unresolved (corFib). The fine structure flows outward over days
//    (corInfo.y, a phase mod 4 so every rate wraps seamlessly);
//  - the shape follows the cycle (corInfo.x): near minimum a belt along the sheet and dark polar holes full of plumes;
//    near maximum round near the Sun — but past ~3 R the smooth background falls away faster than the RAYS (the coarse
//    bundles) and the helmet streamers, so the outer corona is beams, not a disc;
//  - helmet streamers (corStr): a broad closed base narrowing to a cusp, then a long stalk bending toward its sheet
//    latitude (corStr[2k].z, blended across the central meridian on the CPU);
//  - out to kCoronaDynMaxR (24 R) with a radial fade over its outer half: no edge (it ended at 9 R);
//  - CMEs (corCme): a limb CME is a bright loop, its legs, a dark cavity and a bright core, its texture expanding with it;
//    it PUSHES the corona: the rays and streamers in its path are swept to its flanks (an angular warp of where the
//    corona is sampled) and stretched outward behind the front; an Earth-directed one is a halo ring that pushes the
//    whole corona outward as it passes. Their fades are in sim time (fillCorona), and a streamer a CME crossed is blown
//    out and reforms over a day.
const float kCoronaDynMaxR = 24.0;
#ifdef SKY_SENSOR
// Photo mode's shares of the two profiles, fitted so that the mean of a ring (2041-04-30, near minimum, with the zodiacal
// light's F corona) is Baumbach's at 1.2 to 5 solar radii.
const float kSensorCorInnerK = 0.47;
const float kSensorCorOuterK = 0.085;
#endif
float corWrap(float a) { return a - 6.2831853 * floor((a + 3.14159265) / 6.2831853); }
float corSq(float x) { return x * x; }
// The noise at a footpoint (apparent latitude l0 on side s): x the fibres, y the coarse ray bundles. tpp = radians of
// footpoint per pixel. The noise volume has no mips, so the fibres are a mip chain by hand: the 2.6x octave where it
// is resolved, else 2.6 / 2^L and 2.6 / 2^(L+1) cross-faded, L from the texels per pixel (a coarser octave is another
// fibre pattern of the same look, never a sub-pixel one the TAA jitter would sample differently every frame); the 6.3x
// filaments only where resolved and inside ~8 R.
vec2 corFib(float l0, float s, float lr, float ph, float tpp)
{
    vec2  foot = vec2(s * cos(l0), sin(l0));
    float L   = max(log2(2.6 * 128.0 * tpp / 2.5), 0.0);
    float Lf  = floor(L), Lt = L - Lf;
    float s0  = 2.6 * exp2(-Lf);
    float zF  = 0.37 + lr * 0.12 - ph;
    float n0  = texture(cloudNoiseTex, vec3(foot * s0 + 0.21 * Lf, zF)).r;
    if (Lt > 0.0) n0 = mix(n0, texture(cloudNoiseTex, vec3(foot * (0.5 * s0) + 0.21 * (Lf + 1.0), zF)).r, Lt);
    float farK = 1.0 - smoothstep(6.0, 9.0, exp(lr));
    float kE = (1.0 - smoothstep(2.5, 6.0, 6.3 * 128.0 * tpp)) * farK;
    float f = 0.5 + 0.65 * (n0 - 0.5) * (1.0 - 0.3 * Lt * (1.0 - Lt));   // (the blend's own loss of contrast, roughly)
    if (kE > 0.0) f += 0.35 * kE * (texture(cloudNoiseTex, vec3(foot * 6.3, 0.11 + lr * 0.25 - 2.0 * ph)).g - 0.5);
    float nS = texture(cloudNoiseTex, vec3(foot * 0.42 + 0.5, 0.71 + lr * 0.02 - 0.25 * ph)).r;
    return vec2(f, nS);
}
vec3 solarCoronaDyn(vec3 dir, vec3 sunD)
{
    vec3  q  = dir - sunD * dot(dir, sunD);
    float lq = length(q);
    float rS = lq / kSunAngR;
    if (rS < 1.0 || rS > kCoronaDynMaxR) return vec3(0.0);
    vec3  pole = normalize(cloud.eclipticPoleENU.xyz - sunD * dot(cloud.eclipticPoleENU.xyz, sunD));
    vec3  e2   = cross(sunD, pole);
    float Y0 = dot(q, pole) / lq, X0 = dot(q, e2) / lq;        // X > 0: the west limb
    float act  = corInfo.x, ph = corInfo.y;
    float psi0 = atan(X0, Y0);                                  // position angle from north, west positive
    // CMEs push the corona: where a corona's material is now came from nearer the CME's axis (angular), and from lower
    // down behind its front (radial). The structure is read at that warped place; its brightness profile is the true one.
    int   nC   = int(corInfo2.x);
    float dPsi = 0.0, rW = rS;
    for (int c = 0; c < nC; ++c) {
        vec4  a = corCme[2 * c], b = corCme[2 * c + 1];
        float Rf = a.z, push = b.w;
        if (push <= 0.0) continue;
        float behind = smoothstep(Rf * 1.15 + 0.4, Rf * 0.8, rS);   // 1 behind the front, 0 well ahead of it
        if (b.x > 0.5) {
            rW = 1.0 + (rW - 1.0) * (1.0 - 0.3 * push * behind * smoothstep(0.3 * Rf, Rf, rS));
        } else {
            float u  = corWrap(psi0 - a.x) / a.y;
            float au = abs(u);
            float sh = 0.55 * a.y * push * behind * sign(u) * min(au, 1.0) * exp(-corSq(max(au - 1.0, 0.0)) / 1.2);
            dPsi += sh;
            rW = 1.0 + (rW - 1.0) * (1.0 - 0.35 * push * behind * exp(-0.6 * u * u));
        }
    }
    float psi  = psi0 - dPsi;
    float X = sin(psi), Y = cos(psi);
    float side = X >= 0.0 ? 1.0 : -1.0;
    float ell  = atan(Y, abs(X));                               // apparent latitude on this limb
    float lr   = log(rW);
    float beta = side > 0.0 ? corInfo2.z : corInfo2.y;
    float cl   = cos(ell);
    float m    = ell - beta * cl * cl;                          // latitude from the neutral line
    float rss  = mix(2.5, 1.7, act);
    float m0   = acos(clamp(cos(m) / sqrt(min(rW, rss)), 0.0, 1.0));
    m0 = mix(m0, abs(m), 0.45 * act);
    float wN   = smoothstep(-0.05, 0.05, m);
    float cN   = cos(m0);
    float lN   = m0 + beta * cN * cN, lS = -m0 + beta * cN * cN;
#ifdef SKY_SENSOR
    float tpp  = gSensorPixA / lq;   // (Live View's own pixel, not the eye's)
#else
    float tpp  = (pc.fovYRad / cloud.skyScreenH) / lq;          // radians of position angle per pixel here
#endif
    vec2  nz   = corFib(wN >= 0.5 ? lN : lS, side, lr, ph, tpp);
    if (wN > 0.001 && wN < 0.999)                               // the band at the sheet: both footpoints
        nz = mix(corFib(lS, side, lr, ph, tpp), corFib(lN, side, lr, ph, tpp), wN);
    float fib  = smoothstep(0.2, 0.85, nz.x);
    float strmN = smoothstep(0.48, 0.76, nz.y);

    float inner = 1.425 * pow(rS, -7.0) + 2.565 * pow(rS, -17.0);
    float outer = 0.0532 * pow(rS, -2.2);
#ifdef SKY_SENSOR
    inner *= kSensorCorInnerK;
    outer *= kSensorCorOuterK;   // Baumbach's r^-2.5 term is the F corona, the zodiacal block's there: electrons only here
#endif
    // The shape: a belt along the sheet near minimum (the flattened corona), round near maximum.
    float belt   = exp(-m * m / (2.0 * corSq(mix(0.32, 1.2, act))));
    float innerK = mix(0.65 + 0.55 * belt, 1.0, act);
    float outerK = mix(0.2 + 1.7 * belt, 1.0, act);
    // Past ~3 R the smooth background falls away (an extra r^-2), the rays more slowly (past ~9 R): beams, not a disc.
    float bgFar  = 1.0 / (1.0 + corSq(rS / 3.0));
    float rayFar = 1.0 / (1.0 + corSq(rS / 7.0));
    // Polar coronal holes (open field from high footpoints) near minimum: dark, with fine plumes.
    float holeK = (1.0 - act) * smoothstep(0.9, 1.15, m0);
    float plume = 0.0;
    float kPl = 1.0 - smoothstep(1.5, 4.0, 15.0 * 128.0 * tpp);
    if (holeK > 0.001) {
        float nPl = texture(cloudNoiseTex, vec3(vec2(side * cos(m0), sin(m0)) * 15.0, 0.53 + lr * 0.03 - 0.5 * ph)).r;
        plume = holeK * mix(0.25, smoothstep(0.5, 0.85, nPl), kPl);
    }
    // Helmet streamers.
    float sIn = 0.0, sOut = 0.0;
    int   nS  = int(corInfo.z);
    float bend0 = 1.0 - exp(-(rW - 1.0) / 1.2);
    for (int k = 0; k < nS; ++k) {
        vec4  a = corStr[2 * k], b = corStr[2 * k + 1];
        float d   = corWrap(psi - a.x - corWrap(a.z - a.x) * b.w * bend0);   // base -> sheet (position angles, CPU)
        float hlm = smoothstep(b.z + 0.35, b.z - 0.5, rW);       // the closed helmet below its cusp
        float w   = mix(b.y * (1.0 + 0.08 * rW), b.x * (0.65 + 0.5 * smoothstep(1.0, 1.6, rW)), hlm);
        float pr  = a.w * exp(-0.5 * d * d / (w * w));
        sIn  += pr * hlm;
        sOut += pr * (0.25 + 0.75 * (1.0 - hlm));
    }
    // The current sheet's own stalk along the neutral line (strongest near minimum).
    float sheet = exp(-(m * m) / (0.012 + 0.004 * rW)) * smoothstep(1.2, 2.2, rW) * (1.0 - 0.6 * act);
    float B = inner * innerK * (1.0 - 0.5 * holeK) * (0.45 + 1.1 * fib) * (1.0 + 1.6 * sIn)
            + outer * (outerK * (1.0 - 0.6 * holeK) * ((0.4 + 0.6 * strmN) * bgFar + 4.5 * strmN * rayFar + 3.0 * sheet * rayFar)
                       + 5.0 * sOut) * (0.35 + 1.3 * fib)
            + (0.8 * inner + 1.6 * outer * rayFar) * plume;
    // CMEs.
    float cmeB = 0.0, cav = 0.0;
    vec2  P    = rS * vec2(X0, Y0);
    for (int c = 0; c < nC; ++c) {
        vec4  a = corCme[2 * c], b = corCme[2 * c + 1];
        float Rf = a.z;
        if (b.x > 0.5) {
            if (rS > 1.6 * Rf) continue;   // (past the ring: nothing)
            // a halo: the expanding front's edge, brighter on the side of its source; its texture expands with it
            float nH = texture(cloudNoiseTex, vec3(vec2(X0, Y0) * 2.2 + b.y * 0.013, 0.61 + 0.08 * rS / Rf + 0.01 * Rf)).r;
            float ring = exp(-corSq((rS - Rf * (0.92 + 0.16 * nH)) / (0.16 * Rf))) * (0.55 + 0.45 * b.z * cos(psi0 - a.x));
            cmeB += a.w * 0.12 * pow(Rf, -1.8) * (ring * (0.5 + nH) + 0.25 * smoothstep(Rf, 0.85 * Rf, rS) * nH);
        } else {
            vec2  u  = vec2(sin(a.x), cos(a.x));
            float sw = sin(a.y);
            float rad = Rf * sw / (1.0 + sw);
            vec2  C  = u * (Rf - rad);
            vec2  dv = P - C;
            float dist = length(dv);
            vec2  dn = dv / max(dist, 1e-4);
            float rel = dist / rad;
            float ang  = acos(clamp(dot(P / rS, u), -1.0, 1.0));
            // (outside the shell and clear of the legs: nothing to read; the whole field is on screen in a narrow view)
            if (rel > 1.9 && (rS > Rf - rad || abs(ang - a.y) > 0.3)) continue;
            // its texture is fixed on the bubble (angle round it, relative radius): it grows with the CME instead of
            // being read at another depth of the volume as the front moves (the old one boiled as it expanded)
            float nL = texture(cloudNoiseTex, vec3(dn * 1.7 + b.y * 0.013, 0.27 + 0.12 * rel + 0.004 * Rf)).r;
            float nS2 = texture(cloudNoiseTex, vec3(dn * 5.1 + b.y * 0.017, 0.43 + 0.05 * rel)).g;   // strands
            float shell = exp(-corSq((rel - (0.9 + 0.2 * nL)) / (0.2 + 0.05 / rad))) * (0.55 + 0.45 * dot(dn, u))
                        * (0.25 + 1.5 * nL * nL) * (0.7 + 0.6 * nS2);
            float legs = exp(-corSq((ang - a.y) / 0.08)) * (1.0 - smoothstep(Rf - 1.4 * rad, Rf - rad, rS)) * smoothstep(1.0, 1.4, rS)
                       * (0.6 + 0.8 * nS2);
            vec2  cc   = C - u * 0.3 * rad;
            float core = b.z * exp(-dot(P - cc, P - cc) / corSq(0.3 * rad)) * (0.4 + 1.2 * nL);
            cav = max(cav, (1.0 - smoothstep(0.55 * rad, 0.95 * rad, dist)) * smoothstep(1.4, 2.0, Rf) * min(a.w, 1.0));
            cmeB += a.w * 0.1 * pow(Rf, -1.7) * (shell + 0.4 * legs + 1.2 * core);
        }
    }
    B = B * (1.0 - 0.55 * clamp(cav, 0.0, 1.0)) + cmeB;
    // No edge: the last half of the field fades out (the F-corona and the zodiacal light go on).
    B *= 1.0 - smoothstep(0.4 * kCoronaDynMaxR, kCoronaDynMaxR, rS);
#ifdef SKY_SENSOR
    vec3  col = vec3(B);   // radiance: no display lift, and Thomson scattering keeps the Sun's colour
#else
    // The coronagraph's display (the occulter): a radial lift, as coronagraph images are shown.
    B *= mix(1.0, pow(rS, corInfo2.w), corInfo.w);
    vec3  col = B * mix(vec3(0.86, 0.92, 1.0), vec3(1.0, 0.95, 0.86), exp(-(rS - 1.0) * 6.0));
#endif
    // Prominences (evolving with the phase) and the chromosphere.
    if (rS < 1.2) {
#ifdef SKY_SENSOR
        // Photo mode: the chromosphere 7 arcsec deep (the Moon covers it but near second and third contact) and prominences
        // up to ~60 arcsec: tufts a few degrees of limb wide, in strands. The eye's rim is twice as deep and twice as wide.
        float nPw = texture(cloudNoiseTex, vec3(vec2(Y0, X0) * 3.7 + 0.3, 0.83 - 3.0 * ph)).r;
        float nPs = texture(cloudNoiseTex, vec3(vec2(Y0, X0) * 11.0 + 0.7, 0.41 + (rS - 1.0) * 2.5 - 3.0 * ph)).g;
        float xP  = rS - 1.0, kP = smoothstep(0.60, 0.80, nPw);
        float hS  = 0.065 * kP * (0.45 + 1.1 * nPs);
        float prS = kP * (1.0 - smoothstep(0.35 * hS, hS + 1e-4, xP)) * (0.35 + 1.3 * smoothstep(0.35, 0.75, nPs));
        float chS = 1.0 - smoothstep(0.004, 0.009, xP);
        return col + vec3(1.0, 0.16, 0.38) * (5.0 * prS + 8.0 * chS);
#endif
        float nP   = texture(cloudNoiseTex, vec3(vec2(Y0, X0) * 1.9 + 0.3, 0.83 + (rS - 1.0) * 0.9 - 3.0 * ph)).r;
        float hP   = 0.14 * smoothstep(0.55, 0.8, nP);
        float prom = smoothstep(0.0, 0.004, rS - 1.0) * (1.0 - smoothstep(0.6 * hP, hP + 1e-4, rS - 1.0));
        float chrom = 1.0 - smoothstep(0.008, 0.02, rS - 1.0);
        col += vec3(1.0, 0.16, 0.38) * (4.0 * prom * smoothstep(0.55, 0.7, nP) + 2.0 * chrom);
    }
    return col;
}
#endif

#ifdef SKY_SUN_SHADOW
// ── The refraction table (2026-10-26; GroundBeamsBuf's refr* block, SatelliteSimRefraction.cpp) ─────────────────────
// Saemundsson's refraction (rad) at apparent elevation e (rad), for a ground eye.
float refrSaem(float e) { float h = degrees(max(e, -0.0175)); return radians((1.02 / tan(radians(h + 10.3 / (h + 5.11)))) / 60.0); }
// The table at apparent elevation e: xyz = refraction per channel (rad; >= 1 = the ray ends on the surface), w = rms
// angle-of-arrival jitter (rad); cols = the air columns along the bent path (x < 0: none, use the straight Chapman one).
vec4 refrLookup(float e, out vec4 cols)
{
    float N = refrInfo.x;
    cols = vec4(-1.0);
    if (N < 1.5) return vec4(vec3(e >= 0.0 ? refrSaem(e) : 0.0), 0.0);
    float u = refrMap.w + asinh((e - refrMap.x) / refrMap.y) / refrMap.z;
    int   n = int(N);
    if (u >= 1.0) {   // above the table: Saemundsson's shape, the jitter falling as 1 / sqrt(sin e)
        float eTop = refrMap.x + refrMap.y * sinh(refrMap.z * (1.0 - refrMap.w));
        return vec4(vec3(refrInfo.y * refrSaem(e)), refrE[2 * (n - 1)].w * sqrt(max(sin(eTop), 1e-3) / max(sin(e), 1e-3)));
    }
    float fi = max(u, 0.0) * float(n - 1);
    int   i  = min(int(fi), n - 2);
    float w  = clamp(fi - float(i), 0.0, 1.0);
    vec4  a0 = refrE[2 * i], a1 = refrE[2 * i + 2];
    vec3  hit = max(step(1.0, a0.xyz), step(1.0, a1.xyz));
    vec3  R  = mix(mix(a0.xyz, a1.xyz, w), (w < 0.5) ? a0.xyz : a1.xyz, hit);   // at a surface edge: the nearest entry
    cols = (hit.y > 0.5) ? refrE[2 * ((w < 0.5) ? i : i + 1) + 1] : mix(refrE[2 * i + 1], refrE[2 * i + 3], w);
    return vec4(R, mix(a0.w, a1.w, w));
}
// The optical depth of those columns: Rayleigh, Mie (x 1.1 extinction, as sunPathTauExact), ozone, the haze near clouds.
vec3 refrTau(vec4 c, vec3 BR, float BM, float hazeK)
{
    return BR * c.x + vec3(BM * 1.1 * c.y) + atmOzoneBeta() * c.z + vec3(hazeK * BM * c.w);
}
// ── Sunspots (2026-10-27, issue 20261027_000948) ──────────────────────────────────────────────────────────────────
// Active regions as BIPOLAR GROUPS on the solar sphere (SatelliteSimRefraction.cpp fillSunspots: a pure function of sim
// time, in the 11-year cycle's numbers, latitudes and Joy's-law tilts, rotating with the Sun's differential rotation;
// the Sun's Fury's flare region near the central meridian on 2041-05-28). Each group is a leader spot (west, nearer
// the equator), a follower or a cluster of followers, and a scatter of PORES: pinprick dots with no penumbra. Only
// spots past ~2500 km have an umbra inside a ragged, filamented penumbra; a complex (delta) group has umbrae sharing
// one penumbra. Faculae brighten the groups toward the limb. Sizes are in the sphere's radius (the DRAWN disc).
// The Sun's Fury's region (2026-11-17) is flagged by complexity cx = 2 (CPU: kFurySpotMsh / refraction.fury_spot_msh
// sets its size): its leader is a COMPLEX of five umbrae with their penumbrae merged, its followers larger.
//
// Eclipse glasses (2026-11-17, the View popup / hud.right_panel.eclipse_glasses -> refrSpotInfo.w): the disc at its true
// radius, as through a solar filter — limb darkening, spots, the Moon's bite in black — at a display level of its own
// (kGlassesGain x the tint x the disc's transmittance / the centre's air transmittance), with no glare, aureole or lens
// flare. NOT physics: real glasses darken everything else to black; here the rest of the frame keeps its exposure.
const float kGlassesGain = 1.8;
const vec3  kGlassesTint = vec3(1.0, 0.5, 0.18);    // the orange of black-polymer eclipse glasses
uint spHashU(uint x)
{
    x ^= x >> 16; x *= 0x7feb352du; x ^= x >> 15; x *= 0x846ca68bu; x ^= x >> 16;
    return x;
}
float spH(uint s, uint i) { return float(spHashU(s * 0x9E3779B1u + i * 0x85EBCA77u + 0x165667B1u) >> 8) * (1.0 / 16777216.0); }

#ifdef SKY_SENSOR
// Value noise on a lattice, -1 .. 1; wrapX > 0: the x lattice repeats every wrapX cells (an angle round a spot).
float phNoise(vec2 x, int wrapX, uint sd)
{
    vec2  fl = floor(x), f = x - fl;
    ivec2 i  = ivec2(fl);
    f = f * f * (3.0 - 2.0 * f);
    int   x0 = i.x, x1 = i.x + 1;
    if (wrapX > 0) { x0 -= wrapX * int(floor(float(x0) / float(wrapX))); x1 -= wrapX * int(floor(float(x1) / float(wrapX))); }
#define PH_H(a, b) (float(spHashU(uint(a) * 0x9E3779B1u + uint(b) * 0x85EBCA77u + sd) >> 8) * (2.0 / 16777216.0) - 1.0)
    float n = mix(mix(PH_H(x0, i.y), PH_H(x1, i.y), f.x), mix(PH_H(x0, i.y + 1), PH_H(x1, i.y + 1), f.x), f.y);
#undef PH_H
    return n;
}
const float kSunArcsec = 1.0 / 959.6;   // one arcsecond at the disc's centre, in solar radii (the mean disc)
#endif
// One spot: the photosphere factor at distance d (uv offset q) from a spot of radius r, at pixel size aa.
float spotProfile(vec2 q, float r, float aa, uint sd, float penK)
{
    float d  = length(q);
    if (d > 1.6 * r + 2.0 * aa) return 1.0;
    if (r < 0.009) {
        // a pore: a dark dot, its darkness kept when it is smaller than a pixel (area-weighted)
        float w  = max(r, 0.7 * aa);
        float k  = (r * r) / (w * w);
        return 1.0 - 0.62 * k * (1.0 - smoothstep(0.55 * w, 1.25 * w, d));
    }
    float th = atan(q.y, q.x);
    // a ragged outline: low angular orders, the phases per spot
    float rr = r * (1.0 + 0.13 * sin(3.0 * th + 6.28 * spH(sd, 1u)) + 0.07 * sin(5.0 * th + 6.28 * spH(sd, 2u))
                        + 0.04 * sin(9.0 * th + 6.28 * spH(sd, 3u)));
#ifdef SKY_SENSOR
    // Photo mode's telescopes resolve the penumbra: threads ~1.2 arcsec wide and ~10 long, and bundles of them, that also
    // fray its two edges. Each is faded out as it falls under two pixels, so a wide view is the eye's spot.
    float thr = 0.0;
    {
        float k1 = 1.0 - smoothstep(0.25, 0.8, aa / (1.2 * kSunArcsec));
        float k3 = 1.0 - smoothstep(0.25, 0.8, aa / (4.0 * kSunArcsec));
        if (k3 > 0.0) {
            float tw = th + 0.05 * sin(5.0 * d / r + 6.28 * spH(sd, 12u));
            int   n1 = max(int(6.2831853 * r / (1.2 * kSunArcsec)), 8), n3 = max(n1 / 4, 6);
            float u  = tw / 6.2831853 + 0.5;
            thr = 0.45 * k3 * phNoise(vec2(u * float(n3), d / (18.0 * kSunArcsec)), n3, sd * 7u + 3u)
                + 0.55 * k1 * phNoise(vec2(u * float(n1), d / (10.0 * kSunArcsec)), n1, sd * 7u + 5u);
            rr *= 1.0 + 0.09 * thr;
        }
    }
#endif
    float pen = 1.0 - smoothstep(rr - aa, rr + aa, d);
    // the umbra: ~0.42 of the spot, a little off centre, its own outline
    vec2  uo = r * 0.08 * vec2(spH(sd, 4u) - 0.5, spH(sd, 5u) - 0.5);
    float ru = 0.42 * r * (1.0 + 0.10 * sin(4.0 * th + 6.28 * spH(sd, 6u)));
#ifdef SKY_SENSOR
    // (the eye's four-lobed outline is a square at a telescope's scale)
    ru = 0.42 * r * (1.0 + 0.13 * sin(2.0 * th + 6.28 * spH(sd, 6u)) + 0.09 * sin(3.0 * th + 6.28 * spH(sd, 13u))
                         + 0.06 * sin(5.0 * th + 6.28 * spH(sd, 14u)) + 0.04 * sin(8.0 * th + 6.28 * spH(sd, 15u)));
    ru *= 1.0 + 0.24 * thr;
#endif
    float um = 1.0 - smoothstep(ru - aa, ru + aa, length(q - uo));
    // radial penumbral filaments, faded out once they are under ~2 pixels apart
    float nF  = 34.0;
    float fil = 0.07 * sin(nF * th + 4.0 * sin(2.0 * th + spH(sd, 7u) * 6.28)) * (1.0 - smoothstep(0.3, 1.0, aa * nF / max(d, 1e-5)));
#ifdef SKY_SENSOR
    fil = 0.34 * thr;
#endif
    float penV = mix(0.80, 0.66, smoothstep(rr, ru, d)) + fil;   // darker toward the umbra
#ifdef SKY_SENSOR
    // the umbra: a dark core under a lighter rim (its mean stays 0.16), mottled
    float umV = mix(0.10, 0.22, smoothstep(0.2, 1.0, length(q - uo) / max(ru, 1e-6)));
    umV *= 1.0 + 0.35 * phNoise(q / (5.0 * kSunArcsec), 0, sd * 7u + 9u) * (1.0 - smoothstep(0.25, 0.8, aa / (5.0 * kSunArcsec)));
    return mix(1.0, mix(penV, umV, um), pen * penK);
#endif
    return mix(1.0, mix(penV, 0.16, um), pen * penK);
}

// The photosphere factor at sphere point p (unit; -sunD = toward the eye), mu = cos of the emission angle.
float sunspotFactor(vec3 p, float mu, vec3 sunD, float pxS)
{
    int n = int(refrSpotInfo.x + 0.5);
    if (n <= 0) return 1.0;
    vec3  A  = cloud.eclipticPoleENU.xyz;
    A = normalize(A - sunD * dot(A, sunD));
    vec3  B1 = -sunD;
    vec3  B2 = cross(A, B1);
    float lat = asin(clamp(dot(p, A), -1.0, 1.0));
    float lon = atan(dot(p, B2), dot(p, B1));
    float f   = 1.0;
    float fac = 0.0;
    float aa  = max(pxS, 3e-4);
    for (int gi = 0; gi < SUN_GROUP_MAX; ++gi) {
        if (gi >= n) break;
        vec4  ga = refrSpots[2 * gi], gb = refrSpots[2 * gi + 1];
        float E  = ga.z;
        float dl = lon - ga.y;
        dl -= 6.2831853 * round(dl / 6.2831853);
        vec2  q  = vec2(dl * cos(ga.x), lat - ga.x);
        if (dot(q, q) > 2.6 * E * E) continue;
        // the group's axis: the leader to the west (+lon), tilted toward the equator (Joy's law)
        float sg = ga.x >= 0.0 ? 1.0 : -1.0;
        vec2  ax = vec2(cos(gb.x), -sg * sin(gb.x));
        vec2  uv = vec2(dot(q, ax), ax.x * q.y - ax.y * q.x);
        uint  sd = uint(ga.w);
        float env = gb.y, cx = gb.z, sz = gb.w;
        // faculae: the plage round the group, outliving its spots
        fac = max(fac, exp(-dot(uv, uv) / (0.8 * E * E)) * clamp(0.3 + 1.2 * env, 0.0, 1.0));
        float big = smoothstep(0.2, 0.7, sz);
        float rL  = E * (0.16 + 0.10 * big) * sqrt(env) * (0.8 + 0.4 * spH(sd, 10u));
        // the leader, a little west of the axis' middle
        vec2  cL  = vec2(0.42 * E, 0.08 * E * (spH(sd, 11u) - 0.5));
        f = min(f, spotProfile(uv - cL, rL, aa, sd * 31u + 1u, 1.0));
        // a delta group: two more umbrae inside the leader's penumbra; the Fury's (cx 2): five, spread wider, of mixed sizes
        bool  mon = cx > 1.5;
        int   nD  = mon ? 5 : (cx > 0.5 ? 2 : 0);
        for (int k = 0; k < 5; ++k) {
            if (k >= nD) break;
            uint  ix = (k < 2) ? 20u + uint(k) : 150u + uint(k), iy = (k < 2) ? 22u + uint(k) : 160u + uint(k);
            vec2  o  = rL * (mon ? 0.85 : 0.55) * vec2(spH(sd, ix) - 0.5, spH(sd, iy) - 0.5) * 2.0;
            float rk = rL * (mon ? 0.40 + 0.25 * spH(sd, 170u + uint(k)) : 0.55);
            f = min(f, spotProfile(uv - cL - o, rk, aa, sd * 31u + 5u + uint(k), 1.0));
        }
        // the followers: one spot, or a cluster in larger groups
        int nFol = 1 + int(3.0 * big + 0.5);
        for (int k = 0; k < 4; ++k) {
            if (k >= nFol) break;
            float hk = spH(sd, 30u + uint(k));
            // the main follower behind the axis' middle; the others strung between it and the leader
            vec2  cF = (k == 0) ? vec2(-0.40 * E + 0.15 * E * (hk - 0.5), 0.25 * E * (spH(sd, 34u + uint(k)) - 0.5))
                                : vec2((-0.55 + 0.8 * hk) * E, 0.35 * E * (spH(sd, 34u + uint(k)) - 0.5));
            float rF = rL * (k == 0 ? (mon ? 0.85 : 0.70) : (mon ? 0.45 : 0.34)) * (0.6 + 0.7 * spH(sd, 38u + uint(k)));
            f = min(f, spotProfile(uv - cF, rF, aa, sd * 31u + 9u + uint(k), 1.0));
        }
        // pores: pinpricks, crowded near the two poles of the group, a few between
        int nP = 8 + int(14.0 * clamp(sz + 0.3 * cx, 0.0, 1.0));
        for (int k = 0; k < 22; ++k) {
            if (k >= nP) break;
            float h0 = spH(sd, 50u + uint(k)), h1 = spH(sd, 80u + uint(k)), h2 = spH(sd, 110u + uint(k));
            float side = h0 < 0.45 ? 0.40 : (h0 < 0.85 ? -0.40 : 0.0);
            vec2  cP = vec2(side * E + (h1 - 0.5) * (side == 0.0 ? 0.8 : 0.45) * E,
                            (h2 - 0.5) * 0.5 * E);
            float rP = (0.0022 + 0.0045 * spH(sd, 140u + uint(k))) * (0.4 + 0.6 * sqrt(env));
            f = min(f, spotProfile(uv - cP, rP, aa, sd * 31u + 40u + uint(k), 1.0));
        }
    }
    // faculae show toward the limb (their contrast grows as mu falls)
    return f * (1.0 + 0.30 * fac * pow(1.0 - mu, 1.5));
}
#ifdef SKY_SENSOR
// Photo mode's photosphere: the eye's groups (sunspotFactor: the same places, sizes, umbral and penumbral levels) with what
// a telescope resolves. The outlines are frayed by a displacement of 3 to 1 arcsec, and the granulation is cells 1.4 arcsec
// across, bright with dark lanes, ~5 % rms as an 8-inch telescope shows it (14 % resolved), each cell turning over in
// ~10 minutes. Every scale fades out before it is under two pixels, so its mean stays 1 and nothing aliases.
float sensorPhotosphere(vec3 p, float mu, vec3 sunD, float pxS)
{
    vec3  A  = cloud.eclipticPoleENU.xyz;
    A = normalize(A - sunD * dot(A, sunD));
    vec3  B2 = cross(A, -sunD);
    float lat = asin(clamp(dot(p, A), -1.0, 1.0));
    float lon = atan(dot(p, B2), dot(p, -sunD));
    vec2  g  = vec2(lon * cos(lat), lat) / kSunArcsec;           // arcsec on the sphere
    float px = pxS / kSunArcsec;                                 // the pixel, in those arcsec
    vec2  w  = vec2(0.0);
    for (int o = 0; o < 3; ++o) {
        float sc = (o == 0) ? 14.0 : (o == 1) ? 5.5 : 2.4;
        float am = ((o == 0) ? 3.0 : (o == 1) ? 1.7 : 0.8) * (1.0 - smoothstep(0.2, 0.6, px / sc));
        if (am > 0.0) w += am * vec2(phNoise(g / sc, 0, 11u + uint(o)), phNoise(g / sc + 31.7, 0, 21u + uint(o)));
    }
    vec3  east = normalize(cross(A, p));
    vec3  pw = normalize(p + (east * w.x + cross(p, east) * w.y) * kSunArcsec);
    float f  = sunspotFactor(pw, mu, sunD, pxS);
    float kG = 1.0 - smoothstep(0.3, 0.8, px / 1.4);
    if (kG > 0.0) {
        vec2  c  = g / 1.4 + 0.35 * w / 1.4, ci = floor(c), cf = c - ci;
        float d1 = 9.0, d2 = 9.0, br = 0.0;
        for (int j = -1; j <= 1; ++j)
            for (int i = -1; i <= 1; ++i) {
                uint  h = spHashU(uint(int(ci.x) + i) * 0x9E3779B1u + uint(int(ci.y) + j) * 0x85EBCA77u + 77u);
                float h0 = float(h & 1023u) / 1023.0, h1 = float((h >> 10) & 1023u) / 1023.0, h2 = float((h >> 20) & 1023u) / 1023.0;
                float a  = 6.2831853 * (h2 + pc.waveTime / (450.0 + 300.0 * h0));   // (its centre circles: the cells reshape)
                vec2  o  = vec2(float(i), float(j)) + 0.5 + 0.28 * (vec2(h0, h1) - 0.5) * 2.0 + 0.16 * vec2(cos(a), sin(a)) - cf;
                float d  = length(o);
                if (d < d1) { d2 = d1; d1 = d; br = h2; } else d2 = min(d2, d);
            }
        float lane = smoothstep(0.0, 0.35, d2 - d1);             // 0 in the lanes, 1 inside a granule
        f *= 1.0 + kG * mu * (0.15 * (lane - 0.70) + 0.06 * (br - 0.5)) * smoothstep(0.55, 0.95, f);
    }
    return f;
}
#endif
#endif

// Moonlight as SKY BRIGHTNESS (2026-10-29, issue 20261029_182916 "High moon phases should attenuate the Milky Way a lot
// more"): the Moon's scattered light is an additive sky of ~18 mag/arcsec^2 at the full Moon high up (the model the
// stars' naked-eye limit already uses, SatelliteSim::updateStars' Lmoon), ~40x the natural 22. Added to the dark-sky
// gate's background in linear light, so the faint arms go first and only the core survives a bright Moon. `moonK` =
// tm^2 x the Moon's light vs full x the air's share. It replaced a flat (1 - 0.95 moonK) scalar, which left a 38%-lit
// Moon's sky (16x the natural one) dimming the band by a third.
float moonSkyBgMag(float bgMag, float moonK) {
    const float kM = 0.4 * 2.302585093;
    return -(1.0 / kM) * log(exp(-kM * bgMag) + moonK * exp(-kM * 18.0));
}

#ifndef SKY_LITE
// The Reflect-Orbital beams' glow as SKY BRIGHTNESS (2026-12-08, issue_20261208_232622 "Milky way brightness gating"):
// the stars' model term for term (SatelliteSim::starSkyLum, the naked-eye limit's grid), so a sky that gates the faint
// stars out gates the band out too. beamGlowDome[] = sat_orbit.comp's raw glow per sector (fixed point x4096) hugging the
// low sky (0.25 / (el + 0.25))^2; cloud.mwStar2.w = the isotropic glow near a lit site (SatelliteSim::beamSkyIsoRaw);
// faded out over 10-25 km of eye height. The stars take 4 x raw x an 18 mag/arcsec^2 sky: returned here as a ratio to
// the natural 22 one (x 10^1.6), darkSkyArtRatio's unit. 0 with no beam lit (a dark site is unchanged).
// With the beam light volume holding a site (bvAnySite) only the isotropic term counts (issue_20261217_181258 "Black
// triangle above reflect sites"): the volume draws the beams' light as shafts in their own columns, and nothing draws the
// sector dome, so its tent over one 22.5-deg sector (ratio ~100 up to 40 deg elevation from 17 km) gated the Milky Way
// and the zodiacal light out of a hard-edged wedge over the site with no light in its place. SatelliteSim::starSkyLum
// drops the same term (StarSkyTerms::beamDirK) while the volume has sites; the sensor's sky (beamU) skips it too.
float beamSkyRatio(vec3 dir, float eyeH) {
    float secF  = mod(atan(dir.x, dir.y) + 6.283185307, 6.283185307) * (16.0 / 6.283185307) - 0.5;
    int   s0    = int(floor(secF));
    float sf    = secF - float(s0);
    s0 = ((s0 % 16) + 16) % 16;
    float rawAz = mix(float(beamGlowDome[s0]), float(beamGlowDome[(s0 + 1) % 16]), sf) * (1.0 / 4096.0);
    float elF   = 0.25 / (max(dir.z, 0.0) + 0.25);
#ifndef SKY_ENV
    if (bvAnySite()) rawAz = 0.0;
#endif
    return (1.0 - smoothstep(10000.0, 25000.0, eyeH)) * max(rawAz * elF * elF, cloud.mwStar2.w) * (4.0 * 39.810717);
}
// A light of `ratio` x the natural sky added to a background, in linear light (as moonSkyBgMag).
float skyBgMagAdd(float bgMag, float ratio) {
    const float kM = 0.4 * 2.302585093;
    return -(1.0 / kM) * log(exp(-kM * bgMag) + ratio * exp(-kM * kSkyMagPristine));
}
#endif

#if !defined(SKY_LITE) && !defined(SKY_ENV)
// THE NIGHT SKY THE SEA MIRRORS (2026-12-21): the Milky Way and the natural sky along the mirrored ray rd from the sea point
// p, with the terms and constants the sky's own pixels take, so the water shows the sky's colour and level x Fresnel.
// The band used to be added to the sea's radiance BEFORE the tonemap, as the panorama's raw colour: AgX's toe crushes a
// faint colour's blue several fold (the note at skyAgX's hue guard), so under a neutral band the lake was orange, and the
// natural sky (the veil) was not mirrored at all. The eye's part is display light for after the tonemap (gSeaNight below);
// the sensor's is in u, x G by the caller.
vec3 gSeaNight = vec3(0.0);
vec3 seaNightSky(vec3 p, vec3 rd, vec4 sunE, float eyeH, float mwK, float lod) {
    vec3  g    = vec3(dot(rd, cloud.mwBasisRow0.xyz), dot(rd, cloud.mwBasisRow1.xyz), dot(rd, cloud.mwBasisRow2.xyz));
    // A forced, blurred mip, not a plain texture(): the mirrored direction comes off a wave normal, so neighbouring pixels
    // sample points far apart on a high-contrast panorama; a rough surface mirrors a blurred image anyway.
    vec3  mw   = textureLod(milkyWayTex, vec2(0.5 + atan(g.y, g.x) / (2.0 * PI), 0.5 + asin(clamp(g.z, -1.0, 1.0)) / PI), lod).rgb
               * cloud.mwBasisRow0.w;
    float lum  = max(dot(mw, vec3(0.2126, 0.7152, 0.0722)), 1e-8);
    float ext  = pow(10.0, -0.4 * atmExtinctionMag(p, rd, 0.0, cloud.extinctionCoeff));
    float obj  = darkSkySurfMag(lum, kMwRefLum, kMwRefMag, kMwMagSpread);
    float artR = darkSkyArtRatio(rd);
    float beamR = beamSkyRatio(rd, eyeH);
    NK_DECL(nkR)
    float tmR  = clamp(NK(nkR).z / 0.5, 0.0, 1.0);
    float moon = tmR * tmR * NK(nkR).w;
#ifdef SKY_SENSOR
    const float kNatU = 4.266e-9;   // 22.0 mag/arcsec^2 in u
    float beamU = bvAnySite() ? 0.0 : beamR;
    return cloud.sensorSkyTint[0].rgb * kNatU + cloud.sensorSkyTint[1].rgb * (kNatU * artR)
         + cloud.sensorSkyTint[2].rgb * (kNatU * 39.81 * moon) + cloud.sensorSkyTint[3].rgb * (kNatU * beamU)
         + mw / lum * (pow(10.0, -0.4 * (obj - kSensorUMag)) * ext * mwK);
#else
    float adaptMag = max(cloud.mwStar2.y, 0.0);
    float adapt    = pow(10.0, -0.4 * adaptMag);
    float bgMag    = skyBgMagAdd(moonSkyBgMag(darkSkySkyMag(rd, sunE), moon), beamR) - adaptMag;
    // The band in rod vision and at its ground gain (the direct view's "look", under the air).
    float rod  = cloud.mwLook2.y * (1.0 - cloud.nightSkyTint.w);
    vec3  col  = mix(mw, vec3(0.90, 1.00, 1.24) * lum, rod) * (darkSkyVis(obj, bgMag) / (1.0 + artR + beamR) * ext * mwK);
    // The natural sky's veil (the direct view's, at the THE NATURAL SKY'S VEIL note).
    float r0   = R_EARTH + kAirglowGreenPeakM;
    float od   = dot(p, rd);
    float vRh  = r0 * inversesqrt(r0 * r0 - min(dot(p, p) - od * od, R_EARTH * R_EARTH));
    float bg   = 1.0 + max(skyglowInfo.x, 0.0) + 39.81 * moon + cloud.mwStar2.w * (4.0 * 39.810717)
               + pow(10.0, -0.4 * (darkSkyTwilightMag(vec3(0.0, 0.0, 1.0), sunE.xyz, sunE.w) - kSkyMagPristine));
    col += mix(cloud.nightSkyTint.rgb, vec3(0.90, 1.00, 1.24), rod)
         * (kMwRefLum * pow(10.0, -0.4 * (kSkyMagPristine - kMwRefMag)) * (1.0 + 0.5 * max(vRh - 1.0, 0.0) * ext) / bg);
    float atmF = 1.0 - clamp((eyeH - 40000.0) / 60000.0, 0.0, 1.0);
    return col * (adapt * atmF * clamp(-sunE.w * 5.0, 0.0, 1.0) * cloud.mwLook.x * cloud.exposureScale);
#endif
}
#endif

#ifdef SKY_SENSOR
// Live View (flag 64): how the eye's light on a cloud at p divides (2026-12-16, issue_20261215_203855 shot 4). The cloud
// targets hold ONE colour in the eye's gains: the day's light (the Sun / sky table: physical x 4), the Moon's (x
// cloud.moonGain, ~5000 x physical) and the night sky's (terrainErosion.z, ~3e5 x) summed, and their conversions to u
// differ by 1e3 to 1e5. So the sum is converted by the SHARES, from the numbers the march lights a sample by
// (cloud_v2_march.comp), all in the eye's gains:
//   E_day  = the sky's light on the cloud: 0.5 x cv2.amb.y x the upper hemisphere's radiance from the sky table at the
//            point's height and Sun elevation (cv2GroundSkyAt, its cosine-weighted twin) x kSky. kSky is the cloud's
//            sky light over that cosine-weighted mean (the lower hemisphere, and the horizon's glow, which the cosine
//            weighs down and which holds most of the light in deep twilight): 1.3 to Sun -6 deg, 2.6 from -10 deg,
//            fitted to exposures (photo-mode.md "Live View's cloud conversion by shares").
//            The direct Sun needs no term: where it reaches a cloud the sky's light alone is ~100 x the night's.
//   E_moon = cloud.moonGain x cv2.misc.y x the Moon's brightness x the march's nightK ramp x (kKey, 1.5, for the phase
//            and the cloud's own shadow on the lit side, + its sky share 0.03 mu); the aurora's light from above with it.
//   E_sky  = cloud.moonGain x cv2.misc.y x 0.2 x terrainErosion.z, the moonless night sky.
// Returns x = the DAY share E_day / (E_day + E_moon + E_sky), y = the night sky's share, z = the night light's
// conversion over the Moon's (kSensorMoonFlux / cloud.moonGain): the Moon's and the aurora's light at 1, the night
// sky's at 0.003 / terrainErosion.z (the physical render's "Night sky light" over the eye's; 0.015 at the default).
// Limits: one colour per ray, so a cloud's Moon-lit and shaded sides share one split; the city's light on a cloud
// takes the night conversion; cv2.amb.x = 0 (the old sky-light model) is read as the table's too.
vec3 liveCloudShares(vec3 p, vec3 sunDir)
{
    const float kKey = 1.5;
    const vec3  kLum = vec3(0.2126, 0.7152, 0.0722);
    vec3  up     = normalize(p);
    float sunUp  = dot(up, sunDir);
    float kSky   = mix(1.3, 2.6, smoothstep(-0.105, -0.174, sunUp));
    float dayE   = 0.5 * kSky * ((cv2.amb.x > 0.5) ? cv2.amb.y : 1.0)
                 * dot(cv2GroundSkyAt(sunUp, max(length(p) - R_EARTH, 0.0)), kLum);
    float nightK = 1.0 - min(clamp((sunUp + 0.2) / 0.5, 0.0, 1.0) * 3.0, 1.0);
    float moonUp = dot(up, normalize(moonDirENU.xyz));
    float nG     = cloud.moonGain * cv2.misc.y;
    float moonE  = nG * (moonDirENU.w * nightK * (kKey * smoothstep(-0.05, 0.1, moonUp) + 0.03 * max(moonUp, 0.0))
                         + 0.2 * dot(cloud.auroraLight.rgb, kLum));
    float skyE   = nG * 0.2 * cloud.terrainErosion.z;
    float allE   = max(dayE + moonE + skyE, 1e-20);
    return vec3(dayE / allE, skyE / allE, (moonE + nG * 0.2 * 0.003) / max(moonE + skyE, 1e-20));
}
// The red airglow the eye's cloud targets hold for this ray (cloud_march.comp airglowRedMarchCS: keep the two in step),
// for Live View to take out again: the exposure draws no airglow (photoSceneApplyGains, airglowGain 0: the natural sky's
// background holds it), and Live View adds the same background, so the band counted twice (red +0.9 EV over the exposure
// in every clear cell, more where a beam's conversion took it: issue_20261220_233000). From under the shell its patterns
// (1600 km waves) are read at five of the sixteen samples. near = in front of the air, far = behind it (x the clouds').
vec3 liveAirglowPatterns(vec3 rDirECEF) {
    vec3 w = airglowWindDir(rDirECEF);
    return vec3(0.6 + 0.4 * warpPerlin3(w * kAirglowNoiseFreq + airglowTimeOfs(pc.waveTime) + vec3(0.0, 17.0, -5.0)),
                airglowCoverageMask(w, pc.waveTime, vec3(41.0, -7.0, 12.0)),
                cloud.airglowPolarGain > 0.0 ? airglowCoverageMask(w, pc.waveTime, vec3(-19.0, 53.0, 8.0)) : 0.0);
}
void liveRedAirglow(vec3 eye, vec3 dir, vec3 enuX, vec3 enuY, vec3 enuZ, vec3 sunECEF, float obsH, float tScene,
                    out vec3 agNear, out vec3 agFar) {
    agNear = agFar = vec3(0.0);
    if (cloud.airglowGain <= 0.0 || cloud.airglowRedGain <= 0.0 || (cloud.dbgDisableMask & 16u) != 0u) return;
    vec2  tA = raySphere(eye, dir, R_ATMOS), tF = raySphere(eye, dir, R_EARTH + 500000.0);
    float n0 = 0.0, n1 = 0.0, f0 = 0.0, f1 = 0.0;
    if (obsH < 100000.0) { f0 = tA.y; f1 = tF.y; }
    else {
        bool air = tA.x > 0.0;
        n0 = (obsH <= 500000.0) ? 0.0 : max(tF.x, 0.0);
        n1 = air ? tA.x : tF.y;
        if (air) { f0 = tA.y; f1 = tF.y; }
    }
    float lN = max(min(n1, tScene) - n0, 0.0), lF = max(min(f1, tScene) - f0, 0.0);
    if (lN + lF <= 0.0) return;
    float seg = (lN + lF) / 16.0, aN = 0.0, aF = 0.0;
    vec3  pA = vec3(0.0), pB = vec3(0.0);
    for (int i = 0; i < 16; ++i) {
        float s  = (float(i) + 0.5) * seg;
        bool  fr = s >= lN;
        vec3  p  = eye + dir * (fr ? f0 + (s - lN) : n0 + s);
        vec3  d  = normalize(p.x * enuX + p.y * enuY + p.z * enuZ);
        vec3  pat;
        if (lN <= 0.0) {
            if ((i & 3) == 0) {
                vec3 q = eye + dir * (f0 + (float(min(i + 4, 15)) + 0.5) * seg);
                pA = (i == 0) ? liveAirglowPatterns(d) : pB;
                pB = liveAirglowPatterns(normalize(q.x * enuX + q.y * enuY + q.z * enuZ));
            }
            pat = mix(pA, pB, float(i & 3) / (i >= 12 ? 3.0 : 4.0));
        } else pat = liveAirglowPatterns(d);
        float night = 1.0 - clamp((dot(d, sunECEF) + 0.15) / 0.3, 0.0, 1.0);
        float mz    = abs(dot(d, kGeomagPoleECEF));
        float polar = 1.0 + cloud.airglowPolarGain * pat.z * smoothstep(45.0, 12.0, degrees(acos(clamp(mz, 0.0, 1.0))));
        // (cloud_march.comp airglowRedNightK: the hours since sunset, the equatorial arcs)
        float H   = atan(sunECEF.x * d.y - sunECEF.y * d.x, dot(sunECEF, d) - d.z * sunECEF.z);
        float cH0 = -d.z * sunECEF.z / max(sqrt(max((1.0 - d.z * d.z) * (1.0 - sunECEF.z * sunECEF.z), 0.0)), 1e-4);
        float tSS = mod(H - acos(clamp(cH0, -1.0, 1.0)), 6.28318531) * (12.0 / 3.14159265);
        float eia = exp(-((mz - 0.26) * (mz - 0.26)) * 100.0) * (1.0 - smoothstep(3.0, 7.0, tSS));
        float dz  = (length(p) - R_EARTH - 275000.0) / 75000.0;
        float a   = exp(-dz * dz) * seg * night * pat.x * mix(1.0, pat.y, clamp(cloud.airglowCoverageGain, 0.0, 1.0)) * polar
                  * (0.66 + 2.06 * exp(-0.5 * tSS)) * (1.0 + 1.5 * eia);
        if (fr) aF += a; else aN += a;
    }
    float gate = mix(cloud.skyGlareVisibility, 1.0, 1.0 - clamp((obsH - 40000.0) / 60000.0, 0.0, 1.0));
    vec3  col  = kAirglowRedColor * (cloud.airglowRedGain * kAirglowScale * cloud.airglowGain * gate);
    col    = mix(col, cloud.zenithSkyTint.rgb * dot(col, vec3(0.2126, 0.7152, 0.0722)), cloud.zenithSkyTint.w);
    agNear = col * aN;
    agFar  = col * aF;
}
#endif

// A phone's sky watches itself (web/MOBILE.md "The ground"): after each part of the light, a colour that is no number (some
// driver's pow, exp or normalize) falls back to the light before that part, and the pixel's alpha says which part it was
// (1 + the stage; sky_taa.comp reads anything over 1 as an ordinary pixel, ?earthtest=1 reads the stage).
// (the open sky's tiles too: they are most of a phone's sky once their shader is made)
#if defined(SKY_NO_CLOUDS) && defined(SKY_TAA) && !defined(SKY_OCEAN_ONLY)
#define SKY_GUARD 1
bool  notNumber(float v) { return (floatBitsToUint(v) & 0x7f800000u) == 0x7f800000u; }   // (the bits: isnan may be folded away)
vec3  gGoodColor = vec3(0.0);
float gBadStage  = 0.0;
#define SKY_STAGE(k) { if (notNumber(color.r) || notNumber(color.g) || notNumber(color.b)) { color = gGoodColor; if (gBadStage <= 1.0) gBadStage = k; } else gGoodColor = color; }
#else
#define SKY_STAGE(k)
#endif

void main() {
    // Runtime-tunable scattering strength — shadows the physical base constants (common.glsl)
    // with the user-facing "Rayleigh gain"/"Mie/haze gain" sliders, visible to every use of
    // BETA_R/BETA_M below (atmosphere loop, terrain ambient, ocean reflection, moon/sun
    // attenuation). See cloud_params.glsl's atmosRayleighGain/atmosMieGain comment.
    vec3  BETA_R = BETA_R_BASE * cloud.atmosRayleighGain;
    float BETA_M = BETA_M_BASE * cloud.atmosMieGain;

#ifdef SKY_ENV
    sunDirENU = vec4(sunDirENUIn.xyz, sunDirENUIn.z);
    float envViewExposure = max(floor(sunDirENUIn.w) * 0.01, 0.01); // the viewer's (header note)
    float envGlareVis     = fract(sunDirENUIn.w);                   // its sun-glare gate
#endif
#ifdef SKY_SENSOR
    sunDirENU    = vec4(sunDirENUIn.xyz, sunDirENUIn.z);
    gSensorFlags = int(floor(sunDirENUIn.w));
    gSensorLive  = (gSensorFlags & 64) != 0;
    gSensorG     = pow(10.0, round(fract(sunDirENUIn.w) * 64.0) * 0.25);
    gSensorCityK = ((gSensorFlags & 1) != 0) ? 0.12 : kSensorCityU * gSensorG;
    gSensorGlowK = ((gSensorFlags & 1) != 0) ? kNightGlowScale : 0.0;
#endif
#ifdef SKY_REFL
    // This instance's mirror-smooth pixels only (the G-buffer's w = slot + 1, pc.aspect = ours).
    uvec4 reflG = imageLoad(reflGbuf, ivec2(gl_FragCoord.xy));
    if (reflG.w == 0u || reflG.w != uint(pc.aspect + 0.5)) discard;
    vec2 reflOct = unpackUnorm2x16(reflG.x) * 2.0 - 1.0;
    vec3 reflEcef = vec3(reflOct, 1.0 - abs(reflOct.x) - abs(reflOct.y)); // octahedral decode
    if (reflEcef.z < 0.0) reflEcef.xy = (1.0 - abs(reflEcef.yx)) * vec2(reflEcef.x >= 0.0 ? 1.0 : -1.0,
                                                                      reflEcef.y >= 0.0 ? 1.0 : -1.0);
    reflEcef = normalize(reflEcef);
    vec3 reflWeight = vec3(unpackHalf2x16(reflG.y), unpackHalf2x16(reflG.z).x);
#endif

    // ENU→ECEF rotation built from observer ECEF direction (needed early for terrain UV).
    vec3 enuZ = normalize(pc.obsECEFDir.xyz); // observer Up in ECEF
    vec3 enuX = normalize(cross(vec3(0.0, 0.0, 1.0), enuZ)); // East
    vec3 enuY = cross(enuZ, enuX);            // North

#ifdef SKY_REFL
    vec3 dir    = vec3(dot(reflEcef, enuX), dot(reflEcef, enuY), dot(reflEcef, enuZ));
#else
    vec3 dir    = normalize(enuDir);
#ifdef SKY_TAA
    // Sub-pixel jitter (cloud.taaJitter.xy, pixels): the interpolated ray moves linearly across the screen,
    // so its screen derivatives are exact.
    dir = normalize(enuDir + dFdx(enuDir) * cloud.taaJitter.x + dFdy(enuDir) * cloud.taaJitter.y);
    gDirTaa0 = normalize(enuDir);
#endif
#endif
#ifdef SKY_SENSOR
    gSensorPixA = max(0.5 * (length(dFdx(dir)) + length(dFdy(dir))), 1e-7);
#endif
    vec3 sunDir = normalize(sunDirENU.xyz);

#if CLOUD_DEBUG == 6
    // Minimal, direct test: sample cloudNoiseTex straight from the view direction, bypassing
    // the entire raymarch/threshold/lighting pipeline entirely. If the seam still appears here,
    // it's unambiguously baked into the volume itself (or in this one-line coordinate build);
    // if it's clean, something between here and the raymarch is still the culprit.
    {
        vec3 dirECEFView = normalize(dir.x * enuX + dir.y * enuY + dir.z * enuZ);
        outColor = vec4(texture(cloudNoiseTex, dirECEFView * kCloudHorizFreq).rgb, 1.0);
        return;
    }
#endif

    // Sun direction in ECEF — used by evalCloudLayer for per-cloud-point illumination.
    // Transforms ENU sunDir into ECEF so cloud day/night is geographically correct,
    // not relative to the observer's view of the sun.
    vec3 sunDirECEF = sunDir.x * enuX + sunDir.y * enuY + sunDir.z * enuZ;

    // Elevation encoding constants (kElevRange / kMaxTerrain / kElevOffset) and the GPU-side
    // observer ground-height lookup both live in terrain.glsl now — see that file's header for
    // the DEM encoding, which is the single most re-broken piece of knowledge in this project.
#ifdef SKY_ENV
    // A probe renders from a satellite: the main observer's value below is not its eye.
    float obsEffH = observerEffHeight(earthElevTex, earthSpecTex, pc.obsECEFDir);
#else
    // The observer's ground with terrain detail — scene_depth.comp computed it once this frame,
    // unless knockout bit 1024 skipped that pass (then the buffer is stale: compute it here).
#if defined(SKY_ONLY) || defined(SKY_OCEAN_ONLY)
    // Tiled sky passes only run when scene_depth.comp ran this frame (knockout bit 1024 off),
    // so terrainFrame.x is always valid — avoids pulling 35 terrain-detail functions into pure sky/ocean!
    float obsEffH = terrainFrame.x;
#elif defined(SKY_LITE)   // no terrain detail there: the DEM alone
    float obsEffH = ((cloud.dbgDisableMask & 1024u) != 0u)
                  ? observerEffHeight(earthElevTex, earthSpecTex, pc.obsECEFDir)
                  : terrainFrame.x;
#else
    float obsEffH = ((cloud.dbgDisableMask & 1024u) != 0u)
                  ? observerEffHeightDetailed(earthElevTex, earthSpecTex, pc.obsECEFDir)
                  : terrainFrame.x;
#endif
#endif

#ifdef SKY_GUARD
    // (the eye is as high as the program says, or on the ground over that: 1e30 here draws just what a Galaxy S22 showed)
    if (notNumber(obsEffH) || abs(obsEffH - max(pc.obsECEFDir.w, 0.0)) > 9500.0) obsEffH = max(pc.obsECEFDir.w, 0.0), gBadStage = 1.0;
#endif
    // Observer position: +2 m eye height above ground.
    vec3 obsPos = observerPos(obsEffH);

    // For elevated observers the visible region extends below the geometric horizon.
    // limbZ = sin(Earth-limb depression angle) — negative, approaches 0 at sea level.
    float obsR  = length(obsPos);
    float limbZ = (obsR > R_EARTH) ? -sqrt(max(0.0, 1.0 - (R_EARTH / obsR) * (R_EARTH / obsR))) : 0.0;
    float hClip = smoothstep(limbZ - 0.02, limbZ + 0.03, dir.z);

    // ── Phase 1: terrain march (runs before atmosphere so we can truncate tEnd) ─

    vec2 tBase  = raySphere(obsPos, dir, R_EARTH);
    vec2 tShell = raySphere(obsPos, dir, R_EARTH + kMaxTerrain);

    // March for rays that could plausibly intersect terrain (up to ~44° above horizon).
    // Beyond that angle no terrain on Earth is geometrically reachable from any altitude.
    // MARCH_OUT (2026-11-21): the terrain march is not compiled into SKY_LITE (below), so nothing there ever assigns
    // what it writes. Declared const in that variant, glslang folds the tests on them at compile time (the build runs
    // glslc without -O, which keeps every `if (tHit > 0.0)` block otherwise): 1.5 KB of SPIR-V that could never run,
    // which pays for the mesh composite there (+0.77 KB: 230,364 -> 229,584 B in all; CMakeLists SKY_LITE_MAX_BYTES
    // 230,400). The full, env and TAA variants compile to the same bytes as before. A new assignment to one of
    // them must sit inside `#ifndef SKY_LITE` (the SKY_LITE compile fails on it otherwise).
#if defined(SKY_LITE) || defined(SKY_ONLY) || defined(SKY_OCEAN_ONLY)
#define MARCH_OUT const
#else
#define MARCH_OUT
#endif
    MARCH_OUT float tHit      = -1.0;
#ifdef TD_EDGE_AA
    float edgeE = 1e30;   // terrain edge coverage: the closest crest pass, in pixel footprints (terrain_detail.glsl)
#endif
    // The near root from the far one (their product is h (2R + h)): -b - sqrt rounds to ~0.4 m, which drew bands in the
    // lamps' pools on the ground seen from 2 m (2026-12-22).
    float tSeaLvl   = (tBase.x > 0.0) ? (obsEffH + 2.0) * (2.0 * R_EARTH + obsEffH + 2.0) / tBase.y : -1.0;
    // Terrain v2 P2: a LAKE hit (the march met a water body's flat surface above sea level, see
    // terrain.glsl waterAdjustHeight) takes the ocean path at its own level: tSeaLvl becomes the
    // hit's distance and the wave code measures heights from waterLevelM instead of sea level.
    MARCH_OUT float waterLevelM = 0.0;
    // Is the surface pixel water? 1 / 0 once the march decided (its shoreline has the coves the
    // raw map lacks, tdShoreOffset), -1 = not known here (no march): the water map's own test.
#ifdef SKY_OCEAN_ONLY
    const int   waterPx = 1;
#else
    MARCH_OUT int   waterPx = -1;
#endif
    MARCH_OUT vec2  hitUV     = vec2(0.0);
    MARCH_OUT vec3  terrainNorm = vec3(0.0, 0.0, 1.0); // overwritten on terrain hit
    MARCH_OUT vec3  terrainNormDem = vec3(0.0);        // the DEM's own normal (no detail), ENU; 0 = not set

    // Procedural detail state at the hit, kept for the material/AO/shadow terms and debug views.
    vec3     terrainDebugColor = vec3(0.0);
    // Set together with terrainDebugColor by the terrain debug block, tested at the end of main.
    // A separate flag because a SIGN test on the colour is not enough: view 23 (geodot) is
    // (geoSunDot, sunDot, tHit/4000), whose x component is negative on every night pixel — exactly
    // the pixels that view exists for — so the old `terrainDebugColor.x >= 0.0` gate silently kept
    // the beauty frame there. Caught 2026-09-25 by diffing the capture against t_beauty: 159 867 of
    // 160 200 sampled pixels byte-identical, the other 333 differing by <= 3/255 (PNG rounding).
    bool     terrainDebugActive = false;
    MARCH_OUT int      terrainSteps  = 0;
    TdSample terrainDet;
    terrainDet.h = 0.0; terrainDet.grad = vec3(0.0); terrainDet.rough = 0.0; terrainDet.amp = 0.0;
    terrainDet.hEro = 0.0; terrainDet.hC3 = 0.0;
    MARCH_OUT float    terrainH0     = 0.0;   // DEM height at the hit
    MARCH_OUT vec3     tmRatio       = vec3(1.0); // close-up material albedo ratio (terrain v2 P3), 1 = none
    MARCH_OUT float    tmAO          = 1.0;
    MARCH_OUT float    tmFade        = 0.0;
    MARCH_OUT vec3     terrainQ      = vec3(0.0); // hit, observer-relative (terrain_detail.glsl's q)
    MARCH_OUT vec3     terrainUpE    = vec3(0.0, 0.0, 1.0);
    float    pixAngle      = pc.fovYRad / max(cloud.skyLodScreenH, 1.0); // the output pixel while upscaling
#if defined(SKY_ENV) && !defined(SKY_REFL)
    // This render's own pixel (skyLodScreenH is the MAIN view's): the city lights' close-up mean below.
    float    envPixAngle   = max(length(dFdy(dir)), 1e-6);
#else
    float    envPixAngle   = pixAngle;
#endif
    const int kTerrainMaxSteps = 224;

#if !defined(SKY_LITE) && !defined(SKY_ONLY) && !defined(SKY_OCEAN_ONLY)   // no relief march in Planetarium / pure sky / pure ocean tiles
    if (!dbgSkipTerrain() && dir.z < 0.7 && tShell.y > 0.0) {
        float tExit = (tBase.x > 0.0) ? tBase.x
                    : (tShell.y > 0.0  ? tShell.y : 0.0);
        // Cap scales with observer altitude so terrain is visible from LEO (250 km on the ground,
        // 3600 km from 400 km up); limb-grazing rays stay bounded.
        float tCap = mix(250000.0, 3600000.0, clamp(obsEffH / 400000.0, 0.0, 1.0));
        tExit = min(tExit, tCap);
        // S4: past terrainDistFadeEndM the relief is sub-pixel; skip the march and let tSeaLvl
        // stand in (the smooth textured Earth). The detail march's own cost no longer scales with
        // tExit — it steps on the height gap (terrain_detail.glsl) — so the old kN fade is gone and
        // only this cut-off remains.
        //
        // 2026-09-25: the march is terrain_detail.glsl's terrainMarchDetailed(), shared with
        // scene_depth.comp: DEM + procedural detail, stepped by the gap to the surface, no screen
        // jitter. It replaced a fixed quadratic 64-164-step schedule with a per-pixel jittered start,
        // whose jitter was the salt-and-pepper speckle along every silhouette.
        // Seed from the shared depth (scene_depth.comp, earlier this frame): it marched the same
        // surface at half resolution, so start just short of the nearest of the 3x3 half-res
        // texels around this pixel (conservative at silhouettes), and skip the march where none
        // of them found terrain or sea (sky). This is what makes the full-resolution march cheap:
        // it starts where the coarse surface + the bound on the fine octaves was met, usually a
        // few steps from the hit, instead of at the eye. Knockout bit 1024 fills
        // the depth with kNoSurfaceT, so the seed is ignored then (tSeed stays 2).
        float tSeed = 2.0;
        bool  seedSky = false;
#ifdef SKY_TERRAIN_RASTER
        float tSeedHalf   = 2.0;    // the half-res seed alone (the edge coverage's crest)
        bool  rasterSky   = false;  // this pixel's ray misses the rasterized terrain
        bool  rasterTrue  = false;  // Phase 5C/6 true-surface mode (tcAxE.w > 1.5): un-lifted mesh IS the surface
        bool  rasterRefine = false; // Phase 6 mode 5 (tcAxE.w > 2.5): 2-tap local secant refinement + erosion plane
        float tRasterHit  = -1.0;
#else
#define tSeedHalf tSeed
#endif
#ifndef SKY_ENV
#ifdef SKY_SENSOR
        if ((cloud.dbgDisableMask & 1024u) == 0u && !gSensorLive) {
#else
        if ((cloud.dbgDisableMask & 1024u) == 0u) {
#endif
            // The four half-res texels around this pixel (the bilinear footprint): a full-res pixel
            // sits between their ray samples, so their nearest is a conservative start. A 3x3 min
            // pulled foreground distances far across silhouettes and cost long marches there.
            ivec2 dSize = textureSize(sceneDepthTex, 0);
            vec2  dp    = gl_FragCoord.xy / vec2(cloud.skyScreenW, cloud.skyScreenH) * vec2(dSize) - 0.5;
            ivec2 d0    = ivec2(floor(dp));
            float dMin  = kNoSurfaceT;
            for (int sy = 0; sy <= 1; ++sy)
                for (int sx = 0; sx <= 1; ++sx)
                    dMin = min(dMin, texelFetch(sceneDepthTex, clamp(d0 + ivec2(sx, sy), ivec2(0), dSize - 1), 0).r);
            seedSky = dMin >= kNoSurfaceT * 0.5;
            // The depth pass marched the same surface with the same geometry LOD (its 1.2%-of-t floor
            // dominates the pixel term at any normal FOV); its larger footprint makes it stop EARLY,
            // never late. So the seed needs only float slack: at 4% the seeded march measured 3.8 ms of
            // extra sky pass at ground level, at 0.5% most pixels resolve in one or two evaluations.
            tSeed = max(2.0, dMin * 0.995 - 0.5);
#ifdef SKY_TERRAIN_RASTER
            // The raster's seed: this pixel's own ray, so no 2x2 footprint pulls a foreground distance across a
            // silhouette, and a ray that misses the (lifted, so containing) mesh misses the terrain. Both seeds are at or
            // before the hit: the larger is the nearer start. (0.9995 - 0.25: float slack only.)
            // A raster miss skips the march itself but not what follows it (the edge coverage below needs the pixels
            // just over a crest, the half-res seed's neighbourhood: the march would have missed there anyway).
            tSeedHalf = tSeed;
            if (tcAxE.w > 0.5 && all(equal(imageSize(tdRasterT), ivec2(cloud.skyScreenW, cloud.skyScreenH)))) {
                float tR = imageLoad(tdRasterT, ivec2(gl_FragCoord.xy)).r;
                if (tcAxE.w > 1.5) {
                    rasterTrue   = true;
                    rasterRefine = tcAxE.w > 2.5;
                    if (tR >= kNoSurfaceT * 0.5) rasterSky = true;
                    else                         tRasterHit = tR;
                } else {
                    if (tR >= kNoSurfaceT * 0.5) rasterSky = true;
                    else                         tSeed     = max(tSeed, tR * 0.9995 - 0.25);
                }
            }
#endif
        }
#endif
        if (tExit < cloud.terrainDistFadeEndM && !seedSky) {
            float hEye = obsEffH + 2.0;
#ifdef SKY_TERRAIN_RASTER
            if (!rasterSky) {
                if (rasterTrue) {
                    if (tRasterHit > 0.25) {
                        float t0 = min(tRasterHit, tExit);
                        if (rasterRefine && tdEnabled()) {
                            // Phase 6 mode 5: 2-tap secant refinement on top of the un-lifted raster surface,
                            // also populating gTdHitEro/gTdHitEroQ so terrainDetailLinEro gets exact erosion normals.
                            vec3  q0 = vec3(0.0, 0.0, hEye) + t0 * dir;
                            float lod0 = tdGeomLodM(t0, pixAngle);
#ifdef TD_STREAM
                            float gap0 = tdAltitude(q0) - max(tsGround(earthElevTex, earthSpecTex, q0, enuX, enuY, enuZ, lod0), 0.0);
                            if (abs(gap0) > 0.25 * lod0) {
                                float dt = clamp(gap0 / max(abs(dir.z) + 0.35, 0.35), -0.04 * t0, 0.04 * t0);
                                float t1 = clamp(t0 + dt, 0.25, tExit);
                                vec3  q1 = vec3(0.0, 0.0, hEye) + t1 * dir;
                                float gap1 = tdAltitude(q1) - max(tsGround(earthElevTex, earthSpecTex, q1, enuX, enuY, enuZ, lod0), 0.0);
                                float den  = gap0 - gap1;
                                if (abs(den) > 1e-3)
                                    t0 = clamp(mix(t0, t1, clamp(gap0 / den, -0.5, 1.5)), 0.25, tExit);
                            }
#else
                            float h0a, hM3a;
                            tdDemAt(earthElevTex, earthSpecTex, q0, enuX, enuY, enuZ, h0a, hM3a);
                            float hE0 = 0.0;
                            vec3  gE0 = vec3(0.0);
                            if (hM3a > kTdWaterMark) {
                                TdState stR = tdBegin(q0, enuX, enuY, enuZ, h0a, hM3a);
                                tdClipErosion(earthElevTex, stR, q0, enuX, enuY, enuZ, lod0);
                                hE0 = stR.hEro;
                                gE0 = stR.gEro;
                                gTdHitEro  = vec4(gE0, hE0);
                                gTdHitEroQ = q0;
                                float surf0 = h0a + tdClipH(q0, enuX, enuY, enuZ, lod0) + hE0;
                                float gap0  = tdAltitude(q0) - surf0;
                                if (abs(gap0) > 0.25 * lod0) {
                                    float dt = clamp(gap0 / max(abs(dir.z) + 0.35, 0.35), -0.04 * t0, 0.04 * t0);
                                    float t1 = clamp(t0 + dt, 0.25, tExit);
                                    vec3  q1 = vec3(0.0, 0.0, hEye) + t1 * dir;
                                    float h0b, hM3b;
                                    tdDemAt(earthElevTex, earthSpecTex, q1, enuX, enuY, enuZ, h0b, hM3b);
                                    vec3  dq = q1 - q0;
                                    float hE1 = hE0 + dot(gE0, dq.x * enuX + dq.y * enuY + dq.z * enuZ);
                                    float surf1 = h0b + tdClipH(q1, enuX, enuY, enuZ, lod0) + hE1;
                                    float gap1 = tdAltitude(q1) - surf1;
                                    float den  = gap0 - gap1;
                                    if (abs(den) > 1e-3)
                                        t0 = clamp(mix(t0, t1, clamp(gap0 / den, -0.5, 1.5)), 0.25, tExit);
                                }
                            }
#endif
                        }
                        tHit = t0;
                    }
                } else {
                    tHit = terrainMarchDetailed(earthElevTex, earthSpecTex, hEye, dir, enuX, enuY, enuZ,
                                                tSeed, tExit, pixAngle, kTerrainMaxSteps, 1.0, false,
                                                kTdCoarseOctaves, terrainSteps);
                }
            }
#else
            tHit = terrainMarchDetailed(earthElevTex, earthSpecTex, hEye, dir, enuX, enuY, enuZ,
                                        tSeed, tExit, pixAngle, kTerrainMaxSteps, 1.0, false,
                                        kTdCoarseOctaves, terrainSteps);
#endif
#ifdef TD_EDGE_AA
            // Only where what this ray met lies well beyond the nearest surface round it (sky, sea, or terrain 15%
            // farther; tNear: the seed's half-res minimum, undone). On a slope seen at a grazing angle every bump is
            // a crest the ray passes just before hitting the slope behind it: blending there blurred the whole slope
            // one pixel down (view c, mean |diff| 3.1 over the slope, 2026-11-23).
            float tNear = (tSeedHalf + 0.5) / 0.995;
#ifdef SKY_TERRAIN_RASTER
            if (!rasterTrue && tSeedHalf > 2.0 && (tHit < 0.0 || tHit > 1.15 * tNear))
#else
            if (tSeedHalf > 2.0 && (tHit < 0.0 || tHit > 1.15 * tNear))
#endif
                // (e - 1: the march's silhouette is the e = 1 line, a pass within one footprint being a hit; then in
                // THIS render's pixels, which sky_taa.comp's neighbour is one of: larger than pixAngle's output
                // pixel when upscaling)
                edgeE = max(tdEdgeCoverage(earthElevTex, earthSpecTex, hEye, dir, enuX, enuY, enuZ, tNear, pixAngle) - 1.0, 0.0)
                      * pixAngle / max(pc.fovYRad / max(cloud.skyScreenH, 1.0), 1e-9);
#endif
            // Review 9: a ray that ends ON the sea sphere over LAND is a terrain hit there. Land can read
            // 0 m (the Lena delta: DEM 0 where the water map says land), and whether the march landed on the
            // sphere or passed it was step-size luck — terrain shading on some pixels, the flat sea-level
            // land path on others: rings about the nadir and a z-fighting boundary (user snapshot).
            // The surface is evaluated ONCE, at the hit or at the sea-level crossing, and every test below reads it:
            // written out per test (three times) it was the largest single part of the shader's compile time
            // (web/tools/pipe_time.js, 2026-12-22), and a sea pixel paid for it twice.
            float tSurf = tHit > 0.0 ? tHit : tSeaLvl;
            float hS0 = 0.0, hS3 = kTdWaterMark;
            bool  dunkS = false;     // the photo paints this sea-level ground as sea (seaLevelDayDunk)
            if (tSurf > 0.0) {
                vec3 qS = vec3(0.0, 0.0, hEye) + tSurf * dir;
                tdSurfAt(earthElevTex, earthSpecTex, qS, enuX, enuY, enuZ, tdGeomLodM(tSurf, pixAngle), hS0, hS3);
#ifndef SKY_ENV
                dunkS = hS3 > kTdWaterMark && seaLevelDayDunk(hS0, hS3, qS, enuX, enuY, enuZ);
#endif
                if (tHit < 0.0 && tSeaLvl <= tExit + 1.0 && hS3 > kTdWaterMark) {
                    if (dunkS) waterPx = 1;     // the sea, at the sea's level
                    else       tHit = tSeaLvl;
                }
            }
            if (tHit > 0.0) {
                terrainQ = vec3(0.0, 0.0, hEye) + tHit * dir;
                vec3 phE = terrainQ.x * enuX + terrainQ.y * enuY + (R_EARTH + terrainQ.z) * enuZ;
                hitUV = posToUV(phE);
                float hMip3 = hS3;
                terrainH0   = hS0;

                // ── The sea is not terrain ───────────────────────────────────────────────
                // Over water tdDemAt reports h0 = 0 (its sea branch) and nothing the march adds on
                // top is non-zero there (tdAmp0's smoothstep(0, 80, h0), and the erosion scales
                // with it), so the surface this hit lies on IS the sea-level sphere — the same
                // sphere tExit bounds the march by. Landing exactly on it is step-size luck: the
                // ray has to land in the sub-metre band the march accepts (rayH >= -1 in the loop
                // and then gap = rayH - 0 < 0, the regula-falsi branch) while minStep alone is
                // 0.5 m, and a satellite's near-tangential crossing has to win by a fraction of a
                // millimetre before tExit. Which rays win flips with distance, in arcs concentric
                // about the nadir: the ocean rings (harness ocean_rings_sea, `debugview normals`
                // over open water — 15% of the frame repainted at 60 m AGL, 0% at 1200 m).
                // A hit whose surface is the sea is not a terrain hit: void it so the pixel takes
                // the ocean branch below (its own mask test agrees with this h0) instead of the
                // flat, detail-free sea-level land shading this branch draws for it today.
                // h0 alone is the test: it is the march's own height function, so the two cannot
                // disagree, and land cannot read 0 here — the DEM's land baseline (16/255) is 35 m
                // above the sea baseline, and the water mask only forces a sea height below
                // kWaterMaskMaxM (tdDemAt, terrain.glsl).
                bool hitWater = hMip3 <= kTdWaterMark;   // tdDemAt's water mark
                // Sea-level ground the photo paints as sea (seaLevelDayDunk) is the sea, at the sea's level.
                if (dunkS) { hitWater = true; terrainH0 = 0.0; }
                waterPx = hitWater ? 1 : 0;
                if (hitWater && terrainH0 > 0.0) {
                    // A lake: its surface is the flat level the march hit. Water, not terrain.
                    tSeaLvl     = tHit;
                    waterLevelM = terrainH0;
                    tHit        = -1.0;
                } else if (hitWater) {
                    tHit = -1.0;   // sea, not terrain: see above. Land at 0 m stays terrain (review 9)
                } else {
#if defined(TD_CLIPMAP) && defined(TD_STREAM)
                    // Normal: the streamed ground's slope from the clipmap (everything the ground holds, down to the
                    // level's texel), at the shading LOD.
                    float shareT, shareD;
                    vec4  slT  = tsSlope(terrainQ, enuX, enuY, enuZ, tdShadeLodM(tHit, pixAngle), shareT);
                    vec3  slD  = tsSlope(terrainQ, enuX, enuY, enuZ, max(tdShadeLodM(tHit, pixAngle), 340.0), shareD).xyz;
                    terrainUpE = normalize(phE);
                    vec3 slopeE = slT.xyz;
                    terrainDet.grad  = slT.xyz;
                    terrainDet.h     = slT.w;
                    terrainDet.amp   = 1.01;                                 // (h is already the share of it)
                    terrainDet.rough = tdRoughness(terrainH0, hMip3);
                    vec3 nD = normalize(terrainUpE - slD);
                    terrainNormDem = vec3(dot(nD, enuX), dot(nD, enuY), dot(nD, enuZ));
#else
                    // Normal: the DEM gradient over +-1 texel (bilinear central differences are
                    // continuous — the old +-0.69-texel offsets, written for a 21600-wide DEM, gave a
                    // gradient constant per texel, i.e. faceted shading), plus the detail gradient at
                    // the shading LOD (finer than the geometry's: small octaves are normal-mapped).
                    vec2  demSize = vec2(textureSize(earthElevTex, 0));
                    vec2  du = vec2(1.0 / demSize.x, 0.0), dv = vec2(0.0, 1.0 / demSize.y);
                    float hE2 = max(0.0, textureLod(earthElevTex, hitUV + du, 0.0).r * kElevRange - kElevOffset);
                    float hW2 = max(0.0, textureLod(earthElevTex, hitUV - du, 0.0).r * kElevRange - kElevOffset);
                    float hN2 = max(0.0, textureLod(earthElevTex, hitUV - dv, 0.0).r * kElevRange - kElevOffset);
                    float hS2 = max(0.0, textureLod(earthElevTex, hitUV + dv, 0.0).r * kElevRange - kElevOffset);
                    float hitLat2 = PI * 0.5 - hitUV.y * PI;
                    float texLon  = max(100.0, 2.0 * PI * R_EARTH * abs(cos(hitLat2)) / demSize.x);
                    float texLat  = PI * R_EARTH / demSize.y;
                    float dE2     = (hE2 - hW2) / (2.0 * texLon);
                    float dN2     = (hN2 - hS2) / (2.0 * texLat);
                    terrainUpE    = normalize(phE);
                    vec3 hEsE     = normalize(vec3(-terrainUpE.y, terrainUpE.x, 0.0)); // East in ECEF
                    vec3 hNrE     = cross(terrainUpE, hEsE);                            // North in ECEF
                    vec3 slopeE   = dE2 * hEsE + dN2 * hNrE;
                    if (tdEnabled()) {
                        terrainDet = terrainDetailLinEro(terrainQ, enuX, enuY, enuZ, tdShadeLodM(tHit, pixAngle),
                                                         terrainH0, hMip3);   // the march's erosion, as a plane
                        slopeE += terrainDet.grad;
                    }
#ifndef SKY_LITE
                    {   // before the detail: smooth over the DEM's ~2.7-km texel (the city footprint's slope)
                        vec3 nD = normalize(terrainUpE - dE2 * hEsE - dN2 * hNrE);
                        terrainNormDem = vec3(dot(nD, enuX), dot(nD, enuY), dot(nD, enuZ));
                    }
#endif
#endif // !TD_STREAM
                    vec3 nECEF  = normalize(terrainUpE - slopeE);
#if !defined(SKY_ENV) && !defined(SKY_LITE)
                    float padCoreT = cloud.padInfo.x > 0.5 ? padCoreAt(terrainQ) : 0.0;
#else
                    const float padCoreT = 0.0;
#endif
                    if (tdEnabled()) {
                        // Snow in the day map (the material block's test) smooths the micro relief.
                        vec3  dayS  = textureLod(earthDayTex, hitUV, 0.0).rgb;
                        float lumS  = dot(dayS, vec3(0.2126, 0.7152, 0.0722));
                        float mxS   = max(dayS.r, max(dayS.g, dayS.b));
                        float satS  = (mxS - min(dayS.r, min(dayS.g, dayS.b))) / max(mxS, 1e-3);
                        float snowS = smoothstep(0.40, 0.62, lumS) * (1.0 - smoothstep(0.10, 0.28, satS));
                        nECEF = normalize(nECEF - (1.0 - padCoreT) * tdMicroBump(terrainQ, nECEF, enuX, enuY, enuZ,
                                                              tdShadeLodM(tHit, pixAngle), terrainDet.rough, snowS));
                    }
                    // ── Close-up materials (terrain v2 P3) ─────────────────────────────────────────
                    // Within a few metres per pixel, texture sets take over the ground's structure: the
                    // day map (5 km texels) picks WHAT the ground is — green = grass (dark green =
                    // forest floor), bright and unvegetated = sand, else dirt; steep = rock; its white =
                    // snow — and the texture's ratio to its own mean multiplies the map's colour, so the
                    // hue at a distance is unchanged. The two strongest materials are sampled, blended
                    // by their height maps (rock pokes through grass instead of a cross-fade).
                    float tmFoot = pixAngle * tHit / max(abs(dot(dir, vec3(dot(nECEF, enuX), dot(nECEF, enuY), dot(nECEF, enuZ)))), 0.25);
                    // Not inside cities (the night map's lights): their ground is the city layout.
                    vec3  nTm    = max(textureLod(earthNightTex, hitUV, 1.0).rgb - vec3(0.006, 0.006, 0.0132), vec3(0.0));
                    float cityTm = smoothstep(0.002, 0.03, dot(nTm, vec3(0.2126, 0.7152, 0.0722))) * cloud.cityLightsStrength;
                    tmFade = cloud.terrainTextureStrength * cloud.terrainMaterialStrength
                           * (1.0 - smoothstep(0.6, 3.0, pixAngle * tHit)) * (1.0 - cityTm) * (1.0 - padCoreT);
                    if (tdEnabled() && tmFade > 0.001) {
                        vec3  dayT  = textureLod(earthDayTex, hitUV, 0.0).rgb;
                        float lumT  = dot(dayT, vec3(0.2126, 0.7152, 0.0722));
                        float mxT   = max(dayT.r, max(dayT.g, dayT.b));
                        float satT  = (mxT - min(dayT.r, min(dayT.g, dayT.b))) / max(mxT, 1e-3);
                        float snowT = smoothstep(0.40, 0.62, lumT) * (1.0 - smoothstep(0.10, 0.28, satT));
                        float nUpT  = dot(nECEF, terrainUpE);
                        float steep = smoothstep(0.28, 0.55, 1.0 - nUpT);
                        float veg   = smoothstep(0.0, 0.10, (dayT.g - dayT.r) / (dayT.g + dayT.r + 1e-3));
                        float dark  = 1.0 - smoothstep(0.035, 0.09, lumT);
                        float sand  = (1.0 - veg) * smoothstep(0.22, 0.40, lumT);
                        float wT[6];
                        wT[kTmGrass]  = veg * (1.0 - dark);
                        wT[kTmForest] = veg * dark;
                        wT[kTmSand]   = sand;
                        wT[kTmDirt]   = (1.0 - veg) * (1.0 - sand);
                        wT[kTmRock]   = 0.0;
                        wT[kTmSnow]   = 0.0;
                        for (int i = 0; i < 6; ++i) wT[i] *= (1.0 - steep) * (1.0 - snowT);
                        wT[kTmRock] = steep;
                        wT[kTmSnow] = snowT * (1.0 - steep);
                        {   // beaches (beachAt): the sand set
                            float dL;
                            float bw = beachAt(terrainQ, enuX, enuY, enuZ, hitUV, terrainH0, nUpT, dL);
                            wT[kTmSand] = max(wT[kTmSand], bw);
                            for (int bi = 0; bi < 6; ++bi) if (bi != kTmSand) wT[bi] *= 1.0 - bw;
                        }
                        int m0 = 0, m1 = 1;
                        if (wT[1] > wT[0]) { m0 = 1; m1 = 0; }
                        for (int i = 2; i < 6; ++i) {
                            if (wT[i] > wT[m0]) { m1 = m0; m0 = i; }
                            else if (wT[i] > wT[m1]) { m1 = i; }
                        }
                        float w0 = wT[m0], w1 = wT[m1];
                        vec3  offE = terrainQ.x * enuX + terrainQ.y * enuY + terrainQ.z * enuZ;
                        vec3  pT   = (cloud.terrainAnchorRel.xyz + offE) / kTmTileM;
                        float lodT = log2(max(tmFoot / (kTmTileM / 1024.0), 1.0));
                        vec4  a0, n0, a1, n1;
                        tmSample(m0, pT, nECEF, lodT, a0, n0);
                        tmSample(m1, pT, nECEF, lodT, a1, n1);
                        // Height blend: the material standing higher (its height + its weight) wins,
                        // over a narrow band.
                        float b1 = (w1 > 0.02) ? smoothstep(-0.12, 0.12, (a1.a + w1) - (a0.a + w0)) : 0.0;
                        vec4  aT = mix(a0, a1, b1);
                        vec4  nT = mix(n0, n1, b1);
                        // A second read of the main material at 4x the tile, multiplied in, breaks the
                        // 4-m repeat (its mean ratio is 1, so the colour is kept).
                        vec4  aF, nF;
                        tmSample(m0, pT * 0.25, nECEF, max(lodT - 2.0, 0.0), aF, nF);
                        tmRatio = aT.rgb * mix(vec3(1.0), sqrt(max(aF.rgb, vec3(0.0))), 0.6);
                        tmAO    = nT.w;
                        vec3 dn = nT.xyz - nECEF * dot(nT.xyz, nECEF);   // tangential only
                        nECEF   = normalize(nECEF + dn * (0.9 * tmFade));
                    } else {
                        tmFade = 0.0;
                    }
                    terrainNorm = normalize(vec3(dot(nECEF, enuX), dot(nECEF, enuY), dot(nECEF, enuZ)));
                }
            }
            // A ray that passed the march and met the sea sphere: water or land by the MARCH's own
            // shoreline (tdShoreOffset's coves), not the raw map's — landing on the sea level is
            // step-size luck (see above), so most sea pixels come this way.
            if (tHit < 0.0 && waterPx < 0 && tSeaLvl > 0.0) {
                waterPx = (hS3 <= kTdWaterMark || dunkS) ? 1 : 0;
#ifndef SKY_ENV
                // Storm surge (tdSurgeAt): the sea here stands hS0 above the sea sphere, which the march stepped over
                // (a few metres; the level varies over tens of km): the sphere at that level, one fixed-point step.
                if (waterPx == 1 && hS0 > 0.0 && cloud.surgeInfo.x > 0.5) {
                    vec2 tS = raySphere(obsPos, dir, R_EARTH + hS0);
                    if (tS.x > 0.0) { tSeaLvl = tS.x; waterLevelM = hS0; }
                }
#endif
            }
        }
    }
#endif // SKY_LITE

#if !defined(SKY_ENV) && !defined(SKY_LITE) && !defined(SKY_ONLY) && !defined(SKY_OCEAN_ONLY)
    // Past the march's range (no march: waterPx -1) land sat on the SEA-LEVEL sphere, so its air column
    // was the whole atmosphere down to 0 m: from orbit the Tibetan plateau inside the march range was
    // clear and the same plateau past it was buried under 4-5 km more of the densest air — a hazy white
    // disc edge around the observer (user snapshot 1). Land there sits at its DEM height (two fixed-point
    // re-intersections; the relief is sub-pixel at those distances).
    if (tHit < 0.0 && waterPx < 0 && tSeaLvl > 0.0 && tdEnabled()) {
        vec3 eyeL = vec3(0.0, 0.0, R_EARTH + obsEffH + 2.0);
        float tL  = tSeaLvl;
        for (int it = 0; it < 2; ++it) {
            vec3  pL = eyeL + dir * tL;
            vec3  pE = pL.x * enuX + pL.y * enuY + pL.z * enuZ;
            vec2  uvL = dirToUV(normalize(pE));
            if (textureLod(earthSpecTex, uvL, 0.0).r > 0.5) break;           // water: the ocean path's
            float hL = terrainHeightAtUV(earthElevTex, earthSpecTex, uvL, 0.0);
            if (hL <= 0.0) break;
            vec2  tS = raySphere(eyeL, dir, R_EARTH + hL);
            if (tS.x > 0.0) tL = tS.x; else break;
        }
        tSeaLvl = tL;
    }
#endif
    // Effective surface distance: terrain if found, else sea level
#ifdef SKY_ONLY
    const float tSurface = -1.0;
#else
#ifdef SKY_GUARD
    if (notNumber(tHit) || notNumber(tSeaLvl)) tHit = -1.0, tSeaLvl = (tBase.x > 0.0) ? tBase.x : -1.0, gBadStage = 2.0;
#endif
    // (Satellite meshes are not this pass's surfaces since 2026-12-08: mesh_composite.frag draws them over its output.)
    float tSurface = (tHit > 0.0) ? tHit : tSeaLvl;
#endif // !SKY_ONLY

    // ── Half-resolution cloud composite sample (hoisted early) ─────────────────
    // Sampled here — ahead of the moon disc below — so the moon can be occluded by opaque
    // cloud the same way it's occluded by terrain. The actual multiplicative/additive
    // composite (`color = color * cloudB.rgb + cloudA.rgb`) still applies later, after the
    // 2D flat cloud-layer overlay and satellite glow so those get attenuated too; this early
    // sample only reads the alpha channels needed for occlusion tests.
#ifdef SKY_REFL
    // Tier 2 bounced-ray Cloud v2 reflection (cloud_refl.comp, binding 34): rgb = radiance (half),
    // a = transmittance (half), z = exact float32 mean cloud distance (m), w = slotId (reflG.w).
    // Only read when Clouds v2 is enabled and the stored slotId matches this pixel's mirror slot.
    vec2  cloudUV        = vec2(0.0);
    vec4  cloudACenter   = vec4(0.0, 0.0, 0.0, -60000.0);
    vec4  cloudBCenter   = vec4(1.0);
    bool  reflCloudUsed  = false;
    if ((cloud.dbgDisableMask & 32768u) == 0u) {
        uvec4 rc = imageLoad(reflCloudImg, ivec2(gl_FragCoord.xy));
        if (rc.w == reflG.w) {
            vec2  rg       = unpackHalf2x16(rc.x);
            vec2  bt       = unpackHalf2x16(rc.y);
            float rcT      = clamp(bt.y, 0.0, 1.0);
            float rcDistM  = uintBitsToFloat(rc.z);
            // Signed distance in km matches cloudTargetA.a: >= 0 opaque (occludes Moon), < 0 translucent/clear.
            float rcDistKm = (rcDistM < 1e11) ? ((rcT < 0.1) ? (rcDistM * 0.001) : -(rcDistM * 0.001)) : -60000.0;
            cloudACenter   = vec4(max(vec3(rg, bt.x), vec3(0.0)), rcDistKm);
            cloudBCenter   = vec4(vec3(rcT), 1.0);
            reflCloudUsed  = true;
        }
    }
    vec4  cloudA         = cloudACenter;
    vec4  cloudB         = cloudBCenter;
#elif defined(SKY_ENV)
    // No half-res cloud targets for another viewpoint: neutral composite (A adds nothing, B passes
    // everything, no opaque-cloud distance, no ground shadow). The flat layers carry the clouds.
    vec2  cloudUV        = vec2(0.0);
    vec4  cloudACenter   = vec4(0.0, 0.0, 0.0, -1.0);
    vec4  cloudBCenter   = vec4(1.0);
    vec4  cloudA         = cloudACenter;
    vec4  cloudB         = cloudBCenter;
#else
#ifdef SKY_SENSOR
    vec2  cloudUV        = gl_FragCoord.xy / vec2(cloud.skyScreenW, cloud.skyScreenH);
    bool  liveInEye      = true;
    if (gSensorLive) {
        float eyeVz = dot(dir, cloud.eyeCamZ.xyz);
        vec2  eUV   = vec2(0.5 + 0.5 * dot(dir, cloud.eyeCamX.xyz) / max(eyeVz * cloud.eyeCamX.w, 1e-6),
                           0.5 - 0.5 * dot(dir, cloud.eyeCamY.xyz) / max(eyeVz * cloud.eyeCamY.w, 1e-6));
        liveInEye   = (eyeVz > 1e-5) && all(greaterThanEqual(eUV, vec2(0.0))) && all(lessThanEqual(eUV, vec2(1.0)));
        cloudUV     = clamp(eUV, vec2(0.0), vec2(1.0));
    }
    vec4  cloudACenter   = liveInEye ? textureLod(cloudTargetA, cloudUV, 0.0) : vec4(0.0, 0.0, 0.0, -1.0);
    vec4  cloudBCenter   = liveInEye ? textureLod(cloudTargetB, cloudUV, 0.0) : vec4(1.0);
#else
    vec2  cloudUV        = gl_FragCoord.xy / vec2(cloud.skyScreenW, cloud.skyScreenH);
    // (level 0, the only one: texture() here, past the terrain march, is undefined where neighbouring pixels left the march
    // differently. The S22 then sees no light through the clouds and shades no ground: web/MOBILE.md, "The missing ground".
    // Without clouds too: these two carry the aurora, the airglow, the beams and the fireballs' dust.)
    vec4  cloudACenter   = textureLod(cloudTargetA, cloudUV, 0.0);
    vec4  cloudBCenter   = textureLod(cloudTargetB, cloudUV, 0.0);
#endif
    // 3x3 box-blurred over cloudTargetA/B's own half-res texels — same idiom as the
    // cloudGroundShadow 5x5 blur further down. A cloud edge is a single evaluation per half-res
    // texel with no spatial supersampling, so its silhouette is genuinely stair-stepped at that
    // resolution; ordinarily hidden by the natural softness of a sky-color-to-cloud-color
    // transition, but a beam's glow riding inside cloudA.rgb (B_total, see cloud_march.comp's
    // beam pointing-ray loop) turns that same stair-step into a hard, jagged edge wherever a
    // cloud silhouette passes in front of a beam (reported in-app — the edge tracks the cloud's
    // real shape and is fixed in world space, i.e. genuine spatial aliasing of the half-res
    // alpha field, not a screen-space or depth-gate artifact). Only .rgb is blurred — .a
    // (tCloudOcclude / the shadow channel, which gets its own separate 5x5 blur below) keeps its
    // single-tap value, since occlusion tests want the exact per-pixel distance, not a blend of
    // neighbors.
    vec3  cloudARgb = vec3(0.0);
    vec3  cloudBRgb = vec3(0.0);
#ifndef SKY_LITE
    float tCloudOccEdge   = -2.0;    // the opaque cloud's distance (km, -1 none) from the joint-bilateral's texels; -2 unset
#endif
#ifdef SKY_LITE
    // The 3x3 rgb blur below exists only to de-jag a beam's glow riding inside cloudA.rgb where a
    // cloud silhouette crosses it — and SKY_LITE cuts beams. Single tap: −16 texture samples on
    // every pixel (this blur is not terrain-gated, so it was the largest unconditional sample cost
    // left at the Planetarium tier). SKY_OPTIMIZATION_PLAN.md Phase 1.
    cloudARgb = cloudACenter.rgb;
    cloudBRgb = cloudBCenter.rgb;
#else
    // The clouds' temporal resolve (cloud_v2_resolve.comp) already anti-aliases their silhouettes
    // (each half-res pixel accumulates jittered samples), so v1's 3x3 blur here would only soften
    // them: the bilinear tap.
    cloudARgb = cloudACenter.rgb;
    cloudBRgb = cloudBCenter.rgb;
    // ...except where a SURFACE edge crosses the half-res grid (a ridge against the sky, a cloud
    // cut by a mountain): there the bilinear tap mixes a texel marched to the terrain with one
    // marched to the sky, and the cloud's edge along the ridge came out in half-res stair-steps.
    // Joint-bilateral: each of the four texels is weighted by how well its depth (the shared
    // half-res scene depth) matches this full-resolution pixel's surface.
    // 2026-10-22 (issue 20261022_180225, a bright twilight line along every ridge against cloud): the weighting runs in
    // DEPTH texels at any cloud grid, and also where this pixel's surface is FARTHER than all four depth texels'. The
    // depth passes count a near miss of a crest as a hit (conservative), so the half-res depth stands a texel or so proud
    // of the full-res silhouette: the cloud texels there were marched only to the ridge (no cloud behind it), every one
    // of the 2x2 said "terrain" (no edge seen), and the sky pixels just above the ridge showed the clear horizon through
    // the missing cloud — with full-res clouds (the weighting was skipped) and half-res alike. Now a 5x5 of depth
    // texels, each weighted by distance and by how well its depth matches this pixel's surface, and the cloud read at
    // that depth texel's centre (the full-res grid's 2x2 that shares it: cloud_v2_march.comp reads `pix >> grid.z`).
#ifdef SKY_SENSOR
    if (!gSensorLive)
#endif
#ifndef SKY_NO_CLOUDS   // (no cloud edge to place without clouds: the aurora, airglow and dust the targets carry are smooth)
    {
        ivec2 ds = textureSize(sceneDepthTex, 0);
        vec2  hp = cloudUV * vec2(ds) - 0.5;
        ivec2 i0 = ivec2(floor(hp));
        vec2  fr = hp - vec2(i0);
        // Match cloud_v2_resolve.comp's cv2LogSurf: sky rays exit the cloud shell at tShellExit rather than
        // 1e30 (log = 69.1). On a flat distant horizon (e.g. 50-150 km in rain/haze, issues 20261213_204920 and
        // 20261213_205219), using kNoSurfaceT forced a 57-unit log jump and locked clouds to coarse sceneDepthTex
        // blocks along the skyline, while a near mountain ridge (5 km vs 300 km) still keeps a sharp edge.
        float tExitCl = raySphere(obsPos, dir, R_EARTH + 20000.0).y;
        float skyLogT = (tExitCl > 1.0) ? log(tExitCl) : log(kNoSurfaceT);
        float lF = (tSurface > 0.0 && tSurface < 0.5 * kNoSurfaceT) ? log(max(tSurface, 1.0)) : skyLogT;
        float dMin = 1e9, dMax = -1e9;
        for (int k = 0; k < 4; ++k) {
            float dRaw = texelFetch(sceneDepthTex, clamp(i0 + ivec2(k & 1, k >> 1), ivec2(0), ds - 1), 0).r;
            float lDk  = (dRaw > 0.0 && dRaw < 0.5 * kNoSurfaceT) ? log(max(dRaw, 1.0)) : skyLogT;
            dMin = min(dMin, lDk); dMax = max(dMax, lDk);
        }
        // Only engage the depth-snapped 5x5 filter on genuine depth edges (e.g. near ridges), and relax its
        // depth sharpness for distant flat horizons (>25 km) so city-lit rain/cloud haze stays smooth.
        float farHoriz = smoothstep(log(25000.0), log(90000.0), dMin);
        float edgeThr  = mix(0.15, 0.85, farHoriz);
        float depthK   = mix(6.0, 2.2, farHoriz);
        if (dMax - dMin > edgeThr || lF - dMax > edgeThr) {
            ivec2 cs = textureSize(cloudTargetA, 0);
            vec3  sa = vec3(0.0), sb = vec3(0.0);
            float sw = 0.0, so = 0.0, sd = 0.0;   // + the opaque share and its distance (tCloudOcclude, below)
            [[dont_unroll]] for (int k = 0; k < 25; ++k) {
                ivec2 o  = ivec2(k % 5, k / 5) - 2;
                ivec2 tq = clamp(i0 + o, ivec2(0), ds - 1);
                vec2  dd = vec2(o) - fr;
                float w  = exp(-0.9 * dot(dd, dd));
                float dRaw = texelFetch(sceneDepthTex, tq, 0).r;
                float lDk  = (dRaw > 0.0 && dRaw < 0.5 * kNoSurfaceT) ? log(max(dRaw, 1.0)) : skyLogT;
                w *= exp(-abs(lDk - lF) * depthK) + 1e-5;
                if (w < 1e-6) continue;
                vec2  uq = (vec2(tq) + 0.5) / vec2(ds);
                vec3  ak = textureLod(cloudTargetA, uq, 0.0).rgb;
                vec3  bk = textureLod(cloudTargetB, uq, 0.0).rgb;
                sa += w * ak;
                sb += w * bk;
                sw += w;
                // The cloud's opaque distance from the same texels (per texel: a filtered alpha is no distance).
                vec4  gk = textureGather(cloudTargetA, uq, 3);
                vec4  ok = vec4(greaterThan(gk, vec4(0.001)));
                float nk = ok.x + ok.y + ok.z + ok.w;
                so += w * 0.25 * nk;
                sd += w * 0.25 * dot(ok, gk);
            }
            if (sw > 0.0) {
                cloudARgb = mix(sa / sw, cloudACenter.rgb, 0.5 * farHoriz);
                cloudBRgb = mix(sb / sw, cloudBCenter.rgb, 0.5 * farHoriz);
                tCloudOccEdge = (so >= 0.5 * sw) ? sd / max(so, 1e-9) : -1.0;
            }
        }
    }
#endif
#endif
    vec4  cloudA         = vec4(cloudARgb, cloudACenter.a);
    vec4  cloudB         = vec4(cloudBRgb, cloudBCenter.a);
    // Review 18: the FAR CLOUD LAYER (cloud_v2_far.comp), behind everything the half-res composite carries
    // (its clouds are faded out by the same share in cloud_march.comp; aurora, airglow and beam light stay
    // in front): color' = (color T_f + B_f) T + A.
    float farOpq = 0.0, tFarL = 1e12;
#ifndef SKY_NO_CLOUDS
#ifdef SKY_SENSOR
    if (cloud.farBlend > 0.0 && (!gSensorLive || liveInEye)) {
#else
    if (cloud.farBlend > 0.0) {
#endif
        float tFarS = raySphere(obsPos, dir, R_EARTH + 1500.0).x;
#ifdef SKY_LITE
        float farK  = cloud.farBlend;
        ivec2 fsz   = imageSize(cloudFarImg);
        ivec2 fpx   = clamp(ivec2(gl_FragCoord.xy / vec2(cloud.skyScreenW, cloud.skyScreenH) * vec2(fsz)), ivec2(0), fsz - 1);
        vec4  fl    = imageLoad(cloudFarImg, fpx);
#else
        float muFar = (tFarS > 0.0) ? max(-dot(dir, normalize(obsPos + dir * tFarS)), 0.0) : 0.0;
        float farK  = (cloud.auroraLight.w > 0.0) ? cv2FarShareAt(cloud.farBlend, muFar) : cloud.farBlend;
        ivec2 fsz = imageSize(cloudFarImg);
#ifdef SKY_SENSOR
        vec2  fpF = (gSensorLive ? cloudUV * vec2(fsz) : gl_FragCoord.xy * (vec2(fsz) / vec2(cloud.skyScreenW, cloud.skyScreenH))) - 0.5;
#else
        vec2  fpF = gl_FragCoord.xy * (vec2(fsz) / vec2(cloud.skyScreenW, cloud.skyScreenH)) - 0.5;
#endif
        ivec2 fp0 = ivec2(floor(fpF));
        vec2  fFr = fpF - vec2(fp0);
        ivec2 fHi = fsz - 1;
        vec4  fl  = mix(mix(imageLoad(cloudFarImg, clamp(fp0,               ivec2(0), fHi)),
                            imageLoad(cloudFarImg, clamp(fp0 + ivec2(1, 0), ivec2(0), fHi)), fFr.x),
                        mix(imageLoad(cloudFarImg, clamp(fp0 + ivec2(0, 1), ivec2(0), fHi)),
                            imageLoad(cloudFarImg, clamp(fp0 + ivec2(1, 1), ivec2(0), fHi)), fFr.x), fFr.y);
#endif
        float Tf  = mix(1.0, fl.a, farK);
        cloudA.rgb += farK * fl.rgb * cloudB.rgb;
        farOpq      = (1.0 - Tf) * dot(cloudB.rgb, vec3(1.0 / 3.0));
        cloudB.rgb *= Tf;
        if (farOpq > 0.0 && tFarS > 0.0) tFarL = tFarS;
    }
#endif
#ifdef SKY_SENSOR
    // Live View (flag 64) reads the eye's cloud targets without resetting cloud history: convert eye-gain
    // cloudA.rgb into physical u using the CLOUD POINT's local solar/lunar elevation (not observer sunDirENU.w,
    // which is sunlit at 472 km orbit while a hurricane on Earth below is in deep night -> issue_20261213_230951).
    // Also damp eye-only moonless cloud ambient (terrainErosion.z = 0.2 vs physical 0.003 = 66x).
    if (gSensorLive) {
        // Use a smooth analytic distance to the cloud shell (NEVER bilinearly-filtered signed cloudA.a,
        // whose +/- zero-crossings between opaque/clear texels snapped tCl to 0 and flipped liveDayK to 1
        // along 1-px cloud contours!).
        float tCl = 0.0;
        bool  noWeather = false;
        if (tFarL < 1e11) {
            tCl = tFarL;
        } else {
            vec2 tClSph = raySphere(obsPos, dir, R_EARTH + 6000.0);
            if (tClSph.x > 0.0)      tCl = tClSph.x;
            // From inside the shell: where the ray leaves it, or meets the ground first (2026-12-15, issue_20261215_203855
            // shot 4: a ray down to the sea took the shell's exit far past the sea, 150 km on into the night, for the low
            // clouds in front of the sea, which the eye showed lit and Live View black).
            else if (tClSph.y > 0.0) tCl = min(min(tClSph.y, 150000.0), (tSurface > 0.0) ? tSurface : 1e30);
            else {
                // A ray from above that misses the 6-km shell (2026-12-15, issue_20261215_203855 shots 2 / 3, 91-105 km):
                // its lowest point (the tangent, or the eye on a climbing ray), not the eye. Past the weather's top (20 km)
                // the ray meets no cloud at all and cloudA holds only the light of the layers above it, the red airglow
                // band and the aurora, which glow only in the night air: the night conversion. It took the sunlit eye's
                // day conversion (x 0.25 for eye-gain airglow ~5e4 x u) and the sky above the limb was a blood-red wall
                // that ended in the half-res cloud texels along the Earth's limb (night cloud points: the night one).
                tCl       = max(-dot(obsPos, dir), 0.0);
                noWeather = length(obsPos + dir * tCl) > R_EARTH + 20000.0;
            }
        }
        vec3  pCl        = obsPos + dir * tCl;
        vec3  upCl       = normalize(pCl);
        float cloudSunUp = dot(upCl, sunDir);
        float rCl        = max(length(pCl), R_EARTH);
        float horizCl    = -sqrt(max(1.0 - (R_EARTH / rCl) * (R_EARTH / rCl), 0.0));
        // The day conversion's weight is the share of the eye's cloud light at the point that is day light, and the
        // night conversion the Moon's and the night sky's by their shares (liveCloudShares, 2026-12-16,
        // issue_20261215_203855 shot 4). The weight was a fixed ramp in the Sun's elevation (4.6 deg under the point's
        // horizon to 1.1 above): with the Sun 3.4 deg down the low clouds over the Amazon took 0.1 of the day factor
        // though all of their eye light was still the sky table's, and Live View drew them 2.6 EV under the exposure,
        // 2.1 EV more than the water under them and darker than it (2.9-3.2 EV more at Sun -4 to -6 deg).
        // A ray that does not end in cloud also holds what glows BEHIND the cloud at the eye's night gains, the red
        // airglow band and the aurora, which keep the night conversion: with the Sun under the point's horizon the
        // day share goes to the cloud's part of the ray, opq / (opq + (1 - opq) kBehind x the night sky's share), opq
        // the targets' opacity and kBehind, 0.5, the band's radiance over a cloud's under the same night sky (measured
        // 0.2-0.4 at Sun -12 deg). Clear sky keeps the night conversion whole: with the share alone the band was a
        // pink veil over the sky in a 30-s twilight exposure (+8.7 of 255 in red at Sun -12 deg, now +1.8).
        if (liveInEye) {   // (outside the eye's view the targets hold nothing)
            vec3 agN, agF;
            liveRedAirglow(obsPos, dir, enuX, enuY, enuZ, sunDirECEF, obsEffH, (tSurface > 0.0) ? tSurface : 1e30, agN, agF);
            cloudA.rgb = max(cloudA.rgb - agN - agF * cloudB.rgb, vec3(0.0));
        }
        vec3  liveSh     = liveCloudShares(pCl, sunDir);
        float liveDayK   = liveSh.x;
        {
            const float kBehind = 0.5;
            float opqCl = clamp(1.0 - dot(cloudB.rgb, vec3(1.0 / 3.0)), 0.0, 1.0);
            float ownK  = opqCl / max(opqCl + (1.0 - opqCl) * kBehind * liveSh.y, 1e-6);
            liveDayK *= mix(ownK, 1.0, smoothstep(horizCl - 0.004, horizCl + 0.004, cloudSunUp));
        }
        if (noWeather) liveDayK = 0.0;
        float moonUpCl   = dot(upCl, normalize(moonDirENU.xyz));
        float moonLitCl  = smoothstep(-0.05, 0.1, moonUpCl) * moonDirENU.w;
        float eyeNightK  = liveSh.z;
        vec3  liveCloudScale = vec3(mix((kSensorMoonFlux / max(cloud.moonGain, 0.005)) * eyeNightK, 0.25, liveDayK));
        // The Reflect-Orbital beams' light in the cloud targets (2026-12-16, issue_20261215_194909): the shafts and the
        // beam-lit cloud are the eye's display light, physical x the site's display scale K x "Beam light on cloud"
        // (cv2.beam.z) where the physical render's are x G / 4, so their conversion to u is 0.25 / (K cv2.beam.z), not
        // the night's (the Moon's gain: under a thin Moon it crushed one mirror's shaft ~140 x, a black sky over the
        // lit ground). The targets hold one colour, so the share that is beam light is estimated per ray: the beams
        // whose cylinder the ray crosses in the air (GroundBeamsBuf: every beam's landing point, direction, radius,
        // its own irradiance eTop and its site's K), their display irradiance Ed against the eye's night light on a
        // cloud (the Moon and the night sky: cloud.moonGain) weighed by how much cloud the ray holds (the targets'
        // attenuation): clear air in a beam is all shaft. Night only (the march fades the beams out by day).
        // In clear air the share is also held to the light the shafts put there (issue_20261220_233000): cloudA holds the red
        // airglow and the aurora BEHIND the beams too, at the eye's night gains, and the shaft's conversion is 16-40 x the
        // night's: with the irradiances alone the whole ray took it, and a beam's cylinder up to 60 km, where the air
        // scatters next to nothing, was a solid wall of the 630-nm band's colour (kAirglowRedColor), salmon-red columns.
        // shD = the crossed beams' air light as the volume draws it (cloud_v2_beamvol.comp bvColumnLight, per channel),
        // shP = the same at the physical irradiance and the real upper air (atmRayScatK): what is over shD in a channel is
        // no shaft and keeps the night conversion. Beam-lit cloud adds up to its irradiance x the cloud's opacity.
        // Limits: the list holds the 256 strongest beams in range; no cloud shadow in shD (a shaded shaft: all beam light).
        if (liveDayK < 1.0 && (cloud.dbgDisableMask & 128u) == 0u && cv2.beam.z > 0.0) {
            // The ray's stretch in the lit air: to the ground, or out of the 60-km shell the shafts end at.
            vec2  tAirL = raySphere(obsPos, dir, R_EARTH + 60000.0);
            float tEndL = (tSurface > 0.0) ? tSurface : max(tAirL.y, 0.0);
            float tBegL = max(tAirL.x, 0.0);
            float eP = 0.0, eD = 0.0;
            vec3  shD = vec3(0.0), shP = vec3(0.0);
            // The ray's cloud (its texel's own distance: opaque, or the mean of what the ray crossed): a beam lights it where
            // the ray is inside the beam THERE. A beam that only passes in front of a cloud deck, or behind it, lights the
            // air: the deck under a beam's whole height took the beam's conversion, hard white columns over a dim deck.
            float eC = 0.0, ePC = 0.0;
            float cloudK = clamp(1.0 - dot(cloudBCenter.rgb, vec3(1.0 / 3.0)), 0.0, 1.0);
            // (each of the four texels around the ray by its own distance, blended by the bilinear weights: one texel's drew the
            // eye's texels as steps along every edge of a far cloud in a narrow field)
            vec2  cPx    = cloudUV * vec2(textureSize(cloudTargetA, 0)) - 0.5, cFr = fract(cPx);
            vec4  tCld   = abs(textureGather(cloudTargetA, (floor(cPx) + 1.0) / vec2(textureSize(cloudTargetA, 0)), 3)) * 1000.0;
            vec4  wCld   = vec4((1.0 - cFr.x) * cFr.y, cFr.x * cFr.y, cFr.x * (1.0 - cFr.y), (1.0 - cFr.x) * (1.0 - cFr.y));
            int   nBeamL = int(min(groundBeamCount, GROUND_BEAM_MAX));
            // (from pad1 on: the light volume's sites. A site beyond the boxes puts no shaft of its own in the targets, only
            // the merged clusters from 15.5 km up: its beams' cylinders were hard columns over whatever stood behind.)
            for (int bi = int(groundBeamPad1); bi < nBeamL && tEndL > tBegL; ++bi) {
                float eT = groundBeams[bi].eTop;
                if (eT <= 0.0) continue;
                vec2  gxy = groundBeams[bi].groundHitXY;
                vec3  gP  = vec3(gxy, sqrt(max(R_EARTH * R_EARTH - dot(gxy, gxy), 0.0)));   // the landing point (sea level)
                vec3  sB  = solarOctDecode(groundBeams[bi].dirOct);                           // toward the satellite
                // The ray's point nearest the beam's axis, kept inside the lit stretch.
                vec3  w0  = obsPos - gP;
                float bq  = dot(dir, sB), dq = dot(dir, w0), eq = dot(sB, w0);
                float den = 1.0 - bq * bq;
                float tR  = clamp((den > 1e-6) ? (bq * eq - dq) / den : tBegL, tBegL, tEndL);
                vec3  pR  = w0 + dir * tR;
                float sA  = dot(pR, sB);
                if (sA < -500.0) continue;                                                    // under the landing point
                vec3  pp  = pR - sB * sA;
                float uB  = sqrt(dot(pp, pp) * groundBeams[bi].invFootprintSq);
                if (uB > 1.15) continue;
                float dk  = (1.0 - 0.30 * min(uB * uB, 1.0)) * (1.0 - smoothstep(0.68, 1.12, uB)) * 1.3996;   // == bvDisk
                eP += eT * dk;
                eD += eT * dk * groundBeams[bi].dispK;
                // The ray's chord through the beam's cylinder above its landing point, in three pieces.
                float tM  = (bq * eq - dq) / max(den, 1e-6);
                vec3  pM  = w0 + dir * tM;
                pM -= sB * dot(pM, sB);
                float hw2 = (1.0 / groundBeams[bi].invFootprintSq - dot(pM, pM)) / max(den, 1e-6);
                if (hw2 <= 0.0) continue;
                float c0 = max(tM - sqrt(hw2), tBegL), c1 = min(tM + sqrt(hw2), tEndL);
                if (bq > 1e-6) c0 = max(c0, -eq / bq); else if (bq < -1e-6) c1 = min(c1, -eq / bq);
                if (c1 <= c0) continue;
                vec4  gapC = max(max(c0 - tCld, tCld - c1), vec4(0.0)) / (2000.0 + 0.03 * tCld);
                float inC  = dot(wCld, exp(-gapC * gapC));
                eC  += eT * dk * groundBeams[bi].dispK * inC;
                ePC += eT * dk * inC;
                float airT = 1.0 - cloudK * dot(wCld, vec4(lessThan(tCld, vec4(0.5 * (c0 + c1)))));   // (behind the cloud)
                vec3  aD = vec3(0.0), aP = vec3(0.0);
                float cL = (c1 - c0) * (1.0 / 3.0), sEl = dot(sB, gP) / R_EARTH;
                for (int j = 0; j < 3; ++j) liveBeamAir(obsPos, dir, c0 + float(j) * cL, cL, bq, sEl, BETA_R, BETA_M, aD, aP);
                shD += eT * groundBeams[bi].dispK * airT * aD;
                shP += eT * airT * aP;
            }
            if (eD > 0.0) {
                float edZ   = eD * cv2.beam.z;                                               // display Suns
                float emL   = cloud.moonGain * (moonLitCl + cloud.terrainErosion.z) * cloudK;
                float fB    = edZ / (edZ + emL + 2e-5);
                vec3  shZ   = shD * vec3(1.0, 0.97, 0.92) * (cv2.beam.z * cv2.beam.x);        // as beamShafts puts it in cloudA
                float clZ   = cloudK * eC * cv2.beam.z;                                      // the beam-lit cloud's, at most
                vec3  fB3   = min(vec3(fB), (1.15 * shZ + vec3(clZ)) / max(cloudA.rgb, vec3(1e-12)));
                vec3  kCl   = vec3(0.25 * ((eC > 1e-6 * eD) ? ePC / (eC * cv2.beam.z) : eP / edZ));
                vec3  kSh   = 0.25 * shP / max(shD * (cv2.beam.z * max(cv2.beam.x, 1e-3)), vec3(1e-20));
                vec3  kB3   = mix(kSh, kCl, vec3(clZ) / max(vec3(clZ) + shZ, vec3(1e-20)));
                liveCloudScale = mix(liveCloudScale, kB3, fB3 * (1.0 - liveDayK));
            }
        }
        cloudA.rgb *= liveCloudScale;
    }
#endif
#endif
    // Target A's alpha is a signed distance in km (include/cloud_occlusion.glsl): >= 0 opaque.
    float tCloudOcclude  = (cloudA.a >= 0.0) ? cloudA.a * 1000.0 : -1.0;
#if !defined(SKY_ENV) && !defined(SKY_LITE) && !defined(SKY_NO_CLOUDS)
    // PER TEXEL, not the filtered alpha (2026-11-23, wave c28 "dark dashes along the horizon in heavy rain"): at a
    // texel boundary where an opaque texel (+d km) meets one that is not (-its mean distance, or -60000 with no
    // cloud), the bilinear alpha lands anywhere between, often just >= 0: an "opaque cloud" a few metres from the
    // eye. On a sky sample that became this pixel's depth, so everything the main pass depth-tests (the rain
    // particles: the near rain's whole veil in a downpour) was hidden there: 1-px dark dashes along the far
    // horizon, where the half-res texels change from marched-to-the-ground to marched-to-the-sky, moving with the
    // sky TAA's jitter. (The same blend was fixed for the air split, review 8b/9, and point sources, review 12.)
    // Opaque where the opaque texels (> 1 m: a resolve-blended 0 is no distance) hold at least half of the bilinear
    // weight, at their weighted distance. Where a surface edge crosses the grid the joint-bilateral's texels decide
    // instead (tCloudOccEdge: those whose depth matches this sample's surface — the jittered sample that missed the
    // ground over ground-marched texels was the dash; with only the four texels' rule ~1% of them were left).
    {
        vec4  gA = textureGather(cloudTargetA, cloudUV, 3);
        vec2  fA = fract(cloudUV * vec2(textureSize(cloudTargetA, 0)) - 0.5);
        vec4  wA = vec4((1.0 - fA.x) * fA.y, fA.x * fA.y, fA.x * (1.0 - fA.y), (1.0 - fA.x) * (1.0 - fA.y))
                 * vec4(greaterThan(gA, vec4(0.001)));
        float sA = wA.x + wA.y + wA.z + wA.w;
        tCloudOcclude = (sA >= 0.5) ? dot(wA, gA) / sA * 1000.0 : -1.0;
    }
    if (tCloudOccEdge > -1.5) tCloudOcclude = (tCloudOccEdge >= 0.0) ? tCloudOccEdge * 1000.0 : -1.0;
#endif
    // cloudB.a used to carry tEnterCombined, the fused entry distance this shader compared
    // against tSurface to suppress the whole composite. Every volumetric layer is now clamped to
    // the shared scene depth inside cloud_march.comp instead, so there is nothing to test here.
    // The channel is free; the next step gives it the per-pixel cloud shadow.
    //
    // Local cloud opacity at THIS pixel's view ray (0 = clear sky/no cloud, 1 = fully opaque),
    // same formula `cloudBlock` derives from cloudB.rgb further below — computed here too so the
    // night-lights blur-through-cloud blend (city detail block below) can use it before that
    // later point. A soft edge, not a hard cutoff on purpose: even a thin/wispy cloud should
    // diffuse city light a little, not switch abruptly from sharp to blurred.
    float localCloudOpacity = 1.0 - clamp(dot(cloudB.rgb, vec3(1.0 / 3.0)), 0.0, 1.0);

    // ── Phase 2: atmosphere integration, truncated at the surface ─────────────
    vec2  tAtmos = raySphere(obsPos, dir, R_ATMOS);
    // Clamped to 0: when the observer is above R_ATMOS (reachable via the uncapped "Raise
    // Elevation" control) and looking outward/away from Earth, raySphere's forward root
    // (tAtmos.y) goes negative — the 100km shell is now entirely behind the camera. Without
    // this clamp, segLen would go negative and the whole loop below would march backward from
    // the observer instead of contributing nothing, corrupting the sky colour along that ray.
    float tEnd   = max(0.0, (tSurface > 0.0) ? min(tAtmos.y, tSurface) : tAtmos.y);
    // The march starts where the ray ENTERS the atmosphere (0 from inside it). It started at the eye:
    // from orbit nearly every step fell in the vacuum above R_ATMOS (zero density, but each one still
    // paid the city-glow fetch, the trig and the airglow noise), and the few left in the air
    // undersampled it. From 2000 km this loop was 13 of the sky pass's 16.6 ms (harness_runs/impostor).
    float tStart = clamp(tAtmos.x, 0.0, tEnd);

    // Adaptive N_VIEW (perf follow-up, session 24 round 2): a FIXED sample count over segLen =
    // tEnd/N_VIEW badly serves this loop, because tEnd itself varies enormously with viewing
    // geometry, not just altitude — a straight-up ray from the ground has tEnd~100km, but a
    // near-horizon ray (the same geometry as looking toward a low sun near the terminator) can
    // graze a chord of 2000+ km through the thin atmosphere shell, and most rays from orbit hit
    // the shell at a similarly grazing angle. A fixed low N_VIEW gives a razor-thin, accurate
    // step for the short case but a step many times the ~8km Rayleigh scale height (H_R) for the
    // long case — under-resolving the exponential falloff exactly where it's most sensitive,
    // which is what read as rainbow banding near the terminator and a vanishing atmosphere past
    // MEO. This is undersampling, not a floating-point precision problem (precision loss
    // wouldn't recover just by raising the sample count the way this does).
    //
    // Fix: derive a target step length from the user's validated "looks convincing" ground-level
    // case (cloud.viewSamplesMin steps over the reference ~100km straight-up path — kAtmosRefTEnd
    // below is exactly R_ATMOS-R_EARTH), then scale N_VIEW to hold that SAME step length for
    // whatever tEnd this particular ray actually has, clamped to cloud.viewSamplesMax so a
    // pathologically long grazing ray can't balloon the cost unboundedly.
    const float kAtmosRefTEnd = 100000.0; // R_ATMOS - R_EARTH: ground-level straight-up reference path
    float viewSamplesMin = max(2.0, cloud.viewSamplesMin);
    float viewSamplesMax = max(viewSamplesMin, cloud.viewSamplesMax);
#ifdef SKY_SENSOR
    // The render's last frames (flag 32, SatelliteSim::recordPhotoScene: the frame that is read back) march the air in
    // ~1.6-km steps. At the eye's 6 per 100 km a twilight sky's in-scatter, which changes ~10x over a step's height, drew
    // contours of constant elevation (rings round the zenith, ~5 % in R and G) that the eye's TAA does not have to hide
    // here: there is no TAA and the stretch of a frame lifts a 1 % step into a band (issue 20261212_193019, Sun -5).
    if ((gSensorFlags & 32) != 0) {
        viewSamplesMin = max(viewSamplesMin, 64.0);
        viewSamplesMax = max(viewSamplesMax, 512.0);
    }
#endif
    float targetStepLen  = kAtmosRefTEnd / viewSamplesMin;
    // The aerial-perspective volume (2026-10-25, include/sky_ap.glsl): this loop's sums, computed once per screen tile by
    // sky_ap.comp and read at the pixel's distance (after the loop) — everywhere but a band round the horizon / the Earth's
    // limb (and the top of the atmosphere seen from above it), where the integral changes too fast across a tile and this
    // loop runs as before. The band is at least 2.5 tiles (the reconstruction reads the tiles either side).
    // The volume is the more accurate of the two (its slices are finer than this loop's steps: against a fine-step
    // reference ~0.1-0.3 levels where the loop is ~0.5-0.8, up to ~5 at dusk near the horizon), so the band's edge would
    // be a step in brightness: over the band's outer part, from 2.5 tiles out (where the volume is good again) to its edge,
    // the pixel takes both and cross-fades (apW). Inside the band the loop takes cv2.skyAp.w x its steps (1 by default:
    // more costs ~2x the sky pass from orbit, where the band is the whole limb).
    float apW = 0.0;   // 1 = the volume alone (no loop), 0 = the loop alone
#if defined(SKY_SUN_SHADOW) && defined(SKY_AP_TEX)
    bool  apLimb = false, apLimbWrap = false;   // the band's pixel reads the limb volume (no loop either)
    vec3  apLimbFc = vec3(0.0);
#else
    const bool apLimb = false;                  // (SKY_LITE / non-AP-tex has no volume: a constant folds away)
#endif
#if defined(SKY_SUN_SHADOW) && defined(SKY_AP_TEX)
    if (cv2.skyAp.x > 0.5 && !dbgSkipAtmosphere()) {
        float limbAtm = (obsR > R_ATMOS) ? -sqrt(max(0.0, 1.0 - (R_ATMOS / obsR) * (R_ATMOS / obsR))) : limbZ;
        vec2  apBnd   = skyApBand(pc.fovYRad);
        float inner   = apBnd.x;
        float band    = apBnd.y;
        float outside = max(limbZ - dir.z, dir.z - max(limbZ, limbAtm));   // sin(elevation) past the grazing range
        apW = smoothstep(inner, band, outside);
        // The LIMB volume (cv2.skyAp.x = 2; include/sky_ap.glsl): hardware 3D RGBA16F limb lookup.
        if (apW < 1.0 && cv2.skyAp.x > 1.5)
            apLimb = skyApLimbCoord(dir, skyApLimbFrame(mat3(transpose(pc.skyView)), pc.fovYRad, pc.aspect, obsR), skyApLimbZ(obsR, R_EARTH),
                                    tBase.x > 0.0, apLimbFc, apLimbWrap);
#ifdef SKY_SENSOR
        // (The fine frames march every pixel: the volume's 32 slices are the eye's resolution; live view uses its own frustum.)
        if ((gSensorFlags & (32 | 64)) != 0) { apW = 0.0; apLimb = false; }
#endif
#ifndef SKY_AP_ONLY
        if (apW < 1.0 && !apLimb) {
            targetStepLen  /= cv2.skyAp.w;
            viewSamplesMax *= cv2.skyAp.w;
        }
#endif
    }
#endif
#ifdef SKY_AP_ONLY
    const bool  useAp = true;
    const int   N_VIEW = 0;
    const float segLen = 0.0;
#else
    bool  useAp = apW >= 1.0 || apLimb;
    int   N_VIEW = (dbgSkipAtmosphere() || useAp) ? 0
                 : int(clamp(ceil((tEnd - tStart) / targetStepLen), viewSamplesMin, viewSamplesMax));
    float segLen = (tEnd - tStart) / float(N_VIEW);
    // (2026-12-12) While N_VIEW is not clamped the steps keep targetStepLen and the last one is the remainder (the loop's
    // own segLen): N_VIEW is a whole number that grows with the path, and spreading the path evenly over it moved every
    // sample each time it stepped, every few degrees of elevation: rings of constant elevation, 1-2 % in a twilight sky
    // whose multiple scattering changes ~10x over a step's height (sky-bodies.md "Twilight").
    if (N_VIEW > 0 && ceil((tEnd - tStart) / targetStepLen) == float(N_VIEW)) segLen = targetStepLen;
#endif
    float cosA   = dot(dir, sunDir);
#ifdef SKY_SUN_SHADOW
    // "God rays" (cv2.lightVol.w, 0..1): how much of the clouds' shadow the air takes; 0 while the STV is off.
    float sunShK = (cv2.stvH.z > 0.5 || cv2.tsh0.w > 0.5) ? clamp(cv2.lightVol.w, 0.0, 1.0) : 0.0;   // clouds' or terrain's shadow
    // The shaft samples' phase along the ray: per pixel (interleaved gradient noise), and per frame with the sky TAA.
    float shaftJit = fract(52.9829189 * fract(dot(gl_FragCoord.xy + 5.588238 * cloud.taaJitter.xy * 16.0, vec2(0.06711056, 0.00583715))));
#else
    const float sunShK = 0.0;
#endif
    float pR     = phaseR(cosA);
    float pM     = phaseM(cosA);

    vec3  accumR  = vec3(0.0);
    float accumM  = 0.0;
    float accumCity = 0.0;
    // The city glow's map LOD (2026-10-06). The night map at mip 4 (~80 km texels) is the right blur for the
    // dome seen from the ground (a horizon glow gathers the light of a whole region), but from high orbit it drew
    // the air over every town as a round, even blob ~150 km wide — the release cinematic's pull-out (3000-20000
    // km) showed the Canaries and the West African coast as soft discs. Air at height h is lit by the cities
    // within a few h, so from there the LOD follows the sample's height (mip ~1.5 at the 8-km scale height: a
    // halo the shape of the city). Only from 800-3000 km up: lower, a 10-20 km texel spans tens of pixels and
    // bilinear filtering draws it as squares (tried from 30 km: blocky halos round every town from 400 km).
    float cityGlowOrbitK = smoothstep(800000.0, 3000000.0, obsEffH);
    // The same gate the composite applies below (nightFactor): no city glow is drawn while it is 0.
    bool cityGlowOn = smoothstep(-0.05, 0.1, sunDirENU.w) < 1.0;
    // The city glow's share IN FRONT of the clouds (review 5): the composite multiplies the whole
    // sky by the cloud's transmittance, and the cloud march's own airlight has no city glow, so at
    // night every cloud erased the glowing air between it and the eye — the clouds along the horizon
    // were a black band in front of the glow, darker than the ground under them (snapshot 6).
    float accumCityFront = 0.0;
    // The NEAREST cloud of the four half-res texels around the pixel: the filtered alpha blended a
    // cloud's distance with the no-cloud value (-60000 km) at every cloud edge, a distance that changed
    // every frame with the march's jitter — a black flicker along cloud edges at night (review 6).
    float tCloudFrontM   = abs(cloudA.a) * 1000.0;
    float tAirFrontM     = tCloudFrontM;
#ifndef SKY_ENV
    {
        vec4 ga = textureGather(cloudTargetA, cloudUV, 3);
        vec4 da = abs(ga);
        float dn = 1e9;
        for (int k = 0; k < 4; ++k) if (da[k] < 50000.0 && da[k] > 0.001) dn = min(dn, da[k]);
        if (dn < 1e8) tCloudFrontM = dn * 1000.0;
        // The air's split (review 8b): the four texels' distances weighted by their bilinear share and
        // opacity, as the composite blends their (A, B) — at an edge the air follows the cloud that is there.
        vec4  gT = textureGather(cloudTargetB, cloudUV, 1);
        vec2  fq = fract(cloudUV * vec2(textureSize(cloudTargetA, 0)) - 0.5);
        vec4  wq = vec4((1.0 - fq.x) * fq.y, fq.x * fq.y, fq.x * (1.0 - fq.y), (1.0 - fq.x) * (1.0 - fq.y))
                 * clamp(1.0 - gT, 0.0, 1.0) * vec4(lessThan(da, vec4(50000.0))) * vec4(greaterThan(da, vec4(0.001)));
        // (> 1 m: at an edge the resolve can blend history's cloud into a texel whose own sample found none,
        //  T < 1 with a distance of 0 — counted, it put the air's split at the eye: a dark flickering speck.)
        float ws = wq.x + wq.y + wq.z + wq.w;
        // Fallback: the nearest real cloud of the four, else none (review 9). It was the pixel's FILTERED
        // alpha, which at an edge blends a cloud's distance with the no-cloud marker and can land near 0 km:
        // no air in front, a dark 2x2 speck along every cloud edge over the sea (user snapshot).
        tAirFrontM = (ws > 1e-6) ? dot(wq, da) / ws * 1000.0 : ((dn < 1e8) ? dn * 1000.0 : 1e12);
        // The far layer's share of the opacity splits the air at its own distance (review 18).
        if (farOpq > 0.0 && tFarL > 0.0) {
            float om = max(1.0 - dot(cloudB.rgb, vec3(1.0 / 3.0)) - farOpq, 0.0);
            tAirFrontM = (tAirFrontM < 1e11 && om > 1e-4) ? (om * tAirFrontM + farOpq * tFarL) / (om + farOpq) : tFarL;
            tCloudFrontM = min(tCloudFrontM, tFarL);
        }
    }
    // (2026-10-29, perfhigh) Behind (nearly) opaque cloud the air is composited x the cloud's transmittance (< 1e-3):
    // the loop ends just past the air's split (tAirFrontM) instead of the surface or the atmosphere's exit, so its steps
    // cover the air in front. Band pixels only (the volume costs the same either way): storm views -0.5..-0.6 ms.
#if defined(SKY_SUN_SHADOW) && !defined(SKY_AP_ONLY)
    if (!useAp && N_VIEW > 0 && max(cloudB.r, max(cloudB.g, cloudB.b)) < SKY_SURF_HIDDEN_T && tAirFrontM < 1e11) {
        float tE2 = max(tStart, min(tEnd, 1.1 * tAirFrontM + 2000.0));
        if (tE2 < tEnd) {
            tEnd   = tE2;
            N_VIEW = int(clamp(ceil((tEnd - tStart) / targetStepLen), viewSamplesMin, viewSamplesMax));
            segLen = (tEnd - tStart) / float(N_VIEW);
        }
    }
#endif
    // Cloud composite debug views (harness `debugview 46..48`): 46 the air split distance (/100 km, red past
    // it), 47 the cloud transmittance, 48 the cloud radiance x20, 49 the raw alpha (r opaque tHalf, g
    // translucent mean distance, /100 km).
#ifndef SKY_NO_DEBUG_VIEWS
    {
        int dvc = int(cloud.terrainDebugView + 0.5);
        if (dvc >= 46 && dvc <= 49) {
            vec3 dbg;
            if      (dvc == 46) dbg = (tAirFrontM > 1e11) ? vec3(0.0, 0.0, 0.3) : vec3(tAirFrontM / 1e5, min(tAirFrontM / 1e5, 1.0), min(tAirFrontM / 1e5, 1.0));
            else if (dvc == 47) dbg = cloudB.rgb;
            else if (dvc == 48) dbg = cloudA.rgb * 20.0 / (1.0 + cloudA.rgb * 20.0);   // Reinhard: day clouds saturated at x20
            else                dbg = vec3(max(cloudA.a, 0.0) / 100.0, max(-cloudA.a, 0.0) / 100.0, 0.0);
            terrainDebugColor  = dbg;
            terrainDebugActive = true;
        }
    }
#endif
#endif
    vec3  accumAirglow = vec3(0.0); // green + sodium bands (C15) — ride these same samples
    // Review 8: the sunlit (and sky-lit, below) air IN FRONT of the clouds, like accumCityFront: the
    // composite keeps it out of the cloud's attenuation for distant clouds, and the march drops its own
    // airlight for them, so a far cloud and the clear horizon beside it get the SAME air. The march's
    // 8-step airlight read far darker than this loop's at a grazing Sun: the clouds along the horizon
    // were dark silhouettes 100-600 km out with no haze on them (user, review 8).
    vec3  accumRF = vec3(0.0), shRF = vec3(0.0);
    float accumMF = 0.0, shMF = 0.0;
    vec3  shR = vec3(0.0);          // review 7: the in-shadow air, attenuated to the eye (Rayleigh, Mie,
    float shM = 0.0, shT = 0.0, shD = 0.0; //   and its density-weighted distance)
    // The air's multiple scattering (2026-10-26, cv2.amb.w; cloud_lightning.glsl cv2SkyPsiAt): (sigma_R + sigma_M) x Psi
    // per step, to the eye (msS) and for the air in front of the clouds (msSF). It replaces the shadowed air's sky light
    // (review 7, below), which stood in for it: air in a shadow, lit by the rest of the sky, is multiple scattering.
    vec3  msS = vec3(0.0), msSF = vec3(0.0);
#ifdef SKY_LITE
    // (Planetarium, 2026-11-21: always. The shadowed air's stand-in below, skyZenithSky and optDepth's Sun path are what
    //  paid for it in the tier's SPIR-V budget, so "sky_multiple_scattering" 0 has no old path to fall back to there.)
    const bool skyMsOn = true;
#else
    bool  skyMsOn = false;
#ifdef SKY_SUN_SHADOW
    skyMsOn = cv2.amb.w > 0.5;
#elif defined(SKY_REFL)
    skyMsOn = cv2Refl.amb.w > 0.5;
#endif
#endif
    float odR_cam = 0.0;
    float odM_cam = 0.0;

    // ── Orbital terminator gate (artistic) ───────────────────────────────────
    // Strength of the per-sample terminator suppression applied to accumR/accumM below, faded in
    // by observer altitude so ground level is bit-identical to having no gate at all. Reuses the
    // same 40-100 km fade constants as the Milky Way block further down; below 40 km this is 0 and
    // the whole feature compiles out to a multiply by 1.0.
    //
    // Why altitude-gated rather than global: the gate suppresses samples sitting over night-side
    // ground, which from orbit is exactly the unwanted twilight wash, but from the GROUND is the
    // post-sunset sky itself. Measured at sun 2 degrees below the horizon, applying it globally
    // took the western afterglow down 4-8x and removed the Belt of Venus entirely. It is an
    // orbital art knob, not a scattering correction, and it is scoped to say so.
    float atmTermSpace = clamp((obsEffH - 40000.0) / 60000.0, 0.0, 1.0)
                       * clamp(cloud.atmosTermStrength, 0.0, 1.0);
    float atmTermW     = max(1e-4, cloud.atmosTermWidth);

    // The Earth's shadow along this ray, EXACTLY (2026-10-13, issue "Odd sky band"): the shadow of a sphere lit from
    // infinity is the cylinder |p - (p.s) s| < R_EARTH on the anti-Sun side (p.s < 0), so the ray is in it over one
    // interval [tShA, tShB] (a quadratic, once per pixel). Each step below takes the share of its length that is
    // sunlit. It tested only the step's MIDPOINT: with ~15-km steps near the horizon, the dense low air of the whole
    // first step (H_M 1.2 km, the haze aloft's 2.5 km) was lit or not as one block, and which one switched at the view
    // elevation where that midpoint left the shadow — ~4.3 deg in the user's sunset view (Sun -0.84 deg): a hard
    // horizontal band above the horizon, a second one at ~1 deg for the second step's midpoint, and the clouds inside
    // it veiled by the air split's grey sky-lit air (see airFront). Same test as raySphere(sp, sunDir, R_EARTH) for
    // points above the ground.
#ifndef SKY_AP_ONLY
    float tShA = 1e30, tShB = -1e30;
    {
        vec3  op = obsPos - dot(obsPos, sunDir) * sunDir;
        vec3  dp = dir    - dot(dir,    sunDir) * sunDir;
        float qa = dot(dp, dp);
        float qb = dot(op, dp);
        // c = |op|^2 - R^2 in the cancellation-free form (raySphere's note: the naive form loses it at R_EARTH scale).
        float lo = length(op);
        float qc = (lo - R_EARTH) * (lo + R_EARTH);
        float qd = qb * qb - qa * qc;
        if (qa > 1e-12 && qd > 0.0) {
            float q = sqrt(qd);
            tShA = (-qb - q) / qa;
            tShB = (-qb + q) / qa;
            float os = dot(obsPos, sunDir), ds = dot(dir, sunDir);   // clip to the anti-Sun half-space
            if (abs(ds) > 1e-9) {
                float tc = -os / ds;
                if (ds > 0.0) tShB = min(tShB, tc); else tShA = max(tShA, tc);
            } else if (os >= 0.0) { tShA = 1e30; tShB = -1e30; }
        }
    }

    // ── Single-scattering atmosphere integration (Rayleigh + Mie) ────────────
    // N_VIEW uniform steps from the observer toward the atmosphere exit (or truncated at
    // the surface).  At each step the scattered sunlight is accumulated using:
    //   - Two running totals (odR_cam, odM_cam): optical depth from the CAMERA to this step.
    //     These are also read back after the loop to attenuate the surface/moon/cloud colours.
    //   - Per-step sun optical depth (sunOD): optical depth from THIS STEP to the SUN,
    //     computed by calling optDepth along the sun direction.
    //   - Phase functions pR/pM: angular weighting of how much scatter points toward the camera.
    // (The step's start height and its exponentials, carried from the last step's end: atmStepAvg below.)
    float atmHPrev = max(0.0, length(obsPos + dir * tStart) - R_EARTH);
#ifdef SKY_SUN_SHADOW
    // The god rays' geometric weights (below), constant along the ray for each of their two sample counts (gNear reads a
    // step within 30 km, half that beyond; "God ray reads", 8 as built): out of the loop (2026-10-24, perf: four exps a step).
    int  gNear = clamp(int(cv2.perf.z + 0.5), 2, 8), gFar = max(gNear / 2, 1);
    vec2 gw8, gq8, gw4, gq4;
    {
        vec2 zRM = vec2(dir.z / 7994.0, dir.z / 1500.0);
        vec2 d8 = zRM * (segLen / float(gNear)), d4 = zRM * (segLen / float(gFar));
        gw8 = exp(-clamp(d8 * shaftJit, -8.0, 30.0)); gq8 = exp(-clamp(d8, -2.0, 8.0));
        gw4 = exp(-clamp(d4 * shaftJit, -8.0, 30.0)); gq4 = exp(-clamp(d4, -2.0, 8.0));
    }
#endif
    float atmTCl   = -dot(obsPos, dir);   // the ray's closest approach to the Earth's centre
    // The ray's radius from its closed form r^2 = |o|^2 + t (2 o.d + t) (a step's end height), and the height of its
    // closest approach (the god rays' "lowest point of the step" test): 2026-10-24, perf.
    float atmOO    = dot(obsPos, obsPos), atmB2 = -2.0 * atmTCl;
    float atmHCl   = sqrt(max(atmOO - atmTCl * atmTCl, 0.0)) - R_EARTH;   // its height
    vec3  atmEPrev = exp(-atmHPrev * kAtmInvH);
    float segStep = segLen;   // the steps' spacing; the loop's segLen is this step's own length (the last: the remainder)
    for (int i = 0; i < N_VIEW; ++i) {
        float segLen = clamp(tEnd - (tStart + float(i) * segStep), 1e-3 * segStep, segStep);
        vec3  sp  = obsPos + dir * (tStart + float(i) * segStep + 0.5 * segLen);  // midpoint of this atmosphere step
        float len = length(sp);
        if (len < R_EARTH) sp *= R_EARTH / len;  // clamp underground samples to Earth surface
        float h = max(0.0, len - R_EARTH);  // altitude above sea level (metres) (|sp| = max(len, R_EARTH))
        // The step's two ends (2026-10-23, issue 20261023_230542 "Rings in the sky"): the densities are integrated
        // over the step (atmStepAvg: exact for a height linear over each half), not taken at its midpoint. With the
        // default ~15-km steps a midpoint sample of the Mie (1.2 km scale height) and the haze aloft (2.5 km) was off
        // by up to ~50x looking up, and N_VIEW is a whole number that grows with the path's length: each time it
        // stepped (every few degrees away from the zenith) the haze's share jumped — rings round the zenith.
        float tSe0 = tStart + float(i) * segStep;
        float hA   = atmHPrev;
        float tSe1 = tSe0 + segLen;
        float hB   = max(0.0, sqrt(max(atmOO + tSe1 * (atmB2 + tSe1), 0.0)) - R_EARTH);
        vec3  eA   = atmEPrev;
        vec3  eB   = exp(-hB * kAtmInvH);
        // Linear in height from end to end (a ray's height is nearly linear over a step), except across the ray's lowest
        // point (a ray dipping toward the horizon from altitude), where the step is split at its middle.
        vec3  stepAvg;
        if (atmTCl > tSe0 && atmTCl < tSe0 + segLen) {
            vec3 eM = exp(-h * kAtmInvH);
            stepAvg = 0.5 * (atmHalfAvg3(eA, eM, h - hA) + atmHalfAvg3(eM, eB, hB - h));
        } else {
            stepAvg = atmHalfAvg3(eA, eB, hB - hA);
        }
        atmHPrev = hB;
        atmEPrev = eB;

        // Running camera-side optical depth: accumulated from step 0 to this step.
        // densR/densM = density × step length = optical depth contribution of this step alone.
        float densR = stepAvg.x * segLen;   // Rayleigh: peaks at sea level, scale height H_R
        float kRs   = atmRayScatK(h);       // its scattering's share above the troposphere (common.glsl, 2026-12-12)
        float densM = stepAvg.y * segLen;   // Mie: concentrated near surface, scale height H_M
        // Haze near clouds (2026-10-10, "Haze near clouds" = cv2.mid3.w): humid air under and around the weather
        // systems carries more aerosol (the weather cube over ~40 km: cover, + rain), 2.5-km scale height, added to
        // the Mie column of this step. Aerosol is what scatters FORWARD: with it a sunlit stretch between cloud
        // shadows glows toward the Sun (a ray), where clean air only shows the shadows as darker bands.
#ifdef SKY_SUN_SHADOW
        float hLo = min(min(hA, hB), h);
        if (cv2.mid3.w > 0.0 && hLo < 12000.0) {
            vec3  dS  = normalize(sp.x * enuX + sp.y * enuY + sp.z * enuZ);
            float dph = cloud.cloudPhase * cloud.layers[0].driftMult;
            vec4  wx  = textureLod(earthCloudsCube, vec3(dS.x * cos(dph) - dS.y * sin(dph), dS.x * sin(dph) + dS.y * cos(dph), dS.z), 4.0);
            densM += cv2.mid3.w * (0.25 + 0.75 * smoothstep(0.05, 0.4, wx.r) + 0.6 * wx.b) * stepAvg.z
                   * (1.0 - smoothstep(7000.0, 12000.0, hLo)) * segLen;
        }
#endif
        odR_cam += densR;
        odM_cam += densM;

        // sin(sun elevation) at THIS SAMPLE's own geographic point — the same quantity the cloud
        // march gates on (cloudSunDotRaw), which is the whole point: it is what lets the
        // atmosphere cut off on the same variable the clouds already do. Set inside the block
        // below (which computes spDirECEF for city glow / airglow anyway) and consumed at the
        // accumulation, so it costs one dot product that was already being taken.
        float sampleSunDotGeo = 1.0;

        // City light-pollution upwelling (Step 7 / C10, TERRAIN_PLAN.md). An INDEPENDENT light
        // source, not derived from sunlight, so it's computed here — BEFORE the sun-shadow test
        // below, which specifically triggers when this sample is in Earth's shadow (i.e. at
        // night, exactly when city glow matters). Uses camera-side attenuation only (no
        // sun-side optical depth term — irrelevant for a non-solar light source). densR weights
        // near-surface atmosphere heavily, so an observer directly over a city gets strong
        // zenith glow while a distant observer only picks up dim glow from low horizon samples
        // — both fall out naturally from the same accumulation used for Rayleigh/Mie above.
        //
        // SKY_LITE (Planetarium-tier): the green/sodium airglow bands (two warpPerlin3-based
        // coverage masks per step) are cut entirely — that was the bulk of the cost and this tier
        // has no nightglow. City-glow upwelling is KEPT (the sim reads hollow at night without it)
        // but only on the near steps: densR = exp(-h/8km) makes everything past ~3 steps a rounding
        // error, so the per-step earthNightTex fetch + asin/atan is paid ~3× instead of ~10×.
        // sampleSunDotGeo (the orbital terminator gate) needs every step, split out and cheapened:
        // dot(normalize(sp), sunDir) is frame-invariant, skipping the ECEF matrix transform.
#ifdef SKY_LITE
        sampleSunDotGeo = dot(normalize(sp), sunDir);
        if (i < 3) {
            vec3  spDirECEF = normalize(sp.x * enuX + sp.y * enuY + sp.z * enuZ);
            float spLat     = asin(clamp(spDirECEF.z, -1.0, 1.0));
            float spLon     = atan(spDirECEF.y, spDirECEF.x);
            vec2  spUV      = vec2((spLon + PI) / (2.0 * PI), (0.5 * PI - spLat) / PI);
            float spLod     = mix(4.0, clamp(log2(max(length(sp) - R_EARTH, 1500.0) * (3.0 / 4900.0)), 0.0, 4.0), cityGlowOrbitK);
            float spLum     = cityGlowLum(earthNightTex, spUV, spLod, cityGlowOrbitK);
            vec3  attnCam   = exp(-(BETA_R * odR_cam + BETA_M * 1.1 * odM_cam));
            accumCity += cityBrightness(spLum) * densR * dot(attnCam, vec3(1.0 / 3.0));
            accumCityFront += cityBrightness(spLum) * densR * dot(attnCam, vec3(1.0 / 3.0))
                            * (1.0 - smoothstep(0.9 * tCloudFrontM, 1.1 * tCloudFrontM, tSe0 + 0.5 * segLen));
        }
#else
        {
            // The Sun's height at the sample from its ENU direction (the ENU -> ECEF turn is a rotation: the same dot);
            // the ECEF direction only inside the two blocks that read the maps with it (2026-10-24, perf).
            vec3  spDirENU  = sp * (1.0 / max(len, R_EARTH));
            sampleSunDotGeo = dot(spDirENU, sunDir);
            // The city glow is composited x nightFactor (below the loop: 0 once the observer's Sun is ~5.7 deg up),
            // so by day its night-map fetch, asin, atan and exp per step were pure waste (2026-10-23, perf). The
            // gate is uniform (the observer's Sun), the result identical.
            if (cityGlowOn) {
                vec3  spDirECEF = spDirENU.x * enuX + spDirENU.y * enuY + spDirENU.z * enuZ;
                float spLat     = asin(clamp(spDirECEF.z, -1.0, 1.0));
                float spLon     = atan(spDirECEF.y, spDirECEF.x);
                vec2  spUV      = vec2((spLon + PI) / (2.0*PI), (0.5*PI - spLat) / PI);
                float spLod     = mix(4.0, clamp(log2(max(length(sp) - R_EARTH, 1500.0) * (3.0 / 4900.0)), 0.0, 4.0), cityGlowOrbitK);
                float spLum     = cityGlowLum(earthNightTex, spUV, spLod, cityGlowOrbitK);
                vec3  attnCam   = exp(-(BETA_R * odR_cam + BETA_M * 1.1 * odM_cam));
                accumCity += cityBrightness(spLum) * densR * dot(attnCam, vec3(1.0 / 3.0));
                float tCfLoop = (tAirFrontM < 1e11) ? tAirFrontM : tCloudFrontM;
                accumCityFront += cityBrightness(spLum) * densR * dot(attnCam, vec3(1.0 / 3.0))
                                * (1.0 - smoothstep(0.9 * tCfLoop, 1.1 * tCfLoop, tSe0 + 0.5 * segLen));
            }

            // Airglow (C15): green (96km) + sodium (90km) bands both fall inside this loop's
            // own altitude range (h spans 0..~100km along an open-sky ray), so they ride these
            // existing samples for free — no dedicated march needed (unlike red, see below the
            // loop). Gated by the SAMPLE's own geographic day/night (not the observer's), same
            // dot-product test cloud lighting uses (evalCloudLayer/cloudMarch sampleDayness) —
            // physically correct since the glow originates at that geographic point, not at the
            // observer. Horizontal patchiness from a slow analytic domain warp avoids a flat,
            // featureless ring (a pure function of altitude alone has none).
            float airDayness = clamp((sampleSunDotGeo + 0.15) / 0.3, 0.0, 1.0);
            float airNight   = 1.0 - airDayness;
            // Only near the bands (2026-10-23, perf): outside 62-130 km both profiles are below 1e-6 of their peak
            // (green 96 +- 9 km, sodium 90 +- 6.5 km), and their three noise reads per step were 1.4-2.8 ms of the sky
            // pass in the daytime storm views (every step of every ray took them wherever the Sun is under ~8.6 deg).
            if (airNight > 0.001 && h > 62000.0 && h < 130000.0) {
                vec3  spDirECEF = airglowWindDir(spDirENU.x * enuX + spDirENU.y * enuY + spDirENU.z * enuZ);
                float airPatch = 0.6 + 0.4 * warpPerlin3(spDirECEF * kAirglowNoiseFreq
                                    + airglowTimeOfs(pc.waveTime) + vec3(0.0, 17.0, -5.0));
                vec3  agK = airglowNightK(spDirENU, sunDir, vec3(enuX.z, enuY.z, enuZ.z));
                // Coverage patchiness — independent noise samples per band so green and sodium
                // don't brighten/dim in perfect lockstep (real thermospheric density variation
                // doesn't affect both emission layers identically).
                float coverageG = airglowCoverageMask(spDirECEF, pc.waveTime, vec3(3.0, 29.0, -11.0));
                float coverageS = airglowCoverageMask(spDirECEF, pc.waveTime, vec3(-37.0, 6.0, 44.0));
                float covGainC  = clamp(cloud.airglowCoverageGain, 0.0, 1.0);
                float dzG = (h - kAirglowGreenPeakM) / kAirglowGreenHalfWidthM;
                float dzS = (h - kAirglowSodiumPeakM) / kAirglowSodiumHalfWidthM;
                float densAirG = exp(-dzG * dzG) * segLen;
                float densAirS = exp(-dzS * dzS) * segLen;
                accumAirglow += (kAirglowGreenColor  * cloud.airglowGreenGain  * densAirG * mix(1.0, coverageG, covGainC) * agK.x
                                + kAirglowSodiumColor * cloud.airglowSodiumGain * densAirS * mix(1.0, coverageS, covGainC) * agK.y)
                                * airNight * airPatch;
            }
        }
#endif

        // Shadow test: skip samples in Earth's shadow.
        // If the sun-ray from this point has TWO positive intersections with R_EARTH, the sun
        // is behind Earth from here → no direct sunlight → no in-scatter contribution.
        // The step's share in the Earth's shadow (tShA/tShB above; it was the midpoint's all-or-nothing test).
        float tS0  = tSe0;
        // From the lit pieces, so it is exactly 0 in full shadow: 1 - overlap / length left ~1e-7 there on metre-long
        // steps ((t + l) - t rounds), and the step's "lit part" then began at the shadow's far end, where its light
        // overflows (white rings on the ground at night, seen from 2 m; 2026-12-22).
        float litF = clamp((max(0.0, tShA - tS0) + max(0.0, tS0 + segLen - tShB)) / segLen, 0.0, 1.0);
        // The air IN FRONT of the clouds (airFront: accumRF / MF, shRF / MF) takes the share fwC of the step the split
        // falls in, with that PIECE's own density, Earth shadow and (below) cloud shadow (2026-10-22, issues
        // 20261022_180506 / _175844: a band or line at the horizon's elevation across the clouds). It took the whole
        // step's: the steps are ~16 km below the horizon (the ray ends at the sea) and up to ~24 km just above it (it
        // runs to the atmosphere's exit), and the air a few km in front of a cloud in the clouds' shade took the mean
        // light of a step reaching far past them into lit air: lighter above the horizon, a step (view samples 48) or a
        // band (6) there. The full steps in front are unchanged (fPart false: every factor is the step's).
        float fwC   = clamp((tAirFrontM - tS0) / segLen, 0.0, 1.0);
        bool  fPart = fwC > 0.0 && fwC < 1.0;
        float lenF  = fwC * segLen;
        float densR0 = densR, densM0 = densM, fRK = 1.0, fMK = 1.0, litFF = litF;
        // The piece's light reaches the eye through the air to the PIECE's middle (2026-10-27, issue 20261027_001835: a
        // dark line along the horizon drawn through opaque haboob walls and tornadoes). It took the step's middle: with
        // the split ~1-3 km out and the first step ~16 km long below the horizon (the ray ends at the ground) and up to
        // ~24 km above it, the air in front of a near wall or funnel was dimmed by 8-12 km of low hazy air it does not
        // have, more the flatter the ray (darkening toward the horizon) and less just below it (a step there).
        vec3  aFK = vec3(1.0);
        float hPF = h;   // the piece's middle height (its multiple scattering's Psi)
        if (fPart) {
            // The piece's own density per metre over the step's (both integrated as the step's, atmStepAvg).
            float hF  = max(0.0, length(obsPos + dir * (tS0 + 0.5 * lenF)) - R_EARTH);
            float hFe = max(0.0, length(obsPos + dir * (tS0 + lenF)) - R_EARTH);
            vec3  eF  = exp(-hF * kAtmInvH), eFe = exp(-hFe * kAtmInvH);
            vec3  avF = 0.5 * (atmHalfAvg3(eA, eF, hF - hA) + atmHalfAvg3(eF, eFe, hFe - hF));
            hPF = hF;
            fRK = min(avF.x / max(stepAvg.x, 1e-30), 50.0);
            fMK = min(avF.y / max(stepAvg.y, 1e-30), 50.0);
            litFF = clamp((max(0.0, tShA - tS0) + max(0.0, tS0 + lenF - tShB)) / lenF, 0.0, 1.0);
            // (the camera column: the steps before this one + half the piece's own, instead of + half the step's; not in
            //  SKY_LITE: no volumetric clouds there, and it is at its size budget)
#ifndef SKY_LITE
            aFK = exp(-(BETA_R * (densR0 * (0.5 * fRK * fwC - 0.5)) + BETA_M * 1.1 * (densM0 * (0.5 * fMK * fwC - 0.5))));
#endif
        }
        // A solar eclipse: the step's factor once, for the multiple scattering and the sunlight below (eclipse.glsl
        // eclipseLightK: one geometry, 1 outside the penumbra; the pair was called twice a step).
#ifdef SKY_SUN_SHADOW
        vec3 eclK = (cloud.moonMisc.y > 0.5) ? eclipseLightK(sp * 1e-3, sunDir, h, kEclipseMultiScatter) : vec3(1.0);
        if (skyMsOn) {
            vec3 aM = exp(-(BETA_R * (odR_cam - 0.5 * densR0) + BETA_M * 1.1 * (odM_cam - 0.5 * densM0)));
            vec3 ps = cv2SkyPsiAt(dot(normalize(sp), sunDir), h) * eclK;
            msS  += aM * (BETA_R * (densR0 * kRs) + BETA_M * densM0) * ps;
            // (the piece's own height for Psi: it took the step's middle, up to ~10 km above a near cloud's air at a
            //  steep view, where the multiple scattering of a low Sun is bluer and brighter: 2026-11-04)
            vec3 psF = fPart ? cv2SkyPsiAt(dot(normalize(sp), sunDir), hPF) * eclK : ps;
            msSF += aM * aFK * (BETA_R * (densR0 * fRK * kRs) + BETA_M * (densM0 * fMK)) * (fwC * psF);
        }
#elif defined(SKY_LITE)
        // Planetarium (2026-11-21): the same multiple scattering, Psi at the step's middle (the piece in front too), and
        // the eclipse's old pair once a step for it and for the sunlight below.
        vec3 eclK = vec3(1.0);
        if (cloud.moonMisc.y > 0.5) {
            float vD = eclipseSunVis(sp * 1e-3, sunDir, 0.0);
            eclK = vec3(vD) + (1.0 - vD) * kEclipseMultiScatter * eclipseSkyLight(sp * 1e-3, sunDir, h);
        }
        {
            vec3 ps = exp(-(BETA_R * (odR_cam - 0.5 * densR0) + BETA_M * 1.1 * (odM_cam - 0.5 * densM0)))
                    * cv2SkyPsiAt(dot(normalize(sp), sunDir), h) * eclK;
            msS  += ps * (BETA_R * (densR0 * kRs) + BETA_M * densM0);
            msSF += ps * aFK * (BETA_R * (densR0 * fRK * kRs) + BETA_M * (densM0 * fMK)) * fwC;
        }
#elif defined(SKY_REFL)
        // Tier 1 sharp reflection multiple scattering (with piece-height hPF for airFront in front of reflected clouds).
        vec3 eclK = vec3(1.0);
        if (cloud.moonMisc.y > 0.5) {
            float vD = eclipseSunVis(sp * 1e-3, sunDir, 0.0);
            eclK = vec3(vD) + (1.0 - vD) * kEclipseMultiScatter * eclipseSkyLight(sp * 1e-3, sunDir, h);
        }
        if (skyMsOn) {
            vec3 aM  = exp(-(BETA_R * (odR_cam - 0.5 * densR0) + BETA_M * 1.1 * (odM_cam - 0.5 * densM0)));
            vec3 ps  = cv2SkyPsiAt(dot(normalize(sp), sunDir), h) * eclK;
            msS  += aM * (BETA_R * (densR0 * kRs) + BETA_M * densM0) * ps;
            vec3 psF = fPart ? cv2SkyPsiAt(dot(normalize(sp), sunDir), hPF) * eclK : ps;
            msSF += aM * aFK * (BETA_R * (densR0 * fRK * kRs) + BETA_M * (densM0 * fMK)) * (fwC * psF);
        }
#endif
        if (litF < 1.0) {
#ifndef SKY_LITE   // (there the multiple scattering is always on: no stand-in)
            // Review 7: shadowed air, lit by the twilight sky below (see shadowSky after the loop).
            float shF = 1.0 - litF;
            vec3 aC = exp(-(BETA_R * (odR_cam - 0.5 * densR0) + BETA_M * 1.1 * (odM_cam - 0.5 * densM0)));
            shR += aC * densR * shF; shM += dot(aC, vec3(1.0 / 3.0)) * densM * shF;
            shRF += aC * aFK * densR0 * fRK * (1.0 - litFF) * fwC; shMF += dot(aC * aFK, vec3(1.0 / 3.0)) * densM0 * fMK * (1.0 - litFF) * fwC;
            shT += densR * shF * (tS0 + 0.5 * segLen);
            shD += densR * shF;
#endif
            if (litF <= 0.0) continue;
        }
        // The lit part's own middle for the Sun path (the midpoint may be in the shadow); the step's in-scatter below
        // takes its lit share (densR / densM; the camera-side depths above keep the whole step).
        // The step's lit part [tLa, tLb] and its middle (the Earth's shadow covers one end at most).
        vec3  spL = sp;
        float tLa = tS0, tLb = tS0 + segLen;
        if (litF < 1.0) {
            if (tShA <= tS0) tLa = tShB; else tLb = tShA;
            spL = obsPos + dir * (0.5 * (tLa + tLb));
            float lenL = length(spL);
            if (lenL < R_EARTH) spL *= R_EARTH / lenL;
        }
        densR *= litF;
        densM *= litF;

        // The Sun's Rayleigh / Mie columns from the lit part's middle (with the sky's multiple scattering exact, with
        // its ozone: sunPathCols; else optDepth's midpoints to the atmosphere's top).
        // (SKY_LITE takes the whole step's integral below too since 2026-11-22, issue_20261121_160405: the flat cloud
        //  layer it no longer compiles paid for it. Its one-point form, the Sun's transmittance at the middle of the
        //  step's lit part with 4-10 steps a ray, left the twilight sky 30 deg up 24% too red against Medium. skyMsOn
        //  is a constant there: the optDepth branch folds away.)
        vec2 sunC  = vec2(0.0);
        vec3 sunOz = vec3(0.0);
        if (skyMsOn) {
            sunC  = sunPathCols(spL, sunDir);
            sunOz = atmOzoneTau(spL, sunDir);
        } else {
            vec2 tSun = raySphere(spL, sunDir, R_ATMOS);
            if (tSun.y > 0.0) sunC = optDepth(spL, sunDir, tSun.y);
        }
        // The transmittance Sun -> air -> eye (Mie x 1.1: aerosol absorption), averaged over the lit part with each
        // species' density (sky_atmos.glsl atmStepAttn, 2026-11-04). It took the lit middle's alone: the step's air
        // sits at its low end, and toward a low Sun that end is the most extinguished, so a ~15-km step was over-lit,
        // most in the Mie and the blue (the air in front of a sunset storm ~2x a 512-step loop, issue_20261104_020521).
        float hL   = max(0.0, length(spL) - R_EARTH);
        float stMK = densM0 / max(stepAvg.y * segLen, 1e-30);   // the haze near clouds rides the Mie column
        vec2  odS  = vec2(odR_cam - densR0, odM_cam - densM0);  // the eye's columns to the step's start
        // The step's middle (the eye's columns to it, the Sun's at the lit middle): the form before, kept where the Sun's
        // transmittance hardly changes over the step (atmStepAttn's test).
        vec2  odMid = odS + 0.5 * vec2(densR0, densM0);
        vec3  attn  = exp(-(BETA_R * (odMid.x + sunC.x) + BETA_M * 1.1 * (odMid.y + sunC.y) + sunOz));
        float mieK  = 1.0;   // the Mie weighting's transmittance over the Rayleigh's
        if (kStepNodes == 1 && obsR < R_ATMOS) {
            vec4 a = atmStepAttn(atmOO, atmB2, tS0, hA, eA.xy, odS, odMid, stMK, tLa, tLb, hL, sunC, sunOz, BETA_R, BETA_M, 1);
            attn = a.xyz;
            mieK = a.w / max(dot(a.xyz, vec3(1.0 / 3.0)), 1e-30);
        }
        // The piece in front of the clouds (fPart): its own lit stretch, always integrated, as a factor on the step's.
        // (SKY_LITE: the step's own, as before: no volumetric clouds there, and the piece's nodes are not worth its bytes.)
#ifdef SKY_LITE
        vec3  pieceK = aFK;
        float mieKF  = mieK;
#else
        vec3  pieceK = vec3(1.0);
        float mieKF  = mieK;
        if (fPart) {
            float tPb = max(tLa, min(tLb, tS0 + lenF));
            vec4  aP  = atmStepAttn(atmOO, atmB2, tS0, hA, eA.xy, odS, odMid, stMK, tLa, tPb, hL, sunC, sunOz, BETA_R, BETA_M, 2);
            pieceK = min(aP.xyz / max(attn, vec3(1e-30)), vec3(1e6));
            mieKF  = aP.w / max(dot(aP.xyz, vec3(1.0 / 3.0)), 1e-30);
        }
#endif

        // Orbital terminator gate. Deliberately NOT physical: the scattering integral itself was
        // measured (against a clean-room reimplementation of this exact loop) to fall about one
        // decade per 6 degrees across the terminator, which is real twilight's rate. The problem
        // it solves is a tone-mapping mismatch, not a scattering error — this renderer composites
        // an eyeballed HDR scene rather than shooting at a fixed exposure the way the orbital
        // photography it is being compared against does, so the physically-correct twilight tail
        // survives tone mapping far more visibly than a camera would record it. That leaves the
        // clouds (which cut off hard on their own geographic sun angle) reading as oddly dark
        // patches against a still-bright atmosphere. Suppressing the atmosphere is the correct
        // direction to close that gap; raising the clouds' twilight ambient to meet the
        // atmosphere, which was tried first, drives them to full-bright neon seen from the ground.
        //
        // Weighting by the SAMPLE's own geographic sun elevation is what makes this free of
        // daylight cost: samples over daylit ground never enter the rolloff at all, so the day
        // side is untouched to six decimal places while SZA 92 drops ~23x at width 0.08.
        float atmTermW8 = mix(1.0, smoothstep(-atmTermW, atmTermW, sampleSunDotGeo), atmTermSpace);
        // Review 22: the air near the eye's line to the Sun and under the cloud tops is in the shade of the clouds the
        // Sun is behind: x the eye's Sun transmittance (cloud.sunCloudT, 400 km toward the Sun), fading with the
        // sample's distance from that line (~3 km: a cloud's size — one cumulus over the Sun must not darken the
        // whole sky), out by ~50 km along the ray and above 8-14 km. Under a storm the haze's forward peak drew a
        // bright Sun-shaped glow where the disc was hidden (user snap 2). 1 in clear sky and from above the shell.
        // (A no-op while the god rays own the clouds' shade, sunShK 1, or the eye's Sun is clear, sunCloudT 1: both
        // uniform, so its exp and sqrt a step are skipped then, 2026-10-24.)
        if (sunShK < 1.0 && cloud.sunCloudT < 1.0) {
            float tS = tSe0 + 0.5 * segLen;
            float dPerp = cosA < 0.0 ? tS : tS * sqrt(max(1.0 - cosA * cosA, 0.0));   // review 25: continuous at 90 deg (it doubled there)
            atmTermW8 *= mix(1.0, cloud.sunCloudT, (1.0 - smoothstep(8000.0, 14000.0, h))
                                                  * exp(-tS / 50000.0 - dPerp / 3000.0) * (1.0 - sunShK));
        }
        vec3  attnPre = attn;   // before the clouds' shadow: the piece in front takes its own (shKF)
        float shKF    = 0.0;
        float shKMie  = 0.0;    // the Mie column's share of the clouds' shadow (its own weighting along the step)
        // The clouds' shadows on the air (2026-10-10, "God rays" = sunShK): this step's sunlight x the Sun shadow
        // cascade's transmittance, the mean of three points along the step (a step is 10+ km and a storm's shadow a
        // slab a few km deep: one read per step drew its edge as bands). The shadowed share is lit by the sky like
        // the air in the Earth's shadow (shR / shM below), or a storm's shadow would be a black wedge. One light for
        // the clouds and the air between them: the cloud march reads the same lattice for its key light.
#ifdef SKY_SUN_SHADOW
        // A step wholly above the Sun shadow volume's top (+3 km: a froxel's tile and slice, the terrain map's coarse
        // lines) under a Sun above the local horizon is in no cloud's or terrain's shadow: its reads all return 1
        // (2026-10-23, perf: most of a horizon ray's steps run up there; -0.6..-0.8 ms of the sky pass in the user's
        // storm views). The lowest point of the step: the ray's closest approach to the Earth's centre, clamped to it.
        bool shAbove = false;
        if (sunShK > 0.0 && sampleSunDotGeo > 0.05) {
            float hMin = (atmTCl > tSe0 && atmTCl < tSe0 + segLen) ? atmHCl : min(hA, hB);
            shAbove = hMin > ((cv2.stvH.z > 0.5) ? max(cv2.stvH.y, 9400.0) : 9400.0) + 3000.0;
        }
        if (sunShK > 0.0 && !shAbove) {
            // The Sun transmittance along the step: 8 reads within 30 km (single clouds' shafts), 4 beyond, weighted as
            // the haze thins with height along the ray; from the froxel volume ("godray_froxels", cloud_v2_froxel.comp:
            // the same transmittance filled once a frame on a screen-tile x log-depth grid) or the volume itself.
            float tA  = tSe0;
            float zK  = dir.z / 3000.0;
            int   nF  = (tA < 30000.0) ? gNear : gFar;
#ifdef SKY_SENSOR
            bool  frx = (cv2.frox.x > 0.5) && !gSensorLive;
#else
            bool  frx = cv2.frox.x > 0.5;
#endif
            vec2  uvF = gl_FragCoord.xy / vec2(cloud.skyScreenW, cloud.skyScreenH);
            vec3  jitF = cv2FroxJitter();
            // Each sample weighted as the Rayleigh and as the Mie + haze column thin along the step (scale heights ~8 and
            // ~1.5 km), one shadow each (2026-10-24): one 3-km weighting for both, switched off past 30 km, put a step's
            // shadow where its air was not, by a share that changed with the step count (rings round the zenith).
            float accR = 0.0, wSR = 0.0, accMie = 0.0, wSM = 0.0;
            // (geometric weights, from the ray's constants above)
            bool  g8 = tA < 30000.0;
            float wR = g8 ? gw8.x : gw4.x, qR = g8 ? gq8.x : gq4.x;
            float wM = g8 ? gw8.y : gw4.y, qM = g8 ? gq8.y : gq4.y;
            // The piece in front of the clouds: its own shadow, 4 reads over it (see fwC above), in the SAME loop (k >= nF):
            // one inlined copy of the froxel and volume lookups instead of two. The sky pass is a ~800-KB fragment
            // shader whose speed follows the size of the code a step runs, not only its instructions: this (and the
            // piece's densities through atmHalfAvg3) took ~14 KB off the binary and ~0.3 ms off the pass (2026-10-24).
            float accF = 0.0, wF = 0.0;
            int   nT = nF + (fPart ? 4 : 0);
            [[dont_unroll]] for (int k = 0; k < nT; ++k) {
                bool  pc = k >= nF;
                float tr = pc ? lenF * (float(k - nF) + shaftJit) * 0.25 : segLen * (float(k) + shaftJit) / float(nF);
                float tk = tA + tr;
                float Tk = frx ? cv2GodFroxT(uvF, tk, jitF)
                               : cv2StvTFine(dir * tk, length(obsPos + dir * tk) - R_EARTH) * cv2TerrSunTFine(dir * tk);
                if (pc) {
                    float wk = exp(-clamp(zK * tr, -8.0, 30.0));
                    accF += wk * Tk; wF += wk;
                } else {
                    accR += wR * Tk; wSR += wR; wR *= qR;
                    accMie += wM * Tk; wSM += wM; wM *= qM;
                }
            }
            float shK = sunShK * (1.0 - accR / wSR);
            shKMie = sunShK * (1.0 - accMie / wSM);
            shKF = fPart ? sunShK * (1.0 - accF / wF) : shK;
            vec3 aC = exp(-(BETA_R * (odR_cam - 0.5 * densR0) + BETA_M * 1.1 * (odM_cam - 0.5 * densM0)));
            if (shKF > 0.001) {
                shRF += aC * aFK * densR0 * fRK * litFF * shKF * fwC; shMF += dot(aC * aFK, vec3(1.0 / 3.0)) * densM0 * fMK * litFF * shKF * fwC;
            }
            if (shK > 0.001) {
                shR += aC * densR * shK; shM += dot(aC, vec3(1.0 / 3.0)) * densM * shKMie;
                shT += densR * shK * (tSe0 + 0.5 * segLen);
                shD += densR * shK;
                attn *= 1.0 - shK;
            }
        }
#endif
        // A solar eclipse (2026-10-03): the Moon's shadow on THIS sample's sunlight, plus the light scattered in from
        // the sunlit air around it. The whole sky used to be dimmed by the Sun the EYE saw: from inside the umbra the
        // horizon was as dark as the zenith (no orange ring), and from space the air over the shadow stayed blue-lit,
        // blurring the shadow on the ground.
#if defined(SKY_SUN_SHADOW) || defined(SKY_LITE)   // (SKY_LITE: its eclK above is the old pair)
        attn *= eclK; attnPre *= eclK;
#else   // (SKY_ENV: the old pair)
        if (cloud.moonMisc.y > 0.5) {
            vec3  spK = sp * 1e-3;
            float vD  = eclipseSunVis(spK, sunDir, 0.0);
            vec3  eclK = vD + (1.0 - vD) * kEclipseMultiScatter * eclipseSkyLight(spK, sunDir, h);
            attn *= eclK; attnPre *= eclK;
        }
#endif

        // Accumulate in-scattered radiance for each particle type.
        // Multiplying by density (densR/densM) weights by how many particles are at this altitude.
        // accumCity and accumAirglow above are deliberately NOT gated — they are independent
        // emissive sources, not scattered sunlight, and suppressing them past the terminator is
        // the exact opposite of what they exist to do.
        accumR += attn * densR * (atmTermW8 * kRs);          // Rayleigh: wavelength-dependent (blue sky)
        accumM += dot(attnPre, vec3(1.0 / 3.0)) * mieK * (1.0 - shKMie) * densM * atmTermW8; // Mie: wavelength-neutral (white haze/corona)
        // The piece in front (fwC, above): its own density, Earth shadow, transmittance (pieceK: its own stretch's, the
        // eye's column to it included) and clouds' shadow; the step's own when whole.
        vec3 attnF = attnPre * pieceK * (1.0 - shKF);
        accumRF += attnF * densR0 * fRK * litFF * atmTermW8 * fwC * kRs;
        accumMF += dot(attnF, vec3(1.0 / 3.0)) * mieKF * densM0 * fMK * litFF * atmTermW8 * fwC;
    }
#endif // !SKY_AP_ONLY

    // Phase 4: Hardware-filtered 3D RGBA16F AP + Limb LUT lookup (2-3 texture() taps replacing 24-144 SSBO loads).
    vec3 apShadow = vec3(0.0), apShadowF = vec3(0.0);
#if defined(SKY_SUN_SHADOW) && defined(SKY_AP_TEX)
    if (apW > 0.0 || apLimb) {
        vec2  uvAp = gl_FragCoord.xy / vec2(cloud.skyScreenW, cloud.skyScreenH);
        float apL  = ((tBase.x > 0.0) ? min(tAtmos.y, tBase.x) : tAtmos.y) - tStart;
        bool  limbChord = (obsR > R_ATMOS && tBase.x <= 0.0);
        float w  = apLimb ? 1.0 : apW;
        vec2  nE = skyApNorm(obsPos, dir, tEnd);
#ifdef SKY_ONLY
        // Pure sky always terminates at atmosphere exit: pure 2D Sky-View LUT lookup on the last slice.
        float sEnd = float(kSkyApZ - 1);
#else
        float sEnd = skyApSlice(tEnd, tStart, apL, limbChord);
#endif
        SkyApSum e = skyApReadBoth(uvAp, sEnd, false, apLimb, apLimbFc, apLimbWrap, apW);
        accumR    = mix(accumR,    e.accR * nE.x, w);
        accumM    = mix(accumM,    e.accM * nE.y, w);
        odR_cam   = mix(odR_cam,   e.odR * nE.x,  w);
        odM_cam   = mix(odM_cam,   e.odM * nE.y,  w);
        accumCity = mix(accumCity, e.city * nE.x, w);
        accumAirglow = mix(accumAirglow, kAirglowGreenColor * cloud.airglowGreenGain * e.airG
                                       + kAirglowSodiumColor * cloud.airglowSodiumGain * e.airS, w);
        apShadow = e.shadow * (nE.x * w);
        float tF = min(tAirFrontM, tEnd);
        vec2  nF;
        SkyApSum f;
        if (tF >= tEnd - 1.0) {
            nF = nE;
            f  = e;
        } else {
            nF = skyApNorm(obsPos, dir, tF);
            f  = skyApReadBoth(uvAp, skyApSlice(tF, tStart, apL, limbChord), true, apLimb, apLimbFc, apLimbWrap, apW);
        }
        accumRF   = mix(accumRF, f.accR * nF.x, w);
        accumMF   = mix(accumMF, f.accM * nF.y, w);
        apShadowF = f.shadow * (nF.x * w);
        // cityGlowFront uses the smooth opacity-weighted cloud distance tAirFrontM (not hard-min tCloudFrontM,
        // which snapped to <40 km whenever 1 of 4 half-res texels held a faint near wisp, punching black blotches
        // along distant night cloud horizons -> issue_20261213_204920).
        float tCityFrontM = (tAirFrontM < 1e11) ? tAirFrontM : tCloudFrontM;
        float cityFrontLo = mix(3000.0, 40000.0, smoothstep(5000.0, 20000.0, obsEffH));
        if (sunDirENU.w < 0.1 && tCityFrontM > cityFrontLo) {
            float tC = min(tCityFrontM, tEnd);
            float cityC;
            if (abs(tC - tF) < 1.0)        cityC = f.city * nF.x;
            else if (abs(tC - tEnd) < 1.0) cityC = e.city * nE.x;
            else                           cityC = skyApReadCityBoth(uvAp, skyApSlice(tC, tStart, apL, limbChord), apLimb, apLimbFc, apLimbWrap, apW)
                                                 * skyApNorm(obsPos, dir, tC).x;
            accumCityFront = mix(accumCityFront, cityC, w);
        }
#ifndef SKY_AP_ONLY
        shR *= 1.0 - w; shM *= 1.0 - w; shRF *= 1.0 - w; shMF *= 1.0 - w;
        msS *= 1.0 - w; msSF *= 1.0 - w;
#endif
    }
#endif
    vec3 color = SUN_INTENSITY * (pR * BETA_R * accumR + vec3(pM * BETA_M * accumM)) + apShadow;
    vec3 skyShadowF = apShadowF + msSF;
    color += msS;
#if !defined(SKY_LITE) && !defined(SKY_AP_ONLY)
    if (!skyMsOn && shD > 0.0 && atmTermSpace < 1.0) {
        vec3  pm  = obsPos + dir * (shT / shD);
        float rm  = max(length(pm), R_EARTH);
        pm *= rm / length(pm);
        float hS  = -sqrt(max(1.0 - (R_EARTH / rm) * (R_EARTH / rm), 0.0));
        float su  = dot(pm / rm, sunDir);
        vec3  sky = skyZenithSky(pm, sunDir, BETA_R, BETA_M) * smoothstep(hS - 0.09, hS + 0.04, su);
        color += (1.0 - atmTermSpace) * 0.5 * sky * (BETA_R * shR + vec3(BETA_M * shM));
        // ADDED to the volume's share (apShadowF is x apW, shRF / shMF x (1 - apW)): '=' dropped the volume's share over
        // the band's cross-fade, so the air in front of the clouds lost up to all its shadowed-air sky light there: two
        // dark lines along the horizon at the band's edges (issue 20261025_184550, "odd horizon band").
        skyShadowF += (1.0 - atmTermSpace) * 0.5 * sky * (BETA_R * shRF + vec3(BETA_M * shMF));
    }
#endif
#ifdef SKY_EYE_PHOTO_COLOURS
    // The air's own light so far (the Sun's in-scatter: twilight, day) in u: x 1/4 (the SKY_SENSOR note below).
    vec3 eyeAirU = color * 0.25;
#endif
    // The air in front of the clouds, at every distance (the march has none of its own since review 8b).
    vec3 airFront = SUN_INTENSITY * (pR * BETA_R * accumRF + vec3(pM * BETA_M * accumMF)) + skyShadowF;
#ifdef SKY_SENSOR
    // The Sun's in-scatter carries no gain: x G here, so the tap's / G leaves it whole (the air's last twilight under
    // G = 1e6: 7.9e-9 u at the zenith with the Sun 18 degrees down, twice the natural sky, before 2026-12-12; now ~1e-10).
    // x 1/4 into u (2026-12-12, twilight): the air's phase functions have a mean of 1 (phaseR = 3/4 (1 + cos^2)), so its
    // in-scatter is 4 pi L / E_sun, and u is E_sun / pi: L in u = color / 4. Read as u it was 4 x the air's radiance (1.5
    // mag) by day and in twilight alike, where a white diffuser (the terrain's albedo x cos) is in u as it stands. The
    // eye's look keeps its balance of air to ground (every other variant is unchanged).
    color    *= gSensorG * 0.25;
    airFront *= gSensorG * 0.25;
#endif

    SKY_STAGE(3.0)   // the air

    // City light-pollution glow dome, composited once here (see accumCity comment in the loop
    // above). nightFactor fades it out through the day — cheap local gate rather than reusing
    // any later-computed day/night variable, since none exists yet at this point in main().
    float nightFactor = 1.0 - smoothstep(-0.05, 0.1, sunDirENU.w);
    // Its colour is the place's lamp mix scattered by the air (2026-12-12, the user: "make the city glow follow the lamp
    // mix"): cloud.cityGlowTint (luminance 1) = photo::cityGlowRgb(lampMixAt(the observer)), the hue a colour frame of photo
    // mode shows for the same sky, x 0.758, the luminance of the fixed sodium orange (1.0, 0.72, 0.42) it replaces, so the
    // glow's brightness is unchanged.
    vec3 cityGlowCol = cloud.cityGlowTint.rgb * (0.758 * nightFactor * SKY_NIGHT_GLOW_K);
    color += accumCity * cityGlowCol;
    // Only for DISTANT clouds (the horizon band it is for): at low altitude ramp in smoothly over 3-25 km
    // using the opacity-weighted tAirFrontM so distant cloud tops don't cut black silhouettes out of the glowing
    // horizon sky (issue_20261213_204920; 12-65 km gave a cloud at 35 km 40% of it), while keeping 40-150 km from altitude/orbit.
    float tCityFrontEff = (tAirFrontM < 1e11) ? tAirFrontM : tCloudFrontM;
    float cityGlowAltK  = smoothstep(5000.0, 20000.0, obsEffH);
    vec3 cityGlowFront  = accumCityFront * cityGlowCol
                        * smoothstep(mix(3000.0, 40000.0, cityGlowAltK), mix(25000.0, 150000.0, cityGlowAltK), tCityFrontEff);

    // C12 follow-up #41: replaced the directional (azimuth-sector-dome-based) wash from #39/#40
    // with a simple non-directional "sky is brighter near an active beam" term. The directional
    // version read as a narrow rising pillar from one bearing (right for a city's broad glow dome,
    // wrong for one concentrated, often low-angle beam) and measured distance to the beam's GROUND
    // TARGET only, incorrectly fading out as the observer climbed up alongside a beam away from the
    // ground while staying right next to its actual line. cloud.beamProximityGlow (CPU-computed in
    // SatelliteSim.cpp from true point-to-segment distance to the nearest active beam's line,
    // one-frame-stale like every other reflectBeamsBuf readback) already carries the complete
    // [0,1] falloff — applied equally regardless of view direction, so standing near a beam
    // brightens the WHOLE visible sky, not one patch of it. beamGlowDomeBuf itself is untouched —
    // still used below (Milky Way section) and in sat_flare.comp/updateStars() for its original
    // purpose, suppressing other sky objects near an active beam.
    const float kBeamSkyGlowScale = 1.0; // C12 follow-up #40 — see that follow-up's note on why
                                          // this needed to be O(1), not O(1e-6): it multiplies an
                                          // already-[0,1]-normalized value, unlike kNightGlowScale.
    // Reuses the SAME nightFactor just computed for city glow above — an accepted first-pass
    // simplification (an active beam's target is always night-side by construction, but this
    // doesn't separately check the OBSERVER's own day/night).
#ifndef SKY_ENV
#ifdef SKY_SENSOR
    if ((gSensorFlags & 1) != 0)
#endif
    color += vec3(1.0, 0.95, 0.9) * cloud.beamProximityGlow * cloud.beamGlowBleedGain * kBeamSkyGlowScale
           * nightFactor;
#endif

    // ── Airglow (C15) ─────────────────────────────────────────────────────────
    // Green + sodium bands (accumAirglow) rode the N_VIEW loop above for free.
#ifdef SKY_NIGHT_VEIL
    vec3 eyeAgV = vec3(0.0);   // the bands' light as added below (the eye's natural night sky recolours it)
#endif
#ifdef SKY_LITE
    // Planetarium (2026-10-21 QA: at night over the ocean, from orbit, the Earth had no visible horizon): the bands'
    // columns along the ray in closed form (sky_atmos.glsl airglowShellCol), once a pixel instead of per step, no noise.
    // 2026-11-21 (issue_20261121_160405 shots 2-3: "too intense", "the entire night sky green"): it is the full sky's
    // airglow at its MEAN level now, not a green line of its own:
    //  - both bands (it had the green alone: the full sky's limb is olive, green + sodium);
    //  - x the means of what the full loop gives each sample: its patches 0.6 (0.6 + 0.4 x a zero-mean noise) and its
    //    coverage mask 1 - 0.727 x "Airglow coverage" (the mask's mean is 0.273); the patches themselves are not drawn;
    //  - the green x 0.73, the share of its Gaussian (96 +- 9 km) under the top of the air, where the full loop stops
    //    (R_ATMOS, 100 km; the sodium's 90 +- 6.5 km is all under it);
    //  - the night curve's two large terms (airglowNightK itself is 2 KB of the tier's budget): the evening decay
    //    e^(-0.4 h since sunset) as e^(1.5 sin of the Sun's height at the point) (within ~0.05 of the green's factor
    //    at low latitudes), and the sodium's winter maximum as it stands;
    //  - the Sun's glare gate above the air, as the full sky's below.
    // Night, and those terms, at the point the light comes from (the tangent point of a ray grazing over the green
    // shell, else its crossing: the near one from above, the one ahead from below; it was the eye's own place for a
    // ray going up).
    {
        float tc = -dot(obsPos, dir);
        float bL = length(obsPos + dir * tc);                  // the line's distance from the Earth's centre
        float ro = length(obsPos);
        bool  hitsEarth = tc > 0.0 && bL < R_EARTH;
        const float r0 = R_EARTH + kAirglowGreenPeakM;
        vec3  pA = normalize(obsPos + dir * (tc + (ro < r0 ? 1.0 : -1.0) * sqrt(max(r0 * r0 - bL * bL, 0.0))));
        float sA = dot(pA, sunDir);
        float ev = exp(1.5 * min(sA, 0.0));
        vec3  ax = vec3(enuX.z, enuY.z, enuZ.z);               // the Earth's axis in this frame
        accumAirglow += (kAirglowGreenColor * (cloud.airglowGreenGain * (0.85 + 0.4 * ev) * 0.73
                             * airglowShellCol(r0, kAirglowGreenHalfWidthM, bL, tc, ro, hitsEarth))
                       + kAirglowSodiumColor * (cloud.airglowSodiumGain * (0.9 + 0.2 * ev)
                             * (1.0 - 0.45 * clamp(dot(pA, ax) * dot(sunDir, ax) * 3.6, -1.0, 1.0))
                             * airglowShellCol(R_EARTH + kAirglowSodiumPeakM, kAirglowSodiumHalfWidthM, bL, tc, ro, hitsEarth)))
                      * ((1.0 - clamp((sA + 0.15) / 0.3, 0.0, 1.0)) * 0.6 * (1.0 - 0.727 * clamp(cloud.airglowCoverageGain, 0.0, 1.0))
                         * mix(cloud.skyGlareVisibility, 1.0, 1.0 - clamp((obsEffH - 40000.0) / 60000.0, 0.0, 1.0)));
    }
    eyeAgV = accumAirglow * (kAirglowScale * cloud.airglowGain);
    // In the air and against the sky, the colour the eye sees the natural sky in (the full sky's, below), so that no
    // exposure turns the night olive; the limb from above the air keeps its lines. (No gate on sunlit air: the bands are
    // grey light there too, and small beside it.)
    vec3  eyeNatHue = mix(cloud.nightSkyTint.rgb, vec3(0.90, 1.00, 1.24), cloud.mwLook2.y);
    float eyeNatK   = tSurface > 0.0 ? 0.0 : 1.0 - clamp((obsEffH - 40000.0) / 60000.0, 0.0, 1.0);
    color += mix(eyeAgV, eyeNatHue * dot(eyeAgV, vec3(0.2126, 0.7152, 0.0722)), eyeNatK);
#else
    // The Sun's glare gate above the air (2026-11-12), the Milky Way's and the zodiacal light's: with the Sun on screen
    // from orbit (or the eye sunlit, sunlitBgVisibility) the limb's airglow line stayed at full brightness beside the
    // Sun's disc, which no camera or eye exposing for the Sun shows (the line is ~19 mag/arcsec^2). In the air it is 1:
    // there the bands are only ever lit where the SAMPLE is in night (the Sun under ~8.6 deg there). (SKY_LITE: the
    // same gate, in its block above.)
    {
        float agAtm = 1.0 - clamp((obsEffH - 40000.0) / 60000.0, 0.0, 1.0);
#ifdef SKY_ENV
        float agGate = mix(envGlareVis, 1.0, agAtm);
#else
        float agGate = mix(cloud.skyGlareVisibility, 1.0, agAtm);
#endif
#ifdef SKY_SENSOR
        // Live View (flag 64) runs on eye-gain CloudParams where airglowGain (~0.77) is ~50,000x physical u;
        // skip it here just as photoSceneApplyGains zeros cp.airglowGain for physical renders.
        if (!gSensorLive)
#endif
        color += accumAirglow * (kAirglowScale * cloud.airglowGain * agGate);
#ifdef SKY_NIGHT_VEIL
        eyeAgV = accumAirglow * (kAirglowScale * cloud.airglowGain * agGate);
#endif
    }
#endif
#ifdef SKY_EYE_PHOTO_COLOURS
    // THE EYE'S NIGHT SKY IN PHOTO MODE'S COLOURS (2026-12-12, the user: "Normal mode should look like photo mode").
    // The eye draws its night sky with gains made for its one night exposure (the airglow bands ~5e4 x the air's
    // twilight scatter against the real sky), each part in a hand colour: green / sodium airglow, a sodium-era dome,
    // a blue floor. Its brightness stays; its colour is the one photo mode's colour frame gives the same sky: the
    // sum, in physical units (u), of the terms the sensor's scene render draws (sat_sky.frag's SKY_SENSOR block) -
    // the natural sky (22.0 mag/arcsec^2, cloud.nightSkyTint), the city's skyglow (darkSkyArtRatio, cloud.cityGlowTint),
    // the moonlit sky (cloud.moonSkyTint) and the air's own rendered light (twilight) - each in its colour lens colour,
    // daylight balanced. So at full night the hue is the natural sky's (1.35 : 1 : 0.80), under a city the dome's, in
    // twilight the twilight's, under the Moon the moonlit sky's, in the shares photo mode shows them. The airglow
    // bands keep their pattern (it is their luminance). Inside the air only (from orbit the limb keeps its lines); by
    // day the air's light is the whole sum, so nothing changes (and it is skipped above Sun +6 deg).
    float eyePhotoK = cloud.nightSkyTint.w * (1.0 - clamp((obsEffH - 40000.0) / 60000.0, 0.0, 1.0));
#ifdef SKY_SENSOR
    if ((gSensorFlags & 1) == 0) eyePhotoK = 0.0;
#endif
    vec3  eyeNightHue = cloud.nightSkyTint.rgb;   // the colour of the night floor (after the tonemap), lum 1
#ifdef SKY_NIGHT_VEIL
    // THE EYE'S NATURAL NIGHT SKY (2026-12-16, issue_20261215_203134: "in sim, the sky is transparent ... my eyes can
    // cut straight through to space"; at +2.7 EV "quite green and bad"; photo mode's sky is the look). The eye drew
    // only the natural sky's line emission (the green / sodium bands, R : G : B 0.99 : 1 : 0.24) before the tonemap,
    // which AgX's toe crushes to nothing at 0 EV and turns olive when the exposure lifts it (its blue 60 x down), and
    // a flat floor after it, on sky, cloud and ground alike: nothing to see a cloud against. Day and civil twilight
    // are as they were, and so is everything of a night pixel that is not the natural sky's own light (a city's
    // dome, moonlit air, an aurora, lit cloud):
    //  - eyeNatHue: the natural sky's colour as photo mode shows it (cloud.nightSkyTint) seen in rod vision, the
    //    Milky Way's own pull toward its cool grey ("Milky Way night vision", none with eye_photo_colours on);
    //  - the bands (the natural sky's own light, and nothing else of the pixel's) take that colour below, their
    //    luminance and so their pattern kept, x eyeNatK = the natural sky against the air's own rendered light
    //    there, in u (kNatU / (kNatU + the air's)): a gate on sunlit air, 1 at night, ~0 from civil twilight on.
    //    Not on a city or the Moon: the bands were olive in their skies too;
    //  - the tonemap keeps that colour for the bands' part of the pixel's light (the hue guard at skyAgX);
    //  - the veil itself is added after the tonemap in the Milky Way's block, from the band's own anchors, x the
    //    natural sky's share of the sky's light (there it does stand down for a city, the Moon and twilight).
    float eyeNatK   = 0.0;
    vec3  eyeNatHue = mix(cloud.nightSkyTint.rgb, vec3(0.90, 1.00, 1.24), cloud.mwLook2.y * (1.0 - cloud.nightSkyTint.w));
    float eyeNatIn  = 1.0 - clamp((obsEffH - 40000.0) / 60000.0, 0.0, 1.0);
#endif
    // Sky rays only (tSurface <= 0.0): recolouring Earth-hitting rays amplified tiny ozone/twilight eyeAirU
    // chromaticity onto large display-scale airglow/city luminance, turning lower-atmosphere Earth haze
    // neon magenta/purple on descent (2026-12-13, issue_20261213_172511).
    if (eyePhotoK > 0.0 && sunDirENU.w < 0.1 && tSurface <= 0.0) {
        const float kNatU  = 4.266e-9;            // 22.0 mag/arcsec^2 in u (kSkyMagPristine - kSensorUMag)
        const float kMoonU = 1.792e-7;            // the moonlit sky's 18 mag/arcsec^2 at full share, in u
        NK_DECL(nkE)
        float tmE  = clamp(NK(nkE).z / 0.5, 0.0, 1.0);
        vec3  phys = cloud.nightSkyTint.rgb * kNatU + cloud.cityGlowTint.rgb * (kNatU * darkSkyArtRatio(dir))
                   + cloud.moonSkyTint.rgb * NK_TINT * (kMoonU * tmE * tmE * NK(nkE).w) + max(eyeAirU, vec3(0.0));
        eyeNightHue = phys / max(dot(phys, vec3(0.2126, 0.7152, 0.0722)), 1e-30);
        float kE = eyePhotoK * (1.0 - smoothstep(0.05, 0.1, sunDirENU.w));
        color = mix(color, eyeNightHue * dot(color, vec3(0.2126, 0.7152, 0.0722)), kE);
    }
#ifdef SKY_NIGHT_VEIL
    if (eyeNatIn > 0.0 && sunDirENU.w < 0.0 && tSurface <= 0.0) {
        const float kNatUv = 4.266e-9;            // 22.0 mag/arcsec^2 in u (kNatU above)
        eyeNatK = eyeNatIn * kNatUv / (kNatUv + dot(max(eyeAirU, vec3(0.0)), vec3(0.2126, 0.7152, 0.0722)));
        // (With eye_photo_colours on the whole sky took the sum's hue just above: nothing more to do to the bands.)
        color  += (eyeNatHue * dot(eyeAgV, vec3(0.2126, 0.7152, 0.0722)) - eyeAgV) * (eyeNatK * (1.0 - eyePhotoK));
    }
#endif
#endif

#ifndef SKY_LITE
    // Overhead aurora light scattered by the lower atmosphere (Rayleigh + Mie, 2026-12-16, issues 20261216_181946 /
    // 20261207_204202): extended overhead source -> isotropic in-scatter (E / (4 pi) = 0.25 E_u) along the view ray's
    // Rayleigh + Mie optical depth, placed after SKY_EYE_PHOTO_COLOURS so aurora-lit air keeps its line colour. Split
    // into full ray (color, occluded behind clouds) and front-of-cloud airFront (aerial haze in front of clouds).
    // Wavefront-uniform branch on AURORA_LIGHT == 0 -> exact zero impact on dark sites, sensor_scene_gate, and daytime.
    if (dot(AURORA_LIGHT, vec3(1.0)) > 0.0 && nightFactor > 0.0 && (odR_cam > 0.0 || odM_cam > 0.0)) {
#ifdef SKY_SENSOR
        float aurAirGain = gSensorLive ? kSensorMoonFlux : cloud.moonGain;
#else
        float aurAirGain = cloud.moonGain;
#endif
        vec3 aurAirBase = AURORA_LIGHT * (0.25 * aurAirGain * nightFactor);
        vec3 aurTau     = BETA_R * odR_cam + vec3(BETA_M * 0.9 * odM_cam);
        color += aurAirBase * (vec3(1.0) - exp(-aurTau));
        if (tAirFrontM < 1e11) {
            float tF      = min(tAirFrontM, tEnd);
            float hMidF   = max(length(obsPos + dir * (0.5 * tF)) - R_EARTH, 0.0);
            vec3  aurTauF = min((BETA_R * exp(-hMidF / H_R) + vec3(BETA_M * 0.9 * exp(-hMidF / H_M))) * tF, aurTau);
            airFront += aurAirBase * (vec3(1.0) - exp(-aurTauF));
        }
    }
#endif

    // Red band (630nm) supplemental march: peaks at 275km, well past N_VIEW's ~100km ceiling
    // (R_ATMOS), so it never rode those samples the way green/sodium do above. Perf (this
    // session): the dedicated march itself moved to cloud_march.comp (airglowRedMarchCS),
    // alongside aurora — half resolution instead of full-res. Rides along inside cloudA.rgb
    // (B_total) the same way aurora does now; no separate handling needed here. See that
    // function for the full march logic and the entry/exit classification history.

    // ── Aurora (C16, TERRAIN_PLAN.md Phase E) ──────────────────────────────────
    // Perf (this session): the sky curtain march itself moved to cloud_march.comp, alongside
    // clouds/cirrus, so it runs at half resolution instead of full-res (one of the two big
    // remaining levers from "why is aurora so much more expensive than clouds" — the other,
    // baking its noise, is done too — see aurora_noise.comp). Its result now arrives already
    // folded into cloudTargetA's B_total (additive radiance), composited below alongside
    // cirrus/cloud with no separate handling needed here. auroraFrame/auroraCoverage/
    // auroraOvalMask/auroraCurtainNoise/auroraSampleAt (above) and auroraGlowAt (below) STAY here
    // — still used by terrain/ocean ambient lighting and the ocean sky-reflection's aurora sample,
    // both full-resolution. dbgSkipAurora() now lives in CloudMarchPC (mirrors debugDisableMask)
    // since that's where the actual march runs; see cloud_march.comp's auroraMarchCS.

    // ── Moon disc ─────────────────────────────────────────────────────────────
    // Its true topocentric angular radius (x "Moon size"; the CPU's ephemeris) — it was a fixed 3x disc.
    float kMoonAngR = max(cloud.moonCenter.w, 1e-5);
    const float kMoonBright    = 0.54;
    // Set below on an actual ray-disc hit; used later to block the Milky Way skybox (and
    // nothing else — stars are culled per-vertex in star_point.vert) from showing through the
    // Moon's opaque disc on a clear-sky ray. Terrain/cloud occluding the Moon itself already
    // separately block the Milky Way via their own existing visibility terms, so this only
    // needs to be the pure geometric hit, not discFade.
    bool moonDiscHit = false;
    float moonCovTaa = 0.0;   // the Moon's coverage of this pixel (full variants; the sky TAA's marker)
    if (moonDirENU.z > limbZ - kMoonAngR * 2.0 - 0.025) {   // (0.025: refraction lifts it, up to ~1.2 deg from orbit)
        vec3  moonDir3 = normalize(moonDirENU.xyz);
        // The Moon through the refraction table (2026-10-27, issue 20261027_184332 "Moon Refraction"), as the Sun is
        // drawn below: each pixel's APPARENT elevation, jittered by the same angle-of-arrival turbulence, maps to the
        // TRUE direction its light came from per colour channel (flattened near the horizon, raised past the limb from
        // orbit, dispersion rims, the limb boiling), a channel whose ray ends on the sea / ground sees nothing, and the
        // extinction is the table's columns along the BENT path. It was the straight ray: a round, unrefracted disc.
        vec3  dirMn = dir;
        vec3  hitC  = vec3(1.0);
        vec4  mCols = vec4(-1.0);
#ifdef SKY_SUN_SHADOW   // (not in SKY_LITE: its size budget; SKY_ENV probes are a satellite's eye)
        vec3  dirC[3] = vec3[3](dir, dir, dir);
        vec3  onSM    = vec3(1.0);
        // Only near the disc (2026-10-27, the matrix suite: the sky pass +0.8 ms in every cell with the Moon up): the
        // table lookups, the turbulence noise and the three bent rays ran for every pixel of the sky. Refraction moves a
        // ray by at most ~1.2 deg (from orbit), the jitter by arcseconds: 0.035 rad (2 deg) past the disc's edge.
        if (refrInfo.x > 1.5 && refrInfo.z > 0.5 && dot(dir, moonDir3) > cos(kMoonAngR + 0.035)) {
            vec3  upO = normalize(obsPos);
            vec3  dJ  = dir;
            float cz  = dot(upO, dJ);
            float e0  = asin(clamp(cz, -1.0, 1.0));
            // (The limb's turbulence jitter is the turbulence warp's since 2026-10-28, turb_warp.frag.)
            vec4  rs  = refrLookup(e0, mCols);
            vec3  pu = upO - dJ * cz;
            pu = dot(pu, pu) > 1e-12 ? normalize(pu) : vec3(0.0);
            for (int c = 0; c < 3; ++c) {
                float Rc = rs[c];
                if (Rc >= 1.0) { onSM[c] = 0.0; Rc = 0.0; }
                dirC[c] = dJ * cos(Rc) - pu * sin(Rc);
            }
        }
        // Which channels reach the disc, as a COVERAGE of the input pixel (2026-10-28, issue 20261028_191038 "Moon
        // flickers"): the limb was a hard hit test whose bm^2 - (1 - R^2) cancelled in float to ~1 px of the radius,
        // so the edge was a jagged staircase that changed with the sky TAA's jitter. The angle off the Moon's centre
        // is measured as the small offset vector itself (no cancellation) and the edge spans one input pixel. The
        // shading follows the first channel that reaches it (green first), clamped onto the disc.
        float mPixA = max(cloud.mwLook2.w, 1e-7);
#ifdef SKY_SENSOR
        mPixA = gSensorPixA;   // (the sensor's own pixel)
#endif
        vec3  mOff[3];
        for (int c = 0; c < 3; ++c) {
            mOff[c] = dirC[c] - moonDir3 * dot(dirC[c], moonDir3);
            float ang = (dot(dirC[c], moonDir3) > 0.0) ? length(mOff[c]) : 10.0;
            hitC[c] = clamp((kMoonAngR - ang) / mPixA + 0.5, 0.0, 1.0) * onSM[c];
        }
        int mCh = (hitC.g > 0.0) ? 1 : ((hitC.r > 0.0) ? 0 : 2);
        dirMn = dirC[mCh];
        moonCovTaa = max(hitC.r, max(hitC.g, hitC.b));
        // The point on the disc (lateral offset / R, clamped inside the limb for the edge's outer half-pixel).
        vec3  mU = mOff[mCh] / kMoonAngR;
        float mUl = length(mU);
        if (mUl > 0.999) mU *= 0.999 / mUl;
#endif

        // (An atmospheric-refraction "squish" — compressing the disc vertically near the horizon
        // via a Bennett-formula differential-refraction term — used to live here. It was disabled
        // (`squish = 0`) but still ran two tan / a radians / an asin every moon-region pixel to
        // compute a value that fed the identity `dir.z * (1.0 + 0.0)`. Removed, Phase 0 —
        // SKY_OPTIMIZATION_PLAN.md. Re-add from git history if the effect is ever wanted back.)
        vec3  oc    = -moonDir3;
        float bm    = dot(oc, dirMn);
        float cm    = 1.0 - kMoonAngR * kMoonAngR;
        float discm = bm * bm - cm;
        float tm    = -bm - sqrt(max(discm, 0.0));
#ifdef SKY_SUN_SHADOW
        if (moonCovTaa > 0.0) {
            moonDiscHit = moonCovTaa > 0.5;
            // The sphere's normal from the lateral offset (stable to the limb; the ray-sphere form's sqrt(discm) was the
            // float noise at the edge). The observer is ~60 radii away: the perspective term is < 1% of a normal.
            vec3  n  = mU - moonDir3 * sqrt(max(1.0 - dot(mU, mU), 0.0));
#else
        if (discm >= 0.0 && tm > 0.0) {
            moonDiscHit = true;
            vec3  hp = tm * dirMn;
            vec3  n  = normalize(hp - moonDir3);
#endif
            // The disc keeps the lit FRACTION (moonDirENU.w is the Moon's light vs full since review 16, for
            // everything the Moon lights; the disc's look is unchanged).
            float mFrac    = 0.5 * (1.0 - dot(sunDir, moonDir3));
            float mu       = max(0.0, dot(n, -moonDir3));
            // The map (2026-10-27): the point's selenographic longitude / latitude in the body frame, the level from the
            // pixel's footprint on the sphere (explicit: the longitude seam would break derivatives).
            vec3  mPole = cloud.moonPole.xyz, mPrime = cloud.moonPrime.xyz, mEast = cross(mPole, mPrime);
            vec3  nB    = vec3(dot(n, mPrime), dot(n, mEast), dot(n, mPole));
            vec2  mUV   = moonMapUV(nB);
#ifdef SKY_LITE   // its size budget: the implicit level (the longitude seam is on the far side)
            vec4  mTex  = texture(moonTex, mUV);
            const float mShadow = 1.0;
#define nS n
#else
            float mTexH = float(textureSize(moonTex, 0).y);
            float mLod  = max(log2(envPixAngle / kMoonAngR / max(mu, 0.08) * mTexH / PI), 0.0);
            vec4  mTex  = textureLod(moonTex, mUV, mLod);
            vec3  nS    = n;                                     // the smooth sphere (eclipses)
            float mShadow = 1.0;
#endif
#if !defined(SKY_LITE) && !defined(SKY_ENV)
            float mDiscPx = kMoonAngR / max(envPixAngle, 1e-7);  // the disc's radius in pixels
            // Relief: the LOLA heights' gradient at that level tilts the normal (x "Moon relief", faded in as the disc
            // passes ~8-30 px). Cast shadows: near the terminator (the Sun < ~17 deg over the smooth sphere), a march
            // toward the Sun over the heightfield.
            float mRelief = cloud.moonPole.w * smoothstep(8.0, 30.0, mDiscPx);
            if (mRelief > 0.0) {
                float tl   = exp2(mLod);
                float mTexW = 2.0 * mTexH;
                vec2  du = vec2(tl / mTexW, 0.0), dv = vec2(0.0, tl / mTexH);
                float hE = textureLod(moonTex, mUV + du, mLod).a, hW = textureLod(moonTex, mUV - du, mLod).a;
                float hN = textureLod(moonTex, mUV - dv, mLod).a, hS = textureLod(moonTex, mUV + dv, mLod).a;
                float sLat = clamp(nB.z, -1.0, 1.0), cLat = sqrt(max(1.0 - sLat * sLat, 0.0));
                float lonA = atan(nB.y, nB.x);
                float sx = (hE - hW) * mRelief / (2.0 * kMoonRkm * max(cLat, 0.05) * (2.0 * PI * tl / mTexW));
                float sy = (hN - hS) * mRelief / (2.0 * kMoonRkm * (PI * tl / mTexH));
                vec3  tE = -sin(lonA) * mPrime + cos(lonA) * mEast;                         // local east (ENU)
                vec3  tN = -sLat * (cos(lonA) * mPrime + sin(lonA) * mEast) + cLat * mPole; // local north
                n = normalize(n - sx * tE - sy * tN);
                vec3  sB   = vec3(dot(sunDir, mPrime), dot(sunDir, mEast), dot(sunDir, mPole));
                float sinE = dot(nB, sB);                        // the Sun's height over the smooth sphere
                if (cloud.moonPrime.w > 0.5 && sinE > -0.06 && sinE < 0.3 && mDiscPx > 20.0) {
                    float dMax = clamp(14.0 * mRelief / max(sinE + 0.02, 0.01), 40.0, 900.0);
                    float vis = moonTerrainSunVis(nB * (kMoonRkm + mTex.a * mRelief), sB, mLod, mRelief, dMax, mTexH);
                    mShadow = mix(vis, 1.0, smoothstep(0.22, 0.3, sinE));
                }
            }
#endif
            mu = max(dot(n, -moonDir3), 0.0);
            // Lunar photometry (2026-10-27, issue 20261027_003747): regolith scatters as LOMMEL-SEELIGER,
            // 2 mu0 / (mu0 + mu), not Lambert: the full Moon is a flat disc and a gibbous or half Moon stays bright
            // up to its terminator. It was Lambert x the lit fraction x a strong limb darkening (0.35 + 0.65 sqrt mu):
            // a shaded ball, its light 1.8-2x the phase law's at quarter / gibbous. The disc's total now follows the
            // phase law (moonDirENU.w, Allen's, as everything the Moon lights) over the Lommel-Seeliger sphere's own
            // integrated phase function; the scale keeps the full Moon's total light as it was.
            // (SKY_LITE keeps the old shading: its compiled-size budget, CMakeLists SKY_LITE_MAX_BYTES.)
#ifndef SKY_LITE
            float mu0      = max(0.0, dot(n, sunDir));
            float aPh      = min(acos(clamp(-dot(sunDir, moonDir3), -1.0, 1.0)), 3.0);   // the phase angle
            float phiLS    = max(1.0 - sin(0.5 * aPh) * tan(0.5 * aPh) * log(1.0 / tan(max(0.25 * aPh, 1e-4))), 0.02);
            // Allen's law at THIS view's phase angle (moonDirENU.w is the geocentric one: from beyond the Moon the
            // two differ by up to 180 deg).
            float aPhD     = degrees(aPh);
            float mPhase   = exp2(-1.3288 * (0.026 * aPhD + 4.0e-9 * aPhD * aPhD * aPhD * aPhD));
            float diffuse  = 2.0 * mu0 / max(mu0 + mu, 1e-4) * clamp(mPhase / phiLS, 0.0, 1.5);
            float limbDark = 0.605;
#else
            float diffuse  = max(0.0, dot(n, sunDir)) * mFrac;
            float limbDark = 0.35 + 0.65 * sqrt(mu);
#endif
            // Earthshine inversely follows moon phase: new moon (full Earth) = maximum.
            float earthshine = 0.0008 * mu * (1.0 - mFrac);

            // The albedo (LROC WAC, the old photo's units): the far side is real since the map (2026-10-27). The
            // face-on photo this replaced was mapped orthographically, turned by the celestial pole (the lunar pole is
            // near the ECLIPTIC one) and without libration; the far side was that photo mirrored and greyed.
            vec3 texColor = mTex.rgb;
            // Lunar eclipse: the Earth's disc against the Sun's, seen from this point of the Moon (penumbra to
            // umbra), and in the umbra the red light the Earth's atmosphere bends into its shadow.
            float lunarLit = 1.0;
            vec3  lunarRed = vec3(0.0);
            if (cloud.moonMisc.z > 0.5) {
                vec3  pM  = cloud.moonCenter.xyz + nS * kMoonRkm;         // km, Earth-centred ENU
                vec3  toE = -pM;
                float dE  = length(toE);
                vec3  sM  = normalize(sunDir * 1.496e8 - pM);            // the Sun from the Moon (0.15 deg of parallax)
                float aE  = asin(min(6446.0 / dE, 1.0));               // + 1/85 for the atmosphere (Danjon)
                float th  = acos(clamp(dot(toE / dE, sM), -1.0, 1.0));
                lunarLit  = 1.0 - discOverlapFrac(kSunAngR, aE, th);
                // 0 at the umbra's edge (th = aE - sun radius) .. 1 deep in it (th = 0.3 aE): the red dims toward the
                // centre (it read `aE - th`, an inverted depth: the centre was red at full and the edge at 0.45).
                float umb = smoothstep(aE - kSunAngR, 0.3 * aE, th);
                lunarRed  = vec3(1.0, 0.33, 0.12) * 0.025 * (1.0 - lunarLit) * mix(1.0, 0.45, umb);
            }

            // Occluded by terrain OR by opaque cloud (tCloudOcclude, ≥90% opaque along this ray —
            // same threshold satellite/star depth occlusion uses below). Without the cloud term
            // the moon's raw disc brightness survived the later multiplicative cloud attenuation
            // visibly intact even under a thick deck — the composite dims it but doesn't blank
            // the fine albedo detail the way a genuinely opaque cloud should.
            float discFade = (tSurface > 0.0 || tCloudOcclude >= 0.0) ? 0.0 : 1.0;
            vec3 moonColor = texColor * (diffuse * lunarLit * mShadow + earthshine + lunarRed * max(0.0, dot(n, sunDir) + 0.3)) * limbDark * kMoonBright;
            vec3 moonAttn  = exp(-(BETA_R * odR_cam + BETA_M * 1.1 * odM_cam));
#ifdef SKY_SUN_SHADOW
            if (mCols.x >= 0.0) {   // the bent path's air, with the haze near clouds that way (as the Sun's)
                float hazeM = 0.0;
                if (cv2.mid3.w > 0.0) {
                    vec3  upM = normalize(obsPos);
                    vec3  pS  = obsPos + normalize(moonDir3 - upM * dot(moonDir3, upM)) * 80000.0;
                    vec3  dS  = normalize(pS.x * enuX + pS.y * enuY + pS.z * enuZ);
                    float dph = cloud.cloudPhase * cloud.layers[0].driftMult;
                    vec4  wx  = textureLod(earthCloudsCube, vec3(dS.x * cos(dph) - dS.y * sin(dph), dS.x * sin(dph) + dS.y * cos(dph), dS.z), 4.0);
                    hazeM = cv2.mid3.w * (0.25 + 0.75 * smoothstep(0.05, 0.4, wx.r) + 0.6 * wx.b);
                }
                moonAttn = exp(-refrTau(mCols, BETA_R, BETA_M, hazeM));
            }
#endif
#ifdef SKY_SUN_SHADOW
            moonAttn *= hitC;
#endif
#if !defined(SKY_LITE) && !defined(SKY_ENV)
            // The night's exposure burnt a high full Moon to an even white disc (the owner, 2026-12-28: it shows its seas). One factor
            // for the whole disc brings its middle grey (0.62 on the map) down to 1.1 before the display's curve, as sat_sky_phone.frag's
            // phoneMoon. Nothing at the quarter, by day or in the umbra; not in photo mode's sensor (below), which has its own exposure.
#ifdef SKY_SENSOR
            if ((gSensorFlags & 1) != 0)
#endif
            {
                float seen = 1.0;                                        // the eclipse at the disc's middle
                if (cloud.moonMisc.z > 0.5) {
                    vec3  p0 = cloud.moonCenter.xyz;
                    float d0 = length(p0);
                    seen = 1.0 - discOverlapFrac(kSunAngR, asin(min(6446.0 / d0, 1.0)), acos(clamp(dot(-p0 / d0, normalize(sunDir * 1.496e8 - p0)), -1.0, 1.0)));
                }
                float mDay = clamp((sunDirENU.w + 0.2) / 1.2, 0.0, 1.0);  // (the tonemap block's exposure)
                if (cloud.moonMisc.y > 0.5) mDay *= clamp(cloud.moonMisc.y - 1.0, 0.0, 1.0);
                float mExp = mix(EXPOSURE_NIGHT, EXPOSURE_DAY, pow(mDay, 0.4)) * cloud.exposureScale;
                float lvl  = clamp(mPhase / phiLS, 0.0, 1.5) * seen * limbDark * kMoonBright * 0.62 * dot(moonAttn, vec3(0.2126, 0.7152, 0.0722)) * mExp / 1.1;
                moonColor *= pow(1.0 + lvl * lvl * lvl * lvl, -0.25);
            }
#endif
#ifdef SKY_SENSOR
            // The disc as radiance (kSensorMoonDiscK, header): the eye's disc is a display value, and / G it was nothing.
            if ((gSensorFlags & 1) == 0) moonColor *= kSensorMoonFlux / (kSensorMoonEyeMean * kMoonAngR * kMoonAngR) * gSensorG;
#endif
            color += discFade * moonColor * moonAttn;
        }
    }

    // ── Satellite constellation sky glow (pre-tonemap) ────────────────────────
    // Wide Gaussian (kSig = 0.90 rad ~= 51 deg) over 64 sky bins.
    // Each occupied bin represents the brightest satellite in that 45°×11.25° cell.
    // Runs pre-tonemap so the exposure system scales it: invisible at noon,
    // visible at dusk, prominent at night.
    // Knockout bit 65536 (2026-08-10): 64 iterations with an acos() each, on EVERY full-res pixel,
    // unconditionally — the only fixed-cost loop in this shader with no knockout and no quality
    // slider behind it, so its share of the "sky background draw" bucket was previously
    // unmeasurable. Skipping just leaves `color` without the glow term, which is exactly what an
    // all-empty glowBuf already produces.
#if !defined(SKY_LITE) && !defined(SKY_ENV)   // Planetarium-tier / env: drop the 64-iteration satellite sky-glow loop
    if ((cloud.dbgDisableMask & 65536u) == 0u) {
        vec3  flareAttn = exp(-(BETA_R * odR_cam + BETA_M * 1.1 * odM_cam));
        // Bin gi is the direction azimuth (gi / 8 + 0.5) x 45 deg from north through east, sin(elevation) (gi % 8 + 0.5) / 8.
        // Taken a row of equal elevation at a time (2026-12-22, perf: 64 acos + 2 exp + a log2 each were 0.44 ms of the sky
        // pass at 1600x900): the row's eight azimuths are four and their opposites, the air in front of the satellites is the
        // row's, and the Gaussian exp(-angle^2 / (2 x 0.90^2)) is a quartic in the cosine to 0.0015 of its peak.
        // Air (review 6): the glow is a satellite's light scattered forward by the air between the eye and it. Weighted by the
        // pixel's ray alone, from 40+ km up every ray grazing the limb crossed a huge air column, so each glaring satellite lit
        // the whole horizon, with almost no air between the eye and it. So also by the column along the bin's direction from
        // the eye's height (sea-level-equivalent metres; every bin is above the horizontal).
        // A bin starts at a summed flux of 300 (~magnitude -4.4 together) and saturates 64x past it: a Reflect site's ~150
        // mirrors at ~-3 in one bin (summed ~6000: 1.08), not one tumbling piece of debris (-4 = 80: 0). It was log2(the
        // brightest flare) / 4, full at a single magnitude -3.5 (issue 20261016_162337).
        const float kGlowRef = 300.0;
        float atmosW = 1.0 - exp(-odR_cam / 5000.0);
        float colE   = H_R * exp(-obsEffH / H_R) / 5000.0;
        vec4  azC    = vec4(0.3826834, 0.9238795, 0.9238795, 0.3826834) * dir.x + vec4(0.9238795, 0.3826834, -0.3826834, -0.9238795) * dir.y;
        float gSum   = 0.0;
        [[dont_unroll]] for (int er = 0; er < 8; ++er) {
            vec4 f0 = vec4(uvec4(glowBuf.bins[er],      glowBuf.bins[er + 8],  glowBuf.bins[er + 16], glowBuf.bins[er + 24]));
            vec4 f1 = vec4(uvec4(glowBuf.bins[er + 32], glowBuf.bins[er + 40], glowBuf.bins[er + 48], glowBuf.bins[er + 56]));
            if (all(lessThanEqual(max(f0, f1), vec4(kGlowRef)))) continue;
            float elSin = (float(er) + 0.5) / 8.0;
            float elCos = sqrt(1.0 - elSin * elSin);
            vec4  m0 = vec4(dir.z * elSin) + azC * elCos, m1 = vec4(dir.z * elSin) - azC * elCos;
            vec4  k0 = 0.21801 + m0 * (0.422548 + m0 * (0.275835 + m0 * (0.0755059 + m0 * 0.00794964)));
            vec4  k1 = 0.21801 + m1 * (0.422548 + m1 * (0.275835 + m1 * (0.0755059 + m1 * 0.00794964)));
            vec4  i0 = min(log2(max(f0 / kGlowRef, vec4(1.0))) * 0.25, vec4(1.5));
            vec4  i1 = min(log2(max(f1 / kGlowRef, vec4(1.0))) * 0.25, vec4(1.5));
            gSum += (dot(i0, k0) + dot(i1, k1)) * min(atmosW, 1.0 - exp(-colE / elSin));
        }
        color += (hClip * 0.01 * 0.06 * gSum) * vec3(1.0, 0.96, 0.88) * flareAttn;
    }
#endif

    SKY_STAGE(4.0)   // the city glow, the airglow, the satellites' glow

    // ── Phase 3: ground / terrain composite ──────────────────────────────────
    // The atmosphere was truncated at tSurface, so odR_cam/odM_cam represent
    // optical depth from the observer to the surface. Transmittance = e^(-tau).
    // We ADD attenuated surface colour to the atmosphere scatter already in `color`.
#ifndef SKY_ONLY
    if (tSurface > 0.0 && max(cloudB.r, max(cloudB.g, cloudB.b)) < SKY_SURF_HIDDEN_T) {
        // The surface behind (nearly) opaque cloud (2026-10-26): the composite below multiplies it by cloudB.rgb, under
        // SKY_SURF_HIDDEN_T here, so its shading is skipped — from above a cumulus field or a deck most of the terrain / sea
        // was shaded to be multiplied by ~0. Only the sky TAA's sea flag is kept: a sea pixel under opaque cloud gives the
        // resolve alpha 0.5 (sea, no trail), as the ocean branch below would.
        if (tHit < 0.0 && (waterPx >= 0 ? waterPx == 1 : textureLod(earthSpecTex, dirToUV(normalize(
                (obsPos + tSeaLvl * dir).x * enuX + (obsPos + tSeaLvl * dir).y * enuY + (obsPos + tSeaLvl * dir).z * enuZ)), 0.0).r > 0.5))
            gTaaSeaTrail = 0.0;
    } else if (tSurface > 0.0) {
        vec3 surfAttn = exp(-(BETA_R * odR_cam + BETA_M * 1.1 * odM_cam));

        vec2 uvSurf;
        vec3 hitPt;
        if (tHit > 0.0) {
            uvSurf = hitUV;
            hitPt  = obsPos + tHit * dir;
        } else {
            hitPt        = obsPos + tSeaLvl * dir;
            vec3  hE     = hitPt.x * enuX + hitPt.y * enuY + hitPt.z * enuZ;
            float geoLat = asin(clamp(hE.z / R_EARTH, -1.0, 1.0));
            float geoLon = atan(hE.y, hE.x);
            uvSurf = vec2((geoLon + PI) / (2.0*PI), (0.5*PI - geoLat) / PI);
        }
        // The city lights read everything at the UNJITTERED pixel under the sky TAA at 100% (uvTaa0, and
        // taaDn = the jittered hit minus the unjittered ray's point on the hit's tangent plane, ENU m). Their
        // points are pixel-sized and their inputs switch them: the night map minus its blue base crosses zero
        // at a city's fringe, the terrain contour cuts over 120 m of height, and the glitter concentrates a
        // sparse fringe's light into a few points (x ~500) — jittered, a light was on in 1-2 of the 8 phases,
        // and the resolve's flash and clip rules showed it raw (still views from orbit, user snapshots
        // 2026-10-04: dark with the TAA off). Only where the view meets the ground at more than ~12 degrees
        // (|cos| > 0.2 on the unjittered ray, so the choice itself does not move with the jitter): toward a
        // grazing horizon the tangent-plane point slides kilometres for half a pixel and over hills is simply
        // wrong — applied there it doubled the low-horizon flicker (user snapshot, Irvine from 330 m: 2.3% ->
        // 4.6% of pixels). Under the temporal upscale too: an unjittered light then moves by up to half an input
        // pixel per frame, but its points are an input pixel wide (cityGlitter) and measured far steadier.
        vec2 uvTaa0 = uvSurf;
        vec3 taaDn  = vec3(0.0);
        bool taaUnj = false;
#ifdef SKY_TAA
        {
            float tC = tHit > 0.0 ? tHit : tSeaLvl;
            vec3  hu = normalize(hitPt);
            float c0 = dot(gDirTaa0, hu);
            if (tC > 0.0 && abs(c0) > 0.2) {
                vec3 Dn = dir * tC - gDirTaa0 * (tC * dot(dir, hu) / c0);
                vec3 P0 = hitPt - Dn;
                uvTaa0 = dirToUV(normalize(P0.x * enuX + P0.y * enuY + P0.z * enuZ));
                taaUnj = true;
                taaDn  = Dn;   // 100%: the points too
            }
        }
#endif

        vec3  shadingN   = (tHit > 0.0) ? terrainNorm : normalize(hitPt);
        float sunDot     = dot(shadingN, sunDir);
        // Geographic horizon gate: dot(normalize(hitPt), sunDir) is the sun's elevation above
        // the local horizon at the TERRAIN POINT's geographic location.  The slope normal
        // (shadingN) cannot be used for this — a steep slope can face toward the sun even
        // when the terrain point is on the night side of Earth.  Gate dayFrac by the radial
        // direction so no illumination leaks past the terminator regardless of slope angle.
        // Margin [-0.03, 0.02]: thin alpenglow zone for mountain peaks that see the sun just
        // past the flat horizon; anything below -1.7° geographic is forced to zero.
        float geoSunDot   = dot(normalize(hitPt), sunDir);
        float horizonGate = smoothstep(-0.03, 0.02, geoSunDot);
        // Day vs night is the GEOGRAPHIC gate alone. It was also gated by the shading normal
        // (smoothstep(-0.15, -0.12, sunDot)), which sent any face turned more than ~8 degrees past
        // edge-on to the Sun to the NIGHT branch — no skylight at all, in daylight. DEM normals
        // rarely got there; the terrain-detail normals do all the time, and every such facet
        // rendered pure black (a harness flight into a glacier). Direct sun has its own Lambert
        // term (sunLit below); a face turned away still sees the sky.
        float dayFrac     = horizonGate;
        // directSun combines day/night blend for all sun-driven contributions.
        float directSun   = dayFrac;
        directSun *= moonSunVisible(hitPt, sunDir);   // the Moon's shadow in a solar eclipse (2026-09-30)
        // ── Surface twilight gate ──────────────────────────────────────────────────────────────
        // Civil twilight runs until the Sun is 6 degrees below the horizon (sin = -0.105): the
        // ground is still visibly lit by the sky the whole way down, and the sky is at its most
        // orange while the Sun is only a degree or two under. dayFrac above is the DIRECT-SUN
        // gate — it spans 1.5 degrees of Sun altitude and is the right gate for the Sun's disc,
        // but it was also used to blend the whole surface colour, which handed the city-lights
        // map 83% of every ground pixel at Sun -1 degree. The near ground (neutral snow albedo,
        // this terrain) then came out dead grey — 63,63,63 with r=g=b — at the exact instant the
        // sky was at its brightest, and its light was neutral while the peaks kept only a dimmed
        // red from the 17% left over (2026-09-25 twilight-terrain harness captures). Albedo is
        // dimmed by light, not replaced by it: one gate per job.
        const float kCivilTwilightSin = -0.105; // sin of -6 degrees of geographic sun altitude
        float twilightFrac = smoothstep(kCivilTwilightSin, 0.02, geoSunDot);
        // Cloud shadow: cloud_march.comp already marched sunward from this pixel's own terrain
        // hit point and stored the transmittance in cloudB.a (sampled earlier, alongside the rest
        // of the composite).
        //
        // This replaced a 128x128 observer-centred tangent-plane grid, which needed all three of
        // those things plus a texel-snapping residual to stop shadows swimming as the observer
        // moved, and which silently stopped shadowing anything past cloudShadowRangeM. The
        // replacement has no range limit and nothing to snap, because the value is a function of
        // the world point being shaded rather than of where the camera happens to be.
        //
        // Box-blurred over cloudTargetB's own half-res texels rather than a single tap.
        // cloudGroundShadow (cloud_march.comp) is a 12-step raymarch dithered by one noise-texture
        // lookup per half-res pixel, with no temporal accumulation to average it away (single frame
        // in flight) — so the raw value reads as the noise texture itself stamped onto the ground,
        // worst on the ocean where there's no other high-frequency detail to hide it in. A small
        // spatial blur here is the same fix the light-pollution dome already uses.
        //
        // Phase 0 (SKY_OPTIMIZATION_PLAN.md): was a 5x5 (25 texture taps on every ground pixel — the
        // single heaviest sample count in this shader on GCN1). Now a 3x3 at kShadowBlurSpread texel
        // spacing so the FOOTPRINT still ~matches radius-2 (was 2.0, now 1.7) for 9 taps. If ocean
        // graininess returns, strengthen cloudGroundShadow's dither in cloud_march.comp rather than
        // widening this back out.
        const float kShadowBlurSpread = 1.7;
        float cloudShadowT = cloudBCenter.a;   // centre tap — already sampled above, don't re-fetch
#if !defined(SKY_ENV) && !defined(SKY_NO_CLOUDS)
        {
            // Review 9: a [1 2 1] tent at 1-texel spacing — it averages cloud_march.comp's 2x2 ordered
            // shadow offsets EXACTLY at any sub-texel position (a period-2 pattern under [1 2 1] (x) the
            // bilinear weights sums evenly), where 9 even taps at 1.7 left the pattern as a faint grid.
            vec2 shadowTexel = 1.0 / vec2(textureSize(cloudTargetB, 0));
            cloudShadowT *= 4.0;
            for (int sy = -1; sy <= 1; ++sy)
                for (int sx = -1; sx <= 1; ++sx)
                    if ((sx | sy) != 0)
                        cloudShadowT += float((2 - abs(sx)) * (2 - abs(sy)))
                                      * texture(cloudTargetB, cloudUV + vec2(sx, sy) * shadowTexel).a;
            cloudShadowT *= (1.0 / 16.0);
        }
#endif
        directSun *= cloudShadowT;
        // Antimeridian seam fix: longitude wraps at ±PI so dFdx(uvSurf.x) jumps by ~1.0
        // across that boundary. The GPU would pick the highest mip level, blurring a
        // vertical strip. Clamp the derivative to the small expected value instead.
        vec2 uvd_dx = dFdx(uvSurf);
        vec2 uvd_dy = dFdy(uvSurf);
        if (uvd_dx.x >  0.5) uvd_dx.x -= 1.0;
        if (uvd_dx.x < -0.5) uvd_dx.x += 1.0;
        if (uvd_dy.x >  0.5) uvd_dy.x -= 1.0;
        if (uvd_dy.x < -0.5) uvd_dy.x += 1.0;
        vec3 dayColor   = textureGrad(earthDayTex,   uvSurf, uvd_dx, uvd_dy).rgb;
        vec3 nightColor = textureGrad(earthNightTex, uvTaa0, uvd_dx, uvd_dy).rgb;
#if !defined(SKY_ENV) && !defined(SKY_LITE)
        // Ground above the sea painted sea blue (2026-11-03, issue_20261030_204632, the user: "colour it as land"): a
        // 5-km day-map texel that mixes a fjord into its land paints the slopes round it sea blue. Recoloured from the
        // least-blue of eight texels around (two and four texels away), so a fjord wall takes the forest or rock beside
        // it; fading in from 1 to 15 m above the level (the sea-level fringe is dunked instead, seaLevelDayDunk).
        if (tHit > 0.0 && terrainH0 > 1.0) {
            float wet = daySeaBlue(dayColor) * smoothstep(1.0, 15.0, terrainH0);
            // Amid relief only (the DEM's ~20 km mean above 100-200 m), like the dunk: a flat coast keeps its map.
            if (wet > 0.0)
                wet *= smoothstep(100.0, 200.0, textureLod(earthElevTex, uvSurf, 3.0).r * kElevRange - kElevOffset);
            if (wet > 0.0) {
                vec2  o = 1.0 / vec2(textureSize(earthDayTex, 0));
                vec3  best = dayColor;
                float bw = 1.0;
                for (int k = 0; k < 8; ++k) {
                    float r  = (k < 4) ? 2.0 : 4.0;
                    vec2  dk = (k == 0) ? vec2(1, 0) : (k == 1) ? vec2(-1, 0) : (k == 2) ? vec2(0, 1) : (k == 3) ? vec2(0, -1)
                             : (k == 4) ? vec2(0.7071, 0.7071) : (k == 5) ? vec2(-0.7071, 0.7071)
                             : (k == 6) ? vec2(0.7071, -0.7071) : vec2(-0.7071, -0.7071);
                    vec3  c  = textureGrad(earthDayTex, uvSurf + dk * r * o, uvd_dx, uvd_dy).rgb;
                    float w  = daySeaBlue(c);
                    if (w < bw) { bw = w; best = c; }
                }
                dayColor = mix(dayColor, best, wet * (1.0 - bw));
            }
        }
#endif
        // The ground as a satellite sees it (ground_imagery.glsl), over the day map wherever its tiles have arrived.
        // imgA = its share: no invented fields there. imgK = that where the picture resolves the ground: what else is drawn
        // below in place of detail the day map lacks (city plans, beaches, rock on slopes) stands back by it, and returns
        // close up, where the picture's 10 m are a smear.
        float imgA = 0.0, imgK = 0.0;
#ifdef SKY_IMAGERY
        if (tHit > 0.0 || (tSeaLvl > 0.0 && waterPx != 1)) {
            vec3  gQ = tHit > 0.0 ? terrainQ : vec3(0.0, 0.0, obsEffH + 2.0) + tSeaLvl * dir;
            vec3  gN = dot(terrainNormDem, terrainNormDem) > 0.5 && tHit > 0.0 ? terrainNormDem : normalize(hitPt);
            float gT    = tHit > 0.0 ? tHit : tSeaLvl, gFoot = pixAngle * gT;
            GiMap gM    = giMapAt(gQ, dir, gT, gN, pixAngle, enuX, enuY, enuZ);
            vec4  g     = giGround(gM);
            dayColor = mix(dayColor, g.rgb, g.a);
            imgA     = g.a;
            imgK     = g.a * smoothstep(0.5, 1.2, gFoot);
            // The streets' asphalt over the pictures, whose 10 m blur them: where a pixel is finer than that.
            if (gM.foot < 7.0) {
                float rW, rE = stRoadEdge(gM, rW), rF = 0.5 * gM.foot + 0.15;
                float road = rW * imgA * 0.85 * (1.0 - smoothstep(-rF, rF, rE)) * (1.0 - smoothstep(2.5, 7.0, gM.foot));
                float gL   = dot(dayColor, vec3(0.2126, 0.7152, 0.0722));
                dayColor   = mix(dayColor, vec3(1.0, 0.99, 0.97) * min(0.11, 0.35 * gL + 0.03), road);
            }
        }
#endif
        // Launch pads (2026-10-19, padGroundAt): the flat parts of the sites near the observer. Inside a pad's exclusion
        // radius the night map is cut to its base, so no city grid, glitter, detail texture or farm is drawn there; the
        // pad's own lamps and floodlit concrete stand in for its light.
#if !defined(SKY_ENV) && !defined(SKY_LITE)
        PadGround padG;
        padG.excl = 0.0; padG.core = 0.0; padG.alb = vec4(0.0); padG.glow = vec3(0.0); padG.pool = 0.0; padG.shadow = 0.0;
        if (cloud.padInfo.x > 0.5 && (tHit > 0.0 || tSeaLvl > 0.0)) {
            vec3 pQ = tHit > 0.0 ? terrainQ : vec3(0.0, 0.0, obsEffH + 2.0) + tSeaLvl * dir;
            padG = padGroundAt(pQ, dir, sunDir, pixAngle, tHit > 0.0 ? tHit : tSeaLvl);
            nightColor = mix(nightColor, min(nightColor, vec3(0.006, 0.006, 0.0132)), padG.excl);
        }
        // Coast patches around launch sites (2026-10-20, terrain_detail.glsl tdCoastPatch): their land is drawn in the
        // patch's ground colour where the 5-km day map shows water (its texels mix the bay, the beach and the sea:
        // Boca Chica and the Cape read as sea from the ground), varied over ~400 m / ~90 m.
        if (cloud.coastInfo.x > 0.5 && tHit > 0.0) {
            float cK;
            int   cI;
            vec2  cP;
            tdCoastPatch(terrainQ, cK, cI, cP);
            if (cK > 0.0) {
                // Blue over its luminance: the sea, a lagoon, a mudflat mixed with them (0.15 0.20 0.24 at Starbase).
                float lumD = dot(dayColor, vec3(0.2126, 0.7152, 0.0722));
                float wet  = smoothstep(0.05, 0.22, (dayColor.b - 0.5 * (dayColor.r + dayColor.g)) / max(lumD, 0.02));
                float nz   = 0.65 * padValueNoise(cP / 420.0) + 0.35 * padValueNoise(cP / 90.0 + 17.3);
                vec3  land = cloud.coastCol[cI].rgb * (0.7 + 0.6 * nz);
                dayColor   = mix(dayColor, land, max(wet, 0.75) * cK * (1.0 - imgK));   // (the 5-km map is a guess here anyway)
            }
        }
        // Wildfire burn scars (2026-10-24, fireScarAt): the burnt ground behind the fronts, black with grey-white ash,
        // never in a lit town (the fires do not burn there: Biome.cpp's built-up mask). It makes a fire read as what it
        // is from the air and from orbit by day: an arc of flame and smoke at the edge of a dark scar, not a ring.
        if (cloud.fireInfo.x > 0.5 && tHit > 0.0) {
            float ash;
            float scar = fireScarAt(terrainQ, pixAngle * tHit, ash);
            if (scar > 0.0) {
                float lumN = dot(nightColor, vec3(0.2126, 0.7152, 0.0722));
                scar *= 1.0 - smoothstep(0.004, 0.03, lumN - 0.0065);
                dayColor = mix(dayColor, mix(vec3(0.028, 0.026, 0.024), vec3(0.2, 0.19, 0.18), 0.5 * ash), scar);
            }
        }
#endif
        // No blur of the city lights under cloud any more (2026-10-06). It mixed the lights toward the night
        // map at mip ~8 (the old cityLightBlurLod 8.1: ~1000 km of map per texel) by the cloud's opacity in
        // front, so from orbit every city under thin or broken cloud became a grey wash with the cloud's
        // outline — the "blobby" night side of the release cinematic's pull-out (user). The light that
        // really diffuses through a deck spreads over about its thickness (a few km, under one map texel),
        // and the clouds carry the cities' glow themselves (the march's city upwelling). The lights are
        // attenuated by the cloud composite like everything behind it. (Its UBO slot is cityLightDetail now.)
        // SKY_LITE (Planetarium): the night map alone at night (2026-11-22, issue_20261121_160405: "Planetarium already
        // has city light sprites, we do not need the detail texture as having both on looks bad" — the tiled NIGHT
        // detail texture is not compiled in there; city_sprites.comp carries the lights and the map under them is
        // dimmed to a glow, LITE_CITY_GLOW below), the tiled DAY detail texture
        // by day, none of the procedural city pattern, roads, farms, beaches, solar parks or close-up materials
        // (compiled out below).
#ifdef SKY_LITE
        const float cityPatStrength = 0.0;
#else
        float cityPatStrength = cloud.cityLightsStrength;
#endif

#ifdef SKY_OCEAN_ONLY
        const bool  cityCoastK = false;
        const float solarCov = 0.0, solarS2 = 1.5e-4, solarDiffK = 1.0;
        const vec3  solarN   = vec3(0.0, 0.0, 1.0);
#else
        // ── City detail texture blend ───────────────────────────────────────────
        // Fades in a tileable high-frequency detail texture over bright earthNightTex pixels
        // (cities) within a fixed distance of the observer: dayDetail replaces dayColor,
        // nightDetail replaces the night emissive term. Beyond kCityFadeFarM, or over
        // non-city terrain, this is a no-op and dayColor/nightColor pass through unchanged.
#ifndef SKY_NO_PLANS
        {
            const float kCityDetailTileM = 20000.0;  // metres per texture tile repeat
            const float kCityMaskLo      = 0.01;   // nightColor luminance where detail starts
            const float kCityMaskHi      = 0.3;   // luminance where detail is fully blended in
            const float kCityFadeNearM   = 30000.0; // full detail strength inside this distance
            const float kCityFadeFarM    = 300000.0; // detail fully faded out beyond this distance
            float cityDistFade = 1.0 - smoothstep(kCityFadeNearM, kCityFadeFarM, tSurface);
            if (cityDistFade > 0.001)
            {
                // Cheap reject using the already-fetched, full-detail nightColor (no extra texture
                // fetch) before paying for the blurred sample + noise below — most terrain within
                // kCityFadeFarM isn't near a city at all.
                float cityLumFast = dot(nightColor, vec3(0.2126, 0.7152, 0.0722));
                float cityMask = 0.0;
                vec2  worldXY  = vec2(0.0);
                if (cityLumFast > kCityMaskLo - 0.05)
                {
                    // World-fixed ground coordinate — see the detailUV comment below for why this
                    // (not hitPt.xy directly) is what stays glued to the terrain as the observer
                    // moves. Computed here too so the edge-jitter noise below can share it.
                    worldXY = hitPt.xy + vec2(cloud.pad1, cloud.pad2);

                    // earthNightTex is only ~8K across the whole globe (~5 km/texel) — city
                    // silhouettes are inherently blocky at that resolution, and no amount of
                    // filtering recovers detail that was never captured. Two cheap tricks disguise
                    // it instead of trying to resolve it:
                    //   1. Sample luminance at a deliberately coarser LOD than nightColor's own
                    //      (already-mip-selected) sample, so the mask transition isn't chasing the
                    //      raw texel grid — a wider, softer step instead of a hard mip-block edge.
                    //   2. Jitter the smoothstep threshold with the same analytic 3D Perlin noise
                    //      the clouds use (warpPerlin3 — pure ALU, no texture, no tiling seam at any
                    //      zoom), sampled in the world-fixed ground plane at a frequency well above
                    //      the source texture's resolution. This breaks the mip-grid-aligned
                    //      blockiness into an organic, irregular wobble. It can't recover the TRUE
                    //      city boundary (there's no more data than the low-res mask has) — it's
                    //      purely a masking/edge-shape disguise, independent of the (already
                    //      world-fixed) detail texture UV below.
                    const float kCityMaskLod          = 1.5;
                    const float kCityEdgeNoiseFreqInv = 1.0 / 8000.0; // ~800 m noise period
                    const float kCityEdgeNoiseAmt     = 0.05;        // threshold jitter (luminance units)
                    float cityLumBlur = dot(textureLod(earthNightTex, uvSurf, kCityMaskLod).rgb,
                                             vec3(0.2126, 0.7152, 0.0722));
                    float edgeNoise = warpPerlin3(vec3(worldXY * kCityEdgeNoiseFreqInv, 0.0));
                    float jitter    = edgeNoise * kCityEdgeNoiseAmt;
                    // max(sharp, blurred), not blurred alone: blurring dilutes peak brightness (a
                    // city core averaged with its darker surroundings at LOD 1.5 may never cross
                    // kCityMaskHi on its own), which was capping cityMask well below 1.0 even deep
                    // in bright cores — nightColor could never fully hand off to nightDetail, so the
                    // detail pattern was always fighting a still-visible base underneath. The sharp
                    // sample lets genuinely bright pixels reach full mask strength; the blurred+
                    // jittered sample still governs the soft, noisy edge in between.
                    float cityLumForMask = max(cityLumFast, cityLumBlur);
                    // Once kCityEdgeNoiseAmt exceeds kCityMaskLo, jitter can push the lower
                    // threshold below zero — and a negative lower threshold means truly-dark
                    // (cityLumForMask≈0) pixels read as "above threshold", producing spurious light
                    // patches in genuinely unpopulated areas. Shift the whole [lo,hi] band up
                    // together when that would happen (rather than clamping loT alone, which would
                    // narrow or invert the transition width) — preserves the organic per-edge jitter
                    // everywhere it's safe, without ever letting true darkness read as lit.
                    float loT = kCityMaskLo + jitter;
                    float hiT = kCityMaskHi + jitter;
                    const float kCityMaskLoFloor = kCityMaskLo * 0.5;
                    if (loT < kCityMaskLoFloor)
                    {
                        float shift = kCityMaskLoFloor - loT;
                        loT += shift;
                        hiT += shift;
                    }
                    cityMask = smoothstep(loT, hiT, cityLumForMask) * cityDistFade;
                }
                if (cityMask > 0.001)
                {
                    // hitPt.xy (observer-local ENU tangent plane) is a real orthogonal projection —
                    // a physical square patch of ground always looks square in it, at any latitude,
                    // any distance — unlike a lon/lat-derived (plate-carrée-style) UV, which is only
                    // exactly square-scale at the one latitude its metric was evaluated at and
                    // visibly skews elsewhere (tried; no derivative fix rescues it, it's the wrong
                    // coordinate system). So a local ENU tangent plane is the right shape. hitPt.xy's
                    // only flaw is being tied to the observer's live position (drifts as the observer
                    // moves). A fixed-basis anchor was tried to cancel that exactly, but re-deriving
                    // the basis at each grid-snap silently rotated the axes a little, not just
                    // translated them — a visible pop at every snap instead of a seamless jump.
                    //
                    // The actual fix is simpler: hitPt.xy's drift, for any point near the observer,
                    // is to leading order just a uniform shift equal to the observer's OWN north/east
                    // motion (shifting the reference frame doesn't rotate nearby points relative to
                    // each other, it moves them all together). So track the observer's cumulative
                    // north/east displacement on the CPU (cityOffsetEastM/NorthM in
                    // SatelliteSim.cpp, packed into cloud.pad1/pad2) and add it straight back —
                    // a plain per-frame-constant translation, no basis, no trig, no snap events.
                    // worldXY (computed above) is this same hitPt.xy + cloud.pad1/pad2 offset —
                    // reused here rather than recomputed.
                    vec2 detailUV = worldXY / kCityDetailTileM;
                    vec2 duv_dx = dFdx(detailUV);
                    vec2 duv_dy = dFdy(detailUV);
                    vec3 dayDetail   = textureGrad(cityDayDetailTex,   detailUV, duv_dx, duv_dy).rgb;
#ifndef SKY_LITE
                    vec3 nightDetail = textureGrad(cityNightDetailTex, detailUV, duv_dx, duv_dy).rgb;
#endif
                    // Review 7: the day side keeps the texture where the procedural streets no longer resolve
                    // (lots average out below ~20 m a pixel, streets by ~100 m: over 30-120 m). Switched off
                    // at every distance whenever
                    // "City street lights" was on, a city seen from an aircraft or the stratosphere was the
                    // map's smooth 5-km texels — the procedural pattern averages to them by design (user:
                    // "the day textures cut off early"; at 40 km over Beijing the cities were invisible).
                    float dFoot  = pixAngle * tSurface / max(abs(dot(dir, shadingN)), 0.2);
                    float dayTex = 1.0 - cityPatStrength * (1.0 - smoothstep(30.0, 120.0, dFoot));
#ifdef SKY_LITE
                    // Keep daytime city detail texture in Planetarium, but fade it out at night so
                    // procedural street lamps/pools sit cleanly on the terrain without tiled seams.
                    dayColor   = mix(dayColor,   dayDetail,   cityMask * clamp(dayTex, 0.0, 1.0) * twilightFrac);
#else
                    dayColor   = mix(dayColor,   dayDetail,   cityMask * clamp(dayTex, 0.0, 1.0) * (1.0 - imgA));
                    nightColor = mix(nightColor, nightDetail, cityMask * (1.0 - cityPatStrength));
#endif
                }
            }
        }
#endif

        // ── Procedural city layout (.plans/CITIES_PLAN.md): computed once, the day albedo here and
        // the night lights below. On land, and on land AT sea level (the march's hit voided to the sea
        // path, waterPx 0): much of a coastal basin like LA's is DEM 0-35 m. Where the night map has
        // lights; the day albedo is weighted by how much (city presence).
        vec3  cityLights = max(nightColor - vec3(0.006, 0.006, 0.0132), vec3(0.0));
        float cityLum    = dot(cityLights, vec3(0.2126, 0.7152, 0.0722));
#ifdef SKY_IMAGERY
        // The real streets' light, where they have arrived, in place of the map's 5-km texels (which lie over the hills
        // round a city as well).
        GiMap stM;
        vec4  stL = vec4(0.0);
        if (stPar.x > 0.0 && twilightFrac < 1.0 && (tHit > 0.0 || tSeaLvl > 0.0)) {
            float sT = tHit > 0.0 ? tHit : tSeaLvl;
            vec3  sQ = (tHit > 0.0 ? terrainQ : vec3(0.0, 0.0, obsEffH + 2.0) + tSeaLvl * dir) - taaDn * (1.0 - cloud.cityLightDetail * smoothstep(5.0, 10.0, pixAngle * sT));
            vec3  sN = dot(terrainNormDem, terrainNormDem) > 0.5 && tHit > 0.0 ? terrainNormDem : normalize(hitPt);
            stM = giMapAt(sQ, dir, sT, sN, pixAngle, enuX, enuY, enuZ);
            stL = stLight(stM, 1.0);
#ifndef SKY_LITE
            stL.x *= 1.0 - padG.excl;
#endif
        }
        float stOld = 1.0 - stL.w;
#else
        const float stOld = 1.0;
#endif
        // Terrain: lights and built-up land end at a contour above the valley floor and below ~4.5 km
        // (terrain.glsl cityTerrainLimit, shared with the city light sprites).
        if (cityLum > 1e-5 && stOld > 0.001) {
            // At the unjittered point (uvTaa0): the cut is 120 m of height wide, and from orbit the jitter
            // moved the sample a third of a DEM texel — 100-300 m of height on a slope.
#ifdef TD_STREAM
            float cH = tHit > 0.0 ? terrainHeightAtUV(earthElevTex, earthSpecTex, uvTaa0, 0.0) : 0.0;   // (the limit is the DEM's)
#else
            float cH = tHit > 0.0 ? (taaUnj ? terrainHeightAtUV(earthElevTex, earthSpecTex, uvTaa0, 0.0) : terrainH0) : 0.0;
#endif
            float cTerrK = cityTerrainLimit(earthElevTex, uvTaa0, cH, smoothstep(0.004, 0.12, cityLum));
            cityLights *= cTerrK;
            cityLum    *= cTerrK;
        }
#ifdef SKY_IMAGERY
        float cityMapLum = cityLum;     // (the map's: what the layout of ours is drawn with, stOld of it)
        cityLum = mix(cityLum, max(stL.x, 0.1 * stL.y), stL.w);
#else
        float cityMapLum = cityLum;
#endif
        // Past the terrain-detail range there is no march (waterPx -1): the water map decides. Without it
        // the city pattern stopped on an arc around the observer and the far side showed the raw map's
        // 5-km texels (user snapshot 5, Tokyo from 527 km).
        bool  cityLand   = tHit > 0.0 || (tSeaLvl > 0.0 && (waterPx == 0
                         || (waterPx < 0 && textureLod(earthSpecTex, uvTaa0, 0.0).r <= 0.5)));
        // The NIGHT LIGHTS' land test, at the unjittered point like the pattern itself (issue_20261114_162442: city
        // lights on a coast flickered, ~7x the inland frame-to-frame change from orbit). The pixel's own sea / land
        // choice is made at the JITTERED sample (the march's waterPx, or the water map through textureGrad below), so a
        // light within half a pixel of the shore was drawn in the phases whose sample fell on land and replaced by the
        // sea in the others — and on a sea sample the resolve clips the history (sim time running) and caps a lone
        // bright sample (moving): the light blinked. cityLand0 is the lights' land at uvTaa0; a lit pixel there takes
        // the land path below whatever its sample hit, and a pixel whose unjittered point is water draws no lights.
#ifndef SKY_LITE   // (Planetarium: no TAA, and its SPIR-V budget)
        bool  cityLand0  = cityLand;
        bool  cityCoastK = false;   // lit city land at the unjittered point: never the sea branch
#endif
#ifdef SKY_TAA
        if (taaUnj && twilightFrac < 1.0 && cityLum > 1e-5 && tSeaLvl > 0.0) {
            if (waterPx >= 0) {   // no march (waterPx -1): cityLand is already the water map's test at uvTaa0
                // The march's own test (tdDemAt), only where the shore can lie between the two points: the water map's
                // signed shore distance within the coves' reach (tdShoreOffset, 1.6 x 700 m) + the jitter's offset + 1 km
                // of the field's own error. Farther out both points are on the same side and the march's decision stands:
                // run on every city pixel within ~15 km of water (or wherever a launch coast patch is loaded, which is
                // most of the US east coast) it cost +0.3 ms of the sky pass at Norfolk from 3 km. Not widened for a
                // storm surge's or a coast patch's moved shore: there a light more than ~2 km from the map's shore keeps
                // the jittered choice, as before.
                float sd0 = (textureLod(earthSpecTex, uvTaa0, 0.0).r - 0.5) * 2.0 * kShoreSdfMaxM;
                if (abs(sd0) < 1.6 * kTdShoreNoiseM + length(taaDn) + 1000.0) {
                    vec3  q0 = (tHit > 0.0 ? terrainQ : vec3(0.0, 0.0, obsEffH + 2.0) + tSeaLvl * dir) - taaDn;
                    float h0u, h3u;
                    tdSurfAt(earthElevTex, earthSpecTex, q0, enuX, enuY, enuZ, tdGeomLodM(tHit > 0.0 ? tHit : tSeaLvl, pixAngle), h0u, h3u);
                    cityLand0 = h3u > kTdWaterMark && !seaLevelDayDunk(h0u, h3u, q0, enuX, enuY, enuZ);
                }
            }
            cityCoastK = cityLand0;
        }
#endif
        // ── Solar PV parks (2026-10-02): the reflector targets of kind "solar" (fillSolarSites) ─────
        // Rows of glass over graded ground, at every distance (a park is a dark patch from orbit too). The
        // glass's specular lobe takes the Sun below and the Reflect beams in the ground-spot loop.
        float solarCov = 0.0, solarS2 = 1.5e-4, solarBlockK = 0.0, solarDiffK = 1.0, solarShade = 0.0, solarParkK = 0.0;
        vec3  solarN   = vec3(0.0, 0.0, 1.0);
        bool  solarBack = false;
        // A park's outline over a city (the city pattern's presence, cityLum after the terrain limit): its
        // panels go on the roofs (gCityPvK -> cityDayGrid) instead of in ground rows, block by block.
        float solarUrbanK = smoothstep(0.004, 0.02, cityLum) * (cloud.cityLightsStrength > 0.0 ? 1.0 : 0.0);
        float solarRoofK  = 0.0;
#if !defined(SKY_ENV) && !defined(SKY_LITE)   // the site list is in the MAIN observer's ENU frame
        if (cityLand && solarSiteCount > 0u) {
            vec3  sQ  = tHit > 0.0 ? terrainQ : vec3(0.0, 0.0, obsEffH + 2.0) + tSeaLvl * dir;
            float sT  = tHit > 0.0 ? tHit : tSeaLvl;
            vec3  sUp = normalize(hitPt);
            for (uint si = 0u; si < min(solarSiteCount, uint(SOLAR_SITE_MAX)); ++si) {
                float bK, pK, rK, shK, s2i;
                vec3  ni;
                float c = solarSiteAt(solarSites[si], sQ, dir, sUp, sunDir, pixAngle, sT, solarUrbanK,
                                      bK, pK, rK, shK, ni, s2i);
                solarParkK = max(solarParkK, pK);
                solarRoofK = max(solarRoofK, rK);
                if (bK > solarBlockK) {
                    solarCov = c; solarBlockK = bK; solarN = ni; solarS2 = s2i; solarShade = shK;
                }
            }
            solarBack = dot(-dir, solarN) <= 0.0;
            gCityPvK   = solarRoofK * solarUrbanK * 0.85;
            gCityPvCov = kCityPvMean * gCityPvK;   // the expectation, unless the city's day pattern resolves roofs
        }
#endif

        CityLayout cityL;
        bool  cityLOk    = false;
        bool  cityFar    = false;
        float cFoot      = 1e9;
        float cPixK      = 1.0;   // the pixel's angle along the view's ground direction, and across it, over the view's mean (cityRun)
        float cPixX      = 1.0;
        float cFootA     = 0.0;   // the footprint along the view, its slope not clamped (cityFootN)
        vec3  cQ         = vec3(0.0);
        // Low-preset procedural nighttime city lights run in the main view, Planetarium (SKY_LITE),
        // and sharp mirror reflections (SKY_REFL) — never falling back to blocky 5-km night-map squares.
        // Only cubemap probes (SKY_ENV without SKY_REFL) skip them; SKY_LITE / SKY_REFL run night-only
        // (skipping daytime cityDayAlbedo / cityDayFar to keep SKY_LITE well inside its SPIR-V budget).
#if !defined(SKY_ENV) || defined(SKY_REFL)
        {
#ifdef SKY_LITE
            bool cityRun = (twilightFrac < 1.0) && cityLand && cloud.cityLightsStrength > 0.0 && cityLum > 1e-5;
#elif defined(SKY_REFL)
            bool cityRun = (twilightFrac < 1.0) && (cityLand || cityCoastK) && cloud.cityLightsStrength > 0.0 && cityLum > 1e-5;
#else
            bool cityRun = (cityLand || cityCoastK) && cloud.cityLightsStrength > 0.0 && cityLum > 1e-5;
#endif
#ifndef SKY_LITE
            // Screen-space horizontal footprint of the actual rendered terrain surface (before cityRun branch so
            // derivatives stay in uniform Earth-hit control flow). On steep bilinear DEM slopes and procedural hills
            // where the 2-texel central-difference DEM normal averages opposite slopes toward flat (~0.01), cFootA
            // from terrainNormDem can be 3-10x too wide and stretch glitter/roads into vertical streaks
            // (issue_20261203_193906); min() with the measured quad step fixes those faces while staying immune to
            // silhouette depth jumps (where dFdx/dFdy are huge) and keeping flat grazing plains (Lille) steady.
            vec3 cQRaw  = tHit > 0.0 ? terrainQ : vec3(0.0, 0.0, obsEffH + 2.0) + max(tSeaLvl, 0.0) * dir;
            vec3 cUpRaw = normalize(hitPt);
            vec3 cDqX   = dFdx(cQRaw); cDqX -= cUpRaw * dot(cDqX, cUpRaw);
            vec3 cDqY   = dFdy(cQRaw); cDqY -= cUpRaw * dot(cDqY, cUpRaw);
            float cFootQuad = max(length(cDqX), length(cDqY))
                            / max(1.0, cloud.skyLodScreenH / max(cloud.skyScreenH, 1.0));
#endif
            if (cityRun) {
#ifdef SKY_REFL
                float cPixAng = starHdr1.x;
#else
                float cPixAng = pixAngle;
#endif
                float cT = tHit > 0.0 ? tHit : tSeaLvl;
#if !defined(SKY_ENV) && !defined(SKY_LITE)
                // Fine city lights: a wide view's pixels are smaller toward its rim (pixAngle is their mean), and points of one mean pixel
                // were 2-3 of the rim's. The flat picture's pixel at an angle t off the axis is cos(t)^2 wide outward and cos(t) sideways:
                // with one mean for both, the rim's points were dashes.
                {
                    vec3  ax = -vec3(pc.skyView[0][2], pc.skyView[1][2], pc.skyView[2][2]);
                    vec3  hn = normalize(hitPt);
                    vec3  uA = hn - dir * dot(hn, dir);
                    uA /= max(length(uA), 1e-4);
                    float ca = dot(dir, ax), pk = 2.0 * tan(0.5 * pc.fovYRad) / pc.fovYRad * ca * ca;
                    float ua = dot(uA, ax), xa = dot(cross(dir, uA), ax);
                    float fw = cloud.cityLightDetail * smoothstep(5.0, 10.0, cPixAng * cT);
                    cPixK = mix(1.0, min(1.0, pk / sqrt(ca * ca + ua * ua)), fw);
                    cPixX = mix(1.0, min(1.0, pk / sqrt(ca * ca + xa * xa)), fw);
                }
                cPixAng *= cPixK;
#endif
                cQ    = tHit > 0.0 ? terrainQ : vec3(0.0, 0.0, obsEffH + 2.0) + tSeaLvl * dir;
                cQ   -= taaDn * (1.0 - cloud.cityLightDetail * smoothstep(5.0, 10.0, cPixAng * cT));   // the pattern (layout, lamp lines, glitter) at the unjittered pixel (uvTaa0); the fine points, a footprint wide, at the sample itself
                // The slope that stretches the footprint: the shading normal close up, the sphere's from ~100-400 m
                // a pixel. Far out the shading normal is read at the jittered sample within a DEM texel, and the
                // footprint (which sizes the ~1-px glitter points) moved by tens of percent per frame: the lights'
                // edges blinked under the TAA (still views from orbit, user snapshots 33-34, 2026-10-04).
                float cCosS = abs(dot(dir, normalize(hitPt)));
                float cCos  = mix(abs(dot(dir, shadingN)), cCosS,
                                  smoothstep(100.0, 400.0, cPixAng * cT / max(cCosS, 0.2)));
                cFoot = cPixAng * cT / max(cCos, 0.2);
                // Along the view: the slope of the DEM's own normal (a hill facing the view is not stretched as the
                // sphere is), not clamped at 0.2. Not the shading normal: read at the jittered sample, its detail
                // octaves swung |cos| by tens of percent near grazing, and with it the footprint, the glitter's level
                // and every point's stretch — the points flickered as much as before (Lille shot 3, glitter only:
                // 1.8% of pixels past 8 levels with the shading normal, 0.05% with a smooth one).
#ifndef SKY_LITE
                float cCosD = (tHit > 0.0 && dot(terrainNormDem, terrainNormDem) > 0.5) ? abs(dot(dir, terrainNormDem)) : cCosS;
                cFootA = cPixAng * cT / max(cCosD, 0.01);
                if (tHit > 0.0) cFootA = min(cFootA, max(cFootQuad, cPixAng * cT));
#endif
                cityFar = cFoot >= cloud.cityLod.w;
#ifdef SKY_NO_PLANS
                cityFar = true;
#else
                // (Our own layout only where the real streets, or by day the pictures, have not arrived.)
                if (cFoot < cloud.cityLod.w && ((twilightFrac < 1.0 && stOld > 0.001) || (twilightFrac > 0.0 && imgA < 0.99))) {   // past it both patterns are uniform: orbit sees glitter (cityLightFar)
                    cityL   = cityLayout(cQ, enuX, enuY, enuZ, cityMapLum, cFoot < cloud.cityLod.y);
                    cityLOk = true;
#if !defined(SKY_ENV) && !defined(SKY_LITE)
                    float presence = smoothstep(0.002, 0.03, cityMapLum) * cloud.cityLightsStrength * (1.0 - imgA);
                    // The city's base is the map's BRIGHTNESS, not its hue: its 5-km texels take the sea's blue
                    // along a coast and the fields' green inland, and every roof and street inherited it (user
                    // snapshot 6, a blue Tokyo). Faded with the pattern, so the unresolved hue is unchanged.
                    float cFade = 1.0 - smoothstep(0.5 * cloud.cityLod.w, 0.95 * cloud.cityLod.w, cFoot);
                    float dLum  = dot(dayColor, vec3(0.2126, 0.7152, 0.0722));
                    dayColor = mix(dayColor, dLum * vec3(1.03, 1.0, 0.95), 0.85 * presence * cFade);
                    dayColor *= mix(vec3(1.0), clamp(cityDayAlbedo(cityL, cFoot, 0.85 * cFade), vec3(0.0), vec3(4.0)), presence);
#endif
                }
#if !defined(SKY_ENV) && !defined(SKY_LITE)
                // Review 7: past the layout, the far day pattern (to a ~4-km footprint: from LEO too).
                if (cFoot > 80.0 && cFoot < 4000.0 && imgA < 0.99) {
                    float presence = smoothstep(0.002, 0.03, cityMapLum) * cloud.cityLightsStrength * (1.0 - imgA);
                    float wFar = smoothstep(80.0, 200.0, cFoot) * (1.0 - smoothstep(2000.0, 4000.0, cFoot));
                    float dLum = dot(dayColor, vec3(0.2126, 0.7152, 0.0722));
                    dayColor = mix(dayColor, dLum * vec3(1.03, 1.0, 0.95), 0.6 * presence * wFar);
                    dayColor *= mix(vec3(1.0), cityDayFar(cQ, enuX, enuY, enuZ, cFoot, cityMapLum, 0.6), presence * wFar);
                }
#endif
#endif
            }
        }
#endif

        float farmWet = 0.0;   // flooded paddies' open water (review 8): a sky reflection + sun glint below
        // ── Farmland (rural, where the day map is cultivated: not forest, desert, snow, steep, city) ──
#if !defined(SKY_ENV) && !defined(SKY_LITE) && !defined(SKY_NO_PLANS)   // tdEnabled() is false there: no farms, roof PV or beaches
        if (cityLand && cloud.cityLightsStrength > 0.0 && tdEnabled() && imgA < 0.99) {
            float fT    = tHit > 0.0 ? tHit : tSeaLvl;
            float fFoot = pixAngle * fT / max(abs(dot(dir, shadingN)), 0.2);
            // Review 8: the range is a setting ("Ground pattern range (m/px)", groundPatternFootM, 400 as before).
            float gpR = max(cloud.groundPatternFootM, 100.0);
            if (fFoot < gpR) {
                vec3  dm    = textureLod(earthDayTex, uvSurf, 1.0).rgb;
                float lumD  = dot(dm, vec3(0.2126, 0.7152, 0.0722));
                float vegD  = (dm.g - dm.r) / (dm.g + dm.r + 1e-3);
                float mxD   = max(dm.r, max(dm.g, dm.b));
                float satD  = (mxD - min(dm.r, min(dm.g, dm.b))) / max(mxD, 1e-3);
                float forest = 1.0 - smoothstep(0.03, 0.055, lumD);        // dark green = forest
                float desert = smoothstep(0.22, 0.34, lumD) * (1.0 - smoothstep(-0.02, 0.06, vegD));
                float snowD  = smoothstep(0.40, 0.62, lumD) * (1.0 - smoothstep(0.10, 0.28, satD));
                float flatG  = smoothstep(0.93, 0.98, dot(shadingN, normalize(hitPt)));
                float cityP  = smoothstep(0.002, 0.03, cityLum);   // the city's own presence: they cross-fade
                float high   = 1.0 - smoothstep(2500.0, 3500.0, tHit > 0.0 ? terrainH0 : 0.0);
                // Not near water: the 5-km day map blends the sea's blue into coastal land (a flat shelf at
                // Big Sur drew lavender fields) — keep ~0.5 km back from the shore and off water-tinted texels.
                float shoreD = -(textureLod(earthSpecTex, uvSurf, 0.0).r - 0.5) * 2.0 * kShoreSdfMaxM;
                float bluish = smoothstep(0.0, 0.04, dm.b - max(dm.r, dm.g));
                // Settled land only: farms go with towns. The night map's lights averaged over ~160 km
                // (mip 5; its blue base removed) are 0.005-0.05 across the farm belts (Iowa, Punjab, France,
                // Ukraine, the pampas) and 0 over the outback, the Amazon and the Congo, which the colour
                // test alone drew as fields (user review, 2026-09-29).
                vec3  nSet   = max(textureLod(earthNightTex, uvSurf, 5.0).rgb - vec3(0.006, 0.006, 0.0132), vec3(0.0));
                float settled = smoothstep(0.0015, 0.008, dot(nSet, vec3(0.2126, 0.7152, 0.0722)));
                float farm   = (1.0 - forest) * (1.0 - 0.8 * desert) * (1.0 - snowD) * flatG * (1.0 - cityP) * high
                             * smoothstep(300.0, 800.0, shoreD) * (1.0 - bluish) * settled;
                if (farm > 0.01) {
                    vec3  fQ    = tHit > 0.0 ? terrainQ : vec3(0.0, 0.0, obsEffH + 2.0) + tSeaLvl * dir;
                    float green = smoothstep(-0.02, 0.12, vegD);
                    float dry   = smoothstep(0.1, 0.25, lumD) * (1.0 - green);
                    float fWet;
                    vec3  fr = farmDayAlbedo(fQ, enuX, enuY, enuZ, uvSurf.x * 360.0 - 180.0, 90.0 - uvSurf.y * 180.0,
                                             green, dry, fFoot, fWet);
                    float tFade = 1.0 - smoothstep(0.55 * gpR, 0.9 * gpR, fFoot);
                    float fW    = farm * tFade * cloud.cityLightsStrength * (1.0 - solarParkK) * (1.0 - padG.excl) * (1.0 - imgA);
                    dayColor *= mix(vec3(1.0), clamp(fr, vec3(0.0), vec3(4.0)), fW);
                    farmWet = fWet * fW;
                }
            }
        }

        // Rooftop PV (cityDayGrid wrote gCityPvCov): dark glass on the roofs, tilted ~15 deg toward the
        // equator, each roof +-8 deg its own way (roofs face every way; unresolved, a broad lobe). It joins
        // the park's glass for the sky reflection, the Sun's glint and the beams' glint.
        if (gCityPvK > 0.0 && gCityPvCov > 1e-4) {
            vec3  sUpR  = normalize(hitPt);
            vec3  upE   = enuX * sUpR.x + enuY * sUpR.y + enuZ * sUpR.z;               // ECEF
            vec3  nthE  = normalize(vec3(0.0, 0.0, 1.0) - upE * upE.z);
            vec3  nth   = vec3(dot(nthE, enuX), dot(nthE, enuY), dot(nthE, enuZ));      // observer ENU
            vec3  eqD   = upE.z >= 0.0 ? -nth : nth;
            vec3  eastR = cross(nth, sUpR);
            vec3  nR    = normalize(sUpR + 0.27 * eqD + 0.14 * gCityPvRes * (gCityPvJit.x * eastR + gCityPvJit.y * nth));
            float covR  = gCityPvCov * (1.0 - solarBlockK);
            float lum0  = max(dot(dayColor, vec3(0.2126, 0.7152, 0.0722)), 0.01);
            dayColor    = mix(dayColor, vec3(0.018, 0.022, 0.036), covR);
            solarDiffK  = clamp(dot(dayColor, vec3(0.2126, 0.7152, 0.0722)) / lum0, 0.0, 1.0);
            if (covR > solarCov) {
                solarN = nR; solarBack = dot(-dir, nR) <= 0.0;
                solarS2 = 2e-4 + 0.03 * (1.0 - gCityPvRes);
            }
            solarCov = max(solarCov, covR);
        }
#endif
        // Solar PV parks (above, before the farms, which give way to them): dark glass over graded ground.
        if (solarBlockK > 0.0) {
            // Cells under AR glass from the front; from behind, the white backsheets, rails and frames.
            vec3  kPanel = solarBack ? vec3(0.16, 0.16, 0.165) : vec3(0.018, 0.022, 0.036);
            float lum0 = max(dot(dayColor, vec3(0.2126, 0.7152, 0.0722)), 0.01);
            dayColor   = mix(dayColor, dayColor * vec3(0.88, 0.87, 0.85) * (1.0 - 0.75 * solarShade), solarBlockK);
            dayColor   = mix(dayColor, kPanel, solarCov);
            solarDiffK *= clamp(dot(dayColor, vec3(0.2126, 0.7152, 0.0722)) / lum0, 0.0, 1.0);
        }
#if !defined(SKY_ENV) && !defined(SKY_LITE)
        // Launch pads (padGroundAt, above): their ground over the day map, and the tower's / mount's shadows.
        // Only on dry ground: not on water, and not on land at the sea's level either (marsh and sand bars, which the
        // 5-km day map paints as water: a road or a landing zone drawn there crossed a lagoon). The pad itself is
        // graded above it (terrain_detail.glsl tdPadFlat).
        if (!(tHit > 0.0 && terrainH0 > 0.5)) { padG.alb.a = 0.0; padG.glow = vec3(0.0); padG.pool = 0.0; padG.shadow = 0.0; }
        if (padG.alb.a > 0.0)
            dayColor = mix(dayColor, padG.alb.rgb, padG.alb.a);
        dayColor *= 1.0 - 0.7 * padG.shadow;
#endif

        // ── Beaches: sand on low, gentle shores (beachAt) — dry sand, wet near the water ─────────
#if !defined(SKY_ENV) && !defined(SKY_LITE)
        if (cityLand && cloud.terrainMaterialStrength > 0.0 && tdEnabled()) {
            float bT    = tHit > 0.0 ? tHit : tSeaLvl;
            float bFoot = pixAngle * bT / max(abs(dot(dir, shadingN)), 0.2);
            if (bFoot < 350.0) {
                vec3  bQ = tHit > 0.0 ? terrainQ : vec3(0.0, 0.0, obsEffH + 2.0) + tSeaLvl * dir;
                float dLand;
                float bw = beachAt(bQ, enuX, enuY, enuZ, uvSurf, tHit > 0.0 ? terrainH0 : 0.0,
                                   dot(shadingN, normalize(hitPt)), dLand);
                bw *= 1.0 - padG.core;   // not on a launch pad's graded ground
                if (bw > 0.0) {
                    vec3 sand = mix(vec3(0.21, 0.18, 0.13), vec3(0.43, 0.37, 0.26), smoothstep(4.0, 25.0, dLand));
                    // Waterline coverage (2026-09-30): the other half of the ocean side's blend — the pixel the
                    // line crosses is partly water (a dark albedo stands in for it).
                    sand = mix(sand, vec3(0.02, 0.045, 0.07), 0.5 * (1.0 - smoothstep(0.0, bFoot, dLand)));
                    dayColor = mix(dayColor, sand, bw * cloud.terrainMaterialStrength * (1.0 - smoothstep(200.0, 350.0, bFoot)) * (1.0 - imgK));
                }
            }
        }
#endif

        // ── Procedural terrain material (terrain_detail.glsl, 2026-09-25) ──────────
        // The day map is ~4.9 km/texel: from the ground it is one flat colour per hillside. The
        // day map stays the authority on WHAT the ground is (its colour is the biome, its white is
        // snow); this adds what it cannot resolve: a world-fixed mottle (tdMicro), rock on steep
        // faces (dark rock where the map says snow), snow shed from steep faces with a noisy edge,
        // and crevice darkening from the detail height. All of it fades out as the pixel footprint
        // passes ~60-400 m, so from orbit the day map is untouched. terrainMaterialStrength 0 = the
        // day map alone. (A latitude snowline was tried first: it painted the Tibetan plateau white.)
        float terrainAO = 1.0;
        float terrainMatSteep = 0.0, terrainMatSnow = 0.0;
#ifndef SKY_LITE   // no terrain hits there
        if (tHit > 0.0 && cloud.terrainMaterialStrength > 0.0) {
            float foot = pixAngle * tHit;
            float ms   = cloud.terrainMaterialStrength * (1.0 - smoothstep(60.0, 400.0, foot));
            if (ms > 0.0) {
                vec3  nE   = terrainNorm.x * enuX + terrainNorm.y * enuY + terrainNorm.z * enuZ;
                float nUp  = dot(nE, terrainUpE);
                float dn   = terrainDet.amp > 1.0 ? clamp(terrainDet.h / terrainDet.amp, -1.0, 1.0) : 0.0;
                float m    = tdMicro(terrainQ, enuX, enuY, enuZ, foot);
                vec3  day  = dayColor;
                float lum  = dot(day, vec3(0.2126, 0.7152, 0.0722));
                float mx   = max(day.r, max(day.g, day.b));
                float sat  = (mx - min(day.r, min(day.g, day.b))) / max(mx, 1e-3);
                float snowMap = smoothstep(0.40, 0.62, lum) * (1.0 - smoothstep(0.10, 0.28, sat));
                terrainMatSteep = smoothstep(0.30, 0.62, 1.0 - nUp + 0.10 * m);
                vec3  rockBare = mix(vec3(lum), day, 0.35) * (0.72 + 0.18 * m);
                vec3  rock     = mix(rockBare, vec3(0.20, 0.19, 0.17) * (0.85 + 0.25 * m), snowMap);
                vec3  alb      = day * (1.0 + 0.32 * m) * (1.0 + 0.12 * dn);
                vec3  albImg   = alb;   // a satellite's picture has its own rock and snow: the mottle alone
                alb = mix(alb, rock, terrainMatSteep * 0.85);
                terrainMatSnow = snowMap * (1.0 - smoothstep(0.22, 0.48, 1.0 - nUp + 0.12 * m - 0.06 * dn));
                alb = mix(alb, vec3(0.80, 0.82, 0.86) * (0.96 + 0.06 * m), terrainMatSnow);
                dayColor  = mix(dayColor, mix(alb, albImg, imgA), ms);
                terrainAO = mix(1.0, 0.68 + 0.32 * smoothstep(-0.9, 0.6, dn), ms * terrainDet.rough);
            }
        }
#endif
        // Close-up material textures (terrain v2 P3, computed with the shading normal above).
        if (tmFade > 0.0) {
            dayColor  *= mix(vec3(1.0), clamp(tmRatio, vec3(0.0), vec3(3.0)), tmFade);
            terrainAO *= mix(1.0, tmAO, tmFade);
        }
#endif // !SKY_OCEAN_ONLY

        // ── The Sun's shadow line at this hit point, and the colour of the light on it ────────
        // Two things come out of this block, and they are one geometric fact seen twice:
        //
        //   1. `sunDiscVis`: does the Sun's DISC clear this point's OWN horizon? An elevated point
        //      sees further over the Earth's curve, so its horizon is DIPPED by
        //      sin(dip) = sqrt(1 - (R/|hitPt|)^2) — 0.96 degrees at 900 m. The code below always
        //      had this test (the raySphere against R_EARTH) but used it only to CHOOSE A TINT, so
        //      ground that cannot see the Sun at all still received 17% of full direct sunlight
        //      (dayFrac at Sun -0.96 degrees) in WHITE, because the tint fell back to vec3(1.0)
        //      inside the shadow. Measured at the twilight-terrain view (harness tw_terms_fixed,
        //      2026-09-25): the shadowed ground's tDirectSun was (6.0, 6.2, 6.0)e-3 — dead neutral,
        //      and 4x the whole sky ambient (1.4e-3) — a flat grey slab whose edge was exactly the
        //      shadow line, so it appeared to CHASE the red-lit slopes above it as the Sun moved.
        //      0.0046 is sin(0.27 deg), the Sun's own angular radius, so that soft edge is the
        //      physical width of the solar limb crossing the terrain's horizon.
        //   2. `sunSpecTint`: the hue of the light arriving along the Sun's direction, with that
        //      direction clamped to (never below) the same local horizon. Below the shadow line the
        //      ground therefore gets the deep sunset red that grazes the horizon toward the Sun's
        //      azimuth instead of a WHITE fallback, so the tint is continuous ACROSS the line:
        //      warm alpenglow on the slopes above it, its dimmed continuation below, no colour
        //      cliff between them.
        // Where the Sun IS up nothing changes: sunDiscVis is 1, the tint is the same computation
        // from the true sunDir, and tDirectSun's 0.05 sunLit floor and 0.15 terrain-shadow floor
        // (both there for faces turned from a DAYTIME Sun) keep applying.
        vec3  hitUp    = normalize(hitPt);
        float dipCos   = R_EARTH / length(hitPt);
        float dipSin   = sqrt(max(0.0, 1.0 - dipCos * dipCos)); // sin of the horizon dip at this altitude
        float sunDiscVis = smoothstep(-dipSin - 0.0046, -dipSin + 0.0046, geoSunDot);
        // The Moon's shadow in a solar eclipse (2026-10-03): it reached only the sea (directSun), so the land
        // stayed in full sunlight at totality.
        sunDiscVis *= moonSunVisible(hitPt, sunDir);
        vec3  sunDirLocal = (geoSunDot > -dipSin) ? sunDir : normalize(sunDir - hitUp * geoSunDot);
        vec3 sunSpecTint = vec3(1.0);
        float sunTransMax = 1.0;   // review 22: the normalisation sunSpecTint dropped (the Sun glint needs the real light)
        {
            vec2 tSAT = raySphere(hitPt, sunDirLocal, R_ATMOS);
            if (tSAT.y > 0.0) {
                // (With the sky's multiple scattering: the exact path + ozone, the sky's own Sun. 2026-10-26.)
                vec2 sODT    = skyMsOn ? vec2(0.0) : optDepth(hitPt, sunDirLocal, tSAT.y);
                vec3 attnT   = exp(-(skyMsOn ? sunPathTauExact(hitPt, sunDirLocal, BETA_R, BETA_M)
                                            : BETA_R * sODT.x + BETA_M * 1.1 * sODT.y));
                float maxAttn = max(max(attnT.r, attnT.g), max(attnT.b, 0.001));
                sunSpecTint  = attnT / maxAttn;  // hue-normalized: max channel → 1.0
                sunTransMax  = maxAttn;
            }
        }
#if !defined(SKY_LITE) && !defined(SKY_ENV) && !defined(SKY_NO_CLOUDS)
        // Wildfire smoke between this point and the Sun (2026-10-23): dims and reddens its direct light, land and sea.
        // (not at night: 1 ms from orbit; not under full cloud shadow: every use of sunSpecTint is x cloudShadowT)
        if ((smokeCount(selCount) > 0u || selList[kSkySmokePallBase].c.x > 0.5) && cloudShadowT > 1e-4 &&
            dot(hitPt, sunDirLocal) > -0.05 * length(hitPt)) {
            vec3 smT = smokeSunTransmit(hitPt - obsPos, sunDirLocal, dot(normalize(hitPt), sunDirLocal));
            sunSpecTint *= smT;
        }
#endif

        // ── Sky ambient at terrain hit ─────────────────────────────────────────
        // 4-step zenith integration gives the scattered sky color illuminating terrain
        // faces: blue during day, warm-orange during twilight. Mirrors the cloud skyAmbientBase.
        vec3 skyAmbientTerrain = vec3(0.0);
        // Its gate: the zenith integral below had no twilight of its own worth the name (one column, single scattering), so
        // it faded out with civil twilight. The sky's table has it (skyAmbGate 1 there).
        float skyAmbGate = twilightFrac;
#ifdef SKY_SUN_SHADOW
        // With the sky's multiple scattering (2026-10-26, cv2.amb.w): the sky's light on a horizontal face, the cosine-weighted
        // mean radiance of the whole upper hemisphere, single + multiple scattering + ozone (cloud_v2_sunlut.comp pass 2,
        // cv2GroundSkyAt): the sky the eye sees. The zenith alone was ~2.5x too blue by day (B/R 4.9 vs 3.4 at a 60-deg Sun:
        // the horizon is whiter), olive-grey at twilight where the sky is blue-violet, and cut by a gate at -6 deg.
        // Its level: every use takes x 0.4 x "Terrain sky light" (8 by default) = 3.2, so x 1 / 3.2 here puts the default on the
        // physical irradiance (albedo x that mean, the sky's units) — which the old zenith x 3.2 matched within ~4% at a
        // 60-deg Sun (harness_runs/ms/gs1c): the day's look is kept, the colour and the twilight are the sky's.
        if (skyMsOn) {
            skyAmbientTerrain = cv2GroundSkyAt(geoSunDot, max(length(hitPt) - R_EARTH, 0.0)) * (1.0 / 3.2);
            // Under cloud (2026-10-26, cv2.gnd.x; cloud_lightning.glsl cv2VtAt, the cloud's vertical optical depth over this
            // point): the sky's light comes through it by the cloud's diffuse transmission, 1 / (1 + 0.11 tau) (conservative
            // two-stream, g 0.85: the clouds' own ambient), and the Sun's light that the cloud scattered down joins it: its
            // total transmission (1/2 + 3/4 mu) / (1 + 0.11 tau) (Eddington) less the direct beam, which the direct term already
            // carries (cloudShadowT), in the direct term's units (1.5 mu, its colour). Before, the ground under an overcast took
            // the CLEAR sky's light, blue and undimmed, with the direct Sun shadowed: a blue, bright shadow. Now it is grey,
            // ~20-30% of the sunlit ground under a thick deck.
            // (The map holds the means over each cell's columns: under scattered cumulus most columns are clear.)
            if (cv2.gnd.x > 0.5) {
                vec3 vt = cv2VtAt(enuX * hitPt.x + enuY * hitPt.y + enuZ * hitPt.z);
#ifdef SKY_SENSOR
                const float kGndSunK = 1.0;   // Lambert, as the sensor's direct term (below)
#else
                const float kGndSunK = 1.5;
#endif
                skyAmbientTerrain = skyAmbientTerrain * vt.x
                                  + sunSpecTint * (kGndSunK * max(geoSunDot, 0.0) * vt.y * sunDiscVis / 3.2);
            }
            if (cloud.moonMisc.y > 0.5) skyAmbientTerrain *= eclipseSkyLight(hitPt * 1e-3, sunDir, length(hitPt) - R_EARTH);
            skyAmbGate = 1.0;
        } else
#endif
#ifdef SKY_LITE
        // Planetarium (2026-11-21): the same table's sea-level row (cloud_lightning.glsl cv2GroundSkyAt at h = 0: its
        // Earth is flat), in place of the zenith integral below, which had no twilight and no ozone.
        {
            float x  = clamp((0.5 + 0.5 * sign(geoSunDot) * pow(abs(geoSunDot), 1.0 / 3.0)) * 64.0 - 0.125, 0.0, 63.0);
            int   i0 = int(x);
            skyAmbientTerrain = mix(cv2GroundSky[i0].rgb, cv2GroundSky[min(i0 + 1, 63)].rgb, x - float(i0)) * (1.0 / 3.2);
            if (cloud.moonMisc.y > 0.5) skyAmbientTerrain *= eclipseSkyLight(hitPt * 1e-3, sunDir, length(hitPt) - R_EARTH);
            skyAmbGate = 1.0;
        }
#else
#ifdef SKY_REFL
        if (skyMsOn) {
            float x  = clamp((0.5 + 0.5 * sign(geoSunDot) * pow(abs(geoSunDot), 1.0 / 3.0)) * 64.0 - 0.125, 0.0, 63.0);
            int   i0 = int(x);
            skyAmbientTerrain = mix(cv2GroundSky[i0].rgb, cv2GroundSky[min(i0 + 1, 63)].rgb, x - float(i0)) * (1.0 / 3.2);
            if (cloud.moonMisc.y > 0.5) skyAmbientTerrain *= eclipseSkyLight(hitPt * 1e-3, sunDir, length(hitPt) - R_EARTH);
            skyAmbGate = 1.0;
        } else
#endif
        {
            vec3  zenT = normalize(hitPt);  // terrain zenith (radially outward)
            vec2  tSAT = raySphere(hitPt, zenT, R_ATMOS);
            if (tSAT.y > 0.0) {
#ifdef SKY_LITE
                const int N_ZT = 2;   // Planetarium-tier: halve the optDepth zenith integration
#else
                const int N_ZT = 4;
#endif
                float zSegT    = tSAT.y / float(N_ZT);
                float cosAT    = dot(zenT, sunDir);
                float pR_upT   = 0.75 * (1.0 + cosAT * cosAT);
                float pM_upT   = phaseM(cosAT);
                float odR_zt = 0.0, odM_zt = 0.0;
                float skyAmbTM = 0.0;
                vec2  shT = earthShadowSpan(hitPt, zenT, sunDir);
                for (int zi = 0; zi < N_ZT; ++zi) {
                    vec3  sp = hitPt + zenT * ((float(zi) + 0.5) * zSegT);
                    float h  = max(0.0, length(sp) - R_EARTH);
                    float dR = exp(-h / H_R) * zSegT;
                    float dM = exp(-h / H_M) * zSegT;
                    odR_zt += dR;  odM_zt += dM;
                    // The step's sunlit share (earthShadowLit; the midpoint test drew contour lines on the ground).
                    vec2 lit = earthShadowLit(shT, float(zi) * zSegT, float(zi + 1) * zSegT);
                    if (lit.x <= 0.0) continue;
                    if (lit.x < 1.0) {
                        sp = hitPt + zenT * lit.y;
                        float hl = max(0.0, length(sp) - R_EARTH);
                        dR = exp(-hl / H_R) * zSegT * lit.x; dM = exp(-hl / H_M) * zSegT * lit.x;
                    }
                    vec2 tSun = raySphere(sp, sunDir, R_ATMOS);
                    vec2 sunOD = (tSun.y > 0.0) ? optDepth(sp, sunDir, tSun.y) : vec2(0.0);
                    vec3 tau      = BETA_R * (odR_zt + sunOD.x) + BETA_M * 1.1 * (odM_zt + sunOD.y);
                    vec3 attnStep = exp(-tau);
                    skyAmbientTerrain += attnStep * dR;
                    skyAmbTM         += dot(attnStep, vec3(1.0 / 3.0)) * dM;
                }
                skyAmbientTerrain = SUN_INTENSITY * (pR_upT * BETA_R * skyAmbientTerrain
                                                   + vec3(pM_upT * BETA_M * skyAmbTM));
                // A solar eclipse: the sky light over THIS point, from the sunlit air around it (2026-10-03).
                if (cloud.moonMisc.y > 0.5) skyAmbientTerrain *= eclipseSkyLight(hitPt * 1e-3, sunDir, length(hitPt) - R_EARTH);
            }
        }
#endif

#ifdef SKY_OCEAN_ONLY
        vec3 surfColor = vec3(0.0);
#else
        // ── Moonlight at terrain hit ────────────────────────────────────────────
        // Mirrors the sun's own direct-light pattern above (shadingN·dir Lambertian +
        // geographic horizon gate) rather than cloud_march.comp's self-shadow/phase model —
        // terrain has no volumetric self-occlusion to model, so the sun scaffolding already
        // in this block is the closer fit. cloud.moonGain is shared with cloud_march.comp's
        // moonContrib so terrain and moonlit clouds stay calibrated to the same brightness.
        NK_DECL(nkT)   // the Moon (+ the supernova)
        vec3  moonDir3t        = normalize(NK(nkT).xyz);
        float moonDot          = dot(shadingN, moonDir3t);
        float geoMoonDot       = dot(normalize(hitPt), moonDir3t);
        float moonHorizonGate  = smoothstep(-0.03, 0.02, geoMoonDot);
        float moonLitTerrain   = max(0.0, moonDot) * moonHorizonGate * NK(nkT).w;
#ifdef SKY_SENSOR
        float terrMoonGain     = gSensorLive ? kSensorMoonFlux : cloud.moonGain;
        float terrNightSkyF    = gSensorLive ? 0.003 : cloud.terrainErosion.z;
        if (gSensorLive) skyAmbientTerrain *= 0.25;
#else
        float terrMoonGain     = cloud.moonGain;
        float terrNightSkyF    = cloud.terrainErosion.z;
#endif
        vec3  moonContribTerrain = dayColor * vec3(0.92, 0.95, 1.0) * NK_TINT * moonLitTerrain * terrMoonGain;
#if !defined(SKY_ENV) && !defined(SKY_LITE)
        // The clouds' shadow on moonlit ground (2026-11-23, nightvol): by night the transmittance volume holds the night key's
        // light and cloud_march.comp writes ITS shadow to the ground's channel (cloudShadowT), only where the Sun is down.
        if (cv2.stvKey.w > 0.5) moonContribTerrain *= cloudShadowT;
#endif

        // Aurora ground glow removed 2026-09-30 (the user: "looks green and bad"). A real aurora's light on the
        // ground is ~a full Moon at most and colourless to the eye; the sky's own light already reaches the ground
        // through the sky ambient. Kept as a zero term so the debug view (15) and the sum below stay valid.
        vec3  auroraContribTerrain = vec3(0.0);

        // cloudShadowT gates only the direct-sun term (real cloud shadows block the sun, not the
        // diffuse skylight) — skyAmbientTerrain stays outside it, same split the ocean branch
        // below already uses (directSun on the sun specular/diffuse terms, plain dayFrac on the
        // sky reflection). Previously this term used dayFrac alone with no cloud-shadow factor at
        // all, so cloud shadows never appeared on land — only on the ocean/sea-level branch, which
        // is the only place `directSun` (dayFrac * cloudShadowT) was actually consumed.
        // Terrain sun shadow (terrain_detail.glsl terrainSunShadow): a soft march toward the Sun over
        // DEM + detail. Only where the Sun is up at this point and the face can see it.
        float terrainShadow = 1.0;
#if !defined(SKY_LITE) && !defined(SKY_ENV)
        // (Not where the clouds' shadow already takes the direct sun: every use of terrainShadow below is x cloudShadowT,
        // so under ~0.1% of it the march changes the pixel by under a thousandth of the sunlit ground's light. Under an
        // overcast the shadow march was ~2 ms of the sky pass for nothing, 2026-10-24.)
        if (tHit > 0.0 && cloud.terrainShadowStrength > 0.0 && dayFrac > 0.0 && sunDot > -0.05 && cloudShadowT > 1e-3) {
            // The depth pass's shadow (scene_depth.comp .g, 2026-10-25): the half-res texels round this pixel whose surface
            // is this pixel's (within 2% + 5 m), bilinear. Where none is (a silhouette, a mesh, not computed), the march.
            float sh = -1.0;
#ifdef SKY_SENSOR
            if ((cloud.dbgDisableMask & 1024u) == 0u && !gSensorLive) {
#else
            if ((cloud.dbgDisableMask & 1024u) == 0u) {
#endif
                ivec2 ds = textureSize(sceneDepthTex, 0);
                vec2  hp = gl_FragCoord.xy / vec2(cloud.skyScreenW, cloud.skyScreenH) * vec2(ds) - 0.5;
                ivec2 i0 = ivec2(floor(hp));
                vec2  fr = hp - vec2(i0);
                float sw = 0.0, ss = 0.0;
                for (int k = 0; k < 4; ++k) {
                    ivec2 o = ivec2(k & 1, k >> 1);
                    vec2  dk = texelFetch(sceneDepthTex, clamp(i0 + o, ivec2(0), ds - 1), 0).rg;
                    float w  = (o.x == 1 ? fr.x : 1.0 - fr.x) * (o.y == 1 ? fr.y : 1.0 - fr.y) + 1e-3;
                    float shVal = dk.g < 0.0 ? (-dk.g - 1.0) : dk.g;
                    if (shVal <= 1.5 && abs(dk.r - tHit) < 0.02 * tHit + 5.0) { ss += w * shVal; sw += w; }
                }
                if (sw > 0.2) sh = ss / sw;
            }
            if (sh < 0.0)
                sh = terrainSunShadow(earthElevTex, earthSpecTex, terrainQ, terrainNorm, sunDir, enuX, enuY, enuZ,
                                      tdGeomLodM(tHit, pixAngle), terrainH0 + terrainDet.hC3);
            terrainShadow = mix(1.0, sh, cloud.terrainShadowStrength);
        }
#endif
        // Direct sun: 1.5x Lambert with a 0.05 floor. The floor used to be a hard clamp; with the
        // detail normals turning many small facets away from a low Sun its kink drew hard contour
        // rims around every one, so it is now reached smoothly (unchanged above sunDot*1.5 = 0.2).
#ifdef SKY_SENSOR
        // The sensor's ground is Lambert's (2026-12-13, issue_20261213_014255): a white diffuser is cos(Sun) in u, and the
        // eye's 1.5 x (a look, capped at 1) made the sunlit ground 1.5 x too bright at a 35-degree Sun (the floor keeps its
        // shape, / 1.5).
        float sunLit = clamp(sunDot, 0.0, 1.0) + (0.05 / 1.5) * (1.0 - smoothstep(0.0, 0.2, sunDot * 1.5));
#else
        float sunLit = clamp(sunDot * 1.5, 0.0, 1.0) + 0.05 * (1.0 - smoothstep(0.0, 0.2, sunDot * 1.5));
#endif
        // Ground bounce (procedural material only, terrainMaterialStrength): light reflected off the
        // sunlit ground around a face, proportional to that ground's own albedo — the day map's
        // luminance here — and the Sun's height over the local horizon. Snow reflects ~0.8 and lit
        // it strongly: without this a snowfield's faces turned from a low Sun went near-black
        // (harness flight into a glacier); forest (~0.1) barely changes.
        // Land past the terrain march's range takes it too (2026-10-21, issue 20261021_002345): it is the albedo's
        // light, not the relief's, and on terrain hits alone it drew the march's range ("Terrain fade end") from
        // orbit as a brighter disc round the nadir over snow and ice (~+15% at a 33-degree Sun).
        float bounceK = 0.0;
        if ((tHit > 0.0 || (cityLand && tdEnabled())) && cloud.terrainMaterialStrength > 0.0)
            bounceK = 0.3 * cloud.terrainMaterialStrength * dot(dayColor, vec3(0.2126, 0.7152, 0.0722))
                    * max(dot(normalize(hitPt), sunDir), 0.0);
#ifdef SKY_SENSOR
        // The sensor's bounce: the share of the face's view that is ground (1 - its sky view), x that ground's albedo x
        // the Sun on it (in the direct term's units). Flat ground sees none; the eye's 0.3 lit every face.
        bounceK *= (0.5 - 0.5 * dot(shadingN, normalize(hitPt))) / 0.3;
#endif
        // The terrain's own albedo IS the surface all through twilight — dimmed and reddened by
        // the sky, never swapped out for another map — and the city-lights texture is only an
        // emissive ADD on top of it, faded in as the twilight closes (and back out above, the
        // same way). Deep night is therefore unchanged by design: albedo lit by nothing is
        // black, so only the lights and the Moon are left there (no terrain night ambient term —
        // decided in session 25), and the night detail texture stays the city layout at close
        // range, on top of black rather than under a grey wash.
        // Each contribution is named, so the harness debug channels below (`debugview terms`,
        // `direct`, `skyamb`, `night`, `moon`, `aurora`) can report which one actually lights a
        // pixel instead of leaving it to arithmetic on the beauty frame. Behaviour is unchanged:
        // the sum below is the same expression the unnamed version evaluated.
        // mix(0.15, 1, shadow): light bounced off the sunlit terrain around a shadowed face — without it terrain shadows went near-black.
        // * sunDiscVis: no direct sun reaches ground that cannot see the Sun's disc (see the tint
        // block above) — without it the 0.05 sunLit floor, the 0.15 terrain-shadow floor and
        // dayFrac's 1.5-degree soft gate lit the whole night side with a NEUTRAL wash 4x brighter
        // than the sky ambient. That was the grey slab of 2026-09-25.
        vec3 tDirectSun = dayColor * sunSpecTint * (sunLit * mix(0.15, 1.0, terrainShadow) + bounceK)
                        * cloudShadowT * dayFrac * sunDiscVis;
        // Sky view (terrain v2 P1): the share of the sky dome a face sees, 1 flat, 1/2 vertical. The
        // zenith integral above is the light of a horizontal face; x "Terrain sky light"
        // (cloud.terrainErosion.w) scales it toward the hemisphere's real irradiance — at 0.4 the
        // ground in cloud shadow was near-black by day.
        float skyView   = 0.5 + 0.5 * dot(shadingN, hitUp);
        vec3 tSkyAmb    = dayColor * skyAmbientTerrain * (0.4 * cloud.terrainErosion.w * skyView) * skyAmbGate;
        // City lights only (terrain v2 P1). The night map is a Black Marble composite with a BLUE
        // base under every texel (land sRGB ~(12,13,25), ocean ~(5,7,22)); x 0.12 that base out-shone
        // full-moon terrain, so the whole night ground was a flat blue 5 km texture. Subtracting the
        // base (linear 0.006, blue x 2.2) zeroes ~99% of texels and keeps ~all of the lights' energy
        // (measured on the map, 2026-09-29). A plain subtraction, no knee: it is linear above the
        // base, so subtracting after the texture filter is ~subtracting before it — a knee on the
        // filtered value drew every 5 km texel as a hard-edged square from orbit.
        // The procedural lights on the same layout (computed above, with the day albedo): the lamps'
        // heads and the glitter are emission; the lamps' POOLS light the ground's own albedo (the city
        // layout, the ground textures) and follow its shading normal (terrain relief, detail, micro bump).
        vec3 cityPool = vec3(0.0);
        if (twilightFrac < 1.0) {
#ifdef SKY_TAA
            if (!cityLand0) cityLights = vec3(0.0);   // water at the lights' (unjittered) point: none
#endif
            float cNUp = dot(shadingN, normalize(hitPt));
            // The procedural lights take the map's BRIGHTNESS only; their colour is the lamps'. The map's
            // blue base is not uniform, so its subtraction leaves pure-blue (or red) residue at a city's
            // faint fringe, and the fringe's sparse glitter multiplies each point ~25x: vivid blue and red
            // dots around every town from orbit (user review 2, snapshot 2).
#if !defined(SKY_ENV) || defined(SKY_REFL)
            if (cityLOk || cityFar || stOld < 1.0) {
#ifdef SKY_REFL
                float cPixAng = starHdr1.x;
#else
                float cPixAng = pixAngle * cPixX;
#endif
                gCityViewE = enuX * dir.x + enuY * dir.y + enuZ * dir.z;
                gCityFootX = cPixAng * (tHit > 0.0 ? tHit : tSeaLvl)
                           * max(1.0, cloud.skyLodScreenH / max(cloud.skyScreenH, 1.0));
                // The footprint ellipse's long axis (cityFootN): along the view's ground direction, an input pixel
                // where the pattern is jittered (|cos| < 0.2 on the sphere, as the SKY_TAA unjitter test), an output
                // one where it is not.
#ifndef SKY_LITE
                {
                    vec3  hu  = normalize(hitPt);
                    vec3  upE = enuX * hu.x + enuY * hu.y + enuZ * hu.z;
                    vec3  vh  = gCityViewE - upE * dot(gCityViewE, upE);
                    float lvh = length(vh);
                    gCityVA3  = lvh > 1e-5 ? vh / lvh : vec3(1.0, 0.0, 0.0);
                    gCityFootA = cFootA;
                    gCityUpK  = mix(max(1.0, cloud.skyLodScreenH / max(cloud.skyScreenH, 1.0)), 1.0,
                                    smoothstep(0.2, 0.3, abs(dot(dir, hu))));
                }
#endif
                cityLights = mix(cityLights, vec3(dot(cityLights, vec3(0.2126, 0.7152, 0.0722))), cloud.cityLightsStrength);
            }
            // Under cloud a lamp is no longer a point (2026-10-10): the pattern puts a cell's whole light in one
            // pixel (hundreds of times the map's value), so the composite's direct transmittance alone left crisp
            // glitter and road dots showing through a deck (user snapshot, Anchorage from 3 km). The light a cloud
            // passes is scattered: the points give way to the pattern's own local mean as the cloud (and fog) in
            // front thickens — all mean at T <= 0.02, all points from T 0.35. Not a blur of the MAP (the 2026-10-06
            // grey wash from orbit), and the same total light.
#ifndef SKY_LITE
#ifdef SKY_REFL
            if (cloud.cityLightDetail > 0.0) gCityRefK = kCityRefPix / max(starHdr1.x, 1e-9);
#else
            if (cloud.cityLightDetail > 0.0) gCityRefK = kCityRefPix / max(pixAngle * cPixK, 1e-9);
#endif
            if (cloud.cityLightDetail > 0.0) gCityRefMax = kCityRefPix * 1.5 * obsEffH / max(smoothstep(1.0e5, 3.0e5, obsEffH), 1e-4);
#endif
            gCityFlat = 1.0 - smoothstep(0.02, 0.35, dot(cloudB.rgb, vec3(1.0 / 3.0)));
            if (stOld <= 0.001) {
                cityLights = vec3(0.0);
#ifndef SKY_NO_PLANS
            } else if (cityLOk) {
                vec3 poolM;
                vec3 pat = cityLightPattern(cityL, uvSurf, cFoot, cNUp, poolM);
                cityPool = cityLights * poolM * cloud.cityLightsStrength;
                cityLights *= mix(vec3(1.0), pat, cloud.cityLightsStrength);
#endif
            } else if (cityFar) {
                // The glitter's size from the SPHERE's slope, not the shading normal: read at the jittered
                // sample, the terrain normal changed the stretched footprint by tens of percent per frame, and
                // the ~1-px points' edges blinked under the TAA (still views from orbit, 2026-10-04).
#ifdef SKY_REFL
                float cPixAng = starHdr1.x;
#else
                float cPixAng = pixAngle;
#endif
                float cFootG = cPixAng * (tHit > 0.0 ? tHit : tSeaLvl) / max(abs(dot(dir, hitUp)), 0.2);
                vec3 pat = cityLightFar(cQ, enuX, enuY, enuZ, cFootG, cityMapLum, cNUp);
                cityLights *= mix(vec3(1.0), pat, cloud.cityLightsStrength);
            }
#ifdef SKY_IMAGERY
            if (stL.w > 0.0 && cFoot < 1e8) {
                vec3 poolS, stC = vec3(0.0);
                if (cityLand || cityCoastK) stC = cityLightStreets(cQ, enuX, enuY, enuZ, stM, stL, cFoot, poolS);
                else poolS = vec3(0.0);
                cityLights = mix(stC, cityLights, stOld);
                cityPool   = mix(poolS, cityPool, stOld);
            }
#endif
#elif defined(SKY_ENV)
            // No procedural city here, so its MEAN (cityLightPattern's close-up ramp: a city is mostly dark between
            // its lights; 0.12 of the map until the footprint reaches the layout's range). Without it, the Info
            // window's 3D view of a rocket on its pad at night (an env render from ~50 m up) drew the 5-km night
            // map's light under the pad at full strength: a flat, bright beige ground (2026-10-20). From orbit the
            // footprint is far past the ramp: unchanged.
            {
                float tE    = tHit > 0.0 ? tHit : tSeaLvl;
                float eFoot = envPixAngle * tE / max(abs(dot(dir, normalize(hitPt))), 0.2);
                cityLights *= mix(0.12, 1.0, smoothstep(0.1 * cloud.cityLod.w, 0.875 * cloud.cityLod.w, eFoot));
            }
#endif
#ifndef SKY_REFL
            // Where the city light sprites carry the lights (city_sprites.comp, cloud.cityParams.z = their
            // reach), the ground keeps only a share of its glitter (cityParams.y): the sprites are the
            // points, the ground the glow under them. Only past the sprites' start footprint (cityParams.w,
            // m per pixel; city_sprites.comp tests the same footprint per light).
            // Skipped in SKY_REFL because city_sprites.comp does not draw into mirror reflections.
            if (cloud.cityParams.z > 0.0) {
                float sprW = smoothstep(0.75 * cloud.cityParams.w, cloud.cityParams.w, cFoot)
                           * (1.0 - smoothstep(0.75 * cloud.cityParams.z, cloud.cityParams.z, tSurface));
                cityLights *= mix(1.0, cloud.cityParams.y, sprW);
            }
#endif
        }
        // Pools on the albedo: relative to a mid grey (0.12), x the face's up-facing (the lamps are
        // overhead: relief and bumps shade), x the detail AO. Its BRIGHTNESS only: the lamps' colour is
        // the lamps', and the map's green made whole suburbs glow green at night (user snapshot 10).
        vec3  poolAlb  = vec3(clamp(dot(dayColor, vec3(0.2126, 0.7152, 0.0722)) / 0.12, 0.0, 4.0));
        float poolLamb = pow(clamp(dot(shadingN, normalize(hitPt)), 0.0, 1.0), 1.5);
        vec3 tNight     = (cityLights + cityPool * poolAlb * poolLamb * terrainAO) * (SKY_CITY_GROUND_K * (1.0 - twilightFrac));
#if !defined(SKY_ENV) && !defined(SKY_LITE)
        // + a launch pad's lamps and its floodlit concrete (padGroundAt; white-ish halide floods on the apron).
        // (0.2 of the albedo, was 0.35: the apron read as a blank white slab at night, issue 20261019_222938 shot 1.)
        tNight += (padG.glow + 0.2 * padG.pool * poolAlb * vec3(0.95, 0.96, 1.0)) * (SKY_CITY_GROUND_K * (1.0 - twilightFrac));
#endif
        // Night light ON the albedo (terrain v2 P1): the moonlit sky (moonlight scattered by the air —
        // ~0.15 of the direct Moon on a flat face, like the Sun's diffuse share) and the moonless
        // night sky (starlight + airglow), "Night sky light" (cloud.terrainErosion.z) as a fraction of
        // the full Moon overhead. Slightly cool, never the old blue. Both are negligible by day.
        float moonSkyK  = 0.15 * NK(nkT).w * smoothstep(-0.05, 0.3, geoMoonDot);
        vec3 tNightSky  = dayColor * vec3(0.88, 0.93, 1.0) * (terrMoonGain * (moonSkyK * NK_TINT + terrNightSkyF + AURORA_LIGHT) * skyView);
        vec3 surfColor  = (tDirectSun + tSkyAmb + tNightSky) * terrainAO  // terrainAO darkens only the map/sky-lit surface
                        + tNight
                        + moonContribTerrain
                        + auroraContribTerrain;
#if !defined(SKY_ENV) && !defined(SKY_LITE)
        // The beams light the ground as the Sun does (2026-11-24, the beam light volume): the albedo x the irradiance (in
        // Suns, every beam with its own cloud shadow) x the face's cosine toward the satellites, + the lit air's light
        // (~0.12 of it on a flat face, the sky's share of a daylight), at the clouds' scale ("Beam light on cloud",
        // cv2.beam.z): the ground under a beam reads as day, and the clouds over it match. Until 2026-11-24 a flat grey added
        // to the colour (the spot loop below: the same on dark rock as on snow, no relief, no cloud shadow pattern).
        {
            float bvE, bvEp; vec3 bvL;
            if ((cloud.dbgDisableMask & 128u) == 0u && bvGroundLight(hitPt - obsPos, bvE, bvEp, bvL)) {
                vec3 bvTint = vec3(1.0, 0.97, 0.92) * bvAirTint(dot(bvL, hitUp), max(length(hitPt) - R_EARTH, 0.0), cloud.atmosRayleighGain);
                // bvE already carries per-site compression (bvSiteScale in kMode 2): multiply linearly by cv2.beam.z.
                // In physical Photo Mode (non-live SKY_SENSOR), cv2.beam.z = 0.25 * G for 4*pi*L/E_sun clouds/shafts;
                // Lambert ground irradiance is already in u = E_sun / pi, so scale by 4 to reach G * u.
                float bvGroundK = cv2.beam.z;
#ifdef SKY_SENSOR
                if ((gSensorFlags & 1) == 0 && (gSensorFlags & 64) == 0) bvGroundK *= 4.0;
                // Live View (flag 64) draws in the eye's frame: the volume there holds the eye's display Suns and
                // cv2.beam.z is the eye's slider. The ground takes the physical irradiance, in u as the rest of its
                // terrain (2026-12-16, issue_20261215_194909: it took the display value, x ~600 for one mirror, and
                // the meter read +0.3 EV at 1/30 s f/2.5 ISO 100 on a site whose light asks for -8).
                if (gSensorLive) { bvE = bvEp; bvGroundK = 1.0; }
#endif
                surfColor += dayColor * bvTint * (bvE * bvGroundK * (1.0 - dayFrac))
                           * (max(dot(shadingN, bvL), 0.0) + 0.12 * skyView * terrainAO);
            }
#ifndef SKY_NO_DEBUG_VIEWS
            // harness `debugview beamground` (51): the beams' display-scaled irradiance on the ground with every
            // beam's cloud shadow, linear, white = 0.5 display Suns (red past it)
            if (int(cloud.terrainDebugView + 0.5) == 51) {
                float q = ((cloud.dbgDisableMask & 128u) == 0u && bvGroundLight(hitPt - obsPos, bvE, bvEp, bvL)) ? (bvE * cv2.beam.z) / 0.5 : 0.0;
                terrainDebugColor = vec3(min(q, 1.0) + max(q - 1.0, 0.0), min(q, 1.0), min(q, 1.0));
                terrainDebugActive = true;
            }
#endif
        }
#elif defined(SKY_REFL)
        // Beam-lit ground spots in sharp mirror reflections: transform hitPt from satellite ENU into the
        // main observer's ENU (relative to main observer eye) and read cv2BvGround / cv2BvHdr (binding 30).
        if ((cloud.dbgDisableMask & 128u) == 0u && bvAnySiteRefl()) {
            vec3 hitE = hitPt.x * enuX + hitPt.y * enuY + hitPt.z * enuZ;
            vec3 mX, mY, mZ;
            enuBasis(cloud.envMainObsDir.xyz, mX, mY, mZ);
            vec3 dM = hitE - cloud.envMainObsDir.xyz * (R_EARTH + cloud.mwStar2.z);
            vec3 relMain = vec3(dot(dM, mX), dot(dM, mY), dot(dM, mZ));
            float bvE; vec3 bvL;
            if (bvGroundLightRefl(relMain, bvE, bvL)) {
                vec3 nE = shadingN.x * enuX + shadingN.y * enuY + shadingN.z * enuZ;
                vec3 nMain = vec3(dot(nE, mX), dot(nE, mY), dot(nE, mZ));
                vec3 upMain = normalize(relMain + vec3(0.0, 0.0, R_EARTH + cloud.mwStar2.z));
                vec3 bvTint = vec3(1.0, 0.97, 0.92) * bvAirTint(dot(bvL, upMain), max(length(hitPt) - R_EARTH, 0.0), cloud.atmosRayleighGain);
                surfColor += dayColor * bvTint * (bvE * cv2Refl.beam.z * (1.0 - dayFrac))
                           * (max(dot(nMain, bvL), 0.0) + 0.12 * skyView * terrainAO);
            }
        }
#endif
        // Flooded paddies (review 8): open water between the rice reflects the sky (Schlick, n = 1.33) and
        // glints the Sun, like the sea's sky reflection and glint, on the ground's own up vector.
#if !defined(SKY_ENV) && !defined(SKY_LITE)
        if (farmWet > 0.001) {
            float cV   = max(dot(-dir, hitUp), 0.0);
            float fres = 0.02 + 0.98 * pow(1.0 - cV, 5.0);
            float gl   = pow(max(dot(reflect(dir, hitUp), sunDir), 0.0), 300.0) * 38.5;
            surfColor += farmWet * (fres * skyAmbientTerrain * 0.4 * cloud.terrainErosion.w * skyAmbGate
                                  + fres * gl * sunSpecTint * cloudShadowT * dayFrac * sunDiscVis * terrainShadow);
        }

        // Solar panels: the glass reflects the sky (Fresnel at the panel normal: from the ground a park
        // seen at a grazing angle reads like water) and glints the Sun.
        if (solarCov > 0.0 && !solarBack) {
            float cV   = max(dot(-dir, solarN), 0.0);
            float fres = 0.03 + 0.97 * pow(1.0 - cV, 5.0);
            surfColor += solarCov * (fres * skyAmbientTerrain * 0.4 * cloud.terrainErosion.w * skyAmbGate
                                   + sunSpecTint * sunTransMax * solarGlint(solarN, -dir, sunDir, solarS2)
                                     * cloudShadowT * dayFrac * sunDiscVis * terrainShadow);
        }
#endif

        // Terrain debug views (harness `debugview`, cloud.terrainDebugView) — override the pixel.
#if !defined(SKY_LITE) && !defined(SKY_NO_DEBUG_VIEWS)   // terrain debug views: no terrain hits there (SKY_LITE)
        if (cloud.terrainDebugView > 0.5 && cloud.terrainDebugView < 39.5 && tHit > 0.0) {
            int dv = int(cloud.terrainDebugView + 0.5);
            vec3 dbg = vec3(0.0);
            if (dv == 1) dbg = terrainNorm * 0.5 + 0.5;
            else if (dv == 2) dbg = vec3(0.5 + 0.25 * (terrainDet.amp > 1.0 ? clamp(terrainDet.h / terrainDet.amp, -2.0, 2.0) : 0.0));
            else if (dv == 3) {
                float f = clamp(float(terrainSteps) / float(kTerrainMaxSteps), 0.0, 1.0);
                dbg = (f < 0.5) ? mix(vec3(0.0, 0.0, 1.0), vec3(0.0, 1.0, 0.0), f * 2.0)
                                : mix(vec3(0.0, 1.0, 0.0), vec3(1.0, 0.0, 0.0), f * 2.0 - 1.0);
            }
            else if (dv == 4) dbg = dayColor;
            else if (dv == 5) dbg = vec3(terrainShadow * max(sunDot, 0.0));
            else if (dv == 6) dbg = vec3(terrainDet.rough, terrainMatSteep, terrainMatSnow);
            // Zebra views, from the `erosion` branch: stripes at a fixed real-world interval show small
            // jitter a normalized heatmap cannot — broken or jagged stripes are height (7: every 25 m of
            // elevation) or hit-distance (8: every 100 m along the ray) instability, not texture.
            else if (dv == 7) dbg = vec3(mix(0.05, 0.95, mod(floor(tdAltitude(terrainQ) / 25.0), 2.0)));
            else if (dv == 8) dbg = vec3(mix(0.05, 0.95, mod(floor(tHit / 100.0), 2.0)));
            // 9: the erosion octaves alone (grey = none; bright = ridge, dark = gully), relative to
            // their bound; blue where the slope is too gentle for any.
            else if (dv == 9) {
                float eb = terrainDet.amp * cloud.terrainErosion.x * 0.875;
                dbg = eb > 1.0 ? vec3(0.5 + 0.5 * clamp(terrainDet.hEro / eb, -1.0, 1.0)) : vec3(0.1, 0.2, 0.5);
            }
            // 10-24: the terrain LIGHTING, term by term. These are LINEAR radiance values written
            // straight into the frame buffer (this block bypasses the exposure/tonemap at the end of
            // main), so a capture's own pixels are the numbers: the value the eye gets is
            // srgb(v * gain) / 255, i.e. invert the sRGB curve to read v. Radiance terms are scaled
            // x100 (and per-channel, never luminance, so a term's COLOUR shows too); the gates and
            // factors of 16/17/21 are raw. twilight_terrain's ground sits near 8e-3 total, so x100
            // puts the interesting range inside 0..1 with ~1e-4 resolution per 8-bit step.
            else if (dv == 10) dbg = surfColor * 100.0;        // total terrain light, x100
            else if (dv == 11) dbg = tDirectSun * 100.0;       // direct sun (Lambert x dayFrac x cloud shadow)
            else if (dv == 12) dbg = tSkyAmb * 100.0;          // sky ambient x its gate
            else if (dv == 13) dbg = tNight * 100.0;           // city-lights emissive add
            else if (dv == 14) dbg = moonContribTerrain * 100.0;
            else if (dv == 15) dbg = auroraContribTerrain * 100.0;
            else if (dv == 16) dbg = vec3(dayFrac, twilightFrac, terrainShadow);  // the gates
            else if (dv == 17) dbg = vec3(sunLit, bounceK * 10.0, dot(skyAmbientTerrain, vec3(1.0 / 3.0)) * 100.0);
            else if (dv == 18) dbg = skyAmbientTerrain * 100.0;  // its hue: blue day .. orange dusk
            else if (dv == 19) dbg = sunSpecTint;                // sun hue at the hit point (max channel 1)
            else if (dv == 20) dbg = vec3(dot(dayColor, vec3(0.2126, 0.7152, 0.0722)), terrainAO, cloudShadowT);
            else if (dv == 21) dbg = vec3(clamp((sunDir.z + 0.2) / 1.2, 0.0, 1.0), sunDir.z, dot(normalize(hitPt), sunDir));
            else if (dv == 22) dbg = nightColor * 20.0;          // the city-lights map itself here
            else if (dv == 25) dbg = tNightSky * 100.0;          // night sky + moonlit sky on the albedo
            else if (dv == 26) dbg = cityLights * 20.0;          // the night map with its base removed
            else if (dv == 27) dbg = vec3(solarCov, solarBlockK, solarN.x * 0.5 + 0.5);   // solar parks
#if !defined(SKY_ENV) && !defined(SKY_LITE)
#ifdef SKY_SUN_SHADOW
            else if (dv == 29) dbg = cv2GroundSkyAt(geoSunDot, max(length(hitPt) - R_EARTH, 0.0)) * 2.0;
            else if (dv == 31) { vec3 vt = cv2VtAt(enuX * hitPt.x + enuY * hitPt.y + enuZ * hitPt.z); dbg = vec3(log2(1.0 + vt.z) / 10.0, vt.x, vt.y); }   // log2(1 + tau) / 10, sky transmission, Sun scattered down
            else if (dv == 30) dbg = skyAmbientTerrain * 2.0;   // (skyambraw at x2: daylight fits; skyambhemi x2 likewise)
#endif
            else if (dv == 28) dbg = vec3(padG.alb.a, padG.excl, clamp(dot(padG.glow, vec3(0.33)) + padG.pool, 0.0, 1.0));   // launch pads
#endif
            else if (dv == 23) dbg = vec3(geoSunDot, sunDot, tHit / 4000.0);
            // 24: the Sun's shadow line at this hit point. R = sunDiscVis (0 = the Sun's disc is
            // below this point's own horizon, so no direct sun reaches it), G = geoSunDot + dipSin
            // (>= 0 exactly when the disc is clear of that horizon, 0 on the line), B = dipSin at
            // this altitude. R is what tDirectSun is multiplied by, so one capture shows both the
            // gate and its margin over the line.
            else if (dv == 24) dbg = vec3(sunDiscVis, geoSunDot + dipSin, dipSin);
            terrainDebugColor  = dbg;
            terrainDebugActive = true;
        }
#endif
#endif // !SKY_OCEAN_ONLY

#ifndef SKY_TERRAIN_ONLY
        // ── Ocean wave material (sea-level hits only, not terrain) ─────────────
        // ShaderToy "Seascape" by TDM adapted to Earth ENU/ECEF space.
        // heightMapTracing: 8-step secant refinement around the sea-sphere hit.
        // getNormal: central differences on seaMapDetail (5 octaves).
        // getSeaColor: kSeaBase refraction + atmosphere reflection + specular.
        float oceanMask = textureGrad(earthSpecTex, uvSurf, uvd_dx, uvd_dy).r;
        // Not where the night lights' unjittered point is lit city land (cityCoastK): the sea there took a coastal light
        // in some jitter phases only (issue_20261114_162442).
#ifdef SKY_TAA
        if ((waterPx >= 0 ? waterPx == 1 : oceanMask > 0.5) && tHit < 0.0 && !cityCoastK) {
#else
        if ((waterPx >= 0 ? waterPx == 1 : oceanMask > 0.5) && tHit < 0.0) {
#endif
            vec3  surfUp  = normalize(hitPt);
            float dist    = tSeaLvl;
            float seaTime = 1.0 + pc.waveTime * kSeaSpeed;

            

            // Altitude fade: full 3D waves at low altitude, smooth specular from orbit.
            float altFade = 1.0 - smoothstep(3000.0, 8000.0, obsEffH - waterLevelM);
            // Review 24b: the WAVES (normal, ripple) fade with altitude far higher up; the footprint filter (review 14)
            // already drops what a pixel cannot resolve from any height. Faded over 3-8 km they popped in descending
            // through ~7 km (user snaps, 7.9 -> 6.5 km): a smooth sea, then the wave texture and glitter path at once.
            // altFade keeps gating the mirrored features (aurora, Milky Way) and the near wave trace.
            float altFadeW = 1.0 - smoothstep(20000.0, 60000.0, obsEffH - waterLevelM);

            // Wave UV strategy:
            //   posM = hitPt.xy (ENU East/North metres from observer nadir) — always small,
            //   so the 0.5 m normal epsilon is hundreds of float steps above ULP.
            //   An observer-geographic phase offset (modulo first-octave wave period ≈ 39.3 m)
            //   is added so the pattern is approximately Earth-fixed without accumulating
            //   large absolute coordinates. Derived entirely from enuZ (observer ECEF unit vec).
            // Review 9: the city texture's world-fixed offset (the observer's cumulative east/north motion,
            // CPU double from obsDir) — the same translation every nearby surface gets. The old phase (the
            // observer's float lat/lon x R, wrapped to the FIRST octave's period only) left the other octaves
            // sliding against the terrain as the observer moved, and stepped ~1 m with float precision.
            // 2026-09-30: wrapped in double on the CPU into the field's period (the field is exactly periodic):
            // the unbounded float offset lost its precision after a long flight and broke the texture up.
            vec2 obsPhase = cloud.oceanState.xy;
            vec2 posM = hitPt.xy + obsPhase;
            // Sea state from the weather (waves, choppiness, whitecaps), at this point of the sea.
            float seaState = oceanSeaState(normalize(hitPt.x * enuX + hitPt.y * enuY + hitPt.z * enuZ));
#ifndef SKY_LITE
            if (abs(waterLevelM) > 0.5) {   // a water body off the sea's level: a lake (or the sea under a storm surge)
                vec2  wmL = textureLod(earthSpecTex, uvSurf, 0.0).rg;
                float dSh = (wmL.r - 0.5) * 2.0 * kShoreSdfMaxM;
                if (wmL.g > 15.5 / 255.0)   // (the sea's level byte is 15)
                    gSeaBreeze = max(max(kLakeDayBreeze * smoothstep(-0.1, 0.2, sunDirENU.w), smoothstep(1.3, 2.2, seaState)),
                                     smoothstep(5000.0, 18000.0, dSh));
            }
            else if (sunDirENU.w < 0.2 && dist < 100000.0) {   // a harbour or a fjord on a still night
                float dSh = (textureLod(earthSpecTex, uvSurf, 0.0).r - 0.5) * 2.0 * kShoreSdfMaxM;
                if (dSh < 14000.0) gSeaBreeze = shelterBreeze(seaShelter(earthSpecTex, uvSurf, dSh), sunDirENU.w, seaState);
            }
#endif
            gSeaAmp    = seaState * seaAmpK;
            gSeaChoppy = clamp((seaState - 1.0) * 1.2, -1.2, 2.0);
            // Rough seas: the westerly belts reach ~1.4-1.55 (a light touch here), storms 2-4 (full; oceanSeaState).
            // Only where it RAINS (issue 20261012_235712 shot 7): on every stormy sea the kept history dragged the
            // clouds above it across the water whenever the eye moved.
            gTaaSeaTrail = cloud.cityLod2.w * smoothstep(1.3, 1.9, seaState) * smoothstep(0.1, 0.4, gSeaRain) * altFadeW;
            // Shore (2026-09-30): the distance to the height function's waterline, near a shore and near the
            // observer. The waves shoal (damped over the last ~200 m: at full chop their crests stood metres
            // above a beach that rises 0.25 m/m, a hard seam seen from the water), surf lines roll in, and the
            // waterline is anti-aliased against wet sand over a pixel footprint (land does the other half).
            float dShore = 1e9;
#ifndef SKY_LITE   // tdEnabled() is false there
            if (tdEnabled() && dist < 20000.0) {
                vec2 wmS;
                dShore = shoreSignedDist(vec3(0.0, 0.0, obsEffH + 2.0) + tSeaLvl * dir, enuX, enuY, enuZ, uvSurf, wmS);
                if (dShore < 1e8) gSeaAmp *= mix(0.4, 1.0, smoothstep(0.0, 150.0, dShore));
            }
#ifndef SKY_ENV
            // Storm surge (tdSurgeAt): over the flooded land the water is shallow, so its waves are depth-limited (the
            // depth falls from the surge's level at the old coast to 0 at the moved shore), and it is muddy, the mud
            // thinning out a few km offshore (a hard tint at the old coast drew it as an outline from orbit).
            if (cloud.surgeInfo.x > 0.5 && waterLevelM > 0.0) {
                vec2 wmF = textureLod(earthSpecTex, uvSurf, 0.0).rg;
                float dO = (wmF.r - 0.5) * 2.0 * kShoreSdfMaxM;   // < 0: land before the surge
                if (wmF.g > 14.5 / 255.0 && wmF.g < 15.5 / 255.0 && dO < 8000.0) {
                    float sDsF, hDF = max(0.0, textureLod(earthElevTex, uvSurf, 0.0).r * kElevRange - kElevOffset);
                    float sF = tdSurgeAt(earthElevTex, vec3(0.0, 0.0, obsEffH + 2.0) + tSeaLvl * dir, enuX, enuY, enuZ,
                                         uvSurf, hDF, sDsF);
                    float depthF = clamp(1.0 + dO / max(sDsF, 1.0), 0.0, 1.0);
                    if (dO < 0.0) gSeaAmp = min(gSeaAmp, 0.08 + 0.2 * sF * depthF);
                    gSeaFlood = (1.0 - smoothstep(-3000.0, 8000.0, dO)) * smoothstep(0.1, 1.0, sF);
                }
            }
#endif
#endif

            // ── heightMapTracing (low altitude only) ──────────────────────────
            // Bracket: ±2.5 m vertical around the sea-sphere intersection.
            // hm > 0 at the near end (above waves), hx < 0 at the far end (inside).
            // The eye above the waves (2026-10-27, the eye at the sea surface: "the water has a clipping issue there"). The
            // wave field stands on the sea-level sphere (heights 0 .. ~5 m x the sea state), and the eye was 2 m over that
            // sphere at 0 m: inside the waves. Crests stood over the eye as walls cut through the camera, and the trace's
            // bracket began behind the eye. For the WAVES only (the trace, the normal, the glints) the eye stands at least
            // 1 m over 0.8 of the highest crest the octaves can make for the sea state where it is (static in time: no
            // bobbing for the temporal passes to reproject); the sky, the air and the depth keep the true eye.
#ifndef SKY_LITE   // (its size budget: Planetarium keeps the 2-m eye)
            float eyeSea = obsEffH + 2.0 - waterLevelM;   // the eye over the water level (m)
#else
#define eyeSea (obsEffH + 2.0 - waterLevelM)
#endif
            if (altFade > 0.01 && dist < 5000.0) {
#ifndef SKY_LITE
                float seaLift = 0.0;
                if (eyeSea < 60.0) {
                    float rainKeep = gSeaRain;
                    float sE  = oceanSeaState(enuZ);
                    gSeaRain  = rainKeep;
                    float nO  = clamp(cloud.oceanSeaOctaves, 1.0, 8.0);
                    float hMx = 2.0 * kSeaHeight * sE * (1.0 - pow(0.22, nO)) / 0.78;
                    seaLift   = max(0.0, 0.8 * hMx + 1.0 - eyeSea);
                }
#endif
#ifndef SKY_LITE
                float eyeT   = eyeSea + seaLift;
                // The level sphere from the lifted eye (flat over the few km the trace runs: the same ray, further on).
                float tLvl   = tSeaLvl * eyeT / max(eyeSea, 0.05);
#else
#define eyeT eyeSea
#define tLvl tSeaLvl
#endif
                float cosEl  = max(0.05, abs(dot(dir, surfUp)));
                float traceR = min(60.0, 2.5 * max(1.0, seaState) / cosEl);
#ifndef SKY_LITE
                float tm     = max(tLvl - traceR, 0.05);   // never behind the eye
#else
                float tm     = tLvl - traceR;
#endif
                float tx     = tLvl + traceR;

                // Height above sea level computed as obsEffH + 2 + t*dir.z — avoids
                // catastrophic cancellation in length(p)-R_EARTH at sea level (float
                // ULP at 6.37 M m is 0.76 m, which quantises 1.5 m waves into ~2 steps).
                vec3  plo = obsPos + tm * dir;
                float hm  = seaMap(plo.xy + obsPhase, eyeT + tm * dir.z, seaTime);
                vec3  phi = obsPos + tx * dir;
                float hx  = seaMap(phi.xy + obsPhase, eyeT + tx * dir.z, seaTime);

                if (hx < 0.0) {
                    // 2026-09-30: step to the FIRST crossing before refining. A grazing ray crosses several
                    // crests inside the bracket, and the secant alone converged on whichever it liked — often
                    // the back face of a wave the crest in front hides, drawn as flat patches reflecting the
                    // horizon. Five coarse steps (cheaper octaves), then the secant inside that step.
                    float tA = tm, hA = hm;
                    for (int k = 1; k <= 5; ++k) {
                        float tk = mix(tm, tx, float(k) / 5.0);
                        float hk = (k == 5) ? hx : seaMap((obsPos + tk * dir).xy + obsPhase,
                                                          eyeT + tk * dir.z, seaTime);
                        if (hk < 0.0) { tm = tA; hm = hA; tx = tk; hx = hk; break; }
                        tA = tk; hA = hk;
                    }
                    for (int i = 0; i < 6; i++) {
                        float tmid = mix(tm, tx, hm / (hm - hx));
                        vec3  pm   = obsPos + tmid * dir;
                        float hmid = seaMap(pm.xy + obsPhase, eyeT + tmid * dir.z, seaTime);
                        if (hmid < 0.0) { tx = tmid; hx = hmid; }
                        else             { tm = tmid; hm = hmid; }
                        if (abs(hmid) < 0.001) break;
                    }
                    float tWave = mix(tm, tx, hm / (hm - hx));
                    hitPt  = obsPos + tWave * dir;
                    surfUp = normalize(hitPt);
                    posM   = hitPt.xy + obsPhase;
                    dist   = tWave;
#ifndef SKY_LITE
                    eyeSea = eyeT;
#endif
                }
            }

            // Same precision fix: obsEffH + 2 + dist*dir.z instead of length(hitPt)-R_EARTH.
            float pHeight = eyeSea + dist * dir.z;
#ifdef SKY_LITE
#undef eyeSea
#undef eyeT
#undef tLvl
#endif
            vec3  viewDir = normalize(-dir);

            // ── getNormal (central differences on seaMapDetail) ───────────────
            // posM is in ENU East/North metres, so +eps in x = East, +eps in y = North.
            // Normal in ENU = normalize(East_slope, North_slope, Up_component).
            //
            // Perf (session 24 round 3, low-angle/horizon views): the blend factor below only
            // needs `dist`/`altFade`, both already known here — compute it FIRST and skip the
            // three seaMapDetail calls (15 octave evaluations total) entirely when it's already
            // ~1 (result blends back to flat `surfUp` regardless). The original version always
            // paid full detail cost then discarded most of it for distant ocean — exactly the
            // case that dominates horizon views, where most visible ocean is far past the 8km
            // distance fade. Bitwise-identical result for blend<0.99; below that threshold the
            // discarded detail was already imperceptible (>99% blended to flat).
            vec3 waveN = surfUp;
            // How much of the wave slope the footprint filter removed (0 near, 1 where only the 18-m swell is left
            // or less): the reflection is roughened by it instead (review 14), or the filtered far sea was a mirror.
            float seaRough = 0.0;
            float waveCrest = -1.0;        // the wave height here / its maximum (whitecaps), -1 = unresolved
            float waveBlend = 1.0;
            // Review 28: the footprint's lost-slope roughness is computed whatever the wave range. It was set only inside
            // the range (blend < 0.99), so past it the reflection's roughness fell from ~seaState / 2 to 0 in one pixel:
            // a sharp line on the sea at the wave range, wherever the range was set.
            float seaFootW = pixAngle * dist / max(abs(dot(dir, surfUp)), 0.02) * cloud.oceanWaveFootK;
            seaRough = clamp(log2(seaFootW / 2.0) / 3.0, 0.0, 1.0) * clamp(seaState, 0.25, 2.0) / 2.0 * altFadeW * seaAmpK;
            if (altFadeW > 0.01) {
                // Review 21: out to "Sea wave range (km)" (was a fixed 3-8 km: the sea went to a mirror close in; the
                // footprint filter below is what removes the octaves a pixel cannot resolve).
                // Review 28: the fade spans the last "Sea wave range fade" of the range (cityLod2.z, default 0.4 = 0.6x).
                float distFade = smoothstep((1.0 - cloud.cityLod2.z) * cloud.oceanWaveRangeM, cloud.oceanWaveRangeM, dist);
                float blend    = max(distFade, 1.0 - altFadeW);  // 0 = full detail, 1 = flat
                waveBlend = blend;
                if (blend < 0.99) {
                    // The footprint: a pixel's length ALONG the view at this distance (stretched by the grazing angle,
                    // which is where the aliasing is: crests and troughs alternate along the line of sight).
                    // x "Sea wave sharpness" (review 21; 1 = review 14's filter): an octave fades as its cell nears two of
                    // these footprints — at 1 the waves went flat a few km out; the sky TAA averages what is kept.
                    gSeaFootM = seaFootW;
                    float eps = max(max(0.5, dist * 0.0008), 0.5 * gSeaFootM);
                    float n0  = seaMapDetail(posM,                    pHeight, seaTime);
                    waveCrest = (pHeight - n0) / (kSeaHeight * gSeaAmp * 2.56);
                    float nX  = seaMapDetail(posM + vec2(eps, 0.0),  pHeight, seaTime) - n0;
                    float nY  = seaMapDetail(posM + vec2(0.0,  eps), pHeight, seaTime) - n0;
                    gSeaFootM = 0.0;
                    waveN = normalize(vec3(nX, nY, 0.0) + eps * surfUp);
                    waveN = normalize(mix(waveN, surfUp, blend));
                    // The finer detail octaves can still turn a facet slightly away from the eye: lean it back.
                    float nv = dot(waveN, -dir);
                    if (nv < 0.05 * seaAmpK) waveN = normalize(waveN + (0.05 * seaAmpK - nv) * (-dir));
                }
            }

            // Review 24: FAR-SEA RIPPLE. Where the footprint filter (or the wave range) has removed the wave octaves the
            // normal was flat and the sea a mirror: reflections near the horizon were sharp copies of the clouds. A real far
            // sea breaks them into columns of light — its facets tilt along the view, which moves the reflection up and
            // down and changes the Fresnel — banded across the view by the waves it can still resolve. A ripple normal
            // whose cells are ~3 pixel footprints ALONG the view (resolvable, so it cannot alias; across the view the
            // footprint is far smaller, so on screen each band is long and thin), tilted mostly along the view.
            // Its lattice is the waves' (octave-0 cells, periods that divide kSeaCells: exactly periodic).
            if (cloud.seaTune.x > 0.0 && altFadeW > 0.01) {
                float cosG  = max(abs(dot(dir, surfUp)), 0.02);
                float footA = pixAngle * dist / cosG;
                float rip   = max(smoothstep(3.0, 12.0, footA * cloud.oceanWaveFootK), waveBlend) * altFadeW;
                // Review 25: 5 footprints (3 drew each feature ~3 px tall: the value noise's square lattice showed as
                // stair-stepped blocks, "pixelated", user snap 1).
                // Review 27: "Far sea ripple size (px)" (seaTune.w, default 5): smaller = finer ripples, more shimmer.
                float want  = log2(max(cloud.seaTune.w * footA * kSeaFreq, 1.0));   // the cell, in octave-0 cells (log2)
                rip *= 1.0 - smoothstep(9.5, 10.5, want);              // past the field's period: nothing resolvable
                vec3 hView = dir - dot(dir, surfUp) * surfUp;
                if (rip > 0.0 && dot(hView, hView) > 1e-6) {
                    int   i0 = clamp(int(want), 0, 9);
                    float fw = clamp(want - float(i0), 0.0, 1.0);
                    vec2  v0 = mod(vec2(posM.x * 0.75, posM.y) * kSeaFreq, kSeaCells);
                    float dr = seaTime * 0.25;   // wave groups drift (~4.5 m/s)
                    // Review 27: each level is ONE function of its index (it took a different offset as the incoming and
                    // the outgoing level: the pattern jumped at every level boundary, rings round the observer), and the
                    // blend of two independent levels is renormalised (its contrast dipped to 0.71 mid-way: fainter rings).
                    vec2  rn = (seaRippleLevel(i0, v0, dr) * (1.0 - fw) + seaRippleLevel(i0 + 1, v0, dr) * fw)
                             * inversesqrt(max((1.0 - fw) * (1.0 - fw) + fw * fw, 0.25));
                    hView = normalize(hView);
                    vec3  side = cross(surfUp, hView);
                    float a = 0.12 * cloud.seaTune.x * rip * clamp(seaState, 0.3, 2.0) * seaAmpK;
                    waveN = normalize(waveN + a * (rn.x * hView + 0.35 * rn.y * side));
                    float nvR = dot(waveN, -dir);
                    if (nvR < 0.05 * seaAmpK) waveN = normalize(waveN + (0.05 * seaAmpK - nvR) * (-dir));
                }
            }

#ifdef SKY_SENSOR
            // (the field's own slope variance is ~0.12 x its amplitude^2: five octaves, both axes, measured on the function)
            gSeaS2 = (0.003 + 0.00512 * 7.0 * clamp(seaState, 0.2, 2.5)) * seaVarK + 0.12 * gSeaAmp * gSeaAmp;
#endif
#ifdef SEA_GLITTER
            // The satellites' glitter on this water (seaGlitter) against today's points and lobe: none on a mirror (its facets
            // within ~1.5 deg: water_points.comp draws the images), all of it from ~4 deg. The same weight as the points'.
            float glitK = 0.0;
            if (cloud.seaCycB[1].z > 0.5 && cloud.seaCycB[1].w > 0.0) {
                float s2W = (0.003 + 0.00512 * 7.0 * clamp(seaState, 0.2, 2.5)) * seaVarK + 0.12 * gSeaAmp * gSeaAmp;
                glitK = cloud.seaCycB[1].w * glitRough(s2W);
            }
#define GLIT_REST * (1.0 - glitK)
#else
#define GLIT_REST
#endif
            // ── getSeaColor ────────────────────────────────────────────────────
            // Fresnel: cubic ramp, capped at 0.5 (ShaderToy formula)
            float fresnel = min(pow(clamp(1.0 - dot(waveN, viewDir), 0.0, 1.0), 3.0), 0.5);

            // Sky reflection — 6-sample atmosphere, distance-gated
            vec3 reflDir   = reflect(dir, waveN);
            // A facet turned away from the eye (grazing views of steep waves) reflects INTO the sea: the sky
            // march below was skipped and the constant fallback drew flat light-blue patches with yellow rims
            // (2026-09-30). Bend such reflections to just above the horizon instead.
            // In reality such a facet mirrors the next wave's water, not the sky: reflWaterK darkens the reflection
            // toward that (the horizon's light off another wave) as the reflection dips below the horizon.
            float reflWaterK = 1.0;
            // A rough sea seen at a grazing angle reflects the sky well above the mirror direction (the facets that
            // face the eye are tilted toward it), and half of it the next wave's water.
            // Review 16: and the slope the waves never model — wind ripples, centimetres to a metre (Cox & Munk:
            // a slope sd of ~8-12 deg even in light wind) — roughen every reflection, most at a grazing angle,
            // where a real sea smears the sky into vertical streaks. Only the footprint's lost slope did, so a calm
            // sea within ~8 km mirrored clouds and the Milky Way crisply right up to the horizon (user snapshot 4).
            float seaRoughFoot = seaRough;   // the footprint filter's share alone (the Sun glint's lost slope variance)
            seaRough = max(seaRough, (0.3 + 0.2 * clamp(seaState, 0.0, 2.0)) * seaAmpK
                                     * (1.0 - smoothstep(0.03, 0.4, abs(dot(dir, surfUp)))));
            reflDir = normalize(reflDir + surfUp * (0.12 * seaRough));
            reflWaterK = 1.0 - 0.45 * seaRough;
            {
                float rUp = dot(reflDir, surfUp);
                if (rUp < 0.02) {
                    reflWaterK *= mix(1.0, 0.2, smoothstep(0.0, 0.12, -rUp));
                    reflDir = normalize(reflDir + (0.02 - rUp) * surfUp);
                }
            }
            vec3 reflColor = vec3(0.12, 0.28, 0.50) * dayFrac;
            // Review 21: no decay with distance (it was exp(-dist / 40 km), from the first waves): the grazing far sea,
            // ~45 km out from 150 m and the brightest reflection there is, lost most of it — a sharp dark line along
            // the sea horizon under the bright sky. The air in front of the sea is the aerial perspective's.
            float reflStr  = fresnel;
            vec4 wland = vec4(0.0);   // the land the pixel's facets mirror (waterLandAt)
#if !defined(SKY_LITE) && !defined(SKY_ENV) && !defined(SKY_NO_CLOUDS)
            if (cv2.ciHu.z > 0.0 && !dbgSkipOceanRefl())
                wland = waterLandAt(dir, waveN, surfUp, (0.003 + 0.00512 * 7.0 * clamp(seaState, 0.2, 2.5)) * seaVarK
                                                        + 0.06 * seaRoughFoot, dist);
#endif

            // Feature-reflection fade. Clouds, aurora and the Milky Way only reflect believably
            // off resolved 3D wave facets — the close-up detail waveN carries. As the surface
            // flattens toward a perfect mirror, either with observer altitude (altFade, shared
            // with the wave-normal detail budget) or with distance to this ocean point, those
            // discrete sky features should drop out: a mirror-flat sea seen from orbit rendering
            // a crisp inverted Milky Way / aurora band reads as plain wrong. What survives at
            // distance is the smooth scattered-sky reflection (reflColor's atmosphere march) plus
            // the sun and moon glints below — those are broad specular lobes, physically correct
            // on any surface roughness, and are deliberately NOT gated by this.
            float featureReflFade = altFade * (1.0 - smoothstep((1.0 - cloud.cityLod2.z) * cloud.oceanWaveRangeM,
                                                                cloud.oceanWaveRangeM, dist));

            vec3 dbgReflUV = vec3(0.0);   // debug view 50 (oceanshadow): r the cloud shadow on the sea, g the reflected clouds weight
            // Review 19: not gated on reflStr. Looking down (Fresnel ~0 within ~34 deg of the nadir) the march was
            // skipped and reflColor kept the constant fallback above — and the foam and surf take reflColor as their
            // sky light whatever the Fresnel: at dusk a hard light-blue disc on the sea under the observer.
#ifndef SKY_LITE   // Planetarium: no sky reflection march (knockout 8): the constant fallback colour
            if (!dbgSkipOceanRefl() && dot(reflDir, surfUp) > 0.0) {
                vec2 tAR = raySphere(hitPt, reflDir, R_ATMOS);
                if (tAR.y > 0.0) {
                    int   N_REFL = int(max(1.0, cloud.oceanReflSamples)); // perf session 24, was const 6
                    float rStart = max(0.0, tAR.x);
                    float rSeg   = (tAR.y - rStart) / float(N_REFL);
                    float rcosA  = dot(reflDir, sunDir);
                    float rpR    = phaseR(rcosA);
                    float rpM    = phaseM(rcosA);
                    vec3  rAccR  = vec3(0.0);
                    float rAccM  = 0.0;
                    float rodR   = 0.0, rodM = 0.0;
                    vec3  rMs    = vec3(0.0);   // the reflected sky's multiple scattering (as the sky loop's msS)
                    // 2026-09-30: u^2 spacing, dense by the water. Uniform steps over a grazing path (~1000 km to
                    // the top of the air) let each of the 6 samples stand for ~170 km of sea-level air: the extinction
                    // was far too high and the reflected horizon came out tan (streaks on every steep wave face).
                    float rLen = tAR.y - rStart;
                    vec2  shR2 = earthShadowSpan(hitPt, reflDir, sunDir);
                    for (int ri = 0; ri < N_REFL; ++ri) {
                        float u0   = float(ri) / float(N_REFL), u1 = float(ri + 1) / float(N_REFL);
                        float um   = 0.5 * (u0 + u1);
                        float rSegI = rLen * (u1 * u1 - u0 * u0);
                        vec3  rp   = hitPt + reflDir * (rStart + rLen * um * um);
                        float rh   = max(0.0, length(rp) - R_EARTH);
                        float rdR  = exp(-rh / H_R) * rSegI;
                        float rdM  = exp(-rh / H_M) * rSegI;
                        rodR += rdR; rodM += rdM;
#ifdef SKY_SUN_SHADOW
                        if (skyMsOn) {
                            vec3 ps = cv2SkyPsiAt(dot(normalize(rp), sunDir), rh);
                            if (cloud.moonMisc.y > 0.5) ps *= eclipseLightK(rp * 1e-3, sunDir, rh, kEclipseMultiScatter);
                            rMs += exp(-(BETA_R * (rodR - 0.5 * rdR) + BETA_M * 1.1 * (rodM - 0.5 * rdM)))
                                 * (BETA_R * rdR + BETA_M * rdM) * ps;
                        }
#endif
                        // The step's sunlit share (earthShadowLit; it was the sample's all-or-nothing test, which drew
                        // the sky loop's band above the sunset horizon into the sea's reflection as well).
                        vec2 lit = earthShadowLit(shR2, rStart + rLen * u0 * u0, rStart + rLen * u1 * u1);
                        if (lit.x <= 0.0) continue;
                        if (lit.x < 1.0) {
                            rp  = hitPt + reflDir * lit.y;
                            rh  = max(0.0, length(rp) - R_EARTH);
                            rdR = exp(-rh / H_R) * rSegI * lit.x;
                            rdM = exp(-rh / H_M) * rSegI * lit.x;
                        }
                        vec2 tSun = raySphere(rp, sunDir, R_ATMOS);
                        vec2 sOD  = (tSun.y > 0.0 && !skyMsOn) ? optDepth(rp, sunDir, tSun.y) : vec2(0.0);
                        vec3 rtau  = BETA_R * rodR + BETA_M * 1.1 * rodM
                                   + (skyMsOn ? sunPathTauExact(rp, sunDir, BETA_R, BETA_M) : BETA_R * sOD.x + BETA_M * 1.1 * sOD.y);
                        vec3 rattn = exp(-rtau);
                        if (cloud.moonMisc.y > 0.5)                  // a solar eclipse, as in the sky loop
                            rattn *= eclipseLightK(rp * 1e-3, sunDir, rh, kEclipseMultiScatter);
                        rAccR += rattn * rdR;
                        rAccM += dot(rattn, vec3(1.0 / 3.0)) * rdM;
                    }
                    reflColor = SUN_INTENSITY * (rpR * BETA_R * rAccR + vec3(rpM * BETA_M * rAccM)) + rMs;
#ifdef SKY_SENSOR
                    // x G / 4, as the sky's own in-scatter (the SKY_SENSOR note at `color *= gSensorG * 0.25`): 4 pi L / E_sun
                    // into u, and the gain every other term of `color` carries (2026-12-15, issue_20261215_203855 shot 4:
                    // the sea's clear reflection was 4 x the sky over it in Live View, G / 4 off in a physical render).
                    reflColor *= gSensorG * 0.25;
#endif
                    // Reflected aurora atmospheric scatter along reflDir (2026-12-16, issues 20261216_181946 / 20261207_204202),
                    // matching the primary sky's 0.25 * E_u * (1 - exp(-tau)) before reflected cloud occlusion below.
                    if (dot(AURORA_LIGHT, vec3(1.0)) > 0.0 && nightFactor > 0.0) {
#ifdef SKY_SENSOR
                        float aurReflGain = gSensorLive ? kSensorMoonFlux : cloud.moonGain;
#else
                        float aurReflGain = cloud.moonGain;
#endif
                        reflColor += AURORA_LIGHT * (0.25 * aurReflGain * nightFactor)
                                   * (vec3(1.0) - exp(-(BETA_R * rodR + vec3(BETA_M * 0.9 * rodM))));
                    }
                }

                // What the reflected ray's clouds and terrain hide of the aurora and Milky Way reflections below:
                // reflCloudOccl the share of the clear reflected sky the sea's reflection pass leaves (below), reflTerrainOccl
                // the scene depth at the mirrored direction on screen (an off-screen direction fades to unoccluded).
                float reflCloudOccl   = 1.0;
                float reflTerrainOccl = 1.0;
                // Review 22: the clear march stands for the air IN FRONT of the reflected clouds (and, without the reflection
                // pass, for the whole reflected sky), but under an overcast that air and that sky are the deck's shadowed underside: the
                // sea under a storm mirrored half a sunlit clear sky and was brighter than the sky over it (user snap 5:
                // debug view 50 read full cloud shadow and a 0.48 clear-march weight). Where the sea is in cloud shadow
                // (the shadow at this point) that share drops toward the light under a deck (~25%).
                // 2026-10-06: the FILTERED shadow (cloudShadowT). It read the raw centre tap, cloudBCenter.a, which carries
                // cloud_march.comp's 2x2 ordered march offsets (only the [1 2 1] tent above averages them out): under broken
                // cloud the sea's reflection took a grid of period 2 half-res texels, white dots over the bright sea that
                // shimmered as the waves moved under them — the "white static" (user report; Big Sur, 20 m, Sun 4 deg: the
                // period-4-px energy 4.4x its neighbours' without the TAA, 5.0x with it, gone with the cloud shadow off).
                float ovcK = mix(0.35, 1.0, clamp(cloudShadowT, 0.0, 1.0));
                vec3  clearRefl = reflColor;
                reflColor *= ovcK;   // no reflection pass this frame: the deck's underside, not the clear sky
                dbgReflUV.z = ovcK;
#ifndef SKY_ENV
                // 2026-11-15 (cluster c01, issues 20261114_233558 / _234423): the reflected clouds come from the sea's own
                // reflection pass (cloud_v2_searefl.comp: a quarter-res march of the cloud field along the mirrored ray of
                // the flat sea, accumulated over frames), not from the on-screen clouds. The screen-space lookup it replaces
                // (2026-11-12/14: the reflected ray's crossings of five altitudes tested against cloudTargetA's distance)
                // drew reflected clouds as a compressed, banded strip with hard wavy outlines that reshaped with camera
                // motion (at a grazing angle one sea row maps to ~1/4 of a sky row), and missed every cloud off screen or
                // hidden behind a nearer one. The pass gives the clouds' light (rgb) and the share of the clear reflected sky
                // still seen (a: through the gaps, and the air in front of the clouds, shadowed under a deck), weighted for
                // the air in front.
                // 2026-11-15 (cluster c01 "reflflicker", issue 20261115_014814): it is read where the facets' reflections
                // point ON AVERAGE, blurred to their spread, not where this pixel's facet points. Mapped back from each
                // facet's own reflected ray, the near sea's facets (a slope of ~10 deg turns a reflection 20 deg) read
                // directions tens of texels apart, and from 43 m in motion each pixel's facet changes from one frame to
                // the next: every pixel drew a new sample of cloud or gap each frame and the sea flickered bright and dark
                // (the triage's 3-frame |d| 17.5 against 11.6 with the pass off). No filter on that one point helps (a mip
                // as wide as the spread left 15.9): the read itself has to stop jumping. So the direction is the flat
                // sea's mirror lifted as the facets lift it on average (reflDir's roughness lift x kSrLift: at a grazing
                // angle the facets that face the eye tilt toward it, and the band below the horizon mirrors cloud well
                // above it; x3 keeps that band's cloud share, 0.80 -> 0.82 at 233558), at the pass's mip for a spread of
                // kSrSpreadRad (cloud_v2_searefl.comp: levels 1-6, in a row under the region), trilinear. The facets still
                // shape the sea through the Fresnel term and the clear sky's reflection (reflDir), as with the pass off.
#ifndef SKY_NO_CLOUDS
                int srMode = int(cv2.shade.w + 0.5);
                if ((srMode & 1) != 0) {
                    const float kSrLift      = 3.0;    // x reflDir's roughness lift (0.12 x seaRough)
                    const float kSrSpreadRad = 0.1;    // the facets' spread of reflected directions (radians)
                    vec3  upF  = normalize(hitPt);
                    vec3  mDir = normalize(dir - upF * (kSrLift * 0.12 * seaRough));   // (the mirror of the lifted reflection)
                    vec3  mc   = mat3(pc.skyView) * mDir;
                    float tHF  = tan(pc.fovYRad * 0.5);
                    vec2  mUV  = vec2(mc.x / pc.aspect, -mc.y) / (-min(mc.z, -1e-3) * tHF * 2.0) + 0.5;
#ifdef SKY_SENSOR
                    // Live View (flag 64): the pass marched the EYE's frame (as the clouds above, cloud.eyeCam*); read
                    // through the sensor's camera the reflected clouds were squeezed toward the frame's centre and slid
                    // up and down against the horizon as the view pitched (2026-12-15, issue_20261215_203855 shot 4).
                    if (gSensorLive) {
                        float eVz = max(dot(mDir, cloud.eyeCamZ.xyz), 1e-3);
                        mUV = vec2(0.5 + 0.5 * dot(mDir, cloud.eyeCamX.xyz) / (eVz * cloud.eyeCamX.w),
                                   0.5 - 0.5 * dot(mDir, cloud.eyeCamY.xyz) / (eVz * cloud.eyeCamY.w));
                        tHF = cloud.eyeCamY.w;
                    }
#endif
                    ivec2 qS   = (imageSize(cloudFarImg) * 3 + 7) / 8;   // (cloud_v2_searefl.comp: the frame + 25% past each edge)
                    ivec2 qO   = ivec2(((srMode >> 1) & 1) * qS.x, 0);
                    // (texels per radian: qS.y texels over 1.5 x the frame's height, 2 tan(fov / 2) of it at the centre). The
                    // spread (~16 texels at 1080p, 60 deg) is wider than the far sea's vertical smear by distance and roughness
                    // (+-0.006-0.046 of the frame), which it replaces.
                    float srLod = clamp(log2(kSrSpreadRad * float(qS.y) / (3.0 * tHF)), 0.0, 6.0);
                    int   sl0  = int(srLod);
                    float slF  = srLod - float(sl0);
                    vec2  qk   = clamp((mUV + 0.25) / 1.5, vec2(0.0), vec2(1.0)) * vec2(qS);
                    vec4  sr   = vec4(0.0);
                    for (int j = 0; j < 2; ++j) {   // trilinear
                        int   L  = min(sl0 + j, 6);
                        float wL = j == 0 ? 1.0 - slF : slF;
                        if (wL <= 0.0) continue;
                        int   s  = 1 << L;
                        ivec2 sz = (qS + s - 1) / s;
                        // (level 0 is the region itself; level L >= 1 sits under it, after levels 1..L-1)
                        int   mX = 0;
                        for (int l = 1; l < L; ++l) mX += (qS.x + (1 << l) - 1) >> l;
                        ivec2 org = L == 0 ? qO : ivec2(qO.x + mX, qS.y);
                        vec2  q  = qk / float(s) - 0.5;
                        ivec2 q0 = ivec2(floor(q));
                        vec2  fq = q - vec2(q0);
                        ivec2 hi = sz - 1;
                        vec4  s00 = imageLoad(cloudFarImg, clamp(q0, ivec2(0), hi) + org);
                        vec4  s10 = imageLoad(cloudFarImg, clamp(q0 + ivec2(1, 0), ivec2(0), hi) + org);
                        vec4  s01 = imageLoad(cloudFarImg, clamp(q0 + ivec2(0, 1), ivec2(0), hi) + org);
                        vec4  s11 = imageLoad(cloudFarImg, clamp(q0 + ivec2(1, 1), ivec2(0), hi) + org);
                        sr += mix(mix(s00, s10, fq.x), mix(s01, s11, fq.x), fq.y) * wL;
                    }
                    sr.a = clamp(sr.a, 0.0, 1.0);
#ifdef SKY_SENSOR
                    // Live View: the pass's light is at the eye's gains; into u as the clouds above are (cloudA's
                    // liveCloudScale), at the reflected cloud's point: where the mirrored ray leaves the 6-km shell.
                    if (gSensorLive) {
                        vec3  pR   = hitPt + reflDir * clamp(raySphere(hitPt, reflDir, R_EARTH + 6000.0).y, 0.0, 150000.0);
                        vec3  shR  = liveCloudShares(pR, sunDir);   // (the day share and the night light's conversion, as cloudA's)
                        sr.rgb *= mix((kSensorMoonFlux / max(cloud.moonGain, 0.005)) * shR.z, 0.25, shR.x);
                    }
#endif
                    reflColor     = clearRefl * sr.a + max(sr.rgb, vec3(0.0));
                    reflCloudOccl = sr.a;
                    dbgReflUV.z   = sr.a;
                }
#endif
                // The terrain in the mirrored DIRECTION (screen space, for the aurora and Milky Way reflections below).
                vec3  reflCam = mat3(pc.skyView) * reflDir;
#ifdef SKY_SENSOR
                // Live View: sceneDepthTex is the eye's (its camera, cloud.eyeCam*), as the reflection pass above.
                if (gSensorLive)
                    reflCam = vec3(dot(reflDir, cloud.eyeCamX.xyz) * (tan(pc.fovYRad * 0.5) * pc.aspect / cloud.eyeCamX.w),
                                   dot(reflDir, cloud.eyeCamY.xyz) * (tan(pc.fovYRad * 0.5) / cloud.eyeCamY.w),
                                   -dot(reflDir, cloud.eyeCamZ.xyz));
#endif
                if (reflCam.z < -0.01) {
                    float tanHFRefl    = tan(pc.fovYRad * 0.5);
                    vec2  reflUV       = vec2(reflCam.x, -reflCam.y) / (-reflCam.z * tanHFRefl * 2.0);
                    vec2  reflScreenUV = vec2(reflUV.x / pc.aspect + 0.5, reflUV.y + 0.5);
                    // Review 19 / 21 / 22: only where the mirrored direction is on screen, faded out over 30% of the frame
                    // past its edge (off screen the lookup clamps to an edge texel).
                    vec2  eM = min(reflScreenUV, 1.0 - reflScreenUV);
                    float onSSky = smoothstep(-0.3, 0.0, min(eM.x, eM.y));
                    vec2  reflSkyUV = clamp(reflScreenUV, vec2(0.001), vec2(0.999));
                    reflTerrainOccl = mix(1.0, (texture(sceneDepthTex, reflSkyUV).r >= kNoSurfaceT * 0.5) ? 1.0 : 0.0, onSSky);
                }
#if !defined(SKY_LITE)
                // From sunset on the land in the mirror hides the whole reflected sky, not the night terms alone
                // (2026-12-21): a lake mirrored the twilight straight through the mountain over it. Its own light: 0.15 of
                // the sky's (measured on the lake's mountain in an exposure: 3.7 against 26.7 e-). By day the sea still mirrors a sky without land (terrain.md).
                reflColor *= mix(1.0, mix(0.15, 1.0, reflTerrainOccl), (1.0 - smoothstep(-0.1, 0.0, sunDirENU.w)) * (1.0 - cv2.ciHu.z));
#if !defined(SKY_ENV) && !defined(SKY_NO_CLOUDS)
                // The land in the mirror, marched (water_land.comp): its light in place of the sky's, clouds' and all's behind it.
                if (cv2.ciHu.z > 0.0) {
#ifdef SKY_SENSOR
                    if (gSensorLive) {   // (the pass's light is at the eye's gains, as the reflected clouds' above)
                        vec3 shL = liveCloudShares(hitPt, sunDir);
                        wland.rgb *= mix((kSensorMoonFlux / max(cloud.moonGain, 0.005)) * shL.z, 1.0, shL.x);
                    }
#endif
                    reflColor       = reflColor * (1.0 - wland.a) + wland.rgb;
                    reflTerrainOccl = mix(reflTerrainOccl, 1.0 - wland.a, cv2.ciHu.z);
                }
#endif
#endif
#endif

                // Aurora reflection: literally march the curtain shell along the REFLECTED ray
                // instead of the camera ray — reuses the exact same auroraSampleAt() the primary
                // sky view uses, so the aurora shows up as a genuine mirror-like glint on the
                // water (visible in the reflection itself, not just a flat ambient wash) whenever
                // a wave happens to reflect toward it. hitPt is always below the shell here (ocean
                // surface), so only the "observer below shell" entry/exit case applies — no need
                // for the full obsEffH-keyed classification the primary march uses.
                vec2 rAuroraFar = raySphere(hitPt, reflDir, R_EARTH + kAuroraShellOuterM);
                vec2 rAuroraIn  = raySphere(hitPt, reflDir, R_EARTH + kAuroraShellInnerM);
                if (featureReflFade > 0.001 && rAuroraIn.y > 0.0 && rAuroraIn.y < rAuroraFar.y) {
                    const int N_AURORA_REFL = 6;
                    float raSeg = (rAuroraFar.y - rAuroraIn.y) / float(N_AURORA_REFL);
                    vec3  accumAuroraRefl = vec3(0.0);
                    for (int ai = 0; ai < N_AURORA_REFL; ++ai) {
                        vec3 rap = hitPt + reflDir * (rAuroraIn.y + (float(ai) + 0.5) * raSeg);
                        accumAuroraRefl += auroraSampleAt(rap, enuX, enuY, enuZ, sunDirECEF,
                                                           pc.waveTime, cloud.stormStrength);
                    }
                    // Same atmospheric extinction as the primary sky march (see that block's
                    // comment) — using the REFLECTED ray's own elevation, since that's the
                    // direction the aurora's light actually traveled through the atmosphere before
                    // bouncing off the water toward the camera. Ocean views skew toward low-angle
                    // reflections by construction (Fresnel favors grazing angles), so this matters
                    // here at least as much as it does for the direct view.
                    float extinctionAuroraRefl =
                        pow(10.0, -0.4 * atmExtinctionMag(hitPt, reflDir, 0.0, cloud.extinctionCoeff));

                    // Cloud occlusion (reflCloudOccl, hoisted above): this march reused
                    // auroraSampleAt() (the raw curtain function) directly rather than going
                    // through cloud_march.comp's auroraMarchCS, so it had none of that pass's
                    // cloud-suppression — the water mirrored the aurora right through an overcast
                    // sky. Deliberately does NOT take reflTerrainOccl, which is new with the Milky
                    // Way reflection: leaving this term's behaviour exactly as it was.
                    reflColor += accumAuroraRefl * raSeg * kAuroraScale * cloud.auroraGain
                               * extinctionAuroraRefl * reflCloudOccl * featureReflFade * (1.0 - wland.a);
                }

                // ── The night sky's reflection: the Milky Way and the natural sky (seaNightSky) ──────
                // From the wave facet's own mirrored ray, behind the clouds and the terrain the mirror sees. "Milky Way on
                // the sea" is relative to its default, 0.4 = the sky's own level (Fresnel does the rest). Not in SKY_LITE
                // (it draws no Milky Way) nor in the probes.
#if !defined(SKY_LITE) && !defined(SKY_ENV)
                if (sunDirENU.w < 0.0) {
                    vec3 nsk = seaNightSky(hitPt, reflDir, sunDirENU, obsEffH, cloud.oceanMwReflGain * 2.5 * featureReflFade,
                                           3.0 + 4.0 * seaRough) * reflCloudOccl;
#ifdef SKY_SENSOR
                    nsk *= mix(0.15 * (1.0 - cv2.ciHu.z), 1.0, reflTerrainOccl);   // (the land's own light, as above)
                    if ((gSensorFlags & 1) == 0 && (gSensorFlags & (64 | 128)) != 0) reflColor += nsk * gSensorG;
#else
                    gSeaNight = nsk * (reflWaterK * reflStr * reflTerrainOccl);   // display light: added after the tonemap
#endif
                }
#endif
            }
#endif // SKY_LITE

            reflColor *= reflWaterK;

            // Refracted subsurface color (SEA_BASE + diffuse * SEA_WATER_COLOR)
            // directSun replaces dayFrac for all sun-driven contributions so clouds shadow the ocean.
            float diff    = pow(max(0.0, dot(waveN, sunDir)) * 0.4 + 0.6, 80.0) * directSun;
            // Review 23: the light entering the water is the Sun's and the sky's irradiance on the sea (as the foam's),
            // normalised so a high Sun gives the old kSeaBase. It was kSeaBase x directSun (the cloud shadow alone):
            // the water glowed at noon strength and colour up to the terminator, and with the twilight exposure the
            // sea at sunset read cyan (user snap 1).
            // + the beams' light into the water (2026-11-24, bvGroundLight: as the Sun's, at the clouds' scale).
            vec3 bvSea = vec3(0.0);
#if !defined(SKY_ENV) && !defined(SKY_LITE)
            float bvSeaE = 0.0;
            vec3  bvSeaL = vec3(0.0, 0.0, 1.0);
            vec3  bvSeaTint = vec3(1.0);
            {
                float bvE, bvEp; vec3 bvL;
                if ((cloud.dbgDisableMask & 128u) == 0u && bvGroundLight(hitPt - obsPos, bvE, bvEp, bvL)) {
                    bvSeaTint = vec3(1.0, 0.97, 0.92) * bvAirTint(dot(bvL, surfUp), 0.0, cloud.atmosRayleighGain);
                    float bvSeaK = cv2.beam.z;
#ifdef SKY_SENSOR
                    if ((gSensorFlags & 1) == 0 && (gSensorFlags & 64) == 0) bvSeaK *= 4.0;
                    if (gSensorLive) { bvE = bvEp; bvSeaK = 1.0; }   // Live View: the physical irradiance, in u (the terrain's twin above)
#endif
                    bvSeaE = bvE * bvSeaK * (1.0 - dayFrac);
                    bvSeaL = bvL;
                    bvSea = bvSeaTint * bvSeaE * (max(dot(surfUp, bvL), 0.0) + 0.12);
                }
#ifndef SKY_NO_DEBUG_VIEWS
                if (int(cloud.terrainDebugView + 0.5) == 51) {   // debugview beamground (the terrain's twin above)
                    float q = ((cloud.dbgDisableMask & 128u) == 0u && bvGroundLight(hitPt - obsPos, bvE, bvEp, bvL)) ? (bvE * cv2.beam.z) / 0.5 : 0.0;
                    terrainDebugColor = vec3(min(q, 1.0) + max(q - 1.0, 0.0), min(q, 1.0), min(q, 1.0));
                    terrainDebugActive = true;
                }
#endif
            }
#endif
#ifndef SKY_LITE
#ifdef SKY_SENSOR
            vec3 aurSea = AURORA_LIGHT * (gSensorLive ? kSensorMoonFlux : cloud.moonGain);
#else
            vec3 aurSea = AURORA_LIGHT * cloud.moonGain;
#endif
            vec3 seaE = (sunSpecTint * sunTransMax * directSun * max(dot(surfUp, sunDir), 0.0)
                       + skyAmbientTerrain * (0.4 * cloud.terrainErosion.w) * skyAmbGate + bvSea + aurSea) * (1.0 / 1.1);
            vec3 refracted = mix(kSeaBase, vec3(0.055, 0.045, 0.03), gSeaFlood) * seaE + diff * kSeaWaterColor * 0.12 * seaE;
#else
            vec3 seaE = (sunSpecTint * sunTransMax * directSun * max(dot(surfUp, sunDir), 0.0)
                       + skyAmbientTerrain * (0.4 * cloud.terrainErosion.w) * skyAmbGate + bvSea) * (1.0 / 1.1);
            vec3 refracted = kSeaBase * seaE + diff * kSeaWaterColor * 0.12 * seaE;
#endif

            // Fresnel blend (distance-attenuated to prevent orbit-scale glowing ring)
            surfColor = mix(refracted, reflColor, reflStr);
            // The beam-lit air mirrored (2026-11-24): the blue of a daylit sky over the water, ~the airlight of the lit column.
            surfColor += reflStr * bvSea * vec3(0.05, 0.08, 0.13);

            // Wave-height crest shading: raised crests catch more water-color light
            float atten = max(1.0 - dist * dist * 1e-5, 0.0);
            surfColor += kSeaWaterColor * max(pHeight - kSeaHeight, 0.0) * 0.18 * atten * seaE;

            // The Sun glint (review 22): a Beckmann microfacet lobe about the (resolved) wave normal, in this pass's units
            // (pi L / E: a sunlit white Lambertian face = 1), so its brightness is physical — a low Sun's glitter path is
            // tens of times a white surface. Slope variance: Cox & Munk's (0.003 + 0.00512 W, the wind ~7 m/s x the sea
            // state) for the ripples no octave models, plus the slope the footprint filter removed from waveN (far, the
            // whole glitter path is that variance), plus the Sun's own disc. It was a Phong lobe of peak ~0.6 of a white
            // surface whose width shrank as the waves were filtered flat: a sub-pixel disc or nothing (user snap 9).
            {
                vec3  hv   = normalize(sunDir - dir);
                float nh   = max(dot(waveN, hv), 1e-3);
                float nv   = max(dot(waveN, -dir), 1e-3);
                // The shadowing and masking are the WAVE FIELD's, taken against the mean sea surface (Saunders 1967, the
                // Cox-Munk glitter model: the slope variance below is the whole field's). They were taken against the
                // resolved wave normal, and the glint was cut wherever that normal faced away from the Sun: under a low
                // Sun the back slopes of every resolved wave went black and the glitter shrank to lines along the crests
                // (2026-10-27, issue 20261027_001448 shot 1, "the specular flashes should be much more intense").
                float nl   = dot(surfUp, sunDir);
                float nvM  = max(dot(surfUp, -dir), 1e-3);
                float wind = 7.0 * clamp(seaState, 0.2, 2.5);
#ifdef SEA_GLITTER   // "Sun's path from the lost waves" (default 0): the variance the drawn normal really lacks
                float s2   = (0.003 + 0.00512 * wind) * seaVarK + 2e-5
                           + mix(0.06 * seaRoughFoot, seaLostVar(seaFootW, max(max(0.5, dist * 0.0008), 0.5 * seaFootW), waveBlend), cloud.seaCycB[0].w);
#else
                float s2   = (0.003 + 0.00512 * wind) * seaVarK + 0.06 * seaRoughFoot + 2e-5;
#endif
                float c2   = nh * nh;
                float D    = exp(-(1.0 - c2) / (c2 * s2)) / (PI * s2 * c2 * c2);
                float F    = 0.02 + 0.98 * pow(1.0 - max(dot(hv, -dir), 0.0), 5.0);
                // Smith shadowing-masking (Beckmann, Walter's rational fit): at a grazing view most facets that would
                // glint are hidden behind the waves in front of them.
                float sq   = sqrt(s2);
                float aV   = nvM / (sq * sqrt(max(1.0 - nvM * nvM, 1e-6)));
                float aL   = max(nl, 1e-3) / (sq * sqrt(max(1.0 - nl * nl, 1e-6)));
                float gV   = aV < 1.6 ? (3.535 * aV + 2.181 * aV * aV) / (1.0 + 2.276 * aV + 2.577 * aV * aV) : 1.0;
                float gL   = aL < 1.6 ? (3.535 * aL + 2.181 * aL * aL) / (1.0 + 2.276 * aL + 2.577 * aL * aL) : 1.0;
                float glint = nl > 0.0 ? PI * F * D * gV * gL / (4.0 * nv) : 0.0;
#ifndef SKY_LITE   // (its size budget)
                glint *= cloud.surgeInfo.z;   // "Sea glitter (Sun)" (2026-10-27, issue 20261027_001448)
#endif
#ifdef SKY_SUN_SHADOW
                // Glitter: the lobe above is the pixel's MEAN; a sea is millions of facets, the few tilted right each
                // mirroring the Sun's whole disc. Where they cover a small share fs of the surface the light comes as
                // sparkles. 0.4 of the light stays the smooth path: sparkles past the display's white lose energy.
                // (2026-10-27, issue 20261027_180609 "a screen-space mess ... pixels shifting around on a timer"): the
                // sparkles were a hash of the SCREEN pixel (2 x 2 blocks) and of a 6-per-second time bin, tied to nothing
                // on the sea. Now they are FACETS ON THE SEA: a world-fixed lattice on the wave field's own coordinates
                // (posM), cells 0.25 m x 2^k about two pixel footprints along and across the view (two levels blended,
                // as the city glitter's; lattice orientation below), each cell one facet whose unresolved slope (the glint's own variance s2, Beckmann: N(0,
                // s2 / 2) per axis) turns continuously with time (two Gaussians rotated at the cell's own rate: still
                // N(0, s2 / 2) at every instant). The cell flashes while that slope is within r of the slope that mirrors
                // the Sun to the eye (from the resolved wave normal), r^2 set so the chance of a flash is q = fs x the
                // facets the cell stands for, and then carries glint / q (energy kept on average). A sparkle stays on its
                // patch of water as the camera moves, lasts as long as its facet takes to turn through the Sun's image,
                // and the field follows the waves' slopes; from high up a cell holds many facets, q -> 1: the mean.
                {
                    float fs     = glint / max(F * 1.8e5, 1e-6);
                    float footX  = pixAngle * dist;                              // a pixel across the view, m
                    float footA  = footX / max(abs(dot(dir, surfUp)), 0.02);     // ... and along it
                    // The lattice is turned to the view's azimuth in 22.5-deg steps (the two nearest cross-faded) and its
                    // cells are ~2 pixel footprints along each of its axes, so a cell is ~2 x 2 pixels on screen at any
                    // grazing angle (a square cell is tens of pixels wide across a grazing view, or sub-pixel along it:
                    // aliased noise). Each orientation's lattice is fixed on the sea; turning the camera fades between two.
                    vec2  hz     = dir.xy / max(length(dir.xy), 1e-6);
                    // The lattice is read at the UNJITTERED ray's point on the sea (the sky TAA's sub-pixel jitter moves
                    // a grazing ray's sea point by up to half a cell along the view: a sparkle switched cells phase by
                    // phase, and the resolve takes a sparkle at once).
                    vec2  posC   = posM;
#ifdef SKY_TAA
                    {
                        float c0 = dot(gDirTaa0, surfUp);
                        if (c0 < -0.004)
                            posC -= (dir * dist - gDirTaa0 * (dist * dot(dir, surfUp) / c0)).xy;
                    }
#endif
                    float azS    = atan(hz.y, hz.x) / 0.39269908;
                    float o0     = floor(azS);
                    float frO    = azS - o0;
                    // The slope that mirrors the Sun, in the resolved normal's frame.
                    vec3  tA     = normalize(abs(waveN.z) < 0.9 ? cross(waveN, vec3(0.0, 0.0, 1.0)) : cross(waveN, vec3(1.0, 0.0, 0.0)));
                    vec3  tB     = cross(waveN, tA);
                    vec2  mS     = vec2(dot(hv, tA), dot(hv, tB)) / nh;
                    float m2     = dot(mS, mS);
                    float sigA   = sqrt(0.5 * s2);
                    float wSum   = 0.0;
                    bool  lit    = false;
                    float qMin   = 1.0;
                    [[dont_unroll]] for (int j = 0; j < 4; ++j) {
                        float oj  = o0 + float(j & 1);
                        float th  = oj * 0.39269908;
                        vec2  ax  = vec2(cos(th), sin(th));
                        float cd  = abs(dot(ax, hz)), sd = sqrt(max(1.0 - cd * cd, 0.0));
                        // The pixel footprint's extent along the lattice's axes (u ~ along the view, v across it).
                        float eu  = 2.0 * sqrt(footA * footA * cd * cd + footX * footX * sd * sd);
                        float ev  = 2.0 * sqrt(footA * footA * sd * sd + footX * footX * cd * cd);
                        // Cells follow the footprint below 0.25 m too, to 1/32 of it (2026-10-27, the eye at the surface:
                        // floored at 0.25 m a cell was tens of pixels a few metres off and a flash lit it whole, a white
                        // quad: "pixelated"); a cell under 0.25 m holds the 150 facets' density, 150 (C / 0.25 m)^2.
                        float lu  = log2(max(eu / 0.25, 0.03125)), lvv = log2(max(ev / 0.25, 0.03125));
                        float fl  = 0.5 * (fract(lu) + fract(lvv));
                        float ku  = floor(lu) + float(j >> 1), kv = floor(lvv) + float(j >> 1);
                        float Cu  = 0.25 * exp2(ku), Cv = 0.25 * exp2(kv);
                        float qL  = clamp(fs * max(min(150.0, 2400.0 * Cu * Cv), Cu * Cv / 0.09), 0.02, 1.0);
                        float wL  = 1.0;                                          // the mean, for q -> 1
                        if (qL < 0.999) {
                            vec2  pl  = vec2(dot(posC, ax), dot(posC, vec2(-ax.y, ax.x)));
                            ivec2 cid = ivec2(floor(pl / vec2(Cu, Cv)));
                            uint  oid = uint(int(oj) & 15);
                            uint  hh  = uint(cid.x) * 0x8da6b343u ^ uint(cid.y) * 0xd8163841u
                                      ^ (uint(ku + 7.0) * 0xcb1ab31fu + uint(kv + 7.0) * 0x165667b1u + oid * 0x27d4eb2du);
                            hh ^= hh >> 16; hh *= 0x7feb352du; hh ^= hh >> 15; hh *= 0x846ca68bu; hh ^= hh >> 16;
                            uint  h2  = hh * 0x9e3779b9u + 0x632be5abu;
                            h2 ^= h2 >> 15; h2 *= 0x2c1b3c6du; h2 ^= h2 >> 12;
                            vec4  u   = vec4(float(hh & 0xFFFFu), float(hh >> 16), float(h2 & 0xFFFFu), float(h2 >> 16)) / 65536.0
                                      + 1.0 / 131072.0;
                            // Two Gaussian pairs (Box-Muller) and the facet's own rate (0.6-2.4 rad/s).
                            float ra  = sqrt(-2.0 * log(u.x)), rb = sqrt(-2.0 * log(u.z));
                            vec2  g1  = ra * vec2(cos(6.2831853 * u.y), sin(6.2831853 * u.y));
                            vec2  g2  = rb * vec2(cos(6.2831853 * u.w), sin(6.2831853 * u.w));
                            float om  = 0.6 + 1.8 * fract(u.x * 7.31 + u.w * 3.17);
                            float ph  = om * mod(pc.waveTime, 6283.1853) + 6.2831853 * fract(u.y * 5.13 + u.z * 2.71);
                            vec2  tS  = sigA * (g1 * cos(ph) + g2 * sin(ph));
                            // r^2 so that P(|t - m| < r) = q: the slope pdf at m is exp(-m2 / s2) / (pi s2).
                            // The disc stays small enough for that (2026-10-27, the eye at the surface): where the mirror slope
                            // is out in the tail (m2 > ~2 s2) the r^2 that makes the chance q at the pdf's value at m outgrew
                            // the distribution (q s2 e^(m2 / s2)): the disc took in its centre, nearly every cell flashed at
                            // 1 / q and the tail glinted up to 50x its mean — a band of white cells off the glitter path,
                            // whole white quads near the eye. Capped where the pdf is still near-constant over it (r <= s2 /
                            // (2 |m|), r <= sigma), its real chance pL <= q, and the rest of the cell's energy (1 - pL / q)
                            // stays smooth: E[w] = 1 at any m.
                            float xS  = m2 / s2;
                            float r2  = min(qL * s2 * exp(min(xS, 30.0)), min(0.5 * s2, s2 / (4.0 * max(xS, 1e-6))));
                            float pL  = r2 * exp(-xS) / s2;
                            vec2  dS  = tS - mS;
                            // A soft edge (2026-10-27, the matrix suite's sea / storm cells): mS is this pixel's own
                            // (jittered) wave normal's, so a hard |t - m| < r drew each facet's edge pixels lit or dark by
                            // the jitter phase. 1 - smoothstep(0.6, 1.4) of (d / r)^2 has the same area as the disc (energy
                            // kept), and only the core (inside 0.6) is flagged for the sky TAA to take whole.
                            float xr  = dot(dS, dS) / max(r2, 1e-30);
                            wL  = (1.0 - smoothstep(0.6, 1.4, xr)) / qL + (1.0 - pL / qL);
                            lit = lit || (xr < 0.6 && qL < 0.5);
                        }
                        wSum += ((j & 1) == 0 ? 1.0 - frO : frO) * ((j >> 1) == 0 ? 1.0 - fl : fl) * wL;
                        qMin  = min(qMin, qL);
                    }
                    if (qMin < 0.999 && glint > 1e-4) {
                        glint *= 0.4 + 0.6 * wSum;
                        if (lit) gSeaSpark = 1.0;
                    }
                }
                surfColor += sunSpecTint * sunTransMax * min(glint, 4000.0) * directSun;
#else
                surfColor += sunSpecTint * sunTransMax * min(glint, 400.0) * directSun;
#endif
            }
#if !defined(SKY_LITE) && !defined(SKY_ENV)
            // Reflect-Orbital beam glitter on the sea (2026-12-06): Beckmann microfacet lobe toward the converged
            // mirror direction bvSeaL (+ 0.004 slope variance for the multi-mirror angular spread).
            if (bvSeaE > 1e-4) {
                float nlB  = dot(surfUp, bvSeaL);
                if (nlB > 0.0) {
                    vec3  hvB  = normalize(bvSeaL - dir);
                    float nhB  = max(dot(waveN, hvB), 1e-3);
                    float nvB  = max(dot(waveN, -dir), 1e-3);
                    float nvMB = max(dot(surfUp, -dir), 1e-3);
                    float wndB = 7.0 * clamp(seaState, 0.2, 2.5);
                    float s2B  = (0.003 + 0.00512 * wndB) * seaVarK + 0.06 * seaRoughFoot + 0.004;
                    float c2B  = nhB * nhB;
                    float DB   = exp(-(1.0 - c2B) / (c2B * s2B)) / (PI * s2B * c2B * c2B);
                    float FB   = 0.02 + 0.98 * pow(1.0 - max(dot(hvB, -dir), 0.0), 5.0);
                    float sqB  = sqrt(s2B);
                    float aVB  = nvMB / (sqB * sqrt(max(1.0 - nvMB * nvMB, 1e-6)));
                    float aLB  = max(nlB, 1e-3) / (sqB * sqrt(max(1.0 - nlB * nlB, 1e-6)));
                    float gVB  = aVB < 1.6 ? (3.535 * aVB + 2.181 * aVB * aVB) / (1.0 + 2.276 * aVB + 2.577 * aVB * aVB) : 1.0;
                    float gLB  = aLB < 1.6 ? (3.535 * aLB + 2.181 * aLB * aLB) / (1.0 + 2.276 * aLB + 2.577 * aLB * aLB) : 1.0;
                    float glB  = PI * FB * DB * gVB * gLB / (4.0 * nvB);
                    surfColor += bvSeaTint * bvSeaE * min(glB, 25.0) GLIT_REST;
                }
            }
#ifdef SEA_GLITTER
            // The satellites' glitter (2026-12-30): beams and flares mirrored by the facets of the waves drawn here.
            if (glitK > 0.0) {
                int   gN = int(cloud.seaCycB[1].z + 0.5);
                vec2  gH = imageLoad(cloudFarImg, glitOrg(imageSize(cloudFarImg), gN)).xy;   // what there is: beams, flares
                if ((gH.x > 0.0 && bvSeaE > 1e-4) || gH.y > 0.0) {
                    float fX = pixAngle * dist, fA = fX / max(abs(dot(dir, surfUp)), 0.02);
                    vec2  posC = posM;                       // the unjittered ray's sea point (the Sun's sparkles, above)
#ifdef SKY_TAA
                    float c0 = dot(gDirTaa0, surfUp);
                    if (c0 < -0.004) posC -= (dir * dist - gDirTaa0 * (dist * dot(dir, surfUp) / c0)).xy;
#endif
                    float s2G = (0.003 + 0.00512 * 7.0 * clamp(seaState, 0.2, 2.5)) * seaVarK
                              + seaLostVar(seaFootW, max(max(0.5, dist * 0.0008), 0.5 * seaFootW), waveBlend);
                    vec4  g   = seaGlitter(dir, waveN, surfUp, dir.xy * dist, posC, fX, fA, s2G, gN);
                    surfColor += (bvSeaTint * (bvSeaE * g.x) + g.yzw * (1.0 - dayFrac)) * (glitK * cloud.seaCycB[0].z * (1.0 - wland.a));
                }
            }
#endif
            // The engine / floodlight / ship lights mirrored by the sea FROM WHERE THEY ARE (2026-10-20, issue
            // 20261020_181339 "Rocket Ocean Flare"): the Sun glint's Beckmann lobe, but with the light's direction taken
            // from this sea point (a light kilometres away is not at infinity) and its irradiance I / d^2 there (suns; I in
            // suns x m^2, the same lifted value that lights the clouds, lightning.frag mode 2). For a Starship 0.9 km above
            // an eye 4.9 km up and 3 km away, the mirror point is 74 deg BELOW the horizon, not the 17 deg an infinitely
            // far source at the rocket's elevation would give: the reflected cloud composite drew it there (a glitter path
            // from the horizon down under the flame). The flames' own Gaussians are dropped from that reflection where
            // they cannot lie on the reflected ray (rEmitBad, in the sky reflection above).
            {
                // Below ~1e-5 (x the night exposure, ~10: 1e-4 of white) a light's glint does not show; the cloud
                // visibility lookup runs only for the pixels where one does.
                const float kSeaLightMin = 1e-5;
                uint  nEL  = min(selCount & 255u, kSkyEngineLightMax);
                vec3  Pe   = dir * dist;                                   // the sea point, about the eye
                float wndL = 7.0 * clamp(seaState, 0.2, 2.5);
                float s2L  = (0.003 + 0.00512 * wndL) * seaVarK + 0.06 * seaRoughFoot + 2e-5;
                float sqL  = sqrt(s2L);
                float nvL  = max(dot(waveN, -dir), 1e-3);
                float aVL  = nvL / (sqL * sqrt(max(1.0 - nvL * nvL, 1e-6)));
                float gVL  = aVL < 1.6 ? (3.535 * aVL + 2.181 * aVL * aVL) / (1.0 + 2.276 * aVL + 2.577 * aVL * aVL) : 1.0;
                float tanHL = tan(pc.fovYRad * 0.5);
                [[dont_unroll]] for (uint li = 0u; li < nEL; ++li) {
                    SkyEngineLight L = selList[kSkyEngineLightBase + li];
                    vec3  lv = L.c.xyz - Pe;
                    float d2 = dot(lv, lv);
                    float E  = L.c.w / (d2 + L.ia.w * L.ia.w);
                    if (!(E * 0.25 / s2L > kSeaLightMin)) continue;   // even the lobe's peak (D = 1 / (pi s2)) would not show
                    vec3  ld = lv * inversesqrt(max(d2, 1e-6));
                    float nl = dot(waveN, ld);
                    if (nl <= 0.0 || dot(surfUp, ld) <= 0.0) continue;
                    vec3  hv = normalize(ld - dir);
                    float nh = max(dot(waveN, hv), 1e-3);
                    float c2 = nh * nh;
                    float Dl = exp(-(1.0 - c2) / (c2 * s2L)) / (PI * s2L * c2 * c2);
                    float Fl = 0.02 + 0.98 * pow(1.0 - max(dot(hv, -dir), 0.0), 5.0);
                    float g  = min(PI * Fl * Dl * gVL / (4.0 * nvL), 400.0) * E;
                    if (g < kSeaLightMin) continue;
                    float aLL = nl / (sqL * sqrt(max(1.0 - nl * nl, 1e-6)));
                    g *= aLL < 1.6 ? (3.535 * aLL + 2.181 * aLL * aLL) / (1.0 + 2.276 * aLL + 2.577 * aLL * aLL) : 1.0;
                    // Hidden by the clouds the eye sees in front of the light (on screen only: the reflected ray's own
                    // clouds are not known here).
                    float vis = 1.0;
                    vec3  lc  = mat3(pc.skyView) * L.c.xyz;
                    if (lc.z < -0.01) {
                        vec2 luv = vec2(lc.x, -lc.y) / (-lc.z * tanHL * 2.0);
                        luv = vec2(luv.x / pc.aspect + 0.5, luv.y + 0.5);
                        if (all(greaterThan(luv, vec2(0.0))) && all(lessThan(luv, vec2(1.0))))
                            vis = cloudPointVisibilityAt(cloudTargetA, cloudTargetB, luv, length(L.c.xyz), 1.0);
                    }
                    surfColor += L.ia.rgb * (g * vis);
                }
            }
#endif

            // Surf and the waterline (2026-09-30, see dShore above).
            if (dShore < 400.0) {
                float footS = pixAngle * dist / max(abs(dot(dir, surfUp)), 0.03);
                // Diffuse surfaces (surf, sand) take the sky's irradiance, not the mirrored sky (review 22).
#ifndef SKY_LITE
                vec3  sunLitS = sunSpecTint * directSun * max(dot(surfUp, sunDir), 0.0)
                              + skyAmbientTerrain * (0.4 * cloud.terrainErosion.w) * skyAmbGate + aurSea;
#else
                vec3  sunLitS = sunSpecTint * directSun * max(dot(surfUp, sunDir), 0.0)
                              + skyAmbientTerrain * (0.4 * cloud.terrainErosion.w) * skyAmbGate;
#endif
#ifndef SKY_LITE
                float surf = footS < 30.0 ? seaBreakers(posM, dShore, gSurfOpen, footS, seaState) : 0.0;
#else
                float surf = 0.0;
#endif
                surf = max(surf, 1.0 - smoothstep(0.0, 4.0, dShore));                 // the swash
                surf *= clamp(0.4 + 0.6 * seaState, 0.0, 1.5) * (1.0 - smoothstep(4.0, 30.0, footS));
                // At night no darker than the water: its light there (a city's on the clouds, the beams') is in the mirrored sky and not in
                // sunLitS, and foam without it drew the breakers and the swash as black lines (issue_20261229_190028).
                vec3  surfL = 0.7 * sunLitS;
#ifndef SKY_LITE   // (its size budget)
                surfL = mix(max(surfL, surfColor), surfL, dayFrac);
#endif
                surfColor = mix(surfColor, surfL, clamp(surf * 0.8, 0.0, 1.0));
                // Waterline coverage: half the pixel is wet sand where the line crosses it.
                float cov = 0.5 * (1.0 - smoothstep(0.0, footS, dShore));
                vec3  wetSand = vec3(0.21, 0.18, 0.13) * sunLitS;
                surfColor = mix(surfColor, wetSand, cov);
            }

            // Whitecaps (2026-09-30): breaking crests once the sea is up. Near: foam on the highest part of each
            // resolved wave, broken up by a finer noise, spreading as the sea state rises; far (unresolved): the
            // mean foam fraction (~Monahan: a few % in a gale, ~10% in a storm) as a brighter albedo, so a stormy
            // sea reads lighter from altitude. Lit by the Sun on its facet and the reflected sky.
            if (cloud.oceanState.w > 0.0) {
                float fs     = smoothstep(1.05, 2.3, seaState);
                float fMean  = 0.12 * fs * fs * cloud.oceanState.w;
                float fNear  = 0.0;
                if (waveCrest >= 0.0 && fs > 0.0) {
                    float thr   = mix(0.76, 0.6, fs);   // the crest values run ~0.35-0.8 (top 5% ~0.7)
                    float brk   = 0.5 + 0.5 * seaNoise(posM * 0.35 + vec2(seaTime * 0.3, 0.0));
                    fNear = smoothstep(thr, thr + 0.1, waveCrest + 0.12 * (brk - 0.5)) * smoothstep(0.1, 0.6, brk)
                          * fs * cloud.oceanState.w;
                }
                float foam = clamp(mix(fNear, fMean, waveBlend), 0.0, 1.0);
                // Foam is a white DIFFUSER, lit like snow on the terrain: the Sun on its facet (in the Sun's colour),
                // the sky's hemispherical irradiance (the terrain's zenith integral x "Terrain sky light") and the
                // Moon. Review 22: it took 0.9 x reflColor as its sky light — the MIRRORED sky along the specular
                // direction, clouds and all — so whitewater showed a sharp reflected image ("mercury").
                NK_DECL(nkS)
                vec3  moonDirF = normalize(NK(nkS).xyz);
#ifndef SKY_LITE
                vec3  foamL = 0.8 * (sunSpecTint * directSun * max(dot(waveN, sunDir), 0.0)
                                     + skyAmbientTerrain * (0.4 * cloud.terrainErosion.w) * skyAmbGate
                                     + aurSea
                                     + vec3(0.92, 0.95, 1.0) * NK_TINT * max(dot(waveN, moonDirF), 0.0)
                                       * smoothstep(-0.03, 0.02, dot(surfUp, moonDirF)) * NK(nkS).w
#ifdef SKY_SENSOR
                                       * (gSensorLive ? kSensorMoonFlux : cloud.moonGain));
#else
                                       * cloud.moonGain);
#endif
#else
                vec3  foamL = 0.8 * (sunSpecTint * directSun * max(dot(waveN, sunDir), 0.0)
                                     + skyAmbientTerrain * (0.4 * cloud.terrainErosion.w) * skyAmbGate
                                     + vec3(0.92, 0.95, 1.0) * NK_TINT * max(dot(waveN, moonDirF), 0.0)
                                       * smoothstep(-0.03, 0.02, dot(surfUp, moonDirF)) * NK(nkS).w
                                       * cloud.moonGain);
#endif
#ifndef SKY_LITE
                foamL = mix(max(foamL, surfColor), foamL, dayFrac);        // (as the surf's, above)
#endif
                surfColor = mix(surfColor, foamL, foam);
            }

            // Ocean debug views (harness `debugview 40..45`): 40 the sky reflection (x fresnel off), 41 fresnel /
            // reflWaterK / reflStr, 42 sea state (/2) / crest / blend, 43 the whole surface before the moon and glints,
            // 44 the wave normal, 45 the shore distance (r < 0 land side .. g water, /100 m).
#ifndef SKY_NO_DEBUG_VIEWS
            {
                int dvo = int(cloud.terrainDebugView + 0.5);
                if ((dvo >= 40 && dvo <= 45) || dvo == 50) {
                    vec3 dbg = vec3(0.0);
                    if      (dvo == 40) dbg = reflColor * 0.05;
                    else if (dvo == 41) dbg = vec3(fresnel * 2.0, reflWaterK, reflStr * 2.0);
                    else if (dvo == 42) dbg = vec3(seaState * 0.5, max(waveCrest, 0.0), waveBlend);
                    else if (dvo == 43) dbg = surfColor;
                    else if (dvo == 44) dbg = waveN * 0.5 + 0.5;
                    else if (dvo == 50) dbg = vec3(cloudShadowT, dbgReflUV.z, 0.0);
                    else                dbg = vec3(clamp(-dShore / 100.0, 0.0, 1.0), clamp(dShore / 100.0, 0.0, 1.0), 0.0);
                    terrainDebugColor  = dbg;
                    terrainDebugActive = true;
                }
            }
#endif

            // Moon glint on ocean — nighttime only, dims with phase (new moon = brightest Earth).
            NK_DECL(nkG)
            if (NK(nkG).z > limbZ && NK(nkG).w > 0.01) {
                vec3  moonDir3o = normalize(NK(nkG).xyz);
                float mSpecPow  = 120.0;
                float mNrm      = (mSpecPow + 8.0) / (PI * 8.0);
                surfColor += pow(max(0.0, dot(reflect(dir, waveN), moonDir3o)), mSpecPow) * NK_TINT
                           * mNrm * NK(nkG).w * clamp(NK(nkG).z, 0.0, 1.0)
                           * 0.006 * (1.0 - dayFrac);
            }

            // (Aurora ground glow on the sea removed 2026-09-30 at the user's request: it read as a green wash.)
            // Mirror satellite flare glints — own small independent capped atomic-append list
            // (flare architecture overhaul), decoupled from the deleted per-pixel corona system.
            // Now also occlusion-aware (previously had NONE at all): sampled at each entry's own
            // screen position, the same technique already proven this session for the corona loop.
#ifndef SKY_ENV
            {
                // 2026-09-30: skipped outright where its result is multiplied by zero (day, or above ~8 km where
                // altFade is 0): the list is up to 512 entries and each paid two texture fetches per ocean pixel
                // (6 ms of the sky pass looking down on the sea from orbit). The specular test comes first too.
                float gW = (1.0 - dayFrac) * altFade * cloud.oceanGlintGain GLIT_REST;   // (the glitter in their place on rough water)
                uint fCount = (gW > 1e-5) ? min(oceanGlintBuf.oceanGlintCount, kOceanGlintMax) : 0u;
                float tanHFg = tan(pc.fovYRad * 0.5);
                for (uint fi = 0u; fi < fCount; ++fi) {
                    float flux = oceanGlintBuf.oceanGlintEntries[fi].w;
                    // Floor and gain are the Ocean tab's "Flare refl floor" / "Ocean flare refl"
                    // (CloudParams UBO, 2026-09-26). Both default to the constants that were
                    // hardcoded here before then: 2.0 was this cutoff, and a gain of 1.0 is the old
                    // look. Raising the floor is the surgical control for "a mild satellite lights
                    // up the water" — the entry is dropped before any per-pixel work, where the gain
                    // dims the spectacular glints by the same factor.
                    if (flux < cloud.oceanGlintMinFlux) continue;
                    vec3 fe = normalize(oceanGlintBuf.oceanGlintEntries[fi].xyz);
                    if (fe.z < limbZ - 0.02) continue;
                    if (dot(reflect(dir, waveN), fe) < 0.9) continue;   // pow(., 80) < 2e-4: nothing to draw
                    vec3 feCam = mat3(pc.skyView) * fe;
                    if (feCam.z >= -0.01) continue;
                    vec2 feUV = vec2(feCam.x, -feCam.y) / (-feCam.z * tanHFg * 2.0);
                    vec2 feScreenUV = vec2(feUV.x / pc.aspect + 0.5, feUV.y + 0.5);
                    float feCloudOccl = dot(texture(cloudTargetB, feScreenUV).rgb, vec3(1.0 / 3.0));
                    float feTerrainOccl = (texture(sceneDepthTex, feScreenUV).r >= kNoSurfaceT * 0.5) ? 1.0 : 0.0;
                    float fSpecPow = 80.0;
                    float fNrm     = (fSpecPow + 8.0) / (PI * 8.0);
                    float fIntens  = clamp(log2(max(flux, 1.0)) / 10.0, 0.0, 1.0);
                    surfColor += pow(max(0.0, dot(reflect(dir, waveN), fe)), fSpecPow)
                               * fNrm * fIntens * 0.008 * vec3(1.2, 1.1, 1.0) * (1.0 - dayFrac) * altFade
                               * feCloudOccl * feTerrainOccl * cloud.oceanGlintGain GLIT_REST;
                }
            }
#endif
        }
#endif // !SKY_TERRAIN_ONLY

        // ── Reflect-Orbital beam ground-spot (C12) ──────────────────────────────────────────
        // Applies uniformly to whichever branch above produced surfColor (terrain or ocean) —
        // deliberately placed after both, not inside either. Physically a different quantity
        // from cloud_march.comp's volumetric in-scatter term above the surface: this is direct
        // irradiance landing ON the ground, so unlike the volumetric term it does NOT get
        // dimmer in fully clear air — the shadow lookup below only accounts for intervening
        // cloud, not "is there scattering medium to see the beam in" (there's no beam here to
        // see, just a lit patch of ground).
        // (Kept in SKY_LITE — the ground-spot loop is bounded by groundBeamCount and measured
        // cheap; beams are a wanted feature and run fine at the Planetarium tier.)
#if !defined(SKY_ENV) && !defined(SKY_LITE)   // the MAIN observer's ENU frame; Planetarium has no beams (bit 128)
        // (2026-11-24: with the beam light volume the beams light the ground above (bvGroundLight); this loop then runs only
        // for a solar park's panels, whose glint is per beam.)
        bool bvOn = bvAnySite();
        if ((cloud.dbgDisableMask & 128u) == 0u) {
            const float kBeamGroundScale = 4e-8;
            // Normalized against the slider's default (0.05, see SatelliteSim.h) so existing
            // footprint brightness is unchanged at default gain, while still scaling together
            // with cloud_march.comp's sky glow (C12 follow-up #18) — one shared control instead
            // of two independently-tuned pieces, so raising/lowering it visually reads as one
            // continuous beam rather than a mismatched ground patch under an unrelated sky ray.
            float skyGlowNorm = cloud.beamSkyGlowGain / 0.05;
            // Site-referenced (C12 follow-up #5): beams are now written unconditionally by any
            // satellite above the OBSERVER's own orbital horizon, not gated by the ground
            // target's local horizon — so cloud.beamMaxRangeM (settings-tunable, follow-up #6) is
            // the render-time "is the observer close enough to this site" cutoff. Perf follow-up:
            // that cutoff is now applied ONCE, CPU-side, when GroundBeamsBuf is built each frame
            // (see its declaration above) rather than redone here per ground-hit pixel against
            // the full raw list — this loop's trip count is the real cost, not the comparison.
            // 2026-08-10: the loop body is now almost entirely per-pixel work. Everything that
            // did not vary across the screen — the range fade keyed to the chosen target's site,
            // the 5-degree elevation fade, the per-beam cloud shadow attenuation, and the
            // obsPos+satENU / raySphere solve for the beam's REAL ray/ground intersection (two
            // sqrts) — was hoisted to the CPU, which already visits these entries once per frame
            // when it builds GroundBeamsBuf. That loop measured 1.59 ms of this shader at Medium in
            // the Anchorage worst-case sweep, on a list sitting at its full GROUND_BEAM_MAX cap, so
            // every ground-hit pixel paid all of it 256 times.
            //
            // The squared-distance reject is now FIRST rather than last: a pixel nowhere near a
            // landing spot costs one 2D subtract, one dot and one compare per beam, and the two
            // Gaussians (the only genuinely per-pixel maths left) are reached only by pixels that
            // are actually inside a footprint. Working in squared distance also drops the
            // length() sqrt the old reject needed.
            int activeBeamCount = int(min(groundBeamCount, GROUND_BEAM_MAX));
            // With the volume: only the beams of sites beyond its boxes (first groundBeamPad1 entries, the CPU sorts them
            // there), unless a solar park's panels need every beam's glint.
            int nUncov = bvOn ? int(min(groundBeamPad1, GROUND_BEAM_MAX)) : activeBeamCount;
            if (solarCov <= 0.0) activeBeamCount = nUncov;
            for (int bi = 0; bi < activeBeamCount; ++bi) {
                vec2  d  = hitPt.xy - groundBeams[bi].groundHitXY;
                float d2 = dot(d, d);
                if (d2 > groundBeams[bi].cutoffSq) continue;
                float w = groundBeams[bi].weight;
                if (w <= 0.0) continue;

                vec3  toSat  = solarOctDecode(groundBeams[bi].dirOct);
                // Project horizontal displacement perpendicular to the slanted beam ray -> exact 1/sin(elev) ground ellipse.
                float dProj  = dot(d, toSat.xy);
                float dPerp2 = max(d2 - dProj * dProj, 0.0);
                float u      = sqrt(dPerp2 * groundBeams[bi].invFootprintSq);
                if (u > 1.15) continue;
                // 2026-12-06 audit (== beam_vol.glsl bvDisk): limb-darkened solar disk softened over 0.68..1.12 R.
                float disk   = (1.0 - 0.30 * min(u * u, 1.0)) * (1.0 - smoothstep(0.68, 1.12, u)) * 1.3996;

                // The spot's light on the ground's own brightness (it was the same for every surface; a
                // solar park's dark glass takes its share), plus the panels' glass mirroring the satellite:
                // the beam's light comes from one point, so the glint is a sharp path across the rows.
                vec3  bTint  = vec3(1.0, 0.97, 0.92) * bvAirTint(toSat.z, max(length(hitPt) - R_EARTH, 0.0), cloud.atmosRayleighGain);
                // The spot's PHYSICAL irradiance in Suns (2026-12-16, issue_20261215_194909; == the light volume's
                // A F cos(i) / (pi R^2), sat_orbit.comp `intensity` x cv2.beam.w): w carries the fades, the cloud's
                // shadow, the air and sin(elevation). It was 4e-8 x 2 x intensity x "Beam sky glow" / 0.05 with no
                // 1 / (pi R^2): ~4 x the physical at the defaults, whatever the spot's size, in the eye's frames and
                // (with no pre-gain) in the sensor's.
                float bEp    = w * cv2.beam.w * groundBeams[bi].invFootprintSq * (1.0 / PI) * disk;
                // The eye: the site's display scale (GroundBeam.dispK, the CPU's bvSiteScale of the site's summed light)
                // x "Beam light on cloud", as the volume's sites are drawn (bvGroundLight above), so a site keeps its
                // brightness when it loses or wins a box. The sensor's physical render: x G (cv2.beam.z = G / 4, as the
                // volume's ground). Live View: the physical value, in u.
                float bEd    = bEp * groundBeams[bi].dispK * cv2.beam.z;
                // The panels' glint keeps the eye's old scale (a look: at the display scale one mirror's glint would be
                // ~150 x brighter than it has been); the sensor's is the physical irradiance x the lobe.
                float bEg    = kBeamGroundScale * w * 2.0 * disk * skyGlowNorm;
#ifdef SKY_SENSOR
                if ((gSensorFlags & 1) == 0) {
                    bEd = gSensorLive ? bEp : bEp * cv2.beam.z * 4.0;
                    bEg = bEd;
                }
#endif
                // Uncovered sites match bvGroundLight: shade terrain albedo & slope normal (w already includes sinElev).
                if (bi < nUncov) {
                    float uSkyV = 0.5 + 0.5 * dot(shadingN, normalize(hitPt));
                    surfColor += dayColor * bTint * (bEd * (1.0 - dayFrac) * solarDiffK)
                               * (max(dot(shadingN, toSat), 0.0) / max(toSat.z, 0.15) + 0.12 * uSkyV);
                }
                if (solarCov > 0.0)
                    surfColor += bTint * (bEg * solarCov * solarGlint(solarN, -dir, toSat, solarS2));
            }
        }
#elif defined(SKY_REFL)
        // Distant/uncovered Reflect Orbital ground beam spots in sharp mirror reflections (groundBeamsBuf binding 21).
        if ((cloud.dbgDisableMask & 128u) == 0u && groundBeamCount > 0u) {
            bool bvOn = bvAnySiteRefl();
            int activeBeamCount = bvOn ? int(min(groundBeamPad1, GROUND_BEAM_MAX))
                                       : int(min(groundBeamCount, GROUND_BEAM_MAX));
            if (activeBeamCount > 0) {
                vec3 hitE = hitPt.x * enuX + hitPt.y * enuY + hitPt.z * enuZ;
                vec3 mX, mY, mZ;
                enuBasis(cloud.envMainObsDir.xyz, mX, mY, mZ);
                vec2 hitMainXY = vec2(dot(hitE, mX), dot(hitE, mY));
                const float kBeamGroundScale = 4e-8;
                float skyGlowNorm = cloud.beamSkyGlowGain / 0.05;
                for (int bi = 0; bi < activeBeamCount; ++bi) {
                    vec2  d  = hitMainXY - groundBeams[bi].groundHitXY;
                    float d2 = dot(d, d);
                    if (d2 > groundBeams[bi].cutoffSq) continue;
                    float w = groundBeams[bi].weight;
                    if (w <= 0.0) continue;
                    vec2  oe = unpackSnorm2x16(groundBeams[bi].dirOct);
                    vec3  od = vec3(oe, 1.0 - abs(oe.x) - abs(oe.y));
                    if (od.z < 0.0) od.xy = (1.0 - abs(od.yx)) * vec2(od.x >= 0.0 ? 1.0 : -1.0, od.y >= 0.0 ? 1.0 : -1.0);
                    vec3  toSat  = normalize(od);
                    float dProj  = dot(d, toSat.xy);
                    float dPerp2 = max(d2 - dProj * dProj, 0.0);
                    float u      = sqrt(dPerp2 * groundBeams[bi].invFootprintSq);
                    if (u > 1.15) continue;
                    float disk   = (1.0 - 0.30 * min(u * u, 1.0)) * (1.0 - smoothstep(0.68, 1.12, u)) * 1.3996;
                    vec3  bTint  = vec3(1.0, 0.97, 0.92) * bvAirTint(toSat.z, max(length(hitPt) - R_EARTH, 0.0), cloud.atmosRayleighGain);
                    surfColor += bTint * (kBeamGroundScale * w * 2.0 * disk * skyGlowNorm);
                }
            }
        }
#endif

        color += surfColor * surfAttn;
    }
#endif // !SKY_ONLY
    SKY_STAGE(5.0)   // the ground, the sea

    // Sky-only snapshot for evalCloudLayer's aerial-perspective term below — everything folded
    // into `color` up to this point is atmosphere/sky (Rayleigh/Mie inscatter, city/beam glow,
    // airglow, moon disc/corona) with no ground/terrain/ocean surface light yet, since that was
    // just added immediately above. See evalCloudLayer's own comment for why this needs to be
    // kept separate from the ground-inclusive `color`.
    // (No flat cloud layers in SKY_LITE, 2026-11-22: evalCloudLayer is not compiled in there.)
#ifndef SKY_LITE
    vec3 skyOnlyColor = color;

    // ── Cloud layers (C3/C4 unified: thin-shell 2D overlays) ─────────────────
    // Layers 0/1 double as the volumetric shell's base/top (same shellAltM values cloudMarch
    // reads below), so their flat paste here must crossfade against cloudMarch's own fade using
    // the SAME kCloud3DFadeStart/End band — not an independent threshold — or the two renders
    // overlap. Layers 2/3 (e.g. a standalone high cirrus deck) are always flat, at full weight.
    //
    // Iterate HIGH INDEX -> LOW INDEX: layers are conventionally ordered by increasing altitude
    // (layer0 = low/near, layer1 = cirrus/far, and any future layer2/3 should follow the same
    // convention). evalCloudLayer composites each call ON TOP of whatever `color` already holds,
    // so the farthest-from-a-ground-observer shell must be drawn FIRST (as background) and the
    // nearest drawn LAST (on top) for correct back-to-front compositing — ascending-index order
    // had this backwards (cirrus drew over the low deck regardless of which was actually nearer).
#ifndef SKY_NO_CLOUDS
    for (int li = 3; li >= 0; --li) {
        if (cloud.layers[li].enabled < 0.5) continue;
#ifdef SKY_REFL
        // Tier 2 bounced-ray Cloud v2 reflection already covers low/mid/cirrus/storm decks; skip flat stand-ins.
        if (reflCloudUsed && li < 2) continue;
#elif !defined(SKY_ENV)
        // The volumetric clouds draw the low/mid clouds at every distance, so no flat stand-in —
        // unless their march is knocked out (Planetarium/Potato), which leaves the flat layer.
        if (li == 0 && (cloud.dbgDisableMask & 32768u) == 0u) continue;
#endif
        // The 3D->2D weight used to be computed here from observer altitude alone — one value for
        // the entire screen. It now lives inside evalCloudLayer, which knows this ray's own
        // distance to the shell; see the note there.
#ifdef SKY_ENV
        float volumetricPair = 0.0; // no volumetric pass for this viewpoint: every layer flat, full weight
#else
        float volumetricPair = (li < 2) ? 1.0 : 0.0;
#endif
        evalCloudLayer(
            obsPos, dir, tSurface, enuX, enuY, enuZ, sunDirECEF,
            odR_cam, odM_cam,
            // flatCoverageScale / flatSunGainScale calibrate the shared sliders onto this path.
            // Without them one set of values could only ever suit the volumetric OR the flat
            // layer, never both — which is what made the 3D->2D crossfade untunable and forced
            // kCloud3DFadeStart out to 800 km to hide the mismatch.
            cloud.coverage * cloud.layers[li].coverageMult * cloud.flatCoverageScale,
            // flatDensityScale decouples the flat layer's opacity from the volumetric one. They
            // reach opacity by completely different routes — the volumetric accumulates
            // transmittance over many samples, so lowering `density` to soften its shading
            // necessarily thins it; the flat layer multiplies once, so the same value drops
            // straight out as translucency. One shared slider could only ever satisfy one of them.
            cloud.density  * cloud.layers[li].densityMult * cloud.flatDensityScale,
            cloud.sunGain      * cloud.flatSunGainScale,
            cloud.sunGainZenith * cloud.flatSunGainScale,
            cloud.layers[li].shellAltM,
            cloud.layers[li].driftMult,
            cloud.layers[li].alphaMax,
            cloud.layers[li].mipLod,
            cloud.cloudPhase,
            obsEffH, volumetricPair,
            skyOnlyColor,
            color);
    }
#endif
#endif // !SKY_LITE

    // ── Half-resolution cloud composite (C15-perf) ───────────────────────────────
    // cirrusMarch/cloudMarch ran in shaders/cloud_march.comp at half resolution; sample the
    // precomputed result here instead of marching per full-res pixel. Target A: rgb=B_total
    // (combined additive radiance), a=tCloudOcclude (m, -1=none, only set when the cloud is
    // ≥90% opaque — used below for satellite/star depth occlusion, NOT for terrain suppression).
    // Target B: rgb=A_total (combined multiplicative attenuation), a=per-pixel cloud shadow
    // (currently 1.0 — the channel was freed by deleting tEnterCombined and is claimed in the
    // next step).
    // Perf (session 29, resolution-scaling fix): was `gl_FragCoord.xy / (textureSize(
    // cloudTargetA,0)*2.0)`, silently assuming gl_FragCoord always spans the full swap extent —
    // true before renderScale existed, false once sat_sky.frag can render into a SMALLER low-res
    // framebuffer (recordPrePass) while cloudTargetA/B stay sized off the TRUE swap extent
    // (cloud_march.comp's own dispatch is unaffected by renderScale). Dividing by the wrong,
    // larger denominator compressed cloudUV into a shrinking corner of [0,1] as renderScale
    // dropped — reported as clouds drifting off-center and distorting. the sky render-target size (cloud.skyScreenW/H) is always
    // this draw's OWN actual target size, so this now maps to [0,1] correctly regardless of scale.
    // cloudUV/cloudA/cloudB/tCloudOcclude were sampled earlier (right after tSurface), so the
    // moon disc above can be occluded by opaque cloud too — not resampled here.
    // cloudBlock (post-tonemap sun-disc dimming, used below) derived from A_total's luminance
    // rather than a separate stored scalar — A_total already tracks combined opacity closely
    // (→0 when opaque, →1 when clear).
    float cloudBlock    = dot(cloudB.rgb, vec3(1.0/3.0));
    // No terrain-suppression test any more. cloud_march.comp now clamps every layer (cloud,
    // cirrus, aurora, airglow-red) and every beam to the shared scene depth at march time, so
    // whatever reached this composite is already correctly occluded — per layer, and with real
    // partial truncation where a ridge pokes into a shell, which the old single-scalar gate
    // could not express at all.
    // Aurora rides along inside cloudA.rgb (B_total) now — folded in by cloud_march.comp's
    // auroraMarchCS, with its own cloud-suppression already applied there using the local cloud
    // opacity. No separate aurora term needed here; it is terrain-occluded at march time along
    // with everything else in the composite.
    // (A satellite mesh in front of the cloud: mesh_deferred_light.comp, which composites the meshes over this pass.)
#ifdef SKY_SENSOR
    // The clouds arrive marched in the eye's eclipse light: to the photometric one (eclipse.glsl), at their mean distance.
    if (cloud.moonMisc.y > 0.5 && tAirFrontM < 1e11 && (gSensorFlags & 1) == 0) {
        vec3  pC = (obsPos + dir * tAirFrontM) * 1e-3;
        float hC = max(length(pC) * 1000.0 - R_EARTH, 0.0), vC = eclipseSunVis(pC, sunDir, 0.0);
        cloudA.rgb *= (vec3(vC) + 0.25 * eclipseSkyLight(pC, sunDir, hC)) / max(vec3(vC) + 0.25 * eclipseSkyLightEye(pC, sunDir, hC), vec3(1e-6));
    }
#endif
    color = color * cloudB.rgb + cloudA.rgb + (cityGlowFront + airFront) * (vec3(1.0) - cloudB.rgb);
    SKY_STAGE(6.0)   // the half-size composite
#ifdef SKY_ENV
    // From orbit the curtains are in front of every cloud deck: added on top.
    color += envAurora(obsPos, dir, tSurface, enuX, enuY, enuZ, sunDirECEF);
#endif
#ifdef SKY_SENSOR
    {
        // The tap (header note). Everything in `color` is x G here: the night terms through their gains, the Sun's
        // through the Sun / sky table stored x G (cloud_v2_sunlut.comp: the march, the ground's sky light) and the
        // air's in-scatter above; G ramps up through twilight (SatelliteSim::photoSceneBegin).
        vec3  sU     = color / gSensorG;
        float cloudT = clamp(cloudBlock, 0.0, 1.0);
        // (City light on the clouds: the march's own term in the physical gain set, cloud_v2_march.comp "CITY LIGHT FROM
        // BELOW" / cv2_far_lit.glsl, issue_20261215_202659; it was a flat share added here, after the composite.)
        if (tSurface <= 0.0 && !moonDiscHit && cloudT > 0.0 && (gSensorFlags & 1) == 0) {
            float atmFracS = 1.0 - clamp((obsEffH - 40000.0) / 60000.0, 0.0, 1.0);
            float extS     = pow(10.0, -0.4 * atmExtinctionMag(obsPos, dir, 0.0, cloud.extinctionCoeff));
            if ((gSensorFlags & 2) == 0) {
                // The background: starSkyLum term for term (natural x (1 + skyglow), the Moon, the beams). The twilight
                // ramp is switched off through its uniforms by the sensor's gain set: twilight is the rendered scatter.
                NK_DECL(nkSen)
                float tmS   = clamp(NK(nkSen).z / 0.5, 0.0, 1.0);
                // Term by term in u, each in its own colour (cloud.sensorSkyTint: the term's band factors over the
                // Sun's, photo-mode.md "The sky's colour"): the natural sky, the city's part of darkSkySkyMag (its
                // twilight ramp is off in the sensor's gain set), the Moon's 18 mag/arcsec^2 x its share, the beams'
                // ratio to the natural sky. Their sum is the old single-magnitude chain's.
                float natU   = pow(10.0, -0.4 * (kSkyMagPristine - kSensorUMag));
                float skyMagS = gSensorLive ? darkSkyPollutionMagPhys(dir) : darkSkySkyMag(dir, sunDirENU);
                float ncU    = pow(10.0, -0.4 * (mix(kSkyMagPristine, skyMagS, atmFracS) - kSensorUMag));
                float moonU  = tmS * tmS * NK(nkSen).w * atmFracS * pow(10.0, -0.4 * (18.0 - kSensorUMag));
                // When the physical beam volume is active (bvAnySite()), real per-beam shafts in cloudA.rgb carry the
                // Reflect-Orbital sky scatter; skip the coarse 16-sector model band (issue_20261213_005916).
                float beamU  = bvAnySite() ? 0.0 : beamSkyRatio(dir, obsEffH) * natU;
                // Flag 16: the airglow is rendered (its gain calibrated to half the natural zenith sky): the model's
                // natural sky gives that half up.
                float natOwn = natU * (((gSensorFlags & 16) != 0) ? 1.0 - 0.5 * atmFracS : 1.0);
                vec3  bgU    = cloud.sensorSkyTint[0].rgb * natOwn + cloud.sensorSkyTint[1].rgb * max(ncU - natU, 0.0)
                             + cloud.sensorSkyTint[2].rgb * moonU + cloud.sensorSkyTint[3].rgb * beamU;
                // Behind the clouds, but NOT dimmed by the fog / dust layer (the same allowance as the city light's,
                // on the observer's vertical): haze of albedo ~1 under a near-uniform night sky scatters back in what
                // it takes out of the background; only what comes from one direction (stars, the Milky Way, the
                // zodiacal light) loses to it. The march's city term used to light that layer from the night map's
                // blue base (2 to 4e-9 u along a dark site's horizon); with it off and the background x the full
                // transmittance, the sky fell to 0.35 x within a degree of the terrain (T 0.28 at Owens Valley).
                float hzB = exp(kSensorHazeTau / max(abs(dot(dir, normalize(obsPos))), 0.05));
                sU += bgU * min(cloudB.rgb * hzB, vec3(1.0));
            }
            if ((gSensorFlags & 4) == 0) {
                // The Milky Way: the panorama's luminance through its anchor (kMwRefLum = kMwRefMag mag/arcsec^2, the
                // eye model's slope), as emission behind the air and the clouds. No visibility gate, no look.
                vec3  dirGalS = vec3(dot(dir, cloud.mwBasisRow0.xyz), dot(dir, cloud.mwBasisRow1.xyz), dot(dir, cloud.mwBasisRow2.xyz));
                vec2  mwUVS   = vec2(0.5 + atan(dirGalS.y, dirGalS.x) / (2.0 * PI), 0.5 + asin(clamp(dirGalS.z, -1.0, 1.0)) / PI);
                vec2  mwDxS   = dFdx(mwUVS), mwDyS = dFdy(mwUVS);
                mwDxS.x -= round(mwDxS.x);
                mwDyS.x -= round(mwDyS.x);
                vec3  mwColS  = textureGrad(milkyWayTex, mwUVS, mwDxS, mwDyS).rgb * cloud.mwBasisRow0.w;
                float mwLumS  = dot(mwColS, vec3(0.2126, 0.7152, 0.0722));
                float mwMagS  = darkSkySurfMag(mwLumS, kMwRefLum, kMwRefMag, kMwMagSpread);
                sU += mwColS / max(mwLumS, 1e-8) * (pow(10.0, -0.4 * (mwMagS - kSensorUMag)) * extS) * cloudB.rgb;
            }
            if ((gSensorFlags & 8) == 0 && cloud.eclipticPoleENU.w > 0.0) {
                // The zodiacal light and the gegenschein, in S10 (one 10th-magnitude solar star per square degree =
                // 27.78 mag/arcsec^2 = 2.08e-11 u), after Leinert et al. 1998's table: in the ecliptic 259 S10 at 90
                // degrees from the Sun rising as elongation^-2.23 (3000 at 30), 147 at 135, 180 at the antisolar point;
                // across the ecliptic x exp(-1.5 (sin b / sin elongation)^2) (0.22 over the Sun, 77 at the pole). Only
                // the EXCESS over the pole's 77 is added: the natural sky's 22.0 already holds that all-sky part. (The
                // eye block's shape is a flat window made for the look: through its magnitude anchor it measured 22.0
                // at 30 degrees and 21.8 at 60, where the table has 19.1 and 20.7.)
                float epsS   = degrees(acos(clamp(dot(dir, sunDir), -1.0, 1.0)));
                float sinB   = abs(dot(dir, cloud.eclipticPoleENU.xyz));
                float sLat   = min(sinB / max(sin(radians(min(epsS, 90.0))), 0.004), 1.0); // past 90 degrees: sin b alone
                // Inside 5 degrees the same power law IS the F corona (2026-12-22): at 4 solar radii it gives 1.06e-4 u,
                // Baumbach's r^-2.5 term 0.97e-4; at 10, 1.4e-5 and 1.0e-5. It runs in to the limb, rounder there (the F
                // corona's axis ratio is ~1.3 at 4 radii: the latitude exponent falls to 0.25).
                float eclS10 = (epsS <= 90.0) ? 259.0 * pow(90.0 / max(epsS, 0.25), 2.23)
                                              : mix(259.0, 147.0, smoothstep(90.0, 135.0, epsS))
                                                + 33.0 * smoothstep(155.0, 180.0, epsS);
                float zodS10 = max(eclS10 * exp(-mix(0.25, 1.5, smoothstep(0.0, 10.0, epsS)) * sLat * sLat) - 77.0, 0.0);
                sU += vec3(1.0, 0.98, 0.92) * (zodS10 * 2.08e-11 * extS) * cloudB.rgb;
            }
            // The Sun's disc (issue_20261215_203855: no frame of photo mode drew it), in u. 1 u = E_sun / pi, so the disc's
            // mean radiance above the air is E_sun / (pi rS^2) = 1 / rS^2 u (4.62e4 u at 1 au = 1.85e9 cd/m^2), and with the
            // linear limb darkening I(mu) = I0 (1 - 0.6 (1 - mu)) (mean 0.8 I0) its centre is 1.25 / rS^2. rS = the true
            // angular radius (kSunAngR), not the eye's drawn "Sun size". Through the air along the pixel's own ray (per
            // band), not on a ray that ends on terrain or the sea (tSurface, the block's condition), not on the Moon's disc
            // (moonDiscHit: a solar eclipse), behind the clouds' transmittance: the composite's on this ray and the eye's
            // Sun-line value (cloud.sunCloudT: the Sun past the march's reach, or outside the eye's frame in Live View);
            // the march stops at a transmittance of 0.01, so under ~0.02 the stored value means opaque and the disc fades
            // out over 0.02 - 0.1 as the eye's does (1 % of 4.6e4 u would be a 460-u "Sun" through a thundercloud).
            // The instrument's flare is not here: it is the optics' share of this disc's light
            // (shaders/include/sensor_sun_flare.glsl).
        }
        // The Sun (2026-12-22): its disc (the note above) with the eye's sunspot groups, and its corona. Both through the eye's
        // refraction table, as the Moon's disc is above: with the Moon alone refracted, a totality 65 degrees up had the two
        // 27 arcsec apart and a sliver of photosphere past the Moon (its margin at 2041-04-30 is ~18). The corona
        // x (1 - the Moon's coverage), the disc what the coverage leaves of it, so its limb is one smooth edge over them at every phase, with no case for totality.
        if (tSurface <= 0.0 && cloudT > 0.0 && (gSensorFlags & 1) == 0 && moonCovTaa < 1.0 && sunDirENU.w > limbZ - 0.03
            && cosA > 0.9930) {
            float rS   = max(kSunAngR, 1e-4);
            float pxAS = gSensorPixA;
            // A disc smaller than a pixel is drawn one pixel wide at its flux (pi rE^2 = a pixel at rE = 0.564 px).
            float rE   = max(rS, 0.564 * pxAS);
            vec3  upS  = normalize(obsPos), dTs = dir, onSS = vec3(1.0), angS3;
            vec4  colS = vec4(-1.0);
            {
                bool  rOn = refrInfo.x > 1.5 && refrInfo.z > 0.5;
                float czS = dot(upS, dir);
                vec4  rsS = rOn ? refrLookup(asin(clamp(czS, -1.0, 1.0)), colS) : vec4(0.0);
                vec3  puS = upS - dir * czS;
                puS = dot(puS, puS) > 1e-12 ? normalize(puS) : vec3(0.0);
                for (int c = 0; c < 3; ++c) {
                    float Rc = rsS[c];
                    if (Rc >= 1.0) { onSS[c] = 0.0; Rc = 0.0; }
                    vec3 dt = dir * cos(Rc) - puS * sin(Rc);
                    if (c == 1) dTs = dt;
                    angS3[c] = 2.0 * asin(clamp(0.5 * length(dt - sunDir), 0.0, 1.0));
                }
            }
            vec3  sunTransS = colS.x >= 0.0 ? exp(-refrTau(colS, BETA_R, BETA_M, 0.0)) : exp(-sunPathTauExact(obsPos, dir, BETA_R, BETA_M));
            vec3  cSunT     = min(cloudB.rgb, vec3(cloud.sunCloudT));
            float moonK     = 1.0 - moonCovTaa;
            float I0        = 1.25 / (rE * rE);
            if (min(angS3.r, min(angS3.g, angS3.b)) < rE + pxAS) {
                vec3 covS = clamp((vec3(rE) - angS3) / pxAS + 0.5, 0.0, 1.0) * onSS;   // (the Moon's own ramp, above)
                // What shows is the strip between the two limbs, not the product of two coverages: in a pixel both limbs cross
                // the product left a beaded ring of photosphere through a whole totality (each percent of it is 500 u).
                covS = max(covS - vec3(moonCovTaa), vec3(0.0));
                if (max(covS.r, max(covS.g, covS.b)) > 0.0) {
                    vec3  e1S = normalize(cross(sunDir, abs(sunDir.z) < 0.99 ? vec3(0, 0, 1) : vec3(1, 0, 0)));
                    vec3  e2S = cross(sunDir, e1S);
                    vec2  xyS = vec2(dot(dTs, e1S), dot(dTs, e2S)) / rE;
                    float rrS = min(dot(xyS, xyS), 1.0);
                    float muS = sqrt(1.0 - rrS);
                    float ldS = 1.0 - 0.6 * (1.0 - muS);
                    float spS = (pxAS < 0.5 * rE) ? sensorPhotosphere(xyS.x * e1S + xyS.y * e2S - muS * sunDir, muS, sunDir,
                                                                      pxAS / rE / max(muS, 0.15)) : 1.0;
                    float cloudKnownS = smoothstep(0.02, 0.10, dot(cSunT, vec3(1.0 / 3.0)));
                    sU += (I0 * ldS * spS * cloudKnownS) * covS * sunTransS * cSunT;
                }
            }
            // The corona, in radiance: solarCoronaDyn's structure is in units of 1e-6 of the disc's CENTRE brightness (Baumbach
            // 1937, as in Allen: 1e-6 (0.0532 r^-2.5 + 1.425 r^-7 + 2.565 r^-17); 1.3e-6 at 1.1 radii, 4e-9 at 3, 1.7e-9 at
            // 4). Its r^-2.5 term is the F corona: dust, smooth, drawn as the inner end of the zodiacal light above. The other
            // two are the electrons' and carry the structure. There is no gate: by day the sky (0.1 to 1 u here) is over
            // it, in totality (~1e-4 u) it is over the sky, and an airless eye with the Sun occulted has it alone. Only the
            // cost is gated: where even its brightest strand is under a two-hundredth of what the pixel holds it is not evaluated.
            float rC = length(dTs - sunDir * dot(dTs, sunDir)) / rS;
            if (rC >= 1.0 && rC < kCoronaDynMaxR && onSS.g > 0.5) {
                float cI = 1e-6 * 1.25 / (rS * rS);
                float cMax = cI * (4.0 * (1.425 * pow(rC, -7.0) + 2.565 * pow(rC, -17.0)) + 0.6 * pow(rC, -2.2) + (rC < 1.2 ? 6.0 : 0.0));
                if (cMax > 0.005 * dot(sU, vec3(0.2126, 0.7152, 0.0722)))
                    sU += solarCoronaDyn(dTs, sunDir) * (cI * moonK) * sunTransS
                        * ((corInfo.w > 0.5) ? cloudB.rgb : cSunT);   // (the coronagraph's occulter forces sunCloudT to 0)
            }
        }
        // (a surface's distance carries, in its 12 lowest mantissa bits (5e-4 of the distance; 18 on water, 3%): bits 0-5 the clouds'
        // transmittance in front of it (the city lights drawn as points, SatelliteSimPhotoSceneHook.cpp sceneSurfaceCloudT),
        // bit 6 = water, bits 7-11 its slope variance, 1e-6 .. 0.3 in 31 log steps (the points it mirrors, sceneWater),
        // on water bits 12-17 the skyline of the land it mirrors, 0 .. 0.8 rad in 63 dithered steps (sceneWaterLandE))
        uint waterA = gSeaS2 < 0.0 ? 0u
                    : 64u | (uint(clamp(log(max(gSeaS2, 1e-6) * 1e6) * (31.0 / 12.611538), 0.0, 31.0) + 0.5) << 7)
                          | (uint(clamp(gSeaLandE * (63.0 / 0.8) + fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715)))),
                                        0.0, 63.0)) << 12);
        float surfA = uintBitsToFloat((floatBitsToUint(tSurface) & ~(gSeaS2 < 0.0 ? 4095u : 262143u)) | waterA | uint(cloudT * 63.0 + 0.5));
        outColor = vec4(sU, (tSurface > 0.0) ? surfA : -cloudT);
        return;
    }
#endif

    // ── Auto-exposure tone mapping ─────────────────────────────────────────────
    float dayness  = clamp((sunDirENU.w + 0.2) / 1.2, 0.0, 1.0);
#ifndef SKY_ENV
    // A solar eclipse: the eye adapts to the sky light that is left, exactly as SatelliteSim::skyExposure() (the
    // probes, the bloom and every post-tonemap term use that one). moonMisc.y = 1 + that light while possible.
    if (cloud.moonMisc.y > 0.5) dayness *= clamp(cloud.moonMisc.y - 1.0, 0.0, 1.0);
#endif
    float exposure = mix(EXPOSURE_NIGHT, EXPOSURE_DAY, pow(dayness, 0.4));
#ifndef SKY_ENV
    exposure *= cloud.exposureScale;              // "Exposure (EV)"; SatelliteSim::skyExposure() mirrors it
#endif
#ifdef SKY_ENV
    // HDR out: keep the radiance; the display-space terms below accumulate separately and are
    // divided back by the exposure they were tuned against (linear at their small values).
    vec3 envHdr = color;
    color = vec3(0.0);
    float nightAmt = 1.0 - clamp(dayness * 5.0, 0.0, 1.0);
#else
    // "Highlight roll-off" blends toward 1 - 1/(1 + x + x^2/2): equal to 1 - exp(-x) to second
    // order (same toe and midtones) but with a long shoulder — at x = 4 it is 0.92 where the old
    // curve is 0.98 — so sunlit cloud and the sky around the Sun keep their gradations.
#ifndef SKY_ENV
    // "White balance": chromatic adaptation to the sunlight arriving at the observer (the Chapman
    // column, as the clouds are lit). A 15-degree Sun is cream-yellow and everything it lights read
    // as beige; an eye or a camera adapts to its illuminant. Luminance-preserving, faded out as the
    // Sun sets (twilight keeps its colour).
    if (cloud.whiteBalance > 0.0) {
        // The reference sunlight is the Sun's colour 2 km over sea level under the eye, where cumulus is lit (2026-11-05,
        // light2; cloud.wbRef.x), whatever the eye's height. It was the sunlight AT THE EYE: it swung with a kilometre of the eye's altitude near sunset (user
        // snaps 9-10, pass 13: the same clouds gold, then white, as the observer climbed), so the adaptation was faded out
        // from 11.5 deg of Sun down to 1 deg, exactly where the light turns yellow: every cloud between ~4 and ~11 deg read
        // beige (at 5 deg the lit faces' display b/r 0.69, the shaded faces khaki); and from an aircraft or 45 km up (the
        // Sun at the eye nearly white) a sea of cloud below was not adapted at all. At a fixed height nothing moves with
        // the eye, so the adaptation holds down to "White balance holds to" (6 deg; wbRef.zw = the fade's Sun sines, off at
        // ~1 deg: the last degrees keep their orange). Above 60 km it blends back to the eye's own (200 km: from orbit the
        // frame spans the terminator). wbRef.x < 0 = the eye's height, the old reference (the A/B). 2 km, not sea level: the
        // sea-level Sun is yellower than the light on the clouds (which take "Cloud sunlight Rayleigh", 0.65 in the user's
        // settings), and dividing by it turned a 10-km anvil deck lavender from above (lit b/r 1.6 at 10 deg; 1.45 at 2 km).
        float cW = sunDirENU.z;
        float rW = R_EARTH + ((cloud.wbRef.x < 0.0) ? max(obsEffH, 0.0)
                              : mix(cloud.wbRef.x, max(obsEffH, 0.0), smoothstep(60000.0, 200000.0, obsEffH)));
        // The illuminant is the clouds' own sunlight (2026-11-05, light3; cloud.wbRef.y = "Cloud sunlight Rayleigh", > 0):
        // the cloud march's Sun table takes BETA_R_BASE x that gain plus the ozone (cloud_v2_sunlut.comp sunTransmit). With
        // the sky's Rayleigh (0.98 in the user's settings vs the clouds' 0.65) and no ozone, the reference was yellower than
        // the light it was meant to cancel, and high cloud read lavender from above (18 km, Sun 10 deg: lit b/r 1.27).
        // wbRef.y <= 0: the sky's Rayleigh, no ozone (before light3, the A/B).
        // (Not in the light tiers: SKY_LITE's SPIR-V budget; they have no volumetric clouds to balance.)
#ifdef SKY_SUN_SHADOW
        vec3  bRW  = (cloud.wbRef.y > 0.0) ? BETA_R_BASE * cloud.wbRef.y : BETA_R;
        vec3  oW   = (cloud.wbRef.y > 0.0) ? atmOzoneTau(vec3(0.0, 0.0, rW), sunDirENU.xyz) : vec3(0.0);
        vec3  sunW = exp(-(bRW * (atmColumnInf(rW, cW, H_R) * H_R)
                          + BETA_M * 1.1 * (atmColumnInf(rW, cW, H_M) * H_M) + oW));
#else
        vec3  sunW = exp(-(BETA_R * (atmColumnInf(rW, cW, H_R) * H_R)
                          + BETA_M * 1.1 * (atmColumnInf(rW, cW, H_M) * H_M)));
#endif
        vec3  wb = sunW / max(dot(sunW, vec3(0.2126, 0.7152, 0.0722)), 1e-4);
#ifdef SKY_SUN_SHADOW
        wb = cv2WbLimit(wb);
#endif
        float k  = cloud.whiteBalance * smoothstep(cloud.wbRef.z, cloud.wbRef.w, cW);
        color /= mix(vec3(1.0), clamp(wb, vec3(0.4), vec3(2.5)), k);
    }
#endif
    {
        vec3 xe = exposure * color;
        if (cv2.tone.x > 0.5) {
            color = skyAgX(xe);   // (SKY_LITE too since 2026-11-21: Planetarium's light is the full sky's)
#if defined(SKY_EYE_PHOTO_COLOURS) || defined(SKY_NIGHT_VEIL)
            float hk = 0.0;
#ifdef SKY_EYE_PHOTO_COLOURS
            // At night and in twilight the sky keeps its hue through the tonemap (photo mode's stretch is one curve
            // for all three bands): AgX's luminance, the scene's chromaticity. AgX's look (saturation 1.4 and a power
            // of 1.5 on the encoded curve) multiplies a colour's log ratios several fold in its toe: the natural
            // sky's 1.35 : 1 : 0.80 left it 2.7 : 1 : 0.41 at a night exposure, twilight's 0.46 : 1 : 2.3 came out
            // 0.01 : 1 : 11. Clear sky only (not terrain, and weighted by cloudBlock so clouds keep AgX's look);
            // highlights past half of white go back to AgX's roll-off; off above Sun 0, full from Sun -2 deg.
            hk = eyePhotoK * (1.0 - smoothstep(-0.035, 0.0, sunDirENU.w)) * ((tSurface > 0.0) ? 0.0 : 1.0)
                     * clamp(cloudBlock, 0.0, 1.0);
#endif
#ifdef SKY_NIGHT_VEIL
            // The eye's natural night sky: the same for the airglow bands' part of the pixel's light (eyeNatK: 0 on
            // terrain, by day and in civil twilight). The rest (a city's dome, an aurora, lit cloud) keeps AgX's look.
            hk = max(hk, eyeNatK * clamp(exposure * dot(eyeAgV, vec3(0.2126, 0.7152, 0.0722)) * clamp(cloudBlock, 0.0, 1.0)
                                         / max(dot(xe, vec3(0.2126, 0.7152, 0.0722)), 1e-20), 0.0, 1.0));
#endif
            if (hk > 0.0) {
                const vec3 kY = vec3(0.2126, 0.7152, 0.0722);
                vec3 hp = xe * (dot(color, kY) / max(dot(xe, kY), 1e-20));
                hp = mix(hp, color, smoothstep(0.5, 1.0, max(hp.r, max(hp.g, hp.b))));
                color = mix(color, hp, hk);
            }
#endif
        }
        else
        color = mix(vec3(1.0) - exp(-xe), vec3(1.0) - 1.0 / (vec3(1.0) + xe + 0.5 * xe * xe),
                    cloud.highlightRolloff);
    }
    // ── Orbit colour grade (2026-09-30, against the Artemis II photographs) ───────────────────────
    // Seen from space, a camera's filmic response is far steeper than this tonemap (tuned by eye for the
    // ground): in the Artemis II frames sunlit cloud is ~10x the open sea in linear light, here ~2.5x, so
    // the navy sea read sky-cyan under a milky veil. Fitting the photographs' values to the sim's gives
    // y = 1.16 x^2.2 (display-linear) almost exactly; with a 30% desaturation the sea is their muted navy.
    // cloud.taaJitter.z = "Orbit colour grade" x the altitude ramp (30 -> 300 km), 0 on the ground.
    // Review 11: only where the ground (or the limb, for a ray that misses it) is SUNLIT. The curve was fitted
    // to the day side; applied at night its x^2.2 crushed city light, moonlit cloud, airglow and aurora ~10x
    // (the night side from orbit read nearly black; the user's report). Faded over -6 .. +3 deg of Sun there.
    // (3D spacecraft meshes never take this Earth-fitted grade: they are not drawn by this pass.)
    if (cloud.taaJitter.z > 0.0) {
        vec3  pG   = obsPos + dir * ((tSurface > 0.0) ? tSurface : max(-dot(obsPos, dir), 0.0));
        float dayG = smoothstep(-0.10, 0.05, dot(normalize(pG), sunDir));
        vec3  g  = min(1.16 * pow(max(color, vec3(0.0)), vec3(2.2)), vec3(1.0));
        float lg = dot(g, vec3(0.2126, 0.7152, 0.0722));
        g = mix(vec3(lg), g, 0.7);
        color = mix(color, g, cloud.taaJitter.z * dayG);
    }

    // ── Night ambient floor ────────────────────────────────────────────────────
    float nightAmt = 1.0 - clamp(dayness * 5.0, 0.0, 1.0);
#ifdef SKY_EYE_PHOTO_COLOURS
    // In the night sky's colour (eyeNightHue above), its luminance (0.00103) kept; it was a blue (0.0008, 0.001, 0.002).
    color += mix(vec3(0.0008, 0.001, 0.002), eyeNightHue * 0.00103, eyePhotoK) * nightAmt;
#else
    color += vec3(0.0008, 0.001, 0.002) * nightAmt;
#endif
#endif

#if !defined(SKY_LITE) && !defined(SKY_ENV) && !defined(SKY_SENSOR)
    // The night sky mirrored by the sea (seaNightSky), behind the clouds. Not dimmed by the air between: that air scatters
    // the same sky's light toward the eye, and at the grazing angles where it is thick it gives back about what it takes
    // (dimmed, the sea's last degrees were a black band under the bright horizon from ~200 m up).
    gSeaNight *= clamp(cloudBlock, 0.0, 1.0);
    color += gSeaNight;
#endif

    SKY_STAGE(7.0)   // the exposure and the tone curve

    // ── Milky Way skybox ───────────────────────────────────────────────────────
    // Diffuse galactic-plane glow behind the discrete star catalog (star_point.vert/frag).
    // Visible only from truly dark sites or space, using the same gating shape as CPU's
    // updateStars(): sun-elevation/space detection, moonlight, directional light-pollution dome,
    // and atmospheric extinction. Added post-tonemap like the ambient terms around it (comparably
    // faint) rather than folded into the HDR atmosphere accumulation above.
    //
    // SKY_LITE (Planetarium-tier): cut entirely — the equirect projection's atan2/asin plus the
    // panorama texture fetch are disproportionately expensive on weak GPUs (this is the exact term
    // that sank the Potato experiment). The discrete star catalogue still renders.
#ifndef SKY_LITE
    {
        // Space detection: mirrors CPU's updateStars()/atmFrac — linear fade over the last
        // stretch of the simulated atmosphere shell (40-100km, R_ATMOS-R_EARTH=100km) rather
        // than an 80km-scale-height exponential, which decayed too fast and leaked Milky Way
        // brightness into a clear daytime sky by cloud-deck altitude. Keep in sync with that copy.
        const float kMWSpaceFadeStartM = 40000.0;
        const float kMWSpaceFadeEndM   = 100000.0;
        float atmFracSky = 1.0 - clamp((obsEffH - kMWSpaceFadeStartM)
                                        / (kMWSpaceFadeEndM - kMWSpaceFadeStartM), 0.0, 1.0);
        float nightFactorSky = clamp(-sunDirENU.w * 5.0, 0.0, 1.0);
        // cloud.skyGlareVisibility (CPU-eased sun-glare gate) replaces
        // the old flat 1.0 space target — matches the same replacement in CPU's updateStars().
#ifdef SKY_ENV
        float nightFactorEffSky = mix(envGlareVis, nightFactorSky, atmFracSky); // the viewer's glare
#else
        float nightFactorEffSky = mix(cloud.skyGlareVisibility, nightFactorSky, atmFracSky);
#endif
        // Everything below is x these (visibility, starVis): skipped where one is 0 — by day on the ground, on terrain and
        // sea, behind opaque cloud (2026-10-26: ~0.3-0.6 ms of a 1920x1009 daytime frame, computed to be multiplied by 0).
        if (nightFactorEffSky > 0.0 && tSurface <= 0.0 && !moonDiscHit && cloudBlock > 0.0) {

        // Moonlight suppression — same shape as CPU's moonBrightStar.
        NK_DECL(nkM)
        float tm = clamp(NK(nkM).z / 0.5, 0.0, 1.0);
        float moonBrightSky = tm * tm * NK(nkM).w;
        const float kMWMoonMaxDim = 0.95;

        // Sky background surface brightness for THIS view direction (mag/arcsec^2). Replaces
        // cloud.mwSuppressEased, a single non-directional scalar derived from a MAX over all 16
        // sectors — so a city on one horizon suppressed the Milky Way everywhere, including the
        // darkest part of the sky opposite it. See darksky.glsl for the model.
#ifdef SKY_ENV
        // The pollution dome is the main observer's: from orbit a probe sees the pristine sky; inside the air (a launch
        // pad's mesh, a stage on the pad, 2026-10-20) the observer's dome stands in. A pad near a town lit by a pristine
        // Milky Way through its probe read as pale blue-white tanks brighter than the sky behind them.
        float mwSkyBgMag = mix(kSkyMagPristine, darkSkySkyMag(dir, sunDirENU), atmFracSky);
#else
        float mwSkyBgMag = darkSkySkyMag(dir, sunDirENU);
#endif
        mwSkyBgMag = moonSkyBgMag(mwSkyBgMag, moonBrightSky * atmFracSky);
        // The Reflect-Orbital beams' glow (beamSkyRatio, the stars' term): added to the background as the Moon is, and to
        // the contrast loss as the city glow is (below). It replaced (issue_20261208_232622) a separate linear dim
        // (1 - 0.99 x a compressed R / (R + 1) dome with its own elevation shape), which left the band showing through a
        // lit beam column that had gated every faint star out. Not in a probe / mirror (SKY_ENV): the main observer's.
#ifdef SKY_ENV
        const float mwBeamR = 0.0;
#else
        float mwBeamR = beamSkyRatio(dir, obsEffH);
        mwSkyBgMag = skyBgMagAdd(mwSkyBgMag, mwBeamR);
#ifndef SKY_NO_DEBUG_VIEWS
        // debugview mwskymag (52): r = this background (mag/arcsec^2) as (mag - 10) / 16, g = the contrast the artificial
        // light leaves (1 / (1 + city ratio + beam ratio)), b = the beam ratio as r / (1 + r). Linear: decode the capture's sRGB.
        if (int(cloud.terrainDebugView + 0.5) == 52) {
            terrainDebugColor  = vec3(clamp((mwSkyBgMag - 10.0) / 16.0, 0.0, 1.0),
                                      1.0 / (1.0 + darkSkyArtRatio(dir) + mwBeamR), mwBeamR / (1.0 + mwBeamR));
            terrainDebugActive = true;
        }
#endif
#endif
        // Camera/eye adaptation to a blazing resolved satellite/mirror or sunlit Earth filling the frame
        // (cloud.mwStar2.y = satAdaptMag in magnitudes; 0 on dark ground/night skies): shifts the background
        // threshold identically to point-source adaptation (stars/satellites) so the Milky Way vanishes when
        // dazzled by a reflected Sun or bright Earth limb while staying full-strength on dark-side mirrors.
        float satAdaptK = 1.0;
        if (cloud.mwStar2.y > 0.0) {
            mwSkyBgMag -= cloud.mwStar2.y;
            satAdaptK   = pow(10.0, -0.4 * cloud.mwStar2.y);
        }

        // Atmospheric extinction along THIS ray (atmosphere.glsl) — the same line-of-sight column
        // sat_flare.comp and updateStars() use, so the Milky Way, stars and satellites in one
        // direction dim alike. Deliberately NOT atmFracSky, which is about the bright sky AROUND
        // the observer, not the air this ray crosses.
        float extinctionMW = pow(10.0, -0.4 * atmExtinctionMag(obsPos, dir, 0.0, cloud.extinctionCoeff));

        // Sun glare: even in space (where nightFactorEffSky doesn't suppress anything — there's
        // no atmosphere to scatter sunlight into a uniform "day" sky), staring straight at the
        // sun should still wash out the Milky Way — real eye/camera dazzle, not atmospheric
        // scattering, so this is unconditional rather than atmFracSky-gated. On the ground it's
        // mostly redundant with nightFactorEffSky already zeroing everything once the sun is up,
        // but it also correctly dims the Milky Way near the sun during twilight, when the rest of
        // the sky is still dark enough to show it.
        // Gated on the sun actually being above the spherical horizon (same limbZ test the sun
        // disc's own visibility uses below) — a pure angle-to-sunDir test has no notion of what's
        // along that line of sight, so without this it kept dimming the Milky Way toward the
        // sunset point (or, from orbit, toward wherever the Earth hides the sun) long after the
        // sun itself was fully Earth-occluded and no real glare could exist.
        float sunAngleMW = acos(clamp(dot(dir, sunDir), -1.0, 1.0));
        // In a reflection too: the sky next to the Sun's reflected image dims as it does next to the Sun.
        // In SKY_REFL, widen the veiling glare zone (20..60 deg) so the Milky Way never shines right beside
        // the reflected Sun even if satellite adaptation is disabled.
#ifdef SKY_REFL
        float sunGlareSuppress = (sunDirENU.w > limbZ) ? smoothstep(0.35, 1.05, sunAngleMW) : 1.0;
#else
        float sunGlareSuppress = (sunDirENU.w > limbZ) ? smoothstep(0.12, 0.5, sunAngleMW) : 1.0; // 0 within ~7deg, 1 beyond ~29deg or sun occluded
#endif

        // Project the view ray into the galactic frame and sample the panorama.
#ifdef SKY_ENV
        vec3 dirMw = envMainEnuDir(dir, enuX, enuY, enuZ);
#else
        vec3 dirMw = dir;
#endif
        vec3 dirGal = vec3(dot(dirMw, cloud.mwBasisRow0.xyz),
                            dot(dirMw, cloud.mwBasisRow1.xyz),
                            dot(dirMw, cloud.mwBasisRow2.xyz));
        float lonGal = atan(dirGal.y, dirGal.x);
        float latGal = asin(clamp(dirGal.z, -1.0, 1.0));
        vec2  mwUV   = vec2(0.5 + lonGal / (2.0 * PI), 0.5 + latGal / PI);
        // The level from the UV's screen derivatives with the longitude's wrap taken out (2026-10-28, issues
        // 20261028_190641 / _191529): across the seam at the galactic anticentre (u 0 <-> 1, l = 180) the implicit
        // derivative was ~1 and the fetch took the coarsest mip there, a thin dark line across the sky. (The zoomed
        // view's fetches and the sea's reflection name their level; the star-cloud lattice wraps by cell index.)
        vec2  mwDx    = dFdx(mwUV), mwDy = dFdy(mwUV);
        mwDx.x -= round(mwDx.x);
        mwDy.x -= round(mwDy.x);
        vec4  mwTex   = textureGrad(milkyWayTex, mwUV, mwDx, mwDy);
        vec3  mwColor = mwTex.rgb * cloud.mwBasisRow0.w;
        float mwLum = dot(mwColor, vec3(0.2126, 0.7152, 0.0722));
#if !defined(SKY_ENV) || defined(SKY_REFL)
        // The faint, noise-dominated sky (8-bit steps there are tens of % of the light: the JPEG's grain, lifted by the
        // space gain) takes the baked denoised luminance at every field of view; the band itself keeps the photograph's
        // texels exactly. Same fetch (A).
        if (cloud.mwLook.w > 0.5) {
            // Above the air the gain and contrast lift the band's mid-tones too: a wider range there.
            float wq = 1.0 - smoothstep(0.003, mix(0.012, 0.04, 1.0 - atmFracSky), mwTex.a * cloud.mwBasisRow0.w);
            float lq = mix(mwLum, mwTex.a * cloud.mwBasisRow0.w, wq);
            mwColor *= lq / max(mwLum, 1e-8);
            mwLum = lq;
        }
        // Zoomed in (an input pixel under ~0.6 texel, the baked panorama bound): the glow, the dust's sub-texel
        // structure and the star clouds (mwZoomDetail, file scope). zk eases it in from 0.6 to 0.3 texel a pixel, so
        // the default field of view is the single fetch above, unchanged.
        {
#ifdef SKY_REFL
            float mwPixA = starHdr1.x;
#else
            float mwPixA = cloud.mwLook2.w;
#endif
            float mwTexA = 6.2831853 / float(textureSize(milkyWayTex, 0).x);
            float zk = cloud.mwLook.w * (1.0 - smoothstep(cloud.mwStar0.y, cloud.mwStar0.x, mwPixA / mwTexA));
            if (zk > 0.0) {
                float zLum;
                vec3  zCol = mwZoomDetail(mwUV, lonGal, latGal, dirGal, mwPixA, zLum) * cloud.mwBasisRow0.w;
                mwColor = mix(mwColor, zCol, zk);
                mwLum   = mix(mwLum, zLum * cloud.mwBasisRow0.w, zk);
            }
        }
#endif
        // The Andromeda galaxy (2026-10-28). The panorama has the Magellanic Clouds but no M31 (nothing above its
        // noise at l 121.2, b -21.6), though it is a naked-eye object (V 3.4, ~3 deg long). Drawn analytically in the
        // panorama's own photometry: its integrated light is the panorama's LMC (measured in the texture, 1.0e-4 lum sr
        // above the sky; its SMC 1.55e-5, the real ratio within 25%) x 10^(-0.4 (3.44 - 0.9)) = 9.6e-6, split 30 / 70 between an exponential
        // bulge (0.04 deg, axis ratio 0.8, warm) and disk (0.39 deg, 0.3, the inclined disk; neutral-blue), centre and
        // major axis (PA 38 deg) in the panorama's galactic frame (lon = -l). Analytic, so it is sharp at any zoom.
        {
            const vec3 kM31C = vec3(-0.48138244, -0.79566133, -0.36768736);
            const vec3 kM31A = vec3(-0.6965243, 0.09259287, 0.71153387);
            float cm = dot(dirGal, kM31C);
            if (cm > 0.9976) {   // within 4 deg
                vec3  dm = dirGal - kM31C * cm;
                float mx = dot(dm, kM31A), my = dot(dm, cross(kM31C, kM31A));
                // Widened by the pixel (flux kept): the bulge's 0.04-deg cusp point-sampled by a 0.09-deg pixel sparkled.
                float pf = 0.6 * cloud.mwLook2.w;
                float hb = sqrt(0.04 * 0.04 * 3.0462e-4 + pf * pf), hd = sqrt(0.39 * 0.39 * 3.0462e-4 + pf * pf);
                float rb = sqrt(mx * mx + (my / 0.8) * (my / 0.8)) / hb;
                float rd = sqrt(mx * mx + (my / 0.3) * (my / 0.3)) / hd;
                float Ib = 0.3 * 9.6e-6 / (6.2831853 * hb * hb * 0.8) * exp(-rb);
                float Id = 0.7 * 9.6e-6 / (6.2831853 * hd * hd * 0.3) * exp(-rd);
                vec3  m31 = (Ib * vec3(1.16, 1.0, 0.80) + Id * vec3(0.96, 1.0, 1.10)) * cloud.mwBasisRow0.w;
                mwColor += m31;
                mwLum   += dot(m31, vec3(0.2126, 0.7152, 0.0722));
            }
        }

        // Cloud suppression: CUBED, not linear — same reasoning as the aurora's auroraCloudSuppress
        // above (session 28 follow-up #11). A plain `* cloudBlock` still let the Milky Way show
        // clearly through cloud that reads as visually solid, since a "mostly opaque" transmittance
        // of e.g. 0.25 only cuts brightness to a quarter. Reuses the same opacity scalar the sun
        // disc is already dimmed by (see "Sun/moon disc" above); this term is added post-tonemap
        // (deliberately, see comment above) so it can't be folded into the HDR cloud composite the
        // same way aurora/atmosphere are, but a steeper power curve on the same continuous value
        // works without needing that.
        const float kMWCloudSuppressPower = 3.0;

        // ── Dark-sky exposure gate (per-texel, not a uniform dim) ─────────────────────────────
        // The single most important property here: objMag is derived from THIS TEXEL's own
        // luminance, so as the sky brightens the faint outer arms drop out while the galactic core
        // hangs on. That is the real rural->suburban transition, and it is exactly what the
        // previous whole-texture scalar multiply could not produce at any tuning — a scalar can
        // only make the entire Milky Way uniformly dimmer, never thinner.
        //
        // The surface-brightness anchors live at file scope (search "Milky Way surface-brightness
        // anchors") along with their calibration, because the ocean sky-reflection further down
        // gates the same panorama on the same curve — two copies would be free to drift, and the
        // symptom (a reflection fading at a different sky brightness than the sky it reflects)
        // would be subtle.
        float mwObjMag = darkSkySurfMag(mwLum, kMwRefLum, kMwRefMag, kMwMagSpread);

        float visibility = nightFactorEffSky
                          * darkSkyVis(mwObjMag, mwSkyBgMag)
                          * satAdaptK
#ifdef SKY_ENV
                          * darkSkyArtContrast(dir, atmFracSky) // the glow's contrast loss (darksky.glsl)
#else
                          / (1.0 + darkSkyArtRatio(dir) + mwBeamR) // the city's and the beams' contrast loss
#endif
                          * extinctionMW
                          * sunGlareSuppress
                          * (tSurface > 0.0 ? 0.0 : 1.0) // blocked by terrain/ocean
                          * (moonDiscHit ? 0.0 : 1.0)    // blocked by the Moon's own opaque disc
                          * pow(clamp(cloudBlock, 0.0, 1.0), kMWCloudSuppressPower);
#if !defined(SKY_ENV) || defined(SKY_REFL)
        // The look (2026-10-28, cloud.mwLook): under the air a dark-adapted eye sees the band in rod vision, a faint
        // blue-grey ("Milky Way night vision": the colour pulled toward its luminance in a cool grey, luminance kept);
        // above the air the camera's view (Don Pettit's ISS frames): brighter, and contrastier about the band's
        // mid-tone (mwLook.z, a power on the luminance about 0.01), at full colour. atmFracSky blends the two.
        // Enabled in SKY_REFL too (2026-11-30, issue_20261130_213532 shot 3) so mirror reflections show the app's
        // processed Milky Way and dim identically with auto-exposure (cloud.exposureScale) instead of cancelling
        // exposureScale out via envViewExposure and dumping raw milkyWayTex.
        {
            float mwAbove = 1.0 - atmFracSky;
            float mwC     = mix(1.0, cloud.mwLook.z, mwAbove);
            // The contrast keys on the smooth glow's luminance (mwLum, the gate's input), not the pixel's: zoomed in, a
            // star-cloud point is 10-50x its glow, and a power on that lifted the points (not the band) by up to 2x.
            float mwL     = max(dot(mwColor, vec3(0.2126, 0.7152, 0.0722)), 1e-8);
            float cK      = pow(max(mwLum, 1e-8) / 0.01, mwC - 1.0);
            float rod     = cloud.mwLook2.y * atmFracSky;
            // The band's Gaia colour (2026-12-16, issue_20261215_203134; sky-bodies.md "The Milky Way in Gaia's
            // colour"): the texture holds it (SatelliteSim::createMilkyWayBaked multiplies the panorama by Gaia's
            // starlight colour over its own, at large scale, once at load), so nothing is looked up here (per pixel
            // it was +0.14 to +0.17 ms of the sky pass).
#ifdef SKY_EYE_PHOTO_COLOURS
            rod          *= 1.0 - eyePhotoK * atmFracSky;   // photo mode's colours for the eye: no rod pull
#endif
            mwColor       = mix(mwColor, vec3(0.90, 1.00, 1.24) * mwL, rod) * cK;
            mwColor      *= mix(cloud.mwLook.x, cloud.mwLook.y, mwAbove);
        }
        color += mwColor * visibility * cloud.exposureScale;   // the global exposure (SatelliteSim.h)
#else
        color += mwColor * visibility;
#endif
#ifdef SKY_NIGHT_VEIL
        {
            // THE NATURAL SKY'S VEIL (the eye's natural night sky, the note at eyeNatK). No constant of its own:
            //  - level: the Milky Way's anchors. kMwRefLum on screen is kMwRefMag mag/arcsec^2, so the natural sky's
            //    kSkyMagPristine is kMwRefLum x 10^(-0.4 (22.0 - 21.0)) = 0.0199, in real proportion to the band's
            //    brightest parts, x the band's ground gain and the exposure as the band is. (The panorama's stretch
            //    put it at 0.0033, the floor's level: the band stood 15 x over a sky it is 2.5 x over.)
            //  - share: natural / (natural + skyglow + twilight + Moon + beams), x the dazzle of a bright satellite:
            //    the chain the band's background takes (mwSkyBgMag above) in linear form (the Moon's 18 mag/arcsec^2
            //    = 39.8 natural skies x its share), so the veil is gone under a city, the Moon, a reflector site and
            //    by Sun -12 deg (0.94 at -17, 0.12 at -12, 4e-4 at -6). The skyglow and the twilight count by their
            //    ZENITH levels in every direction (skyglowInfo.x, the twilight model straight up): the eye adapts to
            //    the sky as a whole. Direction by direction the dome's and the twilight's rise toward the horizon
            //    cancelled the natural sky's own and the sky came out flat (measured with mwSkyBgMag itself:
            //    19 / 255 at the zenith and at 10 deg, 87 km from Warnes at Sun -17);
            //  - shape: half of the natural zenith sky is the airglow layer (the sensor's flag-16 share), which a
            //    line of sight crosses on a longer path toward the horizon (van Rhijn, a thin shell at the green
            //    line's height: 1.9 x at 30 deg, 4.1 x at 10), the excess behind the air's extinction; the other
            //    half (starlight, zodiacal light) is flat: brightest ~10 deg up (1.6 x), the zenith's level again
            //    at the horizon;
            //  - behind the clouds (their transmittance, linear: a uniform background, not a point's detail), not
            //    on terrain, the sea or the Moon's disc (the block's condition), not above the air.
            float vR0  = R_EARTH + kAirglowGreenPeakM;
            float vOd  = dot(obsPos, dir);
            // (No longer a path than the sea-level horizon's, 5.8 x: a ray over the limb from high in the air.)
            float vRh  = vR0 * inversesqrt(vR0 * vR0 - min(dot(obsPos, obsPos) - vOd * vOd, R_EARTH * R_EARTH));
#ifdef SKY_ENV
            const float vBeamR = 0.0;
#else
            // Isotropic zenith beam sky brightness only (matching skyglowInfo.x and zenith twilight above):
            // directional mwBeamR uses the 16-sector beamGlowDome[], which cut a 22.5-deg black trapezoid
            // out of the natural night veil toward a distant reflector site (issue_20261216_181409).
            float vBeamR = (1.0 - smoothstep(10000.0, 25000.0, obsEffH)) * cloud.mwStar2.w * (4.0 * 39.810717);
#endif
            float vBg  = 1.0 + max(skyglowInfo.x, 0.0)
                       + pow(10.0, -0.4 * (darkSkyTwilightMag(vec3(0.0, 0.0, 1.0), sunDirENU.xyz, sunDirENU.w) - kSkyMagPristine))
                       + 39.81 * moonBrightSky * atmFracSky + vBeamR;
            float vK   = min(satAdaptK / vBg, 1.0)
                       * (1.0 + 0.5 * max(vRh - 1.0, 0.0) * extinctionMW)
                       * nightFactorEffSky * atmFracSky * clamp(cloudBlock, 0.0, 1.0);
            color += eyeNatHue * (kMwRefLum * pow(10.0, -0.4 * (kSkyMagPristine - kMwRefMag)) * cloud.mwLook.x
                                  * cloud.exposureScale * vK);
        }
#endif
#ifdef SKY_ENV
        // The stars, under the same gates as the Milky Way bar the dark-sky one (the main view's stars
        // are the point model's alone). A reflection's pixels are the screen's; elsewhere this
        // render's own pixel angle.
#ifdef SKY_REFL
        float starPAng = starHdr1.x;
        // On a sharp mirror, suppress stars only right next to the reflected solar disc (~1..5 deg) so the dark
        // side of a Reflect sail reflects crisp stars and the Milky Way instead of being wiped by the main view's glare.
        float reflSunSup = smoothstep(0.015, 0.08, acos(clamp(dot(dir, sunDir), -1.0, 1.0)));
        float starVis = nightFactorEffSky * extinctionMW * reflSunSup
                      * (1.0 - moonBrightSky * kMWMoonMaxDim)
                      * (tSurface > 0.0 ? 0.0 : 1.0) * (moonDiscHit ? 0.0 : 1.0)
                      * pow(clamp(cloudBlock, 0.0, 1.0), kMWCloudSuppressPower);
#else
        float starPAng = length(fwidth(dir)) * 0.70710678;
        float starVis = nightFactorEffSky * extinctionMW * sunGlareSuppress
                      * (1.0 - moonBrightSky * kMWMoonMaxDim)
                      * (tSurface > 0.0 ? 0.0 : 1.0) * (moonDiscHit ? 0.0 : 1.0)
                      * pow(clamp(cloudBlock, 0.0, 1.0), kMWCloudSuppressPower);
#endif
        if (starVis > 0.0)
            color += envStars(dir.x * enuX + dir.y * enuY + dir.z * enuZ, starPAng) * starVis;
#endif
        }
    }
#endif

    // ── Zodiacal light ─────────────────────────────────────────────────────────
    // SKY_LITE (Planetarium-tier): cut, same as the Milky Way block above. Cheaper than that one
    // (no panorama fetch, no equirect projection) but not free — two acos, an asin, an atan for
    // the pollution-dome lookup, two exps and two pows per pixel, plus ~100 lines of added
    // fragment code. SKY_LITE exists because this shader's compiled SIZE collapses wavefront
    // occupancy on GCN1-class parts, not only because of what executes, so new post-tonemap
    // sky terms default to being cut there. Flip this to render zodiacal light at that tier.
#ifndef SKY_LITE
    // Sunlight scattered by interplanetary dust in the ecliptic plane — a faint, warm-white
    // diffuse cone brightest a few degrees beyond the sun's own corona, fading with elongation,
    // plus a much fainter "gegenschein" patch directly opposite the sun. Pure analytic falloff,
    // no texture: elongation from the sun needs only sunDir (already in scope); ecliptic latitude
    // needs the one new CPU-computed basis vector, cloud.eclipticPoleENU (see updatePositions()
    // and cloud_params.glsl). Added post-tonemap for the same reason the Milky Way/sun disc/moon
    // corona are — a faint additive term should read at a consistent brightness regardless of
    // whatever exposure the raw HDR atmosphere integral needed that frame, not get compressed or
    // blown out differently by EXPOSURE_DAY/EXPOSURE_NIGHT depending on sky brightness that frame.
    // Deliberately does NOT reuse the Milky Way's sunGlareSuppress above — that exists specifically
    // to dim things NEAR the sun, which is exactly where zodiacal light is brightest; innerFade
    // below handles the seam against the corona for an unrelated reason (avoiding a double-bright
    // ring, not glare). Locals below duplicate the Milky Way block's day/night/moon/extinction/
    // dome shapes rather than reaching across the closed `{}` above — same per-block-local
    // convention this file already uses everywhere else.
    // (Skipped where its visibility is exactly 0, as the Milky Way: the same night factor, terrain / sea, the Moon's disc,
    // opaque cloud, and the gain.)
#ifdef SKY_ENV
    float zodNightGate = mix(envGlareVis, clamp(-sunDirENU.w * 5.0, 0.0, 1.0), 1.0 - clamp((obsEffH - 40000.0) / 60000.0, 0.0, 1.0));
#else
    float zodNightGate = mix(cloud.skyGlareVisibility, clamp(-sunDirENU.w * 5.0, 0.0, 1.0), 1.0 - clamp((obsEffH - 40000.0) / 60000.0, 0.0, 1.0));
#endif
    if (zodNightGate > 0.0 && cloud.eclipticPoleENU.w > 0.0 && tSurface <= 0.0 && !moonDiscHit && cloudBlock > 0.0) {
        float theta = acos(clamp(dot(dir, sunDir), -1.0, 1.0));
#ifdef SKY_ENV
        float beta  = asin(clamp(dot(envMainEnuDir(dir, enuX, enuY, enuZ), cloud.eclipticPoleENU.xyz), -1.0, 1.0));
#else
        float beta  = asin(clamp(dot(dir, cloud.eclipticPoleENU.xyz), -1.0, 1.0));
#endif

        // Main cone: innerFade clears the sun corona's own falloff (coronaSig maxes at ~0.08 rad
        // above), outerFade closes it out by cloud.zodiacalOuterFadeDeg. The ecliptic-latitude
        // sigma narrows with elongation — wide and low near the sun/horizon, narrowing further
        // out — the real cone shape.
        float innerFade = smoothstep(0.09, 0.17, theta);
#ifdef SKY_SUN_SHADOW
        // With the Sun HIDDEN (the coronagraph's occulter, corInfo.w, or totality) there is no glare to hand over to:
        // the cone goes on brightening inward as the F-corona to under the corona (2026-10-30, issue 20261030_141422
        // "weird cutout in the zodiacal light around the Sun": innerFade left a black hole 5-10 deg round it).
        float zodHid = max(corInfo.w, 1.0 - smoothstep(0.0, 0.02, cloud.moonMisc.x));
        innerFade = mix(innerFade, pow(0.17 / clamp(theta, 0.026, 0.17), 0.3), zodHid);
#endif
        float outerR1   = radians(cloud.zodiacalOuterFadeDeg);
        float outerR0   = outerR1 * 0.75;
        float outerFade = 1.0 - smoothstep(outerR0, outerR1, theta);
        float sigmaNear = radians(cloud.zodiacalWidthDeg);
        float sigmaFar  = sigmaNear * 0.45;
        float sigmaLat  = mix(sigmaNear, sigmaFar, smoothstep(0.0, 1.2, theta));
        float latFalloff = exp(-(beta * beta) / (2.0 * sigmaLat * sigmaLat));
        float zodMain = innerFade * outerFade * latFalloff;

        // Gegenschein: same shape mirrored around the antisolar direction, tight and dim, no
        // separate slider — real zodiacal light's opposition brightening is subtle.
        float thetaAnti = acos(clamp(dot(dir, -sunDir), -1.0, 1.0));
        float outerFadeAnti  = 1.0 - smoothstep(radians(15.0), radians(25.0), thetaAnti);
        float sigmaAnti       = sigmaNear * 0.6;
        float latFalloffAnti  = exp(-(beta * beta) / (2.0 * sigmaAnti * sigmaAnti));
        const float kZodGegenscheinRatio = 0.07;
        float gegenschein = outerFadeAnti * latFalloffAnti * kZodGegenscheinRatio;
        float zodShape = zodMain + gegenschein;

        // Color: pale warm-white, far less saturated than the sun disc/corona (vec3(1.8,0.7,0.2)
        // above) — a faint wash, not a second sun. Mirrors the sun disc's own sunsetT shape for a
        // consistent warm shift near the horizon; the gegenschein (night-side) stays unwarmed.
        float sunsetTZod = clamp(1.0 - (sunDirENU.w - limbZ) / 0.15, 0.0, 1.0);
        vec3  zodColMain = mix(vec3(1.00, 0.98, 0.92), vec3(1.05, 0.88, 0.68), sunsetTZod * 0.5);
        vec3  zodColAnti = vec3(1.0, 0.98, 0.95);
        vec3  zodCol = (zodMain * zodColMain + gegenschein * zodColAnti) / max(zodShape, 1e-4);

        // Visibility chain — same day/night, moonlight, terrain/cloud/moon-disc occlusion shape
        // the Milky Way uses above, minus sunGlareSuppress (see header comment). Pollution now
        // goes through the SAME dark-sky exposure gate the Milky Way does (darksky.glsl), reading
        // the same eased dome half: the two features are lit by the same sky, so they should be
        // gated by one model. Their different real-world visibility falls out of their different
        // surface-brightness anchors below, not out of separately-tuned max-dim ceilings.
        float atmFracSkyZ    = 1.0 - clamp((obsEffH - 40000.0) / (100000.0 - 40000.0), 0.0, 1.0);
        float nightFactorSkyZ = clamp(-sunDirENU.w * 5.0, 0.0, 1.0);
        // cloud.skyGlareVisibility, not pc.: this field moved into the CloudParams UBO when
        // SatDrawPC was trimmed to the 128-byte maxPushConstantsSize floor. The Milky Way
        // block above reads it the same way.
#ifdef SKY_ENV
        float nightFactorEffZ = mix(envGlareVis, nightFactorSkyZ, atmFracSkyZ);
#else
        float nightFactorEffZ = mix(cloud.skyGlareVisibility, nightFactorSkyZ, atmFracSkyZ);
#endif

        NK_DECL(nkZ)
        float tmZ = clamp(NK(nkZ).z / 0.5, 0.0, 1.0);
        float moonBrightZ = tmZ * tmZ * NK(nkZ).w;
        const float kZodMoonMaxDim = 0.9;

        // This ray's own line-of-sight extinction (atmosphere.glsl), as for the Milky Way above.
        float extinctionZ = pow(10.0, -0.4 * atmExtinctionMag(obsPos, dir, 0.0, cloud.extinctionCoeff));

        // ── Dark-sky exposure gate ────────────────────────────────────────────────────────────
        // Same model as the Milky Way above (darksky.glsl), replacing the old
        // (1 - domeValZ * 0.85) linear dim with its own hand-picked ceiling. Per-sample here too:
        // zodShape falls off with elongation and ecliptic latitude, so the cone's bright inner
        // part survives a sky that its faint outer edge and the gegenschein do not — the cone
        // shrinks toward the sun as skies brighten instead of the whole wedge fading uniformly.
        //
        // Anchor: peak output is zodShape(<=1) * zodiacalGain (0.01 by default), so 0.01 is the
        // brightest this feature gets. Mapping that to 21.6 mag/arcsec^2 puts it just below the
        // Milky Way's core, matching reality — zodiacal light is comparable in surface brightness
        // to the Milky Way but is generally considered the harder of the two to see, and it
        // correspondingly drops out one step earlier on the Bortle ladder here. Same 0.85 spread
        // as the Milky Way, for the same reason (a tuned artistic falloff, not a radiometric one,
        // and half of the contrast-stretch control — see darksky.glsl).
#ifdef SKY_ENV
        float zodSkyBgMag = mix(kSkyMagPristine, darkSkySkyMag(dir, sunDirENU), atmFracSkyZ); // (as the Milky Way's)
#else
        float zodSkyBgMag = darkSkySkyMag(dir, sunDirENU);
#endif
        zodSkyBgMag = moonSkyBgMag(zodSkyBgMag, moonBrightZ * atmFracSkyZ);
#ifndef SKY_ENV
        float zodBeamR = beamSkyRatio(dir, obsEffH);   // the beams' glow, as the Milky Way's
        zodSkyBgMag = skyBgMagAdd(zodSkyBgMag, zodBeamR);
#endif

        const float kZodRefLum    = 0.01;
        const float kZodRefMag    = 21.6;
        const float kZodMagSpread = 0.85;
        float zodLum = zodShape * cloud.eclipticPoleENU.w * dot(zodCol, vec3(0.2126, 0.7152, 0.0722));
        float zodObjMag = darkSkySurfMag(zodLum, kZodRefLum, kZodRefMag, kZodMagSpread);

        const float kZodCloudSuppressPower = 2.0;
        float visibilityZod = nightFactorEffZ
                             * extinctionZ
                             * (tSurface > 0.0 ? 0.0 : 1.0) // blocked by terrain/ocean
                             * (moonDiscHit ? 0.0 : 1.0)    // blocked by the Moon's own opaque disc
                             * pow(clamp(cloudBlock, 0.0, 1.0), kZodCloudSuppressPower)
                             * darkSkyVis(zodObjMag, zodSkyBgMag)
#ifdef SKY_ENV
                             * darkSkyArtContrast(dir, atmFracSkyZ); // as the Milky Way's
#else
                             / (1.0 + darkSkyArtRatio(dir) + zodBeamR);
#endif

        color += zodCol * zodShape * cloud.eclipticPoleENU.w * visibilityZod * cloud.exposureScale;
    }
#endif

    // ── Moonlight ambient ──────────────────────────────────────────────────────
    float moonIllum = moonDirENU.w;
    // Atmosphere weight: glow and ambient fade to zero above the atmosphere.
    float atmosWeight = 1.0 - exp(-odR_cam / 5000.0);
    // The moonlit air behind a cloud is hidden by it; only the air IN FRONT of it shows (2026-11-14, issue_20261114_150555
    // "Sky light issue?"). These terms are added after the tonemap, so the composite's cloud transmittance never reached
    // them: at night from 5.8 km a near storm cloud wore the whole sky's moon halo above the horizon and none below it
    // (the halo's hClip), a sharp line across its dark face at the horizon's height (+11 levels over the line). Behind
    // the cloud they take its transmittance; in front, the share of the ray's Rayleigh in-scatter (1 - e^-tau, optically
    // thick along the horizon) that lies before the air's split (tAirFrontM, the composite's): ~10-25% for a cloud 15 km off,
    // all of it for one on the horizon. The front share keeps the halo's hClip, as the open pixels beside the cloud do: given
    // none, a deck below the horizon took the halo where the sea between its clouds has none (+3.5 levels at twilight).
    // (Not in SKY_LITE / SKY_ENV: no volumetric clouds there, and SKY_LITE's SPIR-V budget is spent; the #else lines
    //  are the old ones, byte for byte.)
#ifdef SKY_SUN_SHADOW
    float moonSkyT = 1.0, moonFrontK = 0.0;
    if (cloudBlock < 0.999 && odR_cam > 0.0) {   // (by day too: the halo has no nightAmt)
        moonSkyT = clamp(cloudBlock, 0.0, 1.0);
        if (tAirFrontM < 1e11) {
            // (the front column by the midpoint rule, one exp: where the cloud is far enough for it to be off, the
            //  share is ~1 either way. Two skyApNorm calls here grew the sky pass's binary by 7 KB, +0.15 ms.)
            float bR   = dot(BETA_R, vec3(1.0 / 3.0));
            float tF   = min(tAirFrontM, tEnd);
            float tauE = bR * odR_cam;
            float tauF = min(bR * tF * exp(-max(length(obsPos + dir * (0.5 * tF)) - R_EARTH, 0.0) / H_R), tauE);
            moonFrontK = (1.0 - moonSkyT) * (1.0 - exp(-tauF)) / max(1.0 - exp(-tauE), 1e-6);
        }
    }
#endif
    {   // the moonlit sky: from the night key (the supernova's light scatters too); the Moon's glow below stays its own
        NK_DECL(nkA)
#ifdef SKY_SUN_SHADOW
#ifdef SKY_EYE_PHOTO_COLOURS
        // (the moonlit sky's colour lens colour, cloud.moonSkyTint, its luminance 0.002966 kept)
        color += mix(vec3(0.0025, 0.003, 0.004), cloud.moonSkyTint.rgb * 0.002966, eyePhotoK)
               * NK_TINT * NK(nkA).w * clamp(NK(nkA).z, 0.0, 1.0) * nightAmt * atmosWeight * (moonSkyT + moonFrontK);
#else
        color += vec3(0.0025, 0.003, 0.004) * NK_TINT * NK(nkA).w * clamp(NK(nkA).z, 0.0, 1.0) * nightAmt * atmosWeight * (moonSkyT + moonFrontK);
#endif
#else
        color += vec3(0.0025, 0.003, 0.004) * NK_TINT * NK(nkA).w * clamp(NK(nkA).z, 0.0, 1.0) * nightAmt * atmosWeight;
#endif
    }

    SKY_STAGE(8.0)   // the Milky Way, the zodiacal light, the moonlit sky

    // ── Moon glow: tight corona + wide diffuse halo (atmosphere-only) ─────────
    if (moonDirENU.z > limbZ - 0.05) {
        vec3  moonDir3  = normalize(moonDirENU.xyz);
#ifdef SKY_SUN_SHADOW
        if (refrInfo.x > 1.5 && refrInfo.z > 0.5) {   // about the Moon AS SEEN (its centre's refraction, the CPU's)
            vec3 upM = normalize(obsPos), puM = upM - moonDir3 * dot(upM, moonDir3);
            if (dot(puM, puM) > 1e-12) moonDir3 = normalize(moonDir3 * cos(refrSpotInfo.z) + normalize(puM) * sin(refrSpotInfo.z));
        }
#endif
        float moonAngle = acos(clamp(dot(dir, moonDir3), -1.0, 1.0));
        float moonFade  = smoothstep(limbZ - 0.006, limbZ + 0.002, moonDirENU.z);

        // Tight inner corona — peaks at disc edge, falls off quickly.
        float corona = exp(-moonAngle * moonAngle / (2.0 * 0.012 * 0.012)) * nightAmt;
#ifdef SKY_SUN_SHADOW
        float moonGlowK = hClip * (moonSkyT + moonFrontK) * moonFade * moonIllum * atmosWeight;
        color += corona * vec3(0.92, 0.94, 1.00) * NK_TINT * 0.04 * moonGlowK;
#else
        color += hClip * moonFade * corona * vec3(0.92, 0.94, 1.00) * NK_TINT * moonIllum * 0.04 * atmosWeight;
#endif

        // Wide diffuse halo — scattered moonlight glow, atmosphere-only.
        float scale = 100.0;
        float halo  = exp(-moonAngle * moonAngle / (2.0 * 0.018 * 0.018 * scale * scale));
#ifdef SKY_SUN_SHADOW
        color += halo * vec3(0.88, 0.90, 1.00) * NK_TINT * 0.012 * moonGlowK;
#else
        color += hClip * moonFade * halo * vec3(0.88, 0.90, 1.00) * NK_TINT * moonIllum * 0.012 * atmosWeight;
#endif
    }

#ifdef SKY_ENV
    // No sun disc or lens flare (the mesh's GGX sun lobe is the glint) and no depth attachment. The
    // display-space terms go back to radiance through the VIEWER's exposure (header note).
    vec3 envOut = max(envHdr + color / envViewExposure, vec3(0.0));
#ifdef SKY_REFL
    outColor = vec4(envOut * reflWeight, 1.0);
#else
    outColor = vec4(envOut, 1.0);
#endif
#else
    // ── Sun disc + atmospheric corona ─────────────────────────────────────────
    if (sunDirENU.w > limbZ - 0.1) {
        float angle      = acos(clamp(cosA, -1.0, 1.0));
        // (kSunAngR: the solar angular radius, ~0.267 deg — declared with the Moon helpers above main.)
        // Geometric fade: smooth transition as sun centre crosses the geometric limb.
        float geomFade   = smoothstep(limbZ - kSunAngR, limbZ + kSunAngR, sunDirENU.w);
        // Hard gate: terrain/ocean OR genuinely-opaque (>=90%) cloud on THIS fragment's own view
        // ray — same ray the sun disc/corona are drawn along, and the same tSurface/tCloudOcclude
        // pair the moon disc gates on (discFade above). Fixed 2026-07-29: previously `corona` (the
        // wide atmospheric halo, ~10-20x the disc's radius) had NO gate at all — only `discVis`
        // checked tSurface, and neither checked tCloudOcclude — so a mountain or a genuinely opaque
        // cloud deck correctly hid the disc but left its halo glowing right through. The only
        // attenuation either term got was `cloudBlock` (A_total's soft luminance dimming) below,
        // which fades but never reaches zero for real cloud, so it read as "doesn't occlude."
        float sunGate    = (tSurface > 0.0 || tCloudOcclude >= 0.0) ? 0.0 : 1.0;
        // The glare lobes and corona are VEILING light (the eye's / lens's scatter of the Sun), in front of anything
        // the Sun is seen past. Terrain and cloud keep the per-pixel gate here (a ridge or deck in front of a sunset
        // Sun hides its halo); over a satellite mesh they are kept while the Sun itself is not hidden at its own
        // screen position (2026-10-21 QA, Haven-2 backlit): mesh_deferred_light.comp sunLens.
        float veilGate   = sunGate;
        // Solar eclipse (2026-09-30): near the Moon the disc takes its TRUE radius (it may be drawn larger, "Sun size")
        // and is hidden where the Moon is; the glare and corona dim with the share of the Sun the
        // observer still sees, and at totality the solar corona shows round the Moon's black disc.
        // The drawn radius (2026-11-18, issue 20261118_182727): cloud.surgeInfo.w = the true radius x "Sun size (x real)",
        // 1 by default like the Moon's. It was a fixed 0.007 rad (r0; 0.010 r1), ~1.5x true: "Sun size" 1.5 is the old disc.
        float sepSM      = acos(clamp(dot(normalize(moonDirENU.xyz), sunDir), -1.0, 1.0));
        float ek         = 1.0 - smoothstep(0.02, 0.035, sepSM);
        float obsSunF    = mix(1.0, cloud.moonMisc.x, ek);
#ifndef SKY_SUN_SHADOW   // (the full variants draw the disc in the refraction block below, at rD)
        // Disc pixel: hard-clipped by terrain/ocean/opaque-cloud hit for this fragment direction. Its edge +-3% of the
        // radius (the eclipse's, at the true radius) plus a pixel away from the Moon (a true-size disc is ~5 px across).
        // (discVis holds the radius first: a named local costs SKY_LITE's SPIR-V budget bytes, render-pipeline.md.)
        float discVis    = mix(cloud.surgeInfo.w, kSunAngR, ek);
        discVis          = (1.0 - smoothstep(0.97 * discVis, 1.03 * discVis + (1.0 - ek) * pc.fovYRad / cloud.skyScreenH, angle))
                         * sunGate * (moonDiscHit ? 0.0 : 1.0);
#endif
        // Sunset shift: redden and widen corona as sun approaches the limb.
        float sunsetT    = clamp(1.0 - (sunDirENU.w - limbZ) / 0.15, 0.0, 1.0);
        vec3  sunCol     = mix(vec3(1.5, 1.3, 1.0), vec3(1.8, 0.7, 0.2), sunsetT * 0.7);
        float coronaSig  = mix(0.035, 0.08, sunsetT * sunsetT);
        float corona     = exp(-angle * angle / (2.0 * coronaSig * coronaSig)) * veilGate;
        // Bright inner glare bridging the disc edge to the *0.12 wide corona. Without it the disc
        // (full `sunCol`) dropped straight to the dim corona at its edge — a hard brightness step
        // that reads, especially post-tonemap, as a dark ring / "cutout" around the sun. Three
        // stacked pow lobes peaking at ~disc brightness (sum ≈ 1.0), same shape as
        // sat_sky_minimal.frag's Potato corona so the two tiers match. `g = max(cosA,0)`;
        // pow(g,N) ≈ exp(-N·angle²/2), so N = 1800/320/55 → σ ≈ 0.024/0.056/0.135 rad.
        float g          = max(cosA, 0.0);
        float glare      = (pow(g, 1800.0) * 0.85 + pow(g, 320.0) * 0.13 + pow(g, 55.0) * 0.03) * veilGate;
        // Remaining soft dimming (cloudBlock, A_total's luminance) still applies on top for thin/
        // translucent cloud the hard gate above doesn't trip on — a hazy, dimmed disc through mist
        // is correct; sunGate only handles the "actually opaque" case that dimming alone can't.
        // Totality: the corona shows only once nearly all of the photosphere is hidden (2026-10-27, issue
        // 20261027_212202 "Refraction silliness during eclipses"). It was (1 - the share seen)^6, so a partial eclipse
        // with a third of the Sun left drew the corona at 8% — its pink chromosphere a ring round the Sun — and, zoomed
        // in, evaluated it over the whole screen (9 solar radii): ~10 ms of the sky pass at FOV 2 deg.
#ifdef SKY_SUN_SHADOW
        float tot = 1.0 - smoothstep(0.0, 0.02, obsSunF);
        tot *= tot;
#else   // (SKY_LITE's size budget)
        float tot = pow(1.0 - obsSunF, 6.0);
#endif
        vec3  solarCorona = vec3(0.0);
#ifndef SKY_SUN_SHADOW   // there: about the Sun AS SEEN, in the refraction block below
        if (tot > 0.001 && angle < kCoronaMaxR * kSunAngR && !moonDiscHit)
            solarCorona = solarCoronaAt(dir, sunDir) * (tot * sunGate * kCoronaGain);
#endif
#ifdef SKY_SUN_SHADOW
        // The Sun as an OBJECT (2026-10-26, issue 20261026_192501, then 20261026_203414 "Sun refraction mk 2"):
        //  - REFRACTION, MIRAGES AND TURBULENCE through the table SatelliteSimRefraction.cpp traces each frame through the
        //    air's profile at the eye (Refraction.h: a standard atmosphere, the surface layer over a warmer / cooler sea,
        //    an elevated inversion some days). For each pixel's APPARENT elevation it gives the true direction per colour
        //    channel, whether the ray ends on the sea, and the air columns along the bent path: a low Sun is flattened,
        //    an inferior mirage over a warm sea adds its inverted image below (the Etruscan vase, the Omega Sun), an
        //    inversion cuts it into slices, and the dispersion leaves a green rim on the upper limb (the green flash
        //    when the mirage magnifies it). The rays are jittered by the angle-of-arrival turbulence of the same table
        //    (the limb "boils"; the same model twinkles the stars, updateStars). It replaced Saemundsson above the
        //    horizontal and a tangent-height formula below it, which were 0.57 vs 0.48 deg apart at the horizontal and
        //    capped below it: the disc's bottom was cut flat at the horizontal (the report's "Cut") and stepped there.
        //  - its light is the real transmittance of each disc pixel's bent ray (Rayleigh + Mie + ozone + the haze near
        //    clouds, and the cloud / smoke composite), at the disc's PHYSICAL radiance (4 pi / Omega_sun x limb darkening
        //    in the sky's units, x "Sun disc gain"), saturating per channel: white overhead, yellow-orange and brilliant
        //    on a clean sea horizon, a dim red disc only where the column is long and dirty. It was 300 (~1/600 of
        //    physical): a horizon Sun no brighter than the sky round it.
        //  - its glare and corona (veiling light) follow the visible share of the disc and the centre's transmittance.
        {
            vec3  upO  = normalize(obsPos);
            vec3  dJ   = dir;
            float cz   = dot(upO, dJ);
            float e0   = asin(clamp(cz, -1.0, 1.0));
            vec3  puS  = normalize(upO - sunDir * dot(upO, sunDir));
            bool  tabOn = refrInfo.x > 1.5;
            vec4  cols;
            vec4  rs   = refrLookup(e0, cols);
            // (Turbulence: the disc's angle-of-arrival jitter moved to the turbulence warp, turb_warp.frag, 2026-10-28:
            // the whole picture boils through one field, on real time.)
            vec3  pu   = upO - dJ * cz;
            pu = dot(pu, pu) > 1e-12 ? normalize(pu) : vec3(0.0);
            // Eclipse glasses (refrSpotInfo.w, the View popup; the header note at kGlassesGain): the disc at its TRUE radius.
            bool  glasses = refrSpotInfo.w > 0.5;
            float rD   = mix(glasses ? kSunAngR : cloud.surgeInfo.w, kSunAngR * 0.97, ek);  // the drawn radius (x "Sun size"; true near the Moon)
            float pxA  = pc.fovYRad / cloud.skyScreenH;
            vec3  ang3;
            vec3  dTg  = dJ;
            vec3  onS  = vec3(1.0);                             // 0 = this channel's ray ends on the sea / ground
            for (int c = 0; c < 3; ++c) {
                float Rc = (refrInfo.z > 0.5) ? rs[c] : 0.0;
                if (Rc >= 1.0) { onS[c] = 0.0; Rc = 0.0; }
                vec3  dt = dJ * cos(Rc) - pu * sin(Rc);         // the TRUE direction this channel's light came from
                if (c == 1) dTg = dt;
                ang3[c] = acos(clamp(dot(dt, sunDir), -1.0, 1.0));
            }
            // The corona through the same bent rays as the disc (2026-10-27, issue 20261027_212202): it was drawn about the
            // TRUE (unrefracted) Sun while the disc and the Moon were refracted, a ring below the Sun near the horizon.
            // The inertial lock's occulter (a coronagraph, corInfo.w) shows it without an eclipse.
            float totC = max(tot, corInfo.w);
            if (totC > 0.001 && ang3.g < kCoronaDynMaxR * kSunAngR && !moonDiscHit && onS.g > 0.5)
                solarCorona = solarCoronaDyn(dTg, sunDir) * (totC * sunGate * kCoronaGain);
            // The sea under a mirage: rays the drawn sea hides may climb back off the warm layer (the inverted image);
            // the table decides there. Terrain, meshes and opaque cloud still hide the disc.
            // Surfaces hide the disc outright; CLOUD by its transmittance (2026-10-27, issue 20261027_182140 "Sun occlusion
            // on far clouds": "some clouds appear to render behind the sun"). It was hidden only where the composite's
            // opacity flag said >= 90% (a binary per half-res texel, so a thick cloud's edge was a speckle of disc and
            // cloud) and drawn at full brightness through everything thinner — right for the transmitted beam (the Sun
            // through a tau-2 cloud is still ~1000x a sunlit cloud), but the cloud between had no forward glow of its own
            // (the aureole, below), so a thin cloud crossing the disc read as behind it. The march stops at T 0.01, so
            // the stored transmittance means "opaque" below ~0.02: the disc fades out over 0.02-0.1.
            float gateR = (tSurface > 0.0) ? 0.0 : 1.0;
            if (tabOn && tHit <= 0.0 && tSeaLvl > 0.0 && !moonDiscHit) gateR = 1.0;
            // The cloud's transmittance over the disc is a 4x4-texel tent of the half-res composite: its per-texel grain
            // (the march's jitter) near the cutoff otherwise switches whole texels of a saturated disc on and off.
            vec3  cloudTs = cloudB.rgb;
            if (min(ang3.r, min(ang3.g, ang3.b)) < rD + 2.0 * pxA) {
                vec2 ht = 1.0 / vec2(textureSize(cloudTargetB, 0));
                cloudTs = 0.25 * (texture(cloudTargetB, cloudUV + vec2(-ht.x, -ht.y)).rgb + texture(cloudTargetB, cloudUV + vec2(ht.x, -ht.y)).rgb
                                + texture(cloudTargetB, cloudUV + vec2(-ht.x, ht.y)).rgb + texture(cloudTargetB, cloudUV + vec2(ht.x, ht.y)).rgb);
            }
            float cloudKnown = smoothstep(0.02, 0.1, dot(cloudTs, vec3(1.0 / 3.0)));   // 0 = the march stopped: optically thick
            gateR *= cloudKnown;
            vec3  covD = (vec3(1.0) - smoothstep(vec3(rD - pxA), vec3(rD + pxA), ang3)) * onS * gateR;   // the Moon not counted
            vec3  cov3 = covD * (moonDiscHit ? 0.0 : 1.0);
            // The haze near clouds (the sky loop's 2.5-km aerosol) toward the Sun, from the weather ~80 km that way.
            float hazeK = 0.0;
            if (cv2.mid3.w > 0.0) {
                vec3  pS  = obsPos + normalize(sunDir - upO * dot(sunDir, upO)) * 80000.0;
                vec3  dS  = normalize(pS.x * enuX + pS.y * enuY + pS.z * enuZ);
                float dph = cloud.cloudPhase * cloud.layers[0].driftMult;
                vec4  wx  = textureLod(earthCloudsCube, vec3(dS.x * cos(dph) - dS.y * sin(dph), dS.x * sin(dph) + dS.y * cos(dph), dS.z), 4.0);
                hazeK = cv2.mid3.w * (0.25 + 0.75 * smoothstep(0.05, 0.4, wx.r) + 0.6 * wx.b);
            }
            vec4  cC   = tabOn ? refrSunCol : vec4(-1.0);
            vec3  sunApp = normalize(sunDir * cos(refrSun.x) + puS * sin(refrSun.x));   // the Sun's centre as seen
            // Above the table (the Sun over ~4 deg) the exact path has no haze-near-clouds column; the table's rows do:
            // a flat-layer column (2.5-km scale height) keeps the two continuous (2026-10-27).
            float hzH  = tabOn ? hazeK * BETA_M * 2500.0 * exp(-max(length(obsPos) - R_EARTH, 0.0) / 2500.0) : 0.0;
            vec3  TcAir = cC.x >= 0.0 ? exp(-refrTau(cC, BETA_R, BETA_M, hazeK))
                                      : exp(-sunPathTauExact(obsPos, sunApp, BETA_R, BETA_M) - hzH / max(dot(sunApp, upO), 0.05));
            // The glare and corona are VEILING light (the eye's / lens's scatter of the Sun), added in front of everything
            // the Sun is seen past — clouds, the Earth, terrain (2026-10-28, issue 20261028_190911 "Sun glow below clouds
            // from orbit": from 1625 km the halo over the night side was multiplied by each pixel's own cloud
            // transmittance, so every far-layer cloud cut a black hole into it). They follow the light that reaches the
            // eye FROM THE SUN: the cloud composite and the surfaces at the Sun's own place on screen (a few taps across
            // its drawn disc, so a ridge or a cloud's edge crossing it fades the halo, not a per-pixel cut), the eye's
            // Sun-line cloud transmittance (sunCloudT: the Sun off screen, or past the march), the visible share of the
            // disc over the horizon (visS). Hidden by a deck from the ground: no halo anywhere, as before.
            vec3  cloudAtSun = vec3(1.0);
            float surfAtSun  = 1.0;
            if (dot(dir, sunApp) > 0.825) {   // only where the glare / corona reach (34 deg: < 1e-6 of them past it)
                vec3 scS = mat3(pc.skyView) * sunApp;
                if (scS.z < -0.01) {
                    float tHFs = tan(pc.fovYRad * 0.5);
                    vec2  suS  = vec2(scS.x, -scS.y) / (-scS.z * tHFs * 2.0);
                    vec2  uvS  = vec2(suS.x / pc.aspect + 0.5, suS.y + 0.5);
                    float rUv  = rD / (2.0 * tHFs);                 // the drawn radius in uv (y)
                    vec3  cs = vec3(0.0);
                    float ns = 0.0;
                    for (int k = 0; k < 5; ++k) {
                        vec2 o  = (k == 0) ? vec2(0.0) : 0.7 * rUv * vec2((k == 1) ? 1.0 : (k == 2) ? -1.0 : 0.0, (k == 3) ? 1.0 : (k == 4) ? -1.0 : 0.0);
                        vec2 uk = uvS + vec2(o.x / pc.aspect, o.y);
                        if (any(lessThan(uk, vec2(0.0))) || any(greaterThan(uk, vec2(1.0)))) continue;
                        vec3 ck = texture(cloudTargetB, uk).rgb;
#ifndef SKY_NO_CLOUDS
                        if (cloud.farBlend > 0.0) {
                            ivec2 fsz = imageSize(cloudFarImg);
                            ivec2 fpx = clamp(ivec2(uk * vec2(fsz)), ivec2(0), fsz - 1);
                            ck *= mix(1.0, imageLoad(cloudFarImg, fpx).a, cloud.farBlend);
                        }
#endif
                        cs += ck;
                        ns += 1.0;
                    }
                    if (ns > 0.0) cloudAtSun = cs / ns;
                    // A surface in front of the Sun (terrain, a mesh) hides it, by the share of the disc it covers (16 taps,
                    // sunDiscSeen); the smooth sea-level horizon does not count here (visS, the refraction table's share,
                    // already does: it is not counted twice).
                    surfAtSun = sunDiscSeen(uvS, rUv, obsPos, false);
                }
            }
            vec3  Tc   = TcAir * cloudAtSun;
            float lc   = dot(Tc, vec3(0.2126, 0.7152, 0.0722));
            float gs   = 1.0 - exp(-60.0 * lc);                  // veiling glare follows the light that arrives
            vec3  hueC = Tc / max(max(Tc.r, max(Tc.g, Tc.b)), 1e-6);
            vec3  dLight = vec3(0.0);
            vec3  dGlass = vec3(0.0);
            vec3  covU = glasses ? covD : cov3;
            if (max(covU.r, max(covU.g, covU.b)) > 0.0) {
                vec3  T  = (cols.x >= 0.0 ? exp(-refrTau(cols, BETA_R, BETA_M, hazeK))
                                          : exp(-sunPathTauExact(obsPos, dJ, BETA_R, BETA_M) - hzH / max(cz, 0.05))) * cloudTs;
                // disc coordinates (green's true direction), in drawn radii
                vec3  e1 = normalize(cross(sunDir, abs(sunDir.z) < 0.99 ? vec3(0, 0, 1) : vec3(1, 0, 0)));
                vec3  e2 = cross(sunDir, e1);
                vec2  xy = vec2(dot(dTg, e1), dot(dTg, e2)) / max(rD, 1e-6);
                float rr = min(dot(xy, xy), 1.0);
                float ld = 1.0 - 0.6 * (1.0 - sqrt(1.0 - rr));   // limb darkening (u = 0.6)
                // sunspots (2026-10-27): bipolar groups on the solar sphere (sunspotFactor; the CPU's fillSunspots). It
                // was 2-8 identical round spots by Kp at fixed places on the disc.
                float muS = sqrt(max(1.0 - rr, 0.0));
                vec3  pS  = xy.x * e1 + xy.y * e2 - muS * sunDir;
                float sp  = sunspotFactor(pS, muS, sunDir, pxA / max(rD, 1e-6) / max(muS, 0.15));
                // 4 pi / Omega_sun / (1 - u/3) = 2.3e5: the disc centre in the sky's units (pi L / E with mean-1 phases)
                vec3  L  = exposure * 2.3e5 * (tabOn ? refrInfo.w : 1.0) * T * ld * sp;
                dLight = (vec3(1.0) - exp(-L / 250.0)) * cov3;
                // Through the glasses: the same transmittance (its colour: a low Sun stays red), limb darkening and spots,
                // at a display level of its own: the air's loss at the centre is divided out by its brightest channel, so
                // a horizon Sun is as bright as a high one in red. Cloud in front still dims it. The Moon in front is
                // black (its coverage, anti-aliased).
                float mA = max(max(TcAir.r, TcAir.g), max(TcAir.b, 1e-6));
                dGlass = (vec3(1.0) - exp(-kGlassesGain * kGlassesTint * T * cloud.sunCloudT * ld * sp / mA))
                       * (1.0 - moonCovTaa);
            }
            // The AUREOLE of the cloud in front of the Sun (2026-10-27, issue 20261027_182140): cloud droplets send about
            // half of what they scatter into a diffraction peak ~1 deg wide, which the march's broad phase lobes (HG 0.8-0.92,
            // tens of degrees) do not hold. Single scattering of the Sun's beam by the optical depth tau in front of it:
            // pi L / E = 0.5 tau e^(-tau) / (2 sigma^2) x a Gaussian in the angle from the Sun as seen (sigma 0.012 rad,
            // widened by the drawn disc). A thin cloud across the Sun glows white round it and the disc shows through the
            // glow (a cloud in front, not behind); a thick one (the stored T at its floor) gets none. Not over surfaces.
            vec3 dAur = vec3(0.0);
            {
                float lT   = max(cloudBlock, 1e-4);
                float tauA = -log(lT);
                float cosA2 = dot(dir, sunApp);
                float a2   = acos(clamp(cosA2, -1.0, 1.0));
                float sg2  = 0.012 * 0.012 + 0.5 * rD * rD;
                float aur  = 0.25 / sg2 * tauA * lT * exp(-0.5 * a2 * a2 / sg2) * cloudKnown;
                if (aur > 1e-4 && tSurface <= 0.0) {
                    vec3 La = exposure * (tabOn ? refrInfo.w : 1.0) * aur * TcAir * (tabOn ? clamp(refrSun.y, 0.0, 1.0) : geomFade)
                            * obsSunF * clamp(cloud.sunCloudT / lT, 0.0, 1.0);
                    dAur = vec3(1.0) - exp(-La / 250.0);
                }
            }
            dLight = vec3(1.0) - (vec3(1.0) - dLight * cloud.sunCloudT) * (vec3(1.0) - dAur);
            // Glare and corona about the Sun AS SEEN, x the share of its disc that reaches the eye.
            float cosAp  = dot(dir, sunApp);
            float angAp  = acos(clamp(cosAp, -1.0, 1.0));
            float gAp    = max(cosAp, 0.0);
            float glareA = (pow(gAp, 1800.0) * 0.85 + pow(gAp, 320.0) * 0.13 + pow(gAp, 55.0) * 0.03) * surfAtSun;
            float coronA = exp(-angAp * angAp / (2.0 * coronaSig * coronaSig)) * surfAtSun;
            float visS = tabOn ? clamp(refrSun.y, 0.0, 1.0) : geomFade;
            vec3  gCol = mix(sunCol, 1.5 * hueC, 0.8);
            float veilT = min(dot(cloudAtSun, vec3(1.0 / 3.0)), cloud.sunCloudT);
            // The glasses replace what is behind the disc (the filter passes only the Sun) and draw no glare or aureole;
            // the corona (totality) is added on top as without them.
            // (At totality the whole Moon is black: it overhangs the true-radius disc, and a sky-lit ring round a black
            // disc read as a drawing error.)
            if (glasses)
                color = mix(color, dGlass, max(covD, vec3(moonCovTaa * tot)));
            else
                color += dLight
                       + (glareA * visS * gCol * obsSunF * gs + coronA * visS * gCol * 0.12 * obsSunF * gs) * veilT;
            color += solarCorona * geomFade * min(cloudBlock, corInfo.w > 0.5 ? 1.0 : cloud.sunCloudT);
        }
#else
        color += (discVis * geomFade * sunCol
                  + glare  * geomFade * sunCol * obsSunF
                  + corona * geomFade * sunCol * 0.12 * obsSunF
                  + solarCorona * geomFade) * min(cloudBlock, cloud.sunCloudT);
#endif
        // (Review 22: x the Sun's own cloud transmittance from the eye, 400 km toward it: a horizon Sun's pixels
        // see past the march's clouds, so cloudBlock alone let it shine through a storm's overcast.)
    }

    // ── Camera lens flares (post-tonemap) ─────────────────────────────────────
    // Applied after all physics-based rendering so they read as pure camera
    // optical artifacts on top of the scene.
    //
    // UV space: x in [-0.5*aspect, +0.5*aspect], y in [-0.5, +0.5].
    //
    // Fragment projection:
    //   fragCamDir = mat3(skyView) * enuDir  (camera-space ray, z ~= -1)
    //   fragUV = vec2(camDir.x, -camDir.y) * invTanHF2
    //   No perspective divide since z ~= -1 throughout the fullscreen tri.
    //
    // Source projection (satellite or sun):
    //   satCam = mat3(skyView) * normalize(enu)
    //   satUV  = vec2(satCam.x, -satCam.y) / (-satCam.z * tanHF * 2)
    //   Perspective divide by -satCam.z is required here.
    {
        float tanHF     = tan(pc.fovYRad * 0.5);
        float invTanHF2 = 1.0 / (tanHF * 2.0);

        vec3 fragCamDir = mat3(pc.skyView) * enuDir;
        vec2 fragUV     = vec2(fragCamDir.x, -fragCamDir.y) * invTanHF2;

        vec3 flareAccum = vec3(0.0);

        // (Satellite lens flares — the per-pixel loop over glowBuf.flareEntries — lived here.
        // Deleted in the flare architecture overhaul: satellites now get their soft glow+godray
        // treatment from a render-to-texture + blur/streak pipeline, composited separately in
        // flare_composite.frag. Only the sun keeps a hand-authored lensFlare() ghost/corona call,
        // per explicit user decision — see FlareSourcePC's comment in SatelliteSim.h.)

        // ── Sun lens flare ──────────────────────────────────────────────────────
        // Gate on limbZ (sin of geometric limb depression, already accounts for observer
        // altitude) so the flare correctly persists when the sun is visible past the
        // curved Earth from orbit — not just when sunDirENU.w > 0.
#ifdef SKY_SUN_SHADOW
        if (pc.sunDirENU.w > limbZ - 0.05 && refrSpotInfo.w < 0.5) {   // (eclipse glasses: no lens flare)
#else
        if (pc.sunDirENU.w > limbZ - 0.05) {
#endif
            float above        = pc.sunDirENU.w - limbZ;
            float sunIntensity = 10.0 * clamp(above / 0.5, 0.0, 1.0);
            vec3 sunCam = mat3(pc.skyView) * normalize(pc.sunDirENU.xyz);
            if (sunCam.z < -0.01) {
                vec2 sunUV    = vec2(sunCam.x, -sunCam.y) / (-sunCam.z * tanHF * 2.0);
                float sunFade = clamp(above * 8.0, 0.0, 1.0);
                vec3  sunTint = vec3(1.4, 1.2, 0.9);
                // Same cloud-occlusion fix as the satellite flares above — sampled at the SUN's
                // own screen position, not this fragment's (`cloudBlock`, used for the sun disc
                // itself right above, is deliberately not reused here for the same reason).
                vec2  sunScreenUV  = vec2(sunUV.x / pc.aspect + 0.5, sunUV.y + 0.5);
                float sunCloudOccl = dot(texture(cloudTargetB, sunScreenUV).rgb, vec3(1.0/3.0));
                // Terrain occlusion, same technique/reasoning as the satellite loop above — a
                // local ridge or mountain blocking the sun's own direction (distinct from limbZ's
                // Earth-curvature horizon test above) now correctly hides its flare too.
#if !defined(SKY_ENV)
                // A mesh in front of the Sun hides it too (the scene depth holds no meshes since 2026-12-08), in EVERY
                // variant: the sky TAA's pure-sky tiles (SKY_ONLY) skipped it and drew the flare round a Sun hidden
                // behind a panel while the limb's tiles did not (issue_20261208_232321, a black tile-aligned rectangle
                // in the glare). Both by the SHARE of the drawn disc they cover (16 taps, sunDiscSeen; the same in
                // mesh_deferred_light.comp): one tap at the centre switched the flare whole, so a disc sliding past a
                // panel's edge blinked the glow over the whole screen.
                float sunTerrainOccl = sunDiscSeen(sunScreenUV, cloud.surgeInfo.w / (2.0 * tanHF), vec3(0.0), true);
#else
                float sunTerrainOccl = (texture(sceneDepthTex, sunScreenUV).r >= kNoSurfaceT * 0.5) ? 1.0 : 0.0;
#endif
                flareAccum += lensFlare(fragUV, sunUV, sunIntensity, 2.0) * sunTint * sunFade * 0.45
                            * min(sunCloudOccl, cloud.sunCloudT) * sunTerrainOccl
                            * (cloud.moonMisc.y > 0.5 ? cloud.moonMisc.x : 1.0);   // the Sun seen past the Moon
            }
        }

        // Lens flares are a screen-space camera-optics artifact, not light literally travelling
        // to each pixel — source visibility is already handled per-source above (sun: limbZ
        // gate at its `if`; satellites: satDir.z horizon cull + camera-facing check). Do NOT
        // gate flareAccum by this fragment's OWN terrain hit (tHit): that tests whether THIS
        // pixel's unrelated view ray hit land, not whether the source is occluded. The old
        // `tHit > 0.0 ? 0.0 : 1.0` mask zeroed the flare's additive glow on every terrain pixel
        // anywhere on screen — invisible at ground level (terrain only fills the lower frame),
        // but at LEO twilight, where terrain fills most of the screen under a large sun flare,
        // it hard-clipped the raymarched terrain silhouette out of the middle of the glow.
        color += flareAccum;
    }

    SKY_STAGE(9.0)   // the Sun, the Moon, the lens
#ifdef SKY_GUARD
    // A phone's ground is never black: where a part of the light was no number, or where nothing at all came out under a
    // risen Sun, the plain day and night maps on the smooth Earth stand in, as in Potato; over the horizon a plain blue.
    float fSun = normalize(pc.sunDirENU.xyz).z;
#ifndef SKY_ONLY
    if (tBase.x > 0.0) {
        float fT  = (obsEffH + 2.0) * (2.0 * R_EARTH + obsEffH + 2.0) / tBase.y;
        vec3  fN  = normalize(obsPos + fT * dir);
        float fS  = dot(fN, normalize(pc.sunDirENU.xyz));
        bool  dark = fS > 0.1 && max(color.r, max(color.g, color.b)) < 1e-5;
        if (dark && gBadStage <= 1.0) gBadStage = 10.0;
        if (dark || gBadStage > 1.0) {   // (1: the eye's height was put right, the ground is there)
            vec2  fUV  = posToUV(fN.x * enuX + fN.y * enuY + fN.z * enuZ);
            float fL   = clamp(log2(max(pixAngle * fT / max(-dot(fN, dir), 0.05) / 4900.0, 1.0)), 0.0, 9.0);
            float fLit = smoothstep(-0.10, 0.18, fS);
            color = mix(textureLod(earthNightTex, fUV, fL).rgb * 0.4, textureLod(earthDayTex, fUV, fL).rgb * (0.05 + 0.95 * fLit), fLit);
            tHit = -1.0;
            tSeaLvl = fT;
        }
    } else
#endif
    if (gBadStage > 1.0 && gBadStage < 4.0) {
        color += vec3(0.10, 0.22, 0.50) * smoothstep(-0.10, 0.25, fSun) * exp(-max(obsEffH, 0.0) / 9000.0);
    }
#endif

    outColor = vec4(color, 1.0);
#ifndef SKY_NO_DEBUG_VIEWS
    if (terrainDebugActive) outColor = vec4(terrainDebugColor, 1.0);
#endif
#ifdef SKY_TAA
    // Alpha 1 = not sea; [0, 0.5] = sea, 0.5 x (1 - trail). Cloud in front keeps its own clip (it would ghost).
    if (gTaaSeaTrail >= 0.0 && !terrainDebugActive)
        outColor.a = 0.5 * (1.0 - clamp(gTaaSeaTrail * (1.0 - localCloudOpacity), 0.0, 1.0));
    // 0.6 = a Sun-glint sparkle (gSeaSpark): sky_taa.comp takes it at once.
    if (gSeaSpark > 0.5 && !terrainDebugActive && localCloudOpacity < 0.5) outColor.a = 0.6;
    // 0.875 = something that moves on its own the resolve cannot reproject (2026-10-21, issue 20261021_174219): a
    // texel lit only by the plume and flame Gaussians (the composite's emissive flag, read gathered: a filtered alpha
    // is no flag). sky_taa.comp clips and depth-tests them even when the view is still. (Meshes had this marker, and
    // 0.90625, until 2026-12-08: they are not in this pass's image any more.)
    {
        vec4 gE = textureGather(cloudTargetA, cloudUV, 3);
        if (cloudAlphaIsEmit(gE.x) || cloudAlphaIsEmit(gE.y) || cloudAlphaIsEmit(gE.z) || cloudAlphaIsEmit(gE.w))
            outColor.a = 0.875;
    }
    // 0.975 = the Moon's disc (2026-10-28, issue 20261028_191038): with the view still, sky_taa.comp keeps its history
    // there (no flash rule: a crater rim's or the limb's jittered samples reset it every frame, the flicker).
    if (moonCovTaa > 0.0 && outColor.a == 1.0) outColor.a = 0.975;
#endif

    // Unified scene depth (include/depth.glsl) for the passes that follow: the TRUE distance to the
    // first opaque surface — terrain, else ocean (tSeaLvl covers ocean pixels with no terrain
    // hit), else opaque cloud (cloud is above terrain, so tCloudOcclude only applies when nothing
    // nearer was hit) — at any range; 1.0 for sky. Points write their own range, so a satellite in
    // front of the distant Earth seen from orbit passes and one behind a mountain does not.
    float tOcclude = (tHit >= 0.0) ? tHit : tSeaLvl;
    if (tOcclude < 0.0 && tCloudOcclude >= 0.0) tOcclude = tCloudOcclude;
    // The Moon at its distance (2026-09-30): stars and planets behind it are depth-occluded, satellites
    // (nearer) draw in front.
    if (tOcclude < 0.0 && moonDiscHit) tOcclude = cloud.moonMisc.w * 1000.0;
#if !defined(SKY_TAA) || !defined(SKY_NO_CLOUDS)   // (a phone's sky pass has no depth to write: on the web it became a colour output without a target)
    gl_FragDepth = (tOcclude >= 0.0) ? sceneDepthFromDistance(tOcclude) : 1.0;
#endif
#ifdef SKY_TAA
    outDepthCopy = (tOcclude >= 0.0) ? sceneDepthFromDistance(tOcclude) : 1.0;
    // Alpha 0.8 = the depth is an opaque CLOUD's (its light's mean distance, not a surface): sky_taa.comp takes the
    // eye's parallax for its weight / clip there (issue 20261022_174155, run 2: the stacked edge copies climbing
    // under a deck were on these pixels, not on sky-depth ones).
    // (0.875, the moving-object marker above, wins: sky_taa.comp's ranges are 0.77-0.83 and 0.85-0.95.)
    if (tHit < 0.0 && tSeaLvl < 0.0 && tCloudOcclude >= 0.0 && !terrainDebugActive && outColor.a != 0.875) outColor.a = 0.8;
#ifdef TD_EDGE_AA
    // 0.98-0.995 = a terrain EDGE pixel (TERRAIN_EDGES_PLAN 1.1): this ray passed the nearest crest round it within
    // e < 1 pixel of the march's silhouette (edgeE, terrain_detail.glsl tdEdgeCoverage); sky_taa.comp blends it toward
    // its world-down neighbour, which sees that crest, by 1 - e. Only on otherwise unmarked pixels (alpha 1).
    if (outColor.a == 1.0 && edgeE < 1.0 && !terrainDebugActive)
        outColor.a = 0.98 + 0.015 * edgeE;
#endif
#ifdef SKY_GUARD
    if (gBadStage > 0.0) outColor.a = 1.0 + gBadStage;
#endif
#endif
#endif
}
