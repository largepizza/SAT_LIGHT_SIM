// ── cloud_params.glsl ─────────────────────────────────────────────────────────────────────────
// The CloudParams uniform block, shared by every stage that reads it.
//
// This block used to be hand-copied into each consumer. It has grown from 176 to 336 bytes across
// sessions, and every growth meant editing each copy plus the C++ GpuCloudParams in lockstep — a
// silent, whole-buffer corruption if any one of them was missed, with no compiler to catch it.
// One definition removes that failure mode entirely.
//
// Consumers bind it at different indices, so define CLOUD_PARAMS_BINDING before including:
//     #define CLOUD_PARAMS_BINDING 4
//     #include "cloud_params.glsl"
//
// The C++ side (GpuCloudParams in src/simulations/SatelliteSim.h) still has to mirror this by
// hand — GLSL and C++ cannot share a declaration. THAT pairing is the one remaining place a
// mismatch can hide, so any field added here must be added there in the same change.
//
// Not every consumer reads every field. Fields are kept in full regardless, because the layout is
// what matters: dropping one a given shader does not use would shift every field after it.
#ifndef CLOUD_PARAMS_SET
#define CLOUD_PARAMS_SET 0
#endif
#ifndef CLOUD_PARAMS_BINDING
#error "define CLOUD_PARAMS_BINDING before including cloud_params.glsl"
#endif
#define PAD_MAX 12   // launch pads in the block (SatelliteSim.h kMaxPadsGpu)
#define COAST_MAX 4  // coast patches around launch sites (SatelliteSim.h kMaxCoastPatchesGpu)
#define FIRE_MAX 8   // wildfire burn scars near the observer (SatelliteSim.h kMaxFiresGpu)
#define COAST_GRID_N 48 // their signed distance grid's side (kCoastGridN; tools/make_pad_coasts.py GRID_N)

struct CloudLayer {
    float shellAltM;
    float driftMult;
    float alphaMax;
    float mipLod;
    float coverageMult;
    float densityMult;
    float enabled;
    float pad;
};

layout(set = CLOUD_PARAMS_SET, binding = CLOUD_PARAMS_BINDING) uniform CloudParams {
    float coverage;
    float density;
    float driftRate;
    float sunGain;
    float ambientGain;
    float farBlend;           // review 18: the far cloud layer's share (cloud_v2_far.comp; was v1's unread hgG)
    float oceanWaveRangeM;    // review 21: "Sea wave range (km)" x 1000 (was v1's unread marchSteps)
    float oceanWaveFootK;     // review 21: "Sea wave sharpness" (was v1's unread lightSteps)
    float cloudPhase;
    float extinctionCoeff;
    float cirrusWindAngle;
    float cirrusStretch;
    float airglowGain;
    float airglowGreenGain;
    float airglowRedGain;
    float airglowSodiumGain;
    float groundPatternFootM;   // review 8: "Ground pattern range (m/px)" (was v1's unread shadowMaxDistM)
    float skyLodScreenH;      // the sky pass's pixel for its detail LOD (rows): the OUTPUT height while the TAA
                              // upscales, else skyScreenH (2026-10-04; was v1's unread maxRenderDistM)
    float viewSamplesMin;
    float lightSamples;
    float oceanSeaOctaves;
    float oceanDetailOctaves;
    float oceanReflSamples;
    float viewSamplesMax;
    float sunGainZenith;
    float moonGain;           // shared moonlight brightness master — replaces this file's old
    float pad1;               // reserved
    float pad2;               // reserved
    vec4 mwBasisRow0;
    vec4 mwBasisRow1;
    vec4 mwBasisRow2;
    CloudLayer layers[4];
    float stormStrength;
    float auroraGain;
    float auroraCloudGain;
    float auroraGroundGain;
    float auroraCoverageFreq;
    float auroraCoverageAzFreq;
    float auroraCoverageDriftRate;
    float auroraShimmerRate;
    // Struct grew 320->336 (session 30, see GpuCloudParams in SatelliteSim.h for why this was
    // appended here instead of reusing pad1/pad2 above).
    float cloudTwilightAmbientGain;
    float cloudBaseVariance;
    float cloudErosionEdge;
    float cloudErosionCore;
    // Grew 336->352. sunGainElevBand: sin(sun elevation) at which sunGainZenith fully replaces
    // sunGain. Was a hardcoded smoothstep(0,1,...), i.e. only half-way to the zenith value at 30
    // degrees elevation, so a gain tuned for sunset stayed dominant most of the morning.
    float sunGainElevBand;
    // Edges of the twilight ambient bell, in sin(sun elevation) at the cloud sample.
    // Hi: above this the term is zero (raise to start it EARLIER, before the sun has set).
    // Lo: below this the term is zero (lower to carry it deeper into night).
    float twilightBandHi;
    float twilightBandLo;
    // Mip level the VOLUMETRIC march reads the 2D coverage map at. Was hardcoded 4.0, which on
    // the 8K source is ~78 km per texel — every small feature the flat 2D layer shows was already
    // filtered away before the density function saw it, so no coverage value could bring it back.
    float coverageMipLod;
    // Flat-2D-layer calibration. The volumetric and flat paths need DIFFERENT numbers to look the
    // same, because they are structurally different: the volumetric thresholds the coverage map
    // and then erodes it, applies a height profile and accumulates through transmittance, while
    // the flat layer thresholds the same map once and multiplies. Driving both from one set of
    // sliders is what made the 3D->2D crossfade impossible to match. These map the shared slider
    // values onto the flat layer's equivalent, measured against the volumetric at MIP 0.
    float flatCoverageScale;   // volumetric coverage 1.00 matched flat coverage 0.69
    float flatSunGainScale;    // volumetric sun gain 0.46 matched flat sun gain 1.84 (~4x)
    // fogTopAltM/fogDensity (C11, repurposed from pad10/pad11 — zero size change): the ground fog
    // shell (sea level to fogTopAltM) and its density scale. See fogMarchCS in cloud_march.comp.
    float fogTopAltM;
    float fogDensity;
    // Distance-based 3D->2D crossfade, replacing the altitude-only one as the effective control.
    // Keyed on the distance to the cloud shell along THIS ray, so it bounds the march directly —
    // unlike maxRenderDistM, which caps march LENGTH from the shell entry and therefore does
    // nothing from orbit (there the span is just the ~9 km shell crossing, already far under any
    // cap). Also gives a natural horizon transition from the ground, which altitude cannot.
    float cloudDistFadeStartM; // fully volumetric nearer than this
    float cloudDistFadeEndM;   // fully flat-2D beyond this
    // fogCoverage/fogSunGain (C11, repurposed from pad12/pad13 — zero size change): global
    // coverage gate for the ground fog shell's patchiness, and its own sun-lit brightness gain
    // (separate from cloud.sunGain per [[feedback_shared_gain_sliders]]). See fogMarchCS.
    float fogCoverage;
    float fogSunGain;
    // Terrain march distance fade (S4, RELEASE_v1_1_PLAN.md session 31): mirrors
    // cloudDistFadeStartM/EndM above but gates the per-pixel terrain-relief raymarch in
    // sat_sky.frag rather than a volumetric/flat crossfade. Keyed on the ray's own march reach
    // (tExit, which already grows with observer altitude via tCap) — grazing/high-altitude rays
    // fade OUT the march's step budget and, beyond terrainDistFadeEndM, skip it outright, falling
    // back to the already-computed tSeaLvl (a smooth textured Earth, not "nothing" — the same
    // result "terrain off" debug knockout already produces). Below terrainDistFadeStartM, full
    // detail — chosen so the old always-250km ground-level reach is entirely unaffected.
    float terrainDistFadeStartM;
    float terrainDistFadeEndM;
    // Cloud opacity tuning knob (repurposed from pad14): multiplies the volumetric cloud march's
    // per-step extinction coefficient directly. `density` alone cannot push a cloud past full
    // opacity because the per-sample density `d` is clamped to [0,1] before extinction is derived
    // from it (cloudDensity() in cloud_march.comp) — once a column is saturated at d=1, raising
    // `density` further does nothing, so a persistently "leaky" thick cloud (city lights or the
    // sun disc visibly showing through what should read as solid overcast) had no slider that
    // could ever fix it. This scales the extinction-per-metre constant itself, independent of
    // cloud shape/coverage. Default 1.0 reproduces the original hardcoded behavior exactly.
    float cloudOpacityScale;
    // City-lights blur-through-cloud (repurposed from pad15): sat_sky.frag's terrain branch
    // blends earthNightTex/cityNightDetailTex toward a blurrier mip as this pixel's local cloud
    // opacity rises, so light diffused through haze/overcast reads as a soft glow instead of a
    // sharp copy of the raw city-lights texture cutting through partially-transmissive cloud —
    // even a fully correct opacity value still looks wrong if what leaks through is pixel-sharp.
    // This is the mip LOD used at full (opacity=1) blur strength; 0 disables the effect.
    // UNREAD since 2026-10-06: the blur was removed (from orbit it drew cities under thin cloud as blobs).
    // Since 2026-12-29 "Fine city lights" (clouds.city_light_detail): 1 = sat_sky.frag cityGlitterFine and the light held through a zoom.
    float cityLightDetail;
    // Atmospheric scattering strength gains: scale the physical Rayleigh/Mie coefficients
    // (BETA_R_BASE/BETA_M_BASE, common.glsl) uniformly across every consumer that shadows them
    // (sat_sky.frag's evalCloudLayer/main — atmosphere, terrain ambient, ocean reflection, moon/
    // sun attenuation — and cloud_march.comp's cloudMarchCS/cirrusMarchCS/fogMarchCS). Default 1.0
    // reproduces the original hardcoded constants exactly. Rayleigh gain scales the whole vec3
    // uniformly, so it preserves the R:G:B ratio that gives sunsets their color — it only changes
    // how much path length it takes for that color to show up (deepens/shallows the effect, not
    // the hue). Mie gain scales the wavelength-neutral haze term that dilutes Rayleigh's
    // saturation with white/grey — raise it to soften an overly saturated sunset, lower it for a
    // purer, more intensely colored one.
    float atmosRayleighGain;
    float atmosMieGain;
    // Domain-warp shear controls (repurposed from pad16/pad17 - zero size change; the block
    // stays 416). Together these set how much the warp DISTORTS the cloud noise as opposed to
    // merely translating it.
    //
    // The warp maps x -> x*base + A*W(f*x). That stays a well-behaved (non-folding) deformation
    // only while A*f*|grad W| / base < 1. Past 1 the Jacobian determinant passes through zero and
    // the field FOLDS - mirrored back on itself and infinitely compressed along one direction at
    // the fold line. That reads as pinched/squished noise, horizontal banding, and cloud tops
    // undulating like "wavy chips".
    //
    // With |grad W| ~ 2 in the bake's cell space (the FBM's 2x octave contributes nearly as much
    // gradient as the base octave despite only 0.3 amplitude weight), the ratio for the detail
    // lookup is cloudWarpStrength * 2 * cloudWarpFreq / kCloudHorizFreq. Defaults 32 / 3.0 give
    // 0.4 - comfortably clear of folding. It was 32 / 6.0 = 0.8, i.e. right at the edge.
    //
    // Raise STRENGTH for bigger cloud-structure displacement, lower FREQUENCY to keep that
    // displacement smooth. Shear is the PRODUCT, so trading one against the other is how you get
    // large-scale movement without pinching.
    float cloudWarpStrength;
    float cloudWarpFreq;
    // ── Erosion redesign (416 -> 432; APPENDED, not folded into pad1/pad2, which look free but
    // are already repurposed as the city-detail world offsets — see GpuCloudParams) ────────────
    //
    // cloudSurfaceCarve: how the vertical height profile enters cloudDensity().
    //   0 = the original MULTIPLICATIVE form, `eroded * heightProfile`.
    //   1 = fully SUBTRACTIVE, `eroded - (1 - heightProfile)`.
    // This is the single most important knob of the four. Multiplying by a smooth analytic ramp
    // scales the erosion noise toward zero exactly at the cloud's top and bottom surfaces, so
    // those surfaces are defined by the ramp (smooth, per-column, fixed 0.05 width) and the noise
    // only ever appears as speckle superimposed on the interior. Subtracting instead DISPLACES
    // the surface by the noise, which is what makes a boundary bumpy. Containment is preserved at
    // any blend: heightProfile -> 0 drives both forms to zero.
    //
    // cloudErosionBillow: polarity of the erosion field, 0 = original, 1 = flipped.
    // The bake's G channel is an inverted-Worley FBM, which PEAKS at Worley feature points. Used
    // as the erosion threshold that means density is removed in round blobs centred on those
    // points, and what survives is the connected Voronoi web between them — a sponge with holes
    // punched through it. Flipping to (1 - G) removes the web instead and leaves the blobs, i.e.
    // rounded lumps: cauliflower. The three octave weights sum to exactly 1.0, so (1 - G) is
    // exactly the non-inverted Worley FBM and the flip is free.
    //
    // cloudErosionBillowH: normalised column height over which erosion ramps from web-polarity
    // (wispy, streaky — correct for cloud BASES) up to full cloudErosionBillow (billowy lumps —
    // correct for cloud TOPS). This is Schneider/Nubis's height-varying erosion character. 0
    // disables the ramp and applies cloudErosionBillow everywhere.
    //
    // cloudErosionFreq: multiplier on the erosion lookup's coordinate (was a hardcoded 1.5).
    // Raise for smaller-scale surface detail; it re-tiles the same 192^3 bake, so far above ~4
    // expect visible repetition.
    float cloudSurfaceCarve;
    float cloudErosionBillow;
    float cloudErosionBillowH;
    float cloudErosionFreq;
    // ── Directional-shading contrast (432 -> 448) ────────────────────────────────────────────
    // A cloud's only source of lit-side/dark-side variation is sunOptDepth from the self-shadow
    // cone: the view-angle phase function is constant across the whole cloud from any one
    // viewpoint, and every ambient term is additive and non-directional. So everything that
    // compresses sunOptDepth's dynamic range flattens the cloud, and four separate things did.
    //
    // cloudMultiScatter: 0 = pure single-scatter exp(-OD), 1 = the original 3-octave sum. The
    //   slow-decaying octaves fill shadows in on purpose; at typical sunset optical depths they
    //   supplied more than half the remaining light, so most of the "shadow" carried no shape.
    // cloudShadowFloorT: hard floor on sun transmittance (was a fixed 0.05) — directly sets how
    //   dark a fully shadowed cloud side may get, so it caps contrast on its own.
    // cloudGrazeShadow: sunOptDepth multiplier at zero sun elevation (was a fixed
    //   kGrazeShadowFloor = 0.35, i.e. self-shadowing was cut to a third exactly at sunset).
    // cloudConeLenScale: multiplier on the cone's shellThick*2 length cap, which bounds the
    //   maximum optical depth the cone can accumulate and therefore the darkest back-lit shadow
    //   available at any sun angle.
    float cloudMultiScatter;
    float cloudShadowFloorT;
    float cloudGrazeShadow;
    float cloudConeLenScale;
    // ── Shape-aware shading + flat-layer decoupling (448 -> 464) ─────────────────────────────
    // cloudVertShadeGain: strength of the analytic top-bright/bottom-dark ramp, which is a pure
    //   function of height and therefore paints horizontal bands ("lasagna"). It is additionally
    //   weighted by sun elevation now, since a vertical light gradient only makes sense when the
    //   light comes from above. 0 hands all shading to the self-shadow cone.
    // cloudDensityAO / cloudAOPower: occlusion driven by the sample's own local density, the one
    //   cheap shading input that carries real 3D cloud shape rather than height. Power sets where
    //   1-exp(-d*power) bites, and needs tuning against whatever `density` is set to.
    // flatDensityScale: the flat 2D layer's opacity, decoupled from the volumetric `density`.
    //   The two reach opacity by different routes — volumetric accumulates transmittance across
    //   many samples, flat multiplies once — so a `density` low enough to give the volumetric
    //   soft shading left the flat layer visibly translucent. Raise this to compensate.
    float cloudVertShadeGain;
    float cloudDensityAO;
    float cloudAOPower;
    float flatDensityScale;
    // ── Flat-2D Rayleigh decoupling (464 -> 480) ─────────────────────────────────────────────
    // flatRayleighGain: an EXTRA multiplier on the Rayleigh coefficient used by sat_sky.frag's
    //   evalCloudLayer ONLY — i.e. the flat 2D paste, not the volumetric march, not the sky.
    //   It stacks on top of atmosRayleighGain (which stays global), so 1.0 is an exact no-op.
    //   Exists because the two cloud paths reach their colour by structurally different routes:
    //   the flat layer applies BETA_R twice over (once for sunColorFlat, the sun transmittance
    //   AT the cloud, once for attn/airlight, the camera->cloud path) as a single closed-form
    //   multiply, while the volumetric accumulates through transmittance per step. So a Rayleigh
    //   gain tuned to give the volumetric clouds the right sunset depth does NOT land the flat
    //   layer in the same place, and the 3D->2D crossfade shows a hue/depth step across
    //   cloudDistFadeStartM..EndM. This is the knob that closes that step, in the same spirit as
    //   flatCoverageScale/flatSunGainScale/flatDensityScale above.
    // flatTwilightAmbientGain (claimed pad18): the flat layer's share of the twilight sky-ambient
    //   term, stacked on the shared cloudTwilightAmbientGain the volumetric march uses — so the
    //   shared slider still moves both together and this one only sets their RATIO. Before it
    //   existed the flat path had no ambient term at all and went black through twilight while
    //   the volumetric clouds beside it stayed sky-lit blue; see evalCloudLayer in sat_sky.frag.
    //   1.0 = the same strength the volumetric gets.
    // The remaining pads keep the block a multiple of 16 bytes (std140 rounds the block size up
    // to 16 regardless, so the C++ mirror must too or the descriptor range undershoots the block).
    float flatRayleighGain;
    float flatTwilightAmbientGain;
    // ── Orbital terminator gate (claimed pad19/pad20 — zero size change, block stays 480) ─────
    // Read only by sat_sky.frag's N_VIEW atmosphere loop. An ARTISTIC suppression of scattered
    // sunlight past the terminator, not a correction to the scattering: the integral was measured
    // to fall ~1 decade per 6 degrees across the terminator, which is real twilight's rate. What
    // it compensates for is that this renderer composites an eyeballed HDR scene instead of
    // shooting at a fixed exposure, so that physically-correct tail reads far brighter than the
    // orbital photography it gets compared against — leaving hard-cutoff clouds looking like dark
    // patches against a still-lit atmosphere.
    //
    // atmosTermStrength: 0 = exact previous behaviour (the multiply becomes 1.0 — keep this as the
    //   A/B), 1 = full suppression past the cutoff. Additionally scaled by observer altitude over
    //   40-100 km, so it is inert at ground level. That gating is load-bearing, not caution:
    //   applied globally it takes the western afterglow down 4-8x with the sun 2 degrees below the
    //   horizon and removes the Belt of Venus, because the samples it suppresses are the ones over
    //   night-side ground — the unwanted wash seen from orbit, but the actual post-sunset sky seen
    //   from below.
    // atmosTermWidth: half-width of the rolloff in sin(sun elevation), centred on the geometric
    //   terminator — smaller is a harder cliff. Centring on 0 rather than exposing both edges is
    //   deliberate: it anchors the cut to the same place the clouds cut, which is the entire point
    //   of the feature. 0.08 puts SZA 92 about 23x down, 0.035 effectively removes it outright.
    float atmosTermStrength;
    float atmosTermWidth;
    // ── Airglow coverage + polar boost (480 -> 496) ──────────────────────────────────────────
    // airglowCoverageGain: blends green/sodium/red airglow from a uniform, gently-shimmering
    // sky (0) to a genuinely patchy coverage field with real dark gaps between brighter patches
    // (1) — the same threshold-remap idiom auroraCoverage/cloud coverage already use, applied
    // to airglow's existing but much milder airPatch/rPatch shimmer (+-40%, which reads as
    // nearly flat on screen).
    // airglowPolarGain: RED-band-only extra multiplier that ramps up toward the geomagnetic
    // pole (see kGeomagPoleECEF), patchily rather than as a uniform ring. Real 630nm redline
    // nightglow brightens toward the auroral zone from diffuse particle precipitation, well
    // beyond the discrete aurora curtain that auroraGain/auroraGroundGain/auroraCloudGain
    // already control — green/sodium deliberately do NOT get this term, only broader coverage
    // patchiness (see airglowCoverageGain above).
    float airglowCoverageGain;
    float airglowPolarGain;
    // ── Push-constant relief (496 -> 544) ────────────────────────────────────────────────────
    // Ex-push-constant fields from SatDrawPC / CloudMarchPC, moved here so both push-constant
    // ranges fit the 128-byte maxPushConstantsSize floor (oldest AMD integrated GPUs). All are
    // per-frame-uniform. Mirror of GpuCloudParams in SatelliteSim.h — keep field-for-field
    // (tools/check_cloud_params.py). sat_sky.frag reads all of these; cloud_march.comp reads
    // dbgDisableMask / showBeamDebugRays / beamMaxRangeM / beamSkyGlowGain / cloudShadowRangeM.
    uint  dbgDisableMask;    // profiling knockout bitmask (was pc.debugDisableMask)
    uint  showBeamDebugRays; // 0/1 — draw each mirror's live pointing ray
    float skyGlareVisibility;
    float beamMaxRangeM;
    float beamSkyGlowGain;
    float beamGlowBleedGain;
    float beamProximityGlow;
    // Sky background surface brightness (mag/arcsec^2, larger = fainter) that the light-pollution
    // dome asymptotes to at the mwPollutionThresholdHi end of its range — the "inner city" end of
    // the dark-sky exposure gate in darksky.glsl. ~18.0 is a real Bortle 8-9 zenith. Reuses the
    // slot that carried mwSuppressEased, the single non-directional Milky Way suppression scalar
    // that gate replaced (same offset, so the C++ mirror's layout is unchanged).
    float darkSkyCityMag;
    float cloudShadowRangeM;
    float skyScreenW;        // sat_sky.frag render-target size (low-res prepass or full-res); any
    float skyScreenH;        // gl_FragCoord-derived [0,1] UV in that shader divides by this
    // ── Zodiacal light (532 -> 560) ──────────────────────────────────────────────────────────
    // zodiacalWidthDeg: ecliptic-latitude Gaussian sigma near the sun. zodiacalOuterFadeDeg:
    // elongation at which the cone has faded out. eclipticPoleENU.xyz is a CPU-computed
    // (updatePositions(), mirrors the Milky Way's mwBasisRow0-2 idiom) ENU-frame unit vector
    // toward the ecliptic north pole — NOT a full lon/lat basis like the Milky Way's, since
    // zodiacal light is a pure analytic falloff (elongation from the sun + ecliptic latitude),
    // not texture-sampled, so it only ever needs the latitude term:
    // asin(dot(dir, eclipticPoleENU.xyz)). eclipticPoleENU.w = zodiacalGain, the master gain.
    //
    // These claimed pad21/pad22 on the zodiacal-light branch, where they landed at 488/492 and
    // put the vec4 at 496. After the push-constant relief block above they sit at 532/536, which
    // leaves the next free offset at 540 — NOT 16-byte aligned. pad21 below is therefore
    // LOAD-BEARING, not filler: std140 would align eclipticPoleENU up to 544 while C++ (glm::vec4
    // is 4-aligned by default, no GLM_FORCE_ALIGNED_GENTYPES here) would pack it at 540, and
    // every field from there on would read its neighbour's bytes. Same permutation hazard this
    // header's own header comment describes. Keep the pad, and keep GpuCloudParams identical.
    float zodiacalWidthDeg;
    float zodiacalOuterFadeDeg;
    float pad21;             // alignment for the vec4 below — see above, do not reuse
    vec4  eclipticPoleENU;   // xyz = ENU dir to ecliptic north pole, w = zodiacalGain
    // ── Dark-sky twilight term (560 -> 576) ──────────────────────────────────────────────────
    // Sun's own contribution to sky background brightness, for the dark-sky exposure gate in
    // darksky.glsl. Before this, the ONLY solar gate on the Milky Way was nightFactorEffSky's
    // clamp(-sunDirENU.w * 5, 0, 1), which saturates at sin(el) = -0.2 — i.e. it stops suppressing
    // anything once the sun is a mere 11.5 deg below the horizon, less than the end of NAUTICAL
    // twilight. So the Milky Way appeared at full strength while the sky was still visibly bright.
    // It was also completely non-directional, which is the bigger error: real twilight is an arch
    // low on the sun's side of the sky while the antisolar sky is already dark, so the Milky Way
    // should emerge from the east first, not everywhere at once.
    //
    // Appended (not slotted into an existing pad) per this header's own guidance. 3 fields + pad23:
    // std140 rounds the block up to a 16-byte multiple while C++ would pack it at 572, so the pad
    // is LOAD-BEARING exactly like pad21 above. Do not reuse it.
    float darkSkyTwilightMag0;   // sky surface brightness with the sun ON the horizon (mag/arcsec^2)
    float darkSkyTwilightEndDeg; // the span of darksky.glsl's 9-knot twilight table (24: a knot every
                                 // 3 deg; the zenith reaches the floor at 18, the end of astronomical
                                 // twilight)
    float darkSkyTwilightAniso;  // magnitudes the ANTISOLAR sky is darker than the solar side
    float oceanMwReflGain;       // gain on the Milky Way's reflection in the ocean surface
                                 // (sat_sky.frag). Claimed the alignment pad this block was
                                 // appended with — a real float either way, so the 16-byte
                                 // rounding it exists for is unchanged.
    // -- Environment probes (576 -> 592) ------------------------------------------------------------
    // sat_sky.frag built with -DSKY_ENV renders the sky from a SATELLITE's position (the reflection
    // probes and the model viewer's background), whose ENU frame is not the observer's. The Milky
    // Way and zodiacal bases above are in the MAIN observer's ENU frame, so the env variant needs
    // that frame to turn its own directions into it: xyz = the main observer's ECEF up (obsDir),
    // w unused.
    vec4  envMainObsDir;
    // -- Procedural terrain detail (592 -> 656) -- terrain_detail.glsl -------------------------------
    // The noise lattice is anchored to the observer's sea-level point WITHOUT an absolute ECEF
    // coordinate in float: the CPU (double) gives the 2048-m cell it lies in (exact small integers)
    // and its offset inside that cell. See terrain_detail.glsl's header.
    vec4  terrainAnchorRel;      // xyz = observer sea-level point - anchor cell origin (ECEF m, 0..2048)
    vec4  terrainAnchorCell;     // xyz = the anchor's 2048-m cell index (integers stored as float)
    float terrainDetailStrength; // 0 = the plain DEM (the pre-detail terrain), 1 = full
    float terrainDetailAmpM;     // amplitude of the 2048-m octave where roughness = 1 (m)
    float terrainDetailGain;     // amplitude ratio per octave (0.5 = each halving of size halves height)
    float terrainDetailErode;    // slope damping of the finer octaves (0 = plain fBm)
    float terrainShadowStrength; // terrain sun shadows (0 = off)
    float terrainMaterialStrength; // slope/snow/rock albedo and detail AO (0 = the day map only)
    float terrainDebugView;      // 0 off; 1 normals, 2 detail height, 3 march steps, 4 albedo,
                                 // 5 sun shadow, 6 roughness, 7/8 zebras, 9 erosion (sat_sky.frag,
                                 // harness `debugview`)
    float terrainTextureStrength; // close-up material textures (terrain v2 P3), 0 = off (was terrainPad0)
    // The observer's sea-level point as a DEM texel coordinate (texel-centre convention: x = u*W - 0.5,
    // y = v*H - 0.5), split into integer (xy, exact in float) and fraction (zw), from the CPU's double.
    // terrain_detail.glsl adds each point's small lon/lat offset to it, so the DEM is sampled at full
    // precision near the observer (a float UV resolves only ~2.4 m; see tdDemAt).
    vec4  terrainObsTexel;
    // Erosion octaves (terrain_detail.glsl tdErosion, 672 -> 688): x = strength (their amplitude as a
    // fraction of the detail's octave-0 amplitude), y = branching (how much each octave follows the
    // gullies of the ones before it), zw unused.
    vec4  terrainErosion;
    // -- Satellite ocean-glint reflection (688 -> 704) -- sat_sky.frag's OceanGlintBuf loop ----------
    // The mirror-flare glints sat_flare.comp appends to OceanGlintBuf and sat_sky.frag composites onto
    // the sea surface. Unlike the Milky Way's reflection (oceanMwReflGain) these are point-like
    // specular hits, so they are the one part of a flare that is visible only on the water. They
    // shipped at the constants they replaced (gain 1.0, floor 2.0, hardcoded here until 2026-09-26),
    // then were re-defaulted the same day to the tuned pair from the author's settings.json —
    // 0.020175438 / 37.894737; see SatelliteSim.h for why the digits look like that. Shader code
    // only ever reads them, so the defaults live and are documented on the C++ side.
    float oceanGlintGain;    // multiplier on the whole glint contribution (0 = no flare glints at all)
    float oceanGlintMinFlux; // minimum effectFlare (an OceanGlintBuf entry's .w) that draws at all —
                             // the surgical control for "mild satellites light up the water": raising
                             // it drops faint entries where the gain dims the spectacular ones too
    // Two floats keep the gain/floor pair 16-byte padded (C++ would pack at 696); they were pads until
    // the procedural city lights claimed them in place (2026-09-29, .plans/CITIES_PLAN.md).
    float cityLightsStrength; // procedural street lights, 0 = the old city night detail texture
    float cityRoadsStrength;  // the major roads (sky binding 28), x their share of the lights
    // -- Clouds v2 switch (704 -> 720), .plans/CLOUDS_V2_PLAN.md ------------------------------------
    // Review 22 (was cloudsV2, unread since v1's deletion): the Sun disc's cloud transmittance from the eye,
    // marched toward the Sun out to 400 km (cloud_v2_lightning.comp), one frame late and eased on the host.
    // Dims the disc, its glare and corona and the lens flare, which each pixel's own clouds missed at the horizon.
    float sunCloudT;
    float exposureScale;     // 2^(Exposure EV): multiplies the sky's auto exposure (1 = unchanged)
    float highlightRolloff;  // 0 = the tonemap 1 - exp(-x); 1 = 1 - 1/(1 + x + x^2/2): the same
                             // toe and midtones, a far longer shoulder (sunlit cloud keeps its shading)
    float whiteBalance;      // 0..1: chromatic adaptation to the sunlight at the observer (a low Sun
                             // is yellow; an eye or camera adapts, so the scene reads white, not beige)
    // -- City lights (720 -> 736, 2026-09-29 user review): x twinkle rate (rad/s scale of the glitter's
    // scintillation, 1 = the default), y the share of the ground glitter kept where the city light
    // sprites carry the light (city_sprites.comp; 1 = no hand-off), z the sprites' reach (m, 0 = off),
    // w the sprites' start: the ground footprint (m per pixel) past which they draw.
    vec4  cityParams;
    // -- Ocean (736 -> 752, 2026-09-30): xy = the observer's world offset (cityOffsetEast/NorthM) wrapped in
    // double into the wave field's period (sat_sky.frag kSeaPeriodX/Y — the field is exactly periodic, so the
    // wrap is seamless); z = "Sea state from weather" (0 = the old fixed sea, 1 = waves follow the weather
    // cube and a regional wind); w = "Whitecaps" (foam gain).
    vec4  oceanState;
    // -- Aurora sheets (752 -> 768, 2026-09-30): thin emissive curtains over the diffuse volume (cloud_march.comp
    // auroraSheetsAdd): x strength (0 = off, the volume alone), y spacing between sheets (degrees of colatitude),
    // z share of crisp sheets (0 all fuzzy .. 1 all crisp), w fold amount (curls and spirals; 0 = straight arcs).
    vec4  auroraSheets;
    // -- Sky TAA (768 -> 784, 2026-09-30): xy the sub-pixel jitter of this frame's sky pass (pixels), read
    // only by sat_sky.frag -DSKY_TAA; z the orbit colour grade's weight ("Orbit colour grade" x the
    // observer's altitude ramp, sat_sky.frag after the tonemap); w the Sun's true angular radius (rad).
    vec4  taaJitter;
    // -- The Moon as a body (784 -> 816, 2026-09-30): xyz its centre from the Earth's centre in the observer's
    // ENU (km), w its topocentric angular radius (rad, x "Moon size"); moonMisc x the fraction of the Sun's
    // disc the observer sees past the Moon, y > 0.5 = a solar eclipse is possible (the Moon within 2 deg of the
    // Sun; its value is then 1 + the observer's eclipse sky light, the exposure's factor), z 1 = a lunar eclipse is possible (near the antisolar point), w the Moon's distance (km).
    vec4  moonCenter;
    vec4  moonMisc;
    // -- City light LOD (816 -> 848, 2026-09-30, review 13; Night lights tab): the ground footprints (m per
    // pixel) where each layer of the procedural city lights ends. x lamp posts + their pools, y the street
    // grid (every street; past it the glitter alone), z the major roads, w the street LAYOUT (past it only
    // cityLightFar's glitter; the pattern's mean reaches the map's by then). cityLod2: x the streets' share
    // of the light close up, y their share where they start fading out; z "Sea wave range fade" (review 28),
    // w "Storm sea trails" (the sky TAA's unclipped history on a stormy sea, 2026-10-04).
    vec4  cityLod;
    vec4  cityLod2;
    // -- The sea (848 -> 864, review 24, Ocean tab): x "Far sea ripple" (the resolvable ripple normal where the wave
    // octaves are filtered away, sat_sky.frag), y "Sea warp" and z "Sea warp detail" (the wave field's 2D warp, in
    // octave-0 cells, at 24 and 8 cells), w "Far sea ripple size (px)" (the ripple cell in along-view pixel footprints).
    vec4  seaTune;
    // -- The auroral oval (864 -> 928, 2026-10-03; include/aurora_oval.glsl, src/simulations/SpaceWeather.cpp):
    // auroraMidnight xyz toward magnetic midnight in the magnetic equatorial plane (ECEF), w the activity (Kp);
    // auroraOval the colatitudes (deg) of the equatorward edge at midnight / noon and the poleward edge at
    // midnight / noon; auroraSub the substorm's intensity, cos / sin of its MLT angle, 1 / half-width^2;
    // auroraOval2 x the brightness from activity, y the largest colatitude lit, z the edge ripple (deg),
    // w the substorm's poleward push (deg).
    vec4  auroraMidnight;
    vec4  auroraOval;
    vec4  auroraSub;
    vec4  auroraOval2;
    // -- Aurora storms (928 -> 944, 2026-10-14, cloud_march.comp): x "Storm features" (tall red-topped rayed
    // curtains and magenta lower borders above Kp ~5), y "Blue rays (chance)" (rare giant rays whose sunlit tops
    // glow N2+ blue), z "Arc systems" (0 = every sheet alike, the old even rings; 1 = sheets grouped into a few
    // bright arc systems), w "Storm red glow" (the 630-nm red equatorward of the oval in storms).
    vec4  auroraStorm;
    // -- The night key light (944 -> 960; was auroraSky, unread since 2026-10-28): the Moon and the 2041 supernova as one
    // directional source (SatelliteSim::nightKeyLightENU): xyz = direction (ENU), w = its light vs the full Moon.
    // w = 0: no supernova up, sat_sky.frag uses the Moon (moonDirENU) as before.
    vec4  nightKeyENU;
    // -- Launch pads (960 -> 1552, 2026-10-19; SatelliteSimLaunches.cpp launchFillPadParams): the nearest PAD_MAX pads
    // in the observer's ENU frame from its sea-level point (terrain_detail.glsl's q). padInfo x count, y "Launch pad
    // graphics" (0 = off), z night (1 dark .. 0 day), w how many (the nearest first) flatten the terrain;
    // padQ xyz centre, w city exclusion radius (m); padU xyz the layout's heading axis, w kind (0 generic, 1 Falcon,
    // 2 Starship); padAux x plateau height (m), y seed, z flattened radius (m), w landing zone (1/0).
    vec4  padInfo;
    vec4  padQ[PAD_MAX];
    vec4  padU[PAD_MAX];
    vec4  padAux[PAD_MAX];
    // -- Coasts around launch sites (1552 -> 11040, 2026-10-20; data/launch_coasts.json, tools/make_pad_coasts.py,
    // SatelliteSimLaunches.cpp launchFillPadParams; terrain_detail.glsl tdCoastPatch): the nearest COAST_MAX patches.
    // coastInfo x count; coastC xyz centre (q frame), w half-width R (m: the grid covers [-R, R]^2); coastE / coastN xyz
    // the patch's east / north axes; coastCol rgb the land's colour (where the day map shows water), w the land's floor
    // (m). coastG: per patch COAST_GRID_N^2 bytes (rows south to north), the shore's signed distance, > 0 water,
    // d = (byte - 127.5) / 127.5 x 3000 m.
    vec4  coastInfo;
    vec4  coastC[COAST_MAX];
    vec4  coastE[COAST_MAX];
    vec4  coastN[COAST_MAX];
    vec4  coastCol[COAST_MAX];
    uvec4 coastG[COAST_MAX * COAST_GRID_N * COAST_GRID_N / 16];
    // -- Tropical cyclones at sea (11040 -> 11104, 2026-10-23; SatelliteSim::weatherFillSeaParams): the two nearest the
    // observer, for the sea state (sat_sky.frag oceanSeaState). seaCycA xyz the Earth-fixed centre (unit), w the radius of
    // maximum wind (m, 0 = none); seaCycB x vmax (m/s), y the wind field's reach (m); [0].zw and
    // [1].zw are the satellites' glitter on water (sea_glitter.glsl).
    vec4  seaCycA[2];
    vec4  seaCycB[2];
    // -- Storm surge (11104 -> 11184, 2026-10-23; SatelliteSim::weatherFillSeaParams, terrain_detail.glsl tdSurgeAt): per
    // cyclone k of seaCyc*, surgeA xyz its motion (Earth-fixed unit tangent at the centre), w the peak rise of the sea at
    // the coast (m, 0 = none); surgeB xyz the surge side (right of the motion north of the equator, left south), w cos
    // of the field's angular reach. surgeInfo x 1 = any surge (the uniform gate), y the largest peak (m), z the Sun's sea glitter gain
    // (2026-10-27, 'Sea glitter (Sun)', sat_sky.frag), w the Sun's DRAWN angular radius (rad; 2026-11-18, the true radius
    // x 'Sun size (x real)', sat_sky.frag and sat_sky_minimal.frag; SatelliteSimRefraction.cpp's disc share mirrors it).
    vec4  surgeA[2];
    vec4  surgeB[2];
    vec4  surgeInfo;
    // -- Wildfire burn scars (11184 -> 12224, 2026-10-24; SatelliteSimWildfire.cpp weatherFillFireParams, sat_sky.frag
    // fireScarAt): the burnt areas of the nearest FIRE_MAX fires, in the observer's ENU frame from its sea-level point
    // (terrain_detail.glsl's q). fireInfo x count; fireC xyz the burnt ellipse's centre (on the sea-level sphere), w its
    // semi-axis along the spread (m); fireU / fireV xyz the spread / across axes (horizontal at the fire), w of fireU its
    // half width (m), w of fireV the fire's seed; fireAux x how fresh (1 burning .. 0 at its end), y 1 / the edge's
    // softness (m), zw unused; fireK the fingers' radial factor at 64 angles round it (4 a uint, 0.6 + byte / 255 x 0.8).
    vec4  fireInfo;
    vec4  fireC[FIRE_MAX];
    vec4  fireU[FIRE_MAX];
    vec4  fireV[FIRE_MAX];
    vec4  fireAux[FIRE_MAX];
    uvec4 fireK[FIRE_MAX * 4];
    // -- The Moon's body frame (12224 -> 12256, 2026-10-27; SatelliteSim::updatePositions, the IAU rotation model): in the
    // observer's ENU, moonPole xyz the lunar north pole, w "Moon relief" (x the LOLA heights, 0 = smooth); moonPrime xyz
    // the body x axis (0 deg selenographic longitude on the equator), w "Moon shadows" (0/1).
    vec4  moonPole;
    vec4  moonPrime;
    // -- The Milky Way's look (12256 -> 12288, 2026-10-28; SatelliteSim.h GpuCloudParams::mwLook for the fields).
    vec4  mwLook;
    vec4  mwLook2;
    // -- The zoomed star clouds' tunables (12288 -> 12336, 2026-10-28; GpuCloudParams::mwStar0 for the fields).
    vec4  mwStar0;
    vec4  mwStar1;
    vec4  mwStar2;
    // -- light2 (12336 -> 12352, 2026-11-05): "White balance"'s reference sunlight no longer moves with the eye
    // (sat_sky.frag, cloud_v2_lightning.comp). wbRef x the height it is taken at (m: 2000; < 0 = the eye's height,
    // the old reference), y the clouds' "Cloud sunlight Rayleigh" the reference takes (light3; <= 0 = the sky's Rayleigh, no ozone), z / w the Sun's sine at the eye below which the adaptation is off / above which it is
    // full ("White balance holds to", the low-Sun fade).
    vec4  wbRef;
    // -- moonTint (12352 -> 12368, 2026-11-24, issue_20261124_190627): xyz the night key's colour at luminance 1 (a lunar
    // eclipse's red; 1 otherwise), x every moonlit term's colour; w the Moon's eclipse light (already in moonDirENU.w).
    vec4  moonTint;
    // -- auroraLight (12368 -> 12384, 2026-11-25, issue_20261124_232008): xyz the aurora's light from above at the eye
    // (RGB, a share of the full Moon overhead like terrainErosion.z; SatelliteSim auroraSkyLightCpu), added to the
    // night sky light wherever that lights clouds, ground and sea. w (2026-11-30): the far share the v2 march thins every cloud
    // but the storms by (SatelliteSim::cloudFarKeep, clouds_v2_layers.glsl CV2_FAR_KEEP; 0 = off: its output fades instead).
    vec4  auroraLight;
    // -- sensorSkyTint (12384 -> 12448, 2026-12-12; SatelliteSim.h GpuCloudParams::sensorSkyTint): photo mode's sky colour
    // per starSkyLum term (natural, city, Moon, beams), xyz in the instrument's bands against the Sun's (xyz: SKY_SENSOR
    // only). [0].w = 2: the physical gain set (cloud_v2_march.comp, cv2_far_lit.glsl, cloud_v2_beamvol.comp; + 0.25 = the
    // beam volume gathers every block); [1].w = the march's city light on the clouds, kSensorCityU x G.
    vec4  sensorSkyTint[4];
    // -- cityGlowTint (12448 -> 12464, 2026-12-12; SatelliteSim.h GpuCloudParams::cityGlowTint): xyz the eye's city skyglow
    // colour at luminance 1 (the observer's lamp mix x the air's scattering, as photo mode's sensor sees it); since
    // photo/qa3-colour also the colour of the city light on the clouds, the fog and the dust (cloud_v2_march, cv2_far_lit,
    // cloud_refl, cloud_v2_searefl, cloud_v2_lightning: it was the night map's hue). w: photo
    // mode's pre-gain G on the Sun's light during its scene render (0 = none): cloud_v2_sunlut.comp stores its table x G.
    vec4  cityGlowTint;
    // -- nightSkyTint / moonSkyTint / mwStarlightTint (12464 -> 12512, 2026-12-12; SatelliteSim.h GpuCloudParams): the eye's
    // night sky in photo mode's colours (luminance 1 each): the natural sky (w = the eye_photo_colours switch), the
    // moonlit sky, the Milky Way's starlight.
    vec4  nightSkyTint;
    vec4  moonSkyTint;
    vec4  mwStarlightTint;
    // -- zenithSkyTint (12512 -> 12528, 2026-12-12; SatelliteSim.h GpuCloudParams): xyz photo mode's colour of the zenith
    // now (luminance 1), w the eye's share (eye_photo_colours x inside the air): the 630-nm airglow band's colour.
    vec4  zenithSkyTint;
    // -- cityLampTint (12528 -> 12544, 2026-12-13; SatelliteSim.h GpuCloudParams): xyz the direct unscattered lamp mix
    // colour at luminance 1 (photo::cityLampMixRgb): direct street-lamp lighting of cloud undersides and rain. w (2026-12-29):
    // "City lamp colour", 0 = the amber look, 1 = the 2040 mix (city_lamps.glsl cityLedShare).
    vec4  cityLampTint;
    // -- eyeCamX / eyeCamY / eyeCamZ (12544 -> 12592, 2026-12-13; SatelliteSim.h GpuCloudParams): the eye camera's
    // ENU basis (right, up, forward) with tan(fovY/2)*aspect in eyeCamX.w, tan(fovY/2) in eyeCamY.w, and live-view
    // marker in eyeCamZ.w. Lets SKY_SENSOR live view (flag 64) reproject rays into the eye's cloud targets.
    vec4  eyeCamX;
    vec4  eyeCamY;
    vec4  eyeCamZ;
    // -- airLook (12592 -> 12608, 2026-12-29; SatelliteSim.h GpuCloudParams::airLook): x "Sunset colour" (0 = ozone's old
    // red coefficient, 1 = a display's red; ozone.glsl atmOzoneBand); yzw see the C++ side.
    vec4  airLook;
} cloud;
#define CLOUD_PARAMS_GLSL
