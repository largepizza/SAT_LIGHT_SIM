// ── The far cloud layer's light: THE MARCH'S SOURCE TERMS ON A SLAB (2026-11-30, issue_20261130_225726) ──────────────────
// The far layer (cloud_v2_far.comp) and a Reflect mirror's orbital clouds (cloud_refl.comp Part B) draw the cloud as a
// homogeneous slab per pixel. They were lit by a model of their own: a two-stream reflectance x a key gain, the zenith sky x
// a sky gain, 70% of the forward-scattered light let straight through, and the Sun's colour from copies of the march's
// pre-LUT sunColorAt / skyZenithAt. Against the march (the reference: the same frame with the layer off) that read ~1.5x
// darker, blue-grey, translucent, and dark where the march's clouds glow orange at the terminator; no setting closes it.
// Here the slab is lit by what the march computes per sample, integrated through the slab's depth:
//   - the key light: the Sun's colour from the march's table (cv2SunLutTex layer 0 at the cloud's height, x look2.y, the
//     Earth's shadow at the same horizon test), by night the Moon as the march takes it;
//   - per depth sample (N samples, equal shares of the view's extinction 1 - T, so the sum is the march's integral
//     sum sigma T J ds exactly for a uniform slab): the single scattering x e^-od (the droplets' Mie phase at the sample's
//     droplet size, ice's lobe, or the tuned lobes, as the march picks), the low orders and the diffuse field (the march's
//     cv2MicroOrders / cv2DiffuseField, od toward the light = depth / mu0, odBk = the rest of the slab / mu0) or its
//     octaves; the sky from the table's hemispheres (layers 2-3, x amb.y) through the cloud above, with the march's
//     ambVis / ambLow / ambHue;
//   - transmittance e^(-tau / mu): the march's (direct) transmittance, no forward-peak allowance.
// The slab's flat top meets a low Sun at mu0; a field of domes catches it on their sides ("Far cloud layer low-Sun light",
// farTune2.x: the incidence the depth's light paths use, mu0^(1 / (1 + it))). The march's 3D relief, cast shadows and ground
// bounce are not here; farLight.x / .y ("Far cloud layer sunlight / sky light") scale the key and sky terms (1 = the march's).
// Needs: cv2 (CloudsV2 params), cloud (CloudParams), cv2SunLutTex + cv2_sunlut.glsl, cv2HG, eclipse.glsl, earthNightTex,
// cityBrightness, kMoonColor, kCityUpwellStrength; CV2_FAR_MIE: cv2MieTex (binding of the includer) for the droplets' phase.
#ifndef CV2_FAR_LIT_GLSL
#define CV2_FAR_LIT_GLSL

// The slab's optical depth scale for "Far cloud layer density" (farTune.z) under a Sun mu0 up (2026-12-08,
// issue_20261208_232440 "Day clouds read as blue"). The density is FITTED to the march (tools/harness/far_fit.py): it
// stands for what a flat slab cannot draw, the tops' and cells' shading by each other's relief, and the fit's four views
// all have the Sun 6 deg up. Shadows of turrets about as tall as they are wide cover 1 - e^-(tan zenith) of the tops: all
// of them at 6 deg, a quarter at 75 deg. The fitted factor applies in that share of its log: density^g. At a high Sun the
// column keeps most of its own depth: under the noon Sun over a tropical deck (8 N 149 E) the layer at 0.26 was a
// translucent quarter of the march's deck, blue-grey (display R/B of the brightest tops 0.85 against the march's 0.98). A
// low Sun and the night (mu0 <= 0) keep the fitted factor exactly; 0 still clears the layer and 1 is the column's own depth.
float cfDensityScale(float mu0)
{
    float tz = sqrt(max(1.0 - mu0 * mu0, 0.0)) / max(mu0, 1e-3);
    return pow(max(cv2.farTune.z, 0.0), 1.0 - exp(-tz));
}

// (== cloud_v2_march.comp: keep in step.)
float cfMicroReff(float hf, float topH, float h)
{
    float dz = clamp(hf * max(topH - h, 0.0) / max(1.0 - hf, 0.05), 0.0, 15000.0);
    return clamp(cv2.micro.x * 1.15 * pow(dz + 40.0, 1.0 / 3.0), 4.0, 30.0);
}
float cfMicroIce(float h) { return 1.0 - smoothstep(-35.0, -10.0, cv2.micro.y - 0.0065 * h); }
float cfMicroRowV(float reff)
{
    float L = log(reff);
    return (clamp((-0.12333 * L + 6.15259) * L - 8.45660, 0.0, 0.5 / cv2.micro.z - 1.0) + 0.5) * cv2.micro.z;
}
vec3 cfMicroShape(float reff, float ice)
{
    float d   = 2.0 * reff;
    float wD  = exp(-0.599085 / (d - 0.641583) - 0.665888);
    float gHG = exp(-0.0990567 / (d - 1.67154));
    float gD  = exp(-2.20679 / (d + 3.91029) - 0.428934);
    float a   = exp(3.62489 - 8.29288 / (d + 5.52825));
    float gDm = gD * (1.0 + a * (3.0 + 2.0 * gD * gD) / 5.0) / (1.0 + a * (1.0 + 2.0 * gD * gD) / 3.0);
    return mix(vec3(1.0 - wD, gHG, (1.0 - wD) * gHG + wD * gDm), vec3(0.45, 0.995, 0.45 * 0.995 + 0.55 * 0.55), ice);
}
float cfMicroOrders(float tau, float cosK, vec3 sh)
{
    float F = 0.0, pk = exp(-tau), wn = sh.x, gn = sh.y, tn = sh.z;
    [[unroll]] for (int k = 1; k <= 3; ++k) {
        pk *= tau / float(k);
        wn *= sh.x; gn *= sh.y; tn *= sh.z;
        float gb = clamp((tn - wn * gn) / max(1.0 - wn, 1e-3), -0.5, 0.95);
        F += pk * (wn * cv2HG(cosK, gn) + (1.0 - wn) * cv2HG(cosK, gb));
    }
    return F;
}
float cfDiffuseField(float tauT, float tauB, float hV, float cosK, float g, float beamX)
{
    float f = g * g, gp = g / (1.0 + g);
    float t  = (1.0 - f) * tauT, ts = t + (1.0 - f) * tauB;
    float et = exp(-t);
    float C1 = (5.0 - exp(-ts)) / ((1.0 - gp) * ts + 4.0 / 3.0);
    float I1 = C1 - 3.0 * et;
    float I0 = 5.0 - (2.0 / 3.0) * C1 - (1.0 - gp) * C1 * t - 3.0 * et;
    float J  = max(I0 + 0.3 * g * cosK * I1, 0.0) + beamX * (1.0 - f) * max(1.0 + 3.0 * gp * cosK, 0.0) * max(et - exp(-tauT), 0.0);
    return 1.6 * J * exp(-cv2.shade.y * t) * hV;
}
float cfMsOctaves(float od)
{
    float ms = 0.0, a = 1.0, b = 1.0;
    int   n  = int(cv2.mid3.y);
    [[dont_unroll]] for (int k = 0; k < n; ++k) { a *= cv2.light.z; b *= cv2.light.w; ms += b * exp(-od * a); }
    return ms;
}

// The mid layer over the low one (2026-12-30, issue_20261229_192100). Seen from orbit its cloudlets are separate sheets, tau ~7: laid
// over the low cloud as e^-tau alone they were grey-blue patches in a hurricane's white shield and in frontal decks. But the
// light a cloud passes down on another one comes back from it: together they are never darker than the lower one (where that
// stands above the mid layer the sheet is inside it, the same answer). fr the low cloud's share of the pixel, Ls its light;
// over clear ground nothing changes.
vec3 cfOver(vec3 Lm, float Tm, vec3 Ls, float fr) { return mix(Lm, max(Ls, Lm + Tm * Ls), fr); }

// The light the eye gets from a uniform slab, top at hTop, span metres deep, vertical optical depth tau, seen at mu (the
// view's cosine to the local vertical), dir the view direction. ice: 1 = thin ice (the march's "thin" high layer: octaves,
// its HG(0.3) lobe, no diffuse field), 0 = water / mixed cloud. relief scales the key light's incidence (the top's slope).
// Returns the radiance; T = the slab's transmittance along the view.
// The thin ice in its own shadow at a low Sun: the caller's cv2HighSelfSun (clouds_v2_layers.glsl), 1 = none.
float gCfIceSun = 1.0;
vec3 cfSlabLit(vec3 up, vec3 dir, float hTop, float span, float tau, float mu, float relief, float msB, float ice,
               vec3 sunDir, vec3 moonDir, float moonW, vec3 dirE, out float T)
{
    T = exp(-tau / max(mu, 0.02));
    if (tau <= 1e-4) return vec3(0.0);
    float rP     = R_EARTH + hTop;
    float horizS = -sqrt(max(1.0 - (R_EARTH / rP) * (R_EARTH / rP), 0.0));
    float sunUp  = dot(up, sunDir);
    vec3  uvL    = vec3(cv2SunLutUV(sunUp, hTop), 0.0);
    vec3  sunCol = textureLod(cv2SunLutTex, uvL, 0.0).rgb;
    uvL.z = 1.0; vec3 skyZen = textureLod(cv2SunLutTex, uvL, 0.0).rgb;
    uvL.z = 2.0; vec3 skyUpH = textureLod(cv2SunLutTex, uvL, 0.0).rgb;
    uvL.z = 3.0; vec3 skyDnH = textureLod(cv2SunLutTex, uvL, 0.0).rgb;
    vec3  pT = up * rP;
    if (cloud.moonMisc.y > 0.5) {
        vec3 eC = eclipseSkyLight(pT * 1e-3, sunDir, hTop);
        skyZen *= eC; skyUpH *= eC; skyDnH *= eC;
    }
    float sunVis  = smoothstep(horizS - 0.004, horizS + 0.004, sunUp);
    float dayness = clamp((sunUp + 0.2) / 0.5, 0.0, 1.0);
    float nightK  = 1.0 - min(dayness * 3.0, 1.0);
    vec3  moonKey = kMoonColor * cloud.moonTint.rgb * moonW * cloud.moonGain * cv2.misc.y;

    vec3  keyCol = vec3(0.0), keyDir = sunDir;
    bool  moonIsKey = false;
    if (sunVis > 0.0 && dot(sunCol, sunCol) > 0.0) {
        keyCol = sunCol * sunVis * cv2.look2.y;
        if (ice > 0.5) keyCol *= gCfIceSun;
        if (cloud.moonMisc.y > 0.5) keyCol *= eclipseSunVis(pT * 1e-3, sunDir, 0.0);
    } else if (nightK > 0.0) {
        keyCol = moonKey * nightK * smoothstep(-0.05, 0.1, dot(up, moonDir));
        keyDir = moonDir; moonIsKey = true;
    }
    float cosK = dot(dir, keyDir);
    float mu0  = max(dot(up, keyDir) * relief, 0.0);
    float muL  = max(pow(mu0, 1.0 / (1.0 + cv2.farTune2.x)), 0.03);
    // The tuned lobes (the march's phSS / phMS) and its ice lobe.
    float phSS = cv2.phase.y * cv2HG(cosK, cv2.phase.x) + cv2.phase.w * cv2HG(cosK, cv2.phase.z);
    float phMS = 0.85 * cv2HG(cosK, 0.2) + 0.15 * cv2HG(cosK, -0.4);
    vec3  phIce = vec3(cv2HG(cosK, 0.3));
    const float kMoonMieCap = 40.0;   // (== cloud_v2_march.comp kCv2MoonMieCap)

    // The sky, as the march's hemispheres (cv2.amb.x) or its zenith model.
    float twi     = smoothstep(horizS - 0.12, horizS, sunUp) * (1.0 - smoothstep(horizS + 0.05, horizS + 0.25, sunUp));
    float skyDusk = smoothstep(horizS - 0.09, horizS + 0.04, sunUp);
    vec3  skyDay  = skyZen * skyDusk * cv2.look.w * (1.0 + cv2.atmo.y * twi);
    vec3  skyNgt  = moonKey * nightK * 0.03 * max(dot(up, moonDir), 0.0)
                  + (kMoonColor * cloud.terrainErosion.z + cloud.auroraLight.rgb) * (0.2 * cloud.moonGain * cv2.misc.y);
    vec3  hU = (0.5 * cv2.amb.y) * skyUpH, hD = (0.5 * cv2.amb.y) * skyDnH;
    float lU = dot(hU, vec3(0.2126, 0.7152, 0.0722)), lD = dot(hD, vec3(0.2126, 0.7152, 0.0722));
    float skyLum = dot(skyDay, vec3(0.2126, 0.7152, 0.0722));

    float sigma = tau / max(span, 1.0);
    const int N = 6;
    float wS = (1.0 - T) / float(N);
    vec3  L  = vec3(0.0);
    bool  drop = cv2.micro.x > 0.0 && cv2.ms.x > 0.5 && ice < 0.5;
    [[dont_unroll]] for (int k = 0; k < N; ++k) {
        float u   = (float(k) + 0.5) / float(N);
        float tv  = -log(max(1.0 - u * (1.0 - T), 1e-30));        // the view's optical depth to this sample
        float z   = min(tv * mu, tau);                             // its vertical optical depth under the top
        float zm  = z / max(sigma, 1e-9);
        float h   = hTop - zm;
        float hf  = clamp(1.0 - zm / max(span, 1.0), 0.0, 1.0);
        float od  = (ice > 0.5) ? sigma * 400.0 : z / muL;         // (thin ice: the march's own 400 m self-shadow)
        float odBk = max(tau - z, 0.0) / muL;
        // The diffuse field leaks out of the face the eye looks at from below its skin (the march's hV: 1 - e^(-aV x), x the
        // view's optical depth into the cloud): with hV = 1 the slab's top glowed with the interior's whole field (~10x).
        float hV  = 1.0 - exp(-(1.0 - cv2.ms.y * cv2.ms.y) * tv);
        vec3  key = vec3(0.0);
        if (dot(keyCol, keyCol) > 0.0) {
            vec3  pSSv;
            float msK;
            if (drop) {
                float reff = cfMicroReff(hf, hTop, h), icF = cfMicroIce(h);
                vec3  sh   = cfMicroShape(reff, icF);
                float cap  = moonIsKey ? kMoonMieCap : 1e9;
#ifdef CV2_FAR_MIE
                vec3  pW   = 8.0 * textureLod(cv2MieTex, vec2(acos(clamp(cosK, -1.0, 1.0)) * (1.0 / PI), cfMicroRowV(reff)), 0.0).rgb;
#else
                vec3  pW   = vec3(sh.x * cv2HG(cosK, sh.y) + (1.0 - sh.x) * cv2HG(cosK, 0.995));
#endif
                pSSv = min(mix(pW, vec3(0.45 * cv2HG(cosK, 0.995) + 0.55 * cv2HG(cosK, 0.55)), icF), vec3(cap));
                float tCh = od + odBk;
                msK = cv2.micro.w * tCh / (tCh + 2.0) * cfDiffuseField(od, odBk, hV, cosK, sh.z, 0.0)
                    + min(cfMicroOrders(od, cosK, sh), cap);
            } else if (ice > 0.5) {
                pSSv = phIce;
                msK  = phMS * cfMsOctaves(od);
            } else {
                pSSv = vec3(phSS);
                msK  = (cv2.ms.x > 0.5) ? cv2.ms.z * cfDiffuseField(od, odBk, hV, cosK, cv2.ms.y, 1.0) : phMS * cfMsOctaves(od);
            }
            key = keyCol * (pSSv * exp(-od) + msK * msB) * cv2.farLight.x;
        }
        // The sky through the cloud above the sample (the march's ambVis / ambLow / ambHue; thin ice: unoccluded).
        float tauUp  = (ice > 0.5) ? 0.0 : 0.6 * z;
        float ambHue = mix(1.0 / (1.0 + 0.11 * tauUp), 1.0, cv2.shade.x);
        float ambVis = (ice > 0.5) ? 1.0 : mix(0.7, 1.0, hf) / (1.0 + 0.11 * tauUp) * mix(1.0, exp(-sigma * 150.0), 0.3);
        float ambLow = (ice > 0.5) ? 0.0 : 0.35 * (1.0 - hf) * (0.3 + 0.7 / (1.0 + 0.11 * tauUp));
        vec3  ambS;
        if (cv2.amb.x > 0.5)
            ambS = mix(vec3(lU), hU, ambHue) * ambVis + mix(vec3(lD), hD, ambHue) * (ambLow / 0.35) + skyNgt * (ambVis + ambLow);
        else
            ambS = mix(vec3(skyLum), skyDay, ambHue) * ambVis + skyDay * (ambLow * 0.3 * ambHue)
                 + vec3(skyLum * ambLow * (1.0 - 0.3 * ambHue)) + skyNgt * (ambVis + ambLow);
        L += wS * (key + ambS * cv2.farLight.y);
    }
    // City light under the cloud by night (the far layer's term: the march's comes from its light volume).
    if (dayness < 0.9) {
        vec2  uv  = vec2((atan(dirE.y, dirE.x) + PI) / (2.0 * PI), (0.5 * PI - asin(clamp(dirE.z, -1.0, 1.0))) / PI);
        // Through a cubic B-spline (common.glsl textureBspline; issue_20261212_225127): read bilinearly, cityBrightness's
        // saturating curve made each 39 x 29 km texel a flat-topped square, a grid over every lit region from orbit.
        vec3  cr  = textureBspline(earthNightTex, uv, 3.0);
        float lum = dot(cr, vec3(0.2126, 0.7152, 0.0722));
        float R   = 0.1125 * tau / (1.0 + 0.1125 * tau);
        float cK  = cityBrightness(lum) * kCityUpwellStrength * cloud.ambientGain * (1.0 - R);
        // Photo mode's physical render (sensorSkyTint[0].w = 2, issue_20261215_202659; == cloud_v2_march.comp "CITY LIGHT
        // FROM BELOW", keep in step): the map less its land / ocean base and 0.0005, x kSensorCityU x G (sensorSkyTint[1].w);
        // a thick base seen from below returns 0.6 of it, a top seen from above what diffuses through (0.25).
        if (cloud.sensorSkyTint[0].w > 1.5)
            cK = max(dot(max(cr - vec3(0.006, 0.006, 0.0132), vec3(0.0)), vec3(0.2126, 0.7152, 0.0722)) - 0.0005, 0.0)
               * cloud.sensorSkyTint[1].w * mix(0.25, 0.6, smoothstep(-0.15, 0.15, dot(dir, up)));
        L += cloud.cityLampTint.rgb * (cK * (1.0 - dayness) * (1.0 - T));
    }
    return L;
}
#endif
