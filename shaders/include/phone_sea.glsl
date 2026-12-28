// The sea's waves on a phone (docs/subsystems/terrain.md, "The sea on a phone"): sat_sky.frag's seaHeight, whose every octave is one
// shape (seaOctave) at two turns and its own scale and speed, read from a picture of that shape (SatelliteSimPhoneSea.cpp, 30 of its
// cells, repeating) instead of worked out from hashes: two texels an octave. World coordinates, periods and clock are the desktop's.
// The includer declares seaTileTex: x the shape before its sharpening (0 .. 1), yz its slope over a cell, w a smooth noise of a cell.
const float kSeaTileN = 30.0, kSeaTileG = 4.0;   // (== SatelliteSimPhoneSea.cpp)
const float kSeaF = 0.056, kSeaWrap = 1200.0;    // sat_sky.frag's kSeaFreq, kSeaCells
const float kSeaTop = 4.0;                       // m: the first octave's highest crest at sea state 1

// Height (m) and slope at p (m, wrapped into the field's period) at t seconds, of n octaves; foot = the pixel on the water (m): a wave whose
// cell nears it fades (the ridges stand three cells apart; the mips hold what is finer). chop: how sharp the crests are. gone: the slopes' variance that the pixel hides.
float phoneSea(vec2 p, float t, int n, float foot, float chop, out vec2 slope)
{
    vec2  v = mod(vec2(p.x * 0.75, p.y) * kSeaF, kSeaWrap);
    // the ridges meander (its warp, from the noise in w: cells of 20 and 8)
    v += 2.8 * (vec2(textureLod(seaTileTex, v / 600.0, 0.0).w, textureLod(seaTileTex, v.yx / 600.0 + 0.37, 0.0).w) * 2.0 - 1.0)
       + 1.7 * (vec2(textureLod(seaTileTex, v / 240.0 + 0.13, 0.0).w, textureLod(seaTileTex, v.yx / 240.0 + 0.71, 0.0).w) * 2.0 - 1.0);
    mat2  J = mat2(0.75 * kSeaF, 0.0, 0.0, kSeaF);
    float A = 1.0, amp = 0.5 * kSeaTop, c = chop, h = 0.0, clock = 1.0 + 0.75 * t, cell = 1.0 / kSeaF;
    slope = vec2(0.0);
    for (int i = 0; i < n; ++i) {
        A = i == 0 ? 1.0 : i == 1 ? 2.0 : i == 2 ? 3.0 : i == 3 ? 5.0 : 8.0;
        float size = cell / A, w = clamp(1.6 * size / max(foot, 1e-3) - 1.0, 0.0, 1.0);
        if (w <= 0.0) break;
        vec2  a1 = v * A, a2 = vec2(a1.x + a1.y, a1.y - a1.x);
        float ts = mod(clock, kSeaWrap), lod = max(log2(foot / size * (512.0 / kSeaTileN)), 0.0);
        vec3  s1 = textureLod(seaTileTex, (a1 + ts) / kSeaTileN, lod).xyz, s2 = textureLod(seaTileTex, (a2 - ts) / kSeaTileN, lod).xyz;
        float p1 = pow(max(s1.x, 1e-4), c - 1.0), p2 = pow(max(s2.x, 1e-4), c - 1.0);
        vec2  g1 = (s1.yz * 2.0 - 1.0) * (kSeaTileG * c * p1), g2 = (s2.yz * 2.0 - 1.0) * (kSeaTileG * c * p2);
        h     += amp * w * (p1 * s1.x + p2 * s2.x);
        slope += (amp * w * A) * ((g1 + vec2(g2.x - g2.y, g2.x + g2.y)) * J);
        v = mod(vec2(2.0 * v.x + v.y, 2.0 * v.y - v.x), kSeaWrap);
        J = mat2(2.0, -1.0, 1.0, 2.0) * J;
        clock *= 1.9; amp *= 0.22; c = mix(c, 1.0, 0.2); cell *= 0.4472136;
    }
    return h;
}

// Where the ray dir (down = the sine of its angle under the horizontal), whose level water lies eyeW under the eye, meets the waves, and how
// far that is: over the crests down to the troughs in steps of 7 m (20 at most), no farther than 160 m, to the FIRST crossing, then up to six
// times between, to half a pixel: a root found loosely lands on another part of the crest in each pixel, and the crest is grain.
// Where the ray came nearest between two steps (the parabola through three of them) it looks once more: a crest narrower than a step
// is met or missed as a whole, not in splinters. edge = that place on a crest the ray clears by less than a pixel (pixR: a pixel's angle), .y how much of the pixel is the crest's.
// The eye stands over 0.8 of the highest crest, as the desktop's does. rise: the waves' height, x sea state 1's.
float phoneSeaTrace(vec3 dir, float down, float eyeW, vec2 wo, float t, float rise, float px, float chop, float pixR, out vec2 edge)
{
    vec2  sl;
    float top = kSeaTop * rise, eyeT = max(eyeW, 0.976 * top + 1.0), t1 = eyeT / down, t0 = max((eyeT - top) / down, t1 - 160.0);
    int   n  = int(clamp(ceil((t1 - t0) / 7.0), 4.0, 20.0));
    float dt = (t1 - t0) / float(n), hA = eyeT - t0 * down - rise * phoneSea(dir.xy * t0 + wo, t, 2, px, chop, sl), h2 = 1e9;
    float tA = t0, tB = t1, hB = -1e-3;
    edge = vec2(t1, 0.0);
    if (hA <= 0.0) return t0;
    for (int i = 1; i <= n; ++i) {
        float ti = t0 + dt * float(i), hi = eyeT - ti * down - rise * phoneSea(dir.xy * ti + wo, t, 2, px, chop, sl);
        if (hi < 0.0) { tB = ti; hB = hi; break; }
        if (hA < h2 && hA < hi && i > 1) {
            float d = 0.5 * (h2 - hi) / (h2 - 2.0 * hA + hi);                 // (-0.5 .. 0.5 steps from the middle one)
            if (hA - 0.25 * (h2 - hi) * d < 0.15 * rise) {
                float tv = tA + d * dt, hv = eyeT - tv * down - rise * phoneSea(dir.xy * tv + wo, t, 2, px, chop, sl);
                if (hv < 0.0) {
                    tB = tv; hB = hv;
                    if (d < 0.0) { tA -= dt; hA = h2; }
                    break;
                }
                float c = 1.0 - smoothstep(0.0, 1.2, hv / (tv * pixR));
                if (c > edge.y) edge = vec2(tv, c);
            }
        }
        h2 = hA; tA = ti; hA = hi;
    }
    for (int i = 0; i < 6 && tB - tA > 0.05 + 0.5 * tA * pixR; ++i) {
        float ti = mix(tA, tB, (i & 1) == 1 ? 0.5 : clamp(hA / (hA - hB), 0.05, 0.95)), hi = eyeT - ti * down - rise * phoneSea(dir.xy * ti + wo, t, 2, px, chop, sl);
        if (hi < 0.0) { tB = ti; hB = hi; } else { tA = ti; hA = hi; }
    }
    return mix(tA, tB, hA / (hA - hB));
}

// The waves' height over sea state 1's at a water body: state = the sea's there, inland = its level byte is a lake's, off = m from the
// shore, breeze = a sheltered sea's (terrain.glsl), sunS = the sine of the Sun's height.
float phoneSeaAmp(float state, bool lake, float off, float breeze, float sunS)
{
    if (lake)   // a light wind by day, none on a still night (sat_sky.frag's gSeaBreeze)
        return state * mix(0.005, 1.0, max(max(0.15 * smoothstep(-0.1, 0.2, sunS), smoothstep(1.3, 2.2, state)), smoothstep(5000.0, 18000.0, off)));
    return state * mix(0.005, 1.0, breeze) * mix(0.4, 1.0, smoothstep(0.0, 150.0, off));
}
float phoneSeaChop(float state) { return clamp(3.0 + clamp((state - 1.0) * 1.2, -1.2, 2.0), 1.0, 5.0); }
