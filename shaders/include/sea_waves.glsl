#ifndef SATLIGHTSIM_SEA_WAVES_GLSL
#define SATLIGHTSIM_SEA_WAVES_GLSL
// The sea's wave field, shared by the sky pass (sat_sky.frag) and the lights on the water (sea_lights.frag), which has to stand on the
// very waves that are drawn; tools/sea_bench reads it too. Adapted from "Seascape" by Alexander Alekseev aka TDM, 2014
// (CC-BY-NC-SA 3.0, tdmaav@gmail.com). Needs cloud (CloudParams), PI and R_EARTH, and the weather cube (earthCloudsCube).

const float kSeaFreq       = 0.056;
const float kSeaHeight     = 2;
const float kSeaChoppy     = 3.0;   // 4.0 → 2.0: rounder crests, less plateau cliffs
// Review 16: 0.75 (was 1.5). The longest ridges are 6 cells of 17.9 m, ~107 m: a real 107-m wave runs at
// sqrt(g L / 2 pi) ~ 13 m/s; 1.5 moved it at ~27 m/s ("the waves move a tad fast").
const float kSeaSpeed      = 0.75;
const float kSeaCells      = 1200.0;                        // noise period, in octave-0 cells
const float kSeaPeriodY    = kSeaCells / kSeaFreq;          // 21428.6 m (C++: kSeaPeriodYM)
const float kSeaPeriodX    = kSeaCells / (0.75 * kSeaFreq); // 28571.4 m (x is stretched 0.75)
const float kSeaOctA[8]    = float[8](1.0, 2.0, 3.0, 5.0, 8.0, 14.0, 24.0, 41.0);
// Sea state (set per pixel before the wave calls): amplitude and choppiness scale from the weather.
float gSeaAmp    = 1.0;
float gSeaChoppy = 0.0;
// Review 14: the pixel footprint (m) the wave NORMAL is filtered to (0 = none). Octaves whose cells fall
// below ~2 footprints fade out: grazing views of a rough sea under a low Sun aliased into glittering pixel
// noise that crawled whenever the camera moved (user snapshot 4, the South Atlantic at 630 m).
float gSeaFootM  = 0.0;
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
#ifndef SKY_LITE   // (its size budget)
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
#endif
