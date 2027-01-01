// ── sat_point.frag ──────────────────────────────────────────────────────────────
// The satellite's point of light. Its appearance comes from its apparent magnitude through the
// shared point-source model (point_style.glsl) — the same one stars and planets use, so equal
// magnitudes look equal (until 2026-09-23 satellites had their own curve: a mag-6 satellite drew
// like a mag-4.5 star). The soft glow and godray corona of bright points is a separate render-to-
// texture pipeline (flare_source.vert/.frag, composited in flare_composite.frag).
//
// Output is (rgb*brightness, brightness) for additive blend accumulation.
// ─────────────────────────────────────────────────────────────────────────────

#version 450

#define POINT_STYLE_BINDING 11 // pointStyleBuf, descSet (shared with sat_flare.comp)
#include "point_style.glsl"
#include "cloud_occlusion.glsl"
#include "mesh_hide.glsl"

layout(location = 0) in vec3  fragColor;
layout(location = 1) in float fragIntensity;
layout(location = 2) in float fragAngSize;
layout(location = 3) in float fragRangeM;
layout(location = 4) flat in float fragManualDepth; // a city light: manual depth test always (sat_point.vert)

layout(location = 5) flat in float fragNarrow; // < 1: narrowed in a crowd (sat_point.vert)

layout(location = 0) out vec4 outColor;

// ── Cloud occlusion (C12 follow-up #33) ───────────────────────────────────────
// Same half-res cloud composite targets sat_sky.frag reads (bindings 10/11 there; 5/6 here —
// this pipeline's own descriptor set, see createDescriptors()/createDrawPipeline() in
// SatelliteSim.cpp). Previously satellites (including mirror lens flares) had NO cloud
// awareness at all — this is the first time this pipeline reads cloud data.
layout(set = 0, binding = 5) uniform sampler2D cloudTargetA; // a = tCloudOcclude (>=0 => >=90% opaque)
layout(set = 0, binding = 6) uniform sampler2D cloudTargetB; // rgb = A_total (cloud transmittance)
// Shared terrain/ocean depth (flare architecture overhaul added this binding for
// flare_source.frag's own terrain test — already valid here, no descriptor changes needed).
// At renderScale 1.0 this pipeline gets terrain occlusion for free from the main render pass's
// hardware depth test, so the binding is normally unused here — only a draw with
// pc.manualTerrainTest set (renderScale < 1, see buildPointDrawPC) and the city lights pay for the fetch.
layout(set = 0, binding = 7) uniform sampler2D sceneDepthTex;

// Declares a prefix of PointDrawPC (128 bytes — see SatelliteSim.h), through the last field this
// shader reads. debugDisableMask, screenSizePx and manualTerrainTest were relocated here from the
// old shared SatDrawPC tail so both point pipeline layouts fit the 128-byte maxPushConstantsSize
// floor; the sky-only scalars that used to sit between them went to the CloudParams UBO instead.
layout(push_constant) uniform PC {
    mat4  skyView;            // offset 0   — unused here, declared for layout consistency
    float fovYRad;            // offset 64  — unused here
    float aspect;             // offset 68  — unused here
    float waveTime;           // offset 72  — unused here
    float noTwinkle;          // offset 76  — unused here (star_point.vert only)
    vec4  moonDirENU;         // offset 80  — unused here (star_point.vert only)
    vec4  obsECEFDir;         // offset 96  — unused here (star_point.vert only)
    vec2  screenSizePx;       // offset 112 — full-res target size for the cloud/depth UVs below
    uint  debugDisableMask;   // offset 120 — knockout bit 4096 (satellite point cloud occlusion)
    float manualTerrainTest;  // offset 124 — 1 = do the manual sceneDepthTex hit-test below
} pc;

void main() {
    // gl_PointCoord is [0,1] across the point sprite quad; c is centred at (0,0), d is the
    // distance from centre. Done FIRST so fragments in the quad's corners (~21% of them, outside
    // the inscribed circle) exit before paying for the cloud texture fetches below.
    vec2  c = gl_PointCoord - 0.5;
    float d = length(c);
    if (d > 0.5) discard;
    // A city light passes the hardware test everywhere (sat_point.vert), a model's depth included (issue_20261221_000356).
    if (fragManualDepth > 0.5 && behindMesh(gl_FragCoord.xy / pc.screenSizePx, fragRangeM)) discard;

    // Knockout bit 4096 (profiling-only, added 2026-08-09): this pipeline had no knockout bit at
    // all before now, unlike every other perf-sensitive block in the codebase (see CLAUDE.md's
    // "GPU Performance Profiling" subsystem) — added specifically to let a per-fragment cost
    // hypothesis (2 cloud texture fetches x every covered pixel of every satellite sprite, up to
    // 120px each, potentially many simultaneously near that cap for Reflect Orbital's near-perfect
    // mirror alignment) be confirmed or ruled out with real GPU FRAME BREAKDOWN data instead of
    // guessed at — see BEAM_CLOUD_PLAN.md's session 2026-08-09 log for the reported satellite/star
    // draw cost jump this is meant to isolate.
    float cloudVis = 1.0;
    if ((pc.debugDisableMask & 4096u) == 0u) {
        // gl_FragCoord.xy must divide by THIS draw's own target size, never an assumed constant —
        // see sat_sky.frag's documented render-scale gotcha (CLAUDE.md "Subsystem: Resolution
        // Scaling"). Satellites always draw at native resolution regardless of renderScale, but the
        // cloud targets are always sized off the true swap extent, so this is the correct divisor
        // in both cases (matches sat_sky.frag's own cloudUV formula exactly).
        vec2 cloudUV = gl_FragCoord.xy / pc.screenSizePx;
        vec4 cloudA  = texture(cloudTargetA, cloudUV);
        vec4 cloudB  = texture(cloudTargetB, cloudUV);
        float cloudBlock    = dot(cloudB.rgb, vec3(1.0 / 3.0));
        // Two-tier response, mirroring the two ways sat_sky.frag already treats cloud opacity:
        // a hard gate for genuinely opaque cloud (same tCloudOcclude convention that hides the moon
        // disc), and a smooth power-curve dim otherwise (same shape the Milky Way/sun disc use), so
        // satellites join the same existing visual language instead of a new one.
        // Both only for cloud NEARER than the satellite (include/cloud_occlusion.glsl).
        const float kSatCloudSuppressPower = 2.0;
        // A light on the ground (a city light, a wildfire's front: fragManualDepth) is dimmed by the transmittance of
        // what stands in front of it, T, not T^2 (2026-10-24): the dust haze over a dry-season savanna (T ~0.3 along a
        // grazing path 100 km long) squared hid every fire front past ~50 km.
        // A city light's fragRangeM is 0.95 of its range (sat_point.vert: the margin of the TERRAIN test below). Against
        // the cloud it takes the true range (issue_20261212_225127 "allegedly clear sky over this city"): 5% of the
        // range is more than a 1-2 km deck's height over the ground from ~20-40 km up: from 52.7 km over Toulouse the
        // lights (0.95 x 52.4 km) read in front of the overcast's opaque distance (51.5 km) and drew whole through a deck
        // of transmittance ~0.01, which hid them from 20 km down. The flare and glare sprites already test the true range.
        cloudVis = cloudPointVisibilityAt(cloudTargetA, cloudTargetB, cloudUV,
                                          fragManualDepth > 0.5 ? fragRangeM * (1.0 / 0.95) : fragRangeM,
                                          fragManualDepth > 0.5 ? 1.0 : kSatCloudSuppressPower);
    }

    // ── Terrain occlusion ─────────────────────────────────────────────────────
    // Set by the draw at renderScale < 1.0, where the sky pass is a low-res prepass that never
    // writes the frame's depth buffer (see buildPointDrawPC). At renderScale 1.0 the live draw
    // instead gets this for free from the hardware depth test against sat_sky.frag's gl_FragDepth.
    //
    // Same rule as the hardware test (include/depth.glsl): a surface occludes the satellite only if
    // it is nearer than the satellite's own range. (Until Phase 4 both used a 150 km cap instead,
    // so that from orbit the distant Earth did not swallow the satellites in front of it.)
    float terrainVis = 1.0;
    if (fragManualDepth > 0.5) {
        // A city light (2026-12-01, issue_20261201_195336): the FARTHEST of the 3x3 half-res depth texels round it,
        // with a soft edge. Under the true-surface terrain raster (terrain_raster 4/5, Low / Medium) the scene depth
        // is the raster's distance, drawn with the sky TAA's jitter: at a grazing angle the ground behind a far lamp
        // moved by kilometres from frame to frame, across the lamp's own range, and whole stretches of the horizon's
        // lights blinked on and off with time paused (~200 vs 6 levels). The window's far texel spans the jitter;
        // a light more than a texel (~2 px) below a crest is still hidden.
        ivec2 ds = textureSize(sceneDepthTex, 0);
        ivec2 c0 = ivec2(gl_FragCoord.xy / pc.screenSizePx * vec2(ds));
        float dMax = 0.0;
        for (int dy = -1; dy <= 1; ++dy)
            for (int dx = -1; dx <= 1; ++dx)
                dMax = max(dMax, texelFetch(sceneDepthTex, clamp(c0 + ivec2(dx, dy), ivec2(0), ds - 1), 0).r);
        terrainVis = smoothstep(0.92, 1.0, dMax / fragRangeM);
    } else if (pc.manualTerrainTest >= 0.5) {
        vec2 depthUV = gl_FragCoord.xy / pc.screenSizePx;
        terrainVis = (texture(sceneDepthTex, depthUV).r < fragRangeM) ? 0.0 : 1.0;
    }

    // ── Point spread from the apparent magnitude (point_style.glsl) ──────────────
    // A satellite's record is a DISPLAYED effectFlare (sat_flare.comp: x 10^(0.4 satGainMag), which the shifted
    // reference magnitude already applies — undone here); a city light (city_sprites.comp) is not.
    float gainMag = fragManualDepth > 0.5 ? 0.0 : pointStyle.satGainMag;
    vec2  psf  = pointPsf(satFlareToMag(fragIntensity) + gainMag);
    psf.y *= fragNarrow;
    // A resolved satellite's sprite is wider than its point (sat_flare.comp: the object's size): same drawn flux.
    float sig  = max(psf.y, pointSpriteSigmaPx(fragAngSize));
    // Averaged over the pixel (point_style.glsl): sampled at its centre the drawn light pulsed with the sub-pixel phase.
    float core = psf.x * (psf.y * psf.y) / (sig * sig) * pointPixelGauss((gl_PointCoord - 0.5) * fragAngSize, sig);

    float brightness = core * cloudVis * terrainVis;
    outColor = vec4(fragColor * brightness, brightness);
}
