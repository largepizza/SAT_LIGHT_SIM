// What draws a solar park, for sat_sky.frag and sat_sky_phone.frag. Declare before it: SolarSite, PI, tdRand3, cityBoxCover.
// ── Solar PV parks (2026-10-02) ─────────────────────────────────────────────────────────────────
// The exact box-filtered coverage of a pulse train (pulses of width w centred on multiples of P) over
// [x - h, x + h]: continuous at any footprint, so rows resolve close up and average to their ground
// cover ratio from afar, with no aliasing in between.
float solarPulseInt(float x, float P, float w) {
    float k = floor(x / P + 0.5);
    return k * w + clamp(x - k * P + 0.5 * w, 0.0, w);
}
float solarPulseCover(float x, float h, float P, float w) {
    if (h < 1e-3) return abs(x - P * floor(x / P + 0.5)) < 0.5 * w ? 1.0 : 0.0;
    return clamp((solarPulseInt(x + h, P, w) - solarPulseInt(x - h, P, w)) / (2.0 * h), 0.0, 1.0);
}
// The panels' glass: a Beckmann lobe (slope variance s2) in this pass's units (pi L / E: a white
// Lambertian face lit at normal incidence = 1), Schlick F (anti-reflective glass, F0 ~0.03), Smith G.
// The same form as the sea's Sun glint (review 22).
float solarGlint(vec3 n, vec3 v, vec3 l, float s2) {
    float nl = dot(n, l), nv = dot(n, v);
    if (nl <= 0.0 || nv <= 0.0) return 0.0;
    vec3  hv = normalize(l + v);
    float nh = max(dot(n, hv), 1e-3);
    float c2 = nh * nh;
    float D  = exp(-(1.0 - c2) / (c2 * s2)) / (PI * s2 * c2 * c2);
    float F  = 0.03 + 0.97 * pow(1.0 - max(dot(hv, v), 0.0), 5.0);
    float sq = sqrt(s2);
    float aV = nv / (sq * sqrt(max(1.0 - nv * nv, 1e-6)));
    float aL = nl / (sq * sqrt(max(1.0 - nl * nl, 1e-6)));
    float gV = aV < 1.6 ? (3.535 * aV + 2.181 * aV * aV) / (1.0 + 2.276 * aV + 2.577 * aV * aV) : 1.0;
    float gL = aL < 1.6 ? (3.535 * aL + 2.181 * aL * aL) / (1.0 + 2.276 * aL + 2.577 * aL * aL) : 1.0;
    return min(PI * F * D * gV * gL / (4.0 * nv), 400.0);
}
vec3 solarOctDecode(uint w) {
    vec2  e = unpackSnorm2x16(w);
    vec3  d = vec3(e, 1.0 - abs(e.x) - abs(e.y));
    if (d.z < 0.0) d.xy = (1.0 - abs(d.yx)) * vec2(d.x >= 0.0 ? 1.0 : -1.0, d.y >= 0.0 ? 1.0 : -1.0);
    return normalize(d);
}
// One park at the terrain point q (observer ENU, from its sea-level point), viewed along dir (unit,
// observer ENU) with a pixel of pixAngle at distance t over ground of up vector `up`, the Sun along sunD.
// Returns the share of the pixel the panels cover AS SEEN (a tilted panel viewed across its row hides
// the ground behind it); blockK = the park ground's share; shade = the share of the visible ground in the
// panels' shadow; n = the (per-row jittered) panel normal; s2 = the glass's slope variance plus the
// row-to-row tilt spread the pixel cannot resolve.
// urbanK: the city's presence at the pixel; a block is dropped (to the rooftops) where its hash is below
// it, so ground rows thin out block by block into a city. out radK: a smooth radial density for them.
float solarSiteAt(SolarSite S, vec3 q, vec3 dir, vec3 up, vec3 sunD, float pixAngle, float t, float urbanK,
                  out float blockK, out float parkK, out float radK, out float shade, out vec3 n, out float s2) {
    blockK = 0.0; parkK = 0.0; radK = 0.0; shade = 0.0; n = S.normal.xyz; s2 = 1.5e-4;
    vec3  d  = q - S.centerQ.xyz;
    float u  = dot(d, S.across.xyz), v = dot(d, S.along.xyz);
    float R0 = S.centerQ.w;
    // Footprint along each axis: the pixel stretched along the horizontal view direction by 1/|dir.up|.
    float dz  = dot(dir, up);
    float du  = max(abs(dz), 0.04);
    float fp  = pixAngle * t;
    vec3  dh  = dir - up * dz;
    float dh2 = max(dot(dh, dh), 1e-6);
    float cu  = dot(dh, S.across.xyz), cv = dot(dh, S.along.xyz);
    float hu  = 0.5 * fp * mix(1.0, 1.0 / du, cu * cu / dh2);
    float hv  = 0.5 * fp * mix(1.0, 1.0 / du, cv * cv / dh2);
    float rr  = length(vec2(u, v));
    radK = 1.0 - smoothstep(0.55, 1.25, rr / max(R0, 1.0));
    if (rr > 1.35 * R0 + 2.0 * max(hu, hv)) return 0.0;

    float P = S.along.w, W = S.normal.w, L = S.params.w;
    float seed = S.across.w;
    // Plots of 4 x 4 blocks are what a park is assembled from: a plot is in or out of the wobbly outline as
    // a whole (a chunky, rectilinear edge, like real parks' land parcels); inside, a few single blocks stay
    // empty (substations, drainage). Blocks: whole rows x a few segments, 6-m service roads between.
    float Bu = P * floor(170.0 / P), Bv = L * max(1.0, floor(190.0 / L));
    vec2  bi = floor(vec2(u / Bu, v / Bv));
    vec2  pi = floor(bi / 4.0);
    vec2  pc = (pi + 0.5) * 4.0 * vec2(Bu, Bv);
    float phi  = atan(pc.y, pc.x);
    float Rphi = R0 * (0.9 + 0.12 * sin(3.0 * phi + seed) + 0.07 * sin(5.0 * phi + 1.7 * seed));
    float hP   = tdRand3(ivec3(ivec2(pi), int(seed) + 9151)).x * 0.5 + 0.5;
    float occP = hP < 1.0 - smoothstep(0.75, 1.1, length(pc) / max(Rphi, 1.0)) ? 1.0 : 0.0;
    float hB   = tdRand3(ivec3(ivec2(bi), int(seed) + 9137)).x * 0.5 + 0.5;
    float hU   = tdRand3(ivec3(ivec2(bi), int(seed) + 9161)).x * 0.5 + 0.5;
    float occB = (hB < 0.95 && hU >= urbanK) ? 1.0 : 0.0;
    vec2  lb   = vec2(u, v) - (bi + 0.5) * vec2(Bu, Bv);
    float inB  = cityBoxCover(lb.x, Bu - 12.0, 2.0 * hu) * cityBoxCover(lb.y, Bv - 12.0, 2.0 * hv);
    float meanIn = (Bu - 12.0) * (Bv - 12.0) / (Bu * Bv);
    // Past ~half a block per pixel the blocks' expectation; past half a plot the outline's.
    float fb   = 2.0 * max(hu, hv);
    float kBlk = smoothstep(0.2 * Bu, 0.6 * Bu, fb);
    float kPlt = smoothstep(0.8 * Bu, 2.4 * Bu, fb);
    float plotMean = 1.0 - smoothstep(0.75, 1.1, rr / max(R0 * 0.9, 1.0));
    parkK  = mix(occP, plotMean, kPlt);   // inside the park's plots (farms give way here)
    blockK = parkK * mix(occB * inB, 0.95 * meanIn * (1.0 - urbanK), kBlk);
    if (blockK <= 0.0) return 0.0;

    // Rows across (with the view's parallax: a panel of width W tilted to normal n covers W |nz + nx dx/dz|
    // of ground seen along dir, its centre 1.6 m up shifted by -1.6 dx/dz), segments along with their gaps.
    float nx = dot(n, S.across.xyz), nz = dot(n, up);
    float vr = clamp(dot(dir, S.across.xyz) / min(dz, -0.03), -30.0, 30.0);
    float Wv = min(W * abs(nz + nx * vr), 0.98 * P);
    float rowC = solarPulseCover(u + 1.6 * vr, hu, P, Wv);
    float segC = solarPulseCover(v, hv, L, L - (S.params.y > 0.5 ? 2.0 : 1.0));
    // Their shadows on the ground (the Sun's projection, the same form), on the ground left visible.
    float sz = dot(sunD, up);
    if (sz > 0.02) {
        float sr = clamp(dot(sunD, S.across.xyz) / sz, -30.0, 30.0);
        float Ws = min(W * abs(nz + nx * sr), 0.98 * P);
        shade = solarPulseCover(u + 1.6 * sr, hu, P, Ws) * segC * smoothstep(0.02, 0.08, sz);
    }
    // Each row segment is tilted by its own +-1.5 degrees about the row axis (tracker tolerance, table
    // build): resolved, a glint path breaks into separate rows; unresolved, it widens the lobe.
    float rowK = floor((u + 1.6 * vr) / P + 0.5), segK = floor(v / L);
    float jit  = tdRand3(ivec3(int(rowK), int(segK), int(seed) + 4241)).x * 0.026;
    float resK = 1.0 - smoothstep(0.5 * P, 2.0 * P, 2.0 * hu);
    vec3  perp = normalize(cross(S.along.xyz, n));
    n  = normalize(n + perp * (jit * resK));
    s2 = 1.5e-4 + 2.2e-4 * (1.0 - resK) + 2e-5;
    float cov = rowC * segC;
    shade *= 1.0 - cov;
    return blockK * cov;
}
