#version 450

// ── flare_source.vert ──────────────────────────────────────────────────────────
// Stage 1 of the flare architecture overhaul (see FlareSourcePC's comment in SatelliteSim.h).
// Renders every visible satellite (from satVisibleBuf, exactly like sat_point.vert — same
// SatVisible layout, same projection math) plus one extra virtual point representing the sun
// (its own 1-vertex draw, gl_InstanceIndex == 1 — see below) into a small offscreen target that a couple of cheap compute
// blur/streak passes then turn into a soft corona+godray texture, replacing the old per-pixel
// flareEntries loop in sat_sky.frag. This is a SECOND, parallel draw of the same satellite data
// into a different, smaller, blurred target — not a replacement for the crisp dot-sprite pass.

struct SatVisible { // GpuSatVisible (SatelliteSim.h)
    vec3  skyDir;
    float flareIntensity;
    uint  color;          // tint, packUnorm4x8 (alpha unused)
    float angularSize;    // point sprite size (pixels)
    float rangeM;         // distance to the object, m; 0 = at infinity (stars, planets)
    float meshPx;         // pre-photometry: model mesh diameter on screen (px), 0 = none (Phase 4d)
};
layout(set = 0, binding = 1) readonly buffer SatVisibleBuf {
    SatVisible satellites[];
};

layout(push_constant) uniform PC {
    mat4  skyView;
    float fovYRad;
    float aspect;
    uint  satCeilingBits; // floatBitsToUint: the satellites' bloom ceiling (sunFlareRefIntensity, undimmed; was satCount)
    float sunRefIntensity;
    vec4  sunDirENU;     // xyz = dir, w = sin(elevation)
    vec2  screenSizePx;  // this pass's own target size — unused here, read by the fragment stage
    float resScale;      // flareExtent / ctx.swapExtent ratio
    float sunDayCompensation; // 1/flareEyeAdaptGain — cancels the later shared daytime-suppression
                              // multiply (flare_blur.comp's streakGain, flare_composite's gain) so
                              // the sun's own godray contribution reads at full strength all day,
                              // not just at night. Satellites don't read this field.
} pc;

layout(location = 0) out vec3  fragColor;
layout(location = 1) out float fragIntensity;
layout(location = 2) out float fragRangeM; // distance, m (5e29 = at infinity: the sun)
layout(location = 3) flat out float fragGround; // 1 = a light on the ground (city_sprites.comp, a fire)

void main() {
    vec3  skyDir;
    float intensity;
    vec3  baseColor;
    float angSize;
    float rangeM = 5.0e29;
    fragGround = 0.0;

    // Phase 1b: the satellite draw is vkCmdDrawIndirect over the compact visible list, whose
    // length only the GPU knows, so the sun can no longer be "vertex satCount". It is a separate
    // vkCmdDraw(1 vertex, firstInstance = 1); the indirect satellite draw uses firstInstance 0.
    if (gl_InstanceIndex > 0) {
        // Virtual "sun" point — not read from satVisibleBuf at all.
        skyDir = normalize(pc.sunDirENU.xyz);
        // Smooth fade instead of the old hard "< -0.05 => 0" step. That step was the real bug
        // behind "the sun's flare disappears near sunset/low angle" — it cut the sun's
        // contribution to exactly zero the moment it dipped ~2.9 deg below the horizon, which is
        // precisely the low-sun-angle/sunset regime this effect is meant to be strongest in (that's
        // when godrays through clouds read best). Now: full strength through the whole daytime AND
        // right down to the horizon, fading out smoothly over nautical twilight instead of at it.
        float sunVisFade = smoothstep(-0.15, -0.02, pc.sunDirENU.w);
        // sunDayCompensation cancels the shared daytime eye-adapt suppression (flare_blur.comp/
        // flare_composite.frag both scale down during the day to keep satellite glow tame) — the
        // sun's own godray effect is explicitly meant to be strong in daylight, the opposite intent,
        // so its own written brightness is pre-boosted to net out at full strength regardless.
        intensity = pc.sunRefIntensity * sunVisFade * pc.sunDayCompensation;
        baseColor = vec3(1.0, 0.95, 0.85);
        // Small, tight seed — NOT a big disc. A satellite's corona/streak reads as "coronal"
        // specifically because the streak pass's short directional taps clearly extend past a
        // small bright point; a large seed (this was tried at 220-2200) just produces a big soft
        // circle, since the same short taps get lost inside it. Sized near what a bright satellite
        // actually uses, not its 120px hard cap.
        angSize = 48.0;
    } else {
        SatVisible sat = satellites[gl_VertexIndex];
        skyDir    = sat.skyDir;
        vec4 colA = unpackUnorm4x8(sat.color);
        // sat.color.a = bloomGlareKeep (sat_flare.comp, 2026-11-30): 1.0 for unresolved points/stars/cities,
        // fades to 0 for grey resolved sprites whose surface brightness is below white so they don't ignite
        // giant white bloom balls beside dim 3D meshes.
        float rawI = sat.flareIntensity * colA.a;
        // The S3 soft ceiling (2026-10-22, moved here from sat_flare.comp): a satellite's bloom never outshines the
        // Sun's virtual point; its point and glare (other passes) keep the true value.
        float ceil = uintBitsToFloat(pc.satCeilingBits);
        intensity = ceil > 0.0 ? ceil * rawI / (rawI + ceil) : rawI;
        baseColor = colA.rgb;
        angSize   = sat.angularSize;
        rangeM    = sat.rangeM > 0.0 ? sat.rangeM : 5.0e29;
        fragGround = sat.meshPx < -0.5 ? 1.0 : 0.0;
    }

#ifdef PHONE_LIST   // (a phone: how far the eye went since the list was made, SatelliteSim::phoneListView)
    vec3 cam = (pc.skyView * vec4(skyDir, 1.0 / rangeM)).xyz;
#else
    vec3 cam = (pc.skyView * vec4(skyDir, 0.0)).xyz;
#endif

    if (intensity <= 0.0 || cam.z >= -0.001) {
        gl_Position  = vec4(0.0, 0.0, 2.0, 1.0);
        gl_PointSize = 0.001;
        fragColor     = vec3(0.0);
        fragIntensity = 0.0;
        fragRangeM    = 0.0;
        return;
    }

    float tanHalfFov = tan(pc.fovYRad * 0.5);
    float ndcX =  cam.x / (-cam.z) / (tanHalfFov * pc.aspect);
    float ndcY = -cam.y / (-cam.z) /  tanHalfFov;

    gl_Position  = vec4(ndcX, ndcY, 0.5, 1.0);
    // Scale down to this pass's own (smaller) target resolution — the blur/streak passes add the
    // rest of the softness; without this scale, points would look proportionally oversized once
    // the composite draw upsamples the result back to full resolution.
    gl_PointSize = max(angSize * pc.resScale, 1.0);

    fragColor     = baseColor;
    fragIntensity = intensity;
    fragRangeM    = rangeM;
}
