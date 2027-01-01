#ifndef SATLIGHTSIM_CLOUDS_V2_SAMPLERS_GLSL
#define SATLIGHTSIM_CLOUDS_V2_SAMPLERS_GLSL
layout(set = 0, binding = CV2_WEATHER_BINDING) uniform samplerCube cv2WeatherTex;
// The cube's finest level is 2048 (~5 km, 2026-10-25); every other read names the LOGICAL mip of the 1024 cube it was
// written against (1 = ~20 km ... ), which is one level up. Only cv2WeatherSmooth's own fine read uses the 2048 level.
#ifndef CV2_WX_LOD
#define CV2_WX_LOD(l) ((l) + 1.0)
#endif
layout(set = 0, binding = CV2_SHAPE_BINDING)   uniform sampler3D   cv2ShapeTex;
layout(set = 0, binding = CV2_MESO_BINDING)    uniform sampler3D   cv2MesoTex;
#ifdef CV2_DETAIL_BINDING
layout(set = 0, binding = CV2_DETAIL_BINDING)  uniform sampler3D   cv2DetailTex;
#endif
#ifdef CV2_MORPH_BINDING
layout(set = 0, binding = CV2_MORPH_BINDING)   uniform sampler2D   cv2MorphTex;
#endif
#ifndef SKY_LITE
#endif
#include "cv2_storms.glsl"   // the storm objects' towers (CV2_STORM_BINDING)

// A point, in the forms the field needs.
struct CV2Pos {
    vec3  rSeaE;     // offset from the observer's sea-level point, ECEF axes (m)
    vec3  seaProjE;  // its radial projection onto the sea-level sphere, same origin/axes (m)
    vec3  dirE;      // unit ECEF direction from the Earth's centre (weather lookup)
    float h;         // altitude above sea level (m)
};

// relENU: the point relative to the EYE, ENU axes. eyeH: the eye's altitude above sea level.
CV2Pos cv2Pos(vec3 relENU, float eyeH, mat3 enuToEcef)
{
    vec3  s      = vec3(relENU.xy, relENU.z + eyeH);          // relative to the sea-level point
    float horiz2 = dot(s.xy, s.xy);
    float rz     = R_EARTH + s.z;
    float pl     = sqrt(horiz2 + rz * rz);
    CV2Pos o;
    // |p|^2 - R^2 = horiz2 + s.z (2R + s.z): no cancellation, unlike length(p) - R.
    o.h        = (horiz2 + s.z * (2.0 * R_EARTH + s.z)) / (pl + R_EARTH);
    // (R + s.z) R/|p| - R = -R horiz2 / (|p| (R + s.z + |p|)), again cancellation-free.
    vec3 proj  = vec3(s.xy * (R_EARTH / pl), -R_EARTH * horiz2 / (pl * (rz + pl)));
    o.rSeaE    = enuToEcef * s;
    o.seaProjE = enuToEcef * proj;
    o.dirE     = enuToEcef * (vec3(s.xy, rz) / pl);
    return o;
}

CV2Type cv2TypeAt(float t)
{
    float fi = clamp(t, 0.0, 1.0) * float(CV2_NUM_TYPES - 1);
    int   i0 = min(int(fi), CV2_NUM_TYPES - 2);
    float f  = fi - float(i0);
    CV2Type r;
    r.alt   = mix(cv2.types[i0].alt,   cv2.types[i0 + 1].alt,   f);
    r.shape = mix(cv2.types[i0].shape, cv2.types[i0 + 1].shape, f);
    r.look  = mix(cv2.types[i0].look,  cv2.types[i0 + 1].look,  f);
    return r;
}

// An Earth-fixed vector turned into the DRIFTED frame the whole field is read in: the weather cube
// and the noise volumes alike, so the clouds move with the map as one body (and the resolve can
// reproject that motion exactly — cv2.extra.zw).
vec3 cv2Drift(vec3 v)
{
    return vec3(v.x * cv2.cover.z - v.y * cv2.cover.w, v.x * cv2.cover.w + v.y * cv2.cover.z, v.z);
}
vec3 cv2WeatherDir(vec3 d) { return cv2Drift(d); }

// Tropopause (cloud-top scale): ~16 km in the tropics, ~9 km at the poles; the type table's tops are
// written for the mid-latitudes (scale 1.0 at ~11 km). A function of latitude only, so it is computed
// here (the weather cube's alpha used to store it and now carries the ground height).
float cv2Tropo(vec3 wd)
{
    float latAbs = abs(asin(clamp(wd.z, -1.0, 1.0))) * (180.0 / PI);
    return mix(1.35, 0.8, smoothstep(15.0, 65.0, latAbs));
}

// The ground under a column, smoothed over ~20 km (the weather cube's alpha: DEM height / 8 km,
// baked per mip). Read at the EARTH-FIXED direction: the map drifts, the terrain does not.
bool  gCv2GroundSet = false;   // cv2Field reads the ground once per sample for every layer
float gCv2Ground    = 0.0;
float cv2Ground(vec3 dirE)
{
    if (gCv2GroundSet) return gCv2Ground;
    return textureLod(cv2WeatherTex, dirE, CV2_WX_LOD(1.5)).a * 8000.0;
}

// ── Orographic clouds: the terrain's hold on the passing cloud (2026-11-06, issue 20261105_174850; "Orographic clouds",
// oro0.x) ──────────────────────────────────────────────────────────────────────────────────────────────────────────────────
// Not an object: a modifier of the layers the wind carries over the relief. Air forced over a ridge rises and, downwind of
// it, oscillates in a standing lee wave of wavelength lambda = 2 pi U / N (~12 km at 20 m/s): its streamlines are lifted
// over the ridge and at each crest one, two wavelengths downwind, and sink in the troughs between. Where the lift carries
// the mid layer's moist air past its condensation level it condenses into a smooth lens that stays put while the air
// streams through it; in the troughs it evaporates. The low cloud does not climb a massif: it parts around it.
// gCv2Oro (cv2OroField, per sample, Earth-fixed, from the DEM: binding 25):
//   x the streamlines' lift (m): e(0.1 lambda upwind) + 0.7 e(lambda) - 0.6 max(e(lambda / 2) - e(0.1 lambda), 0), e =
//     the ~6 km relief's excess over the ~19 km massif (DEM mips 1.2 and 2.8: smooth over the lee wave's scale) at the
//     upwind tap: the crest over the ridge, the first lee crest, and the trough half a wavelength downwind of a ridge (not
//     over a summit wider than lambda / 2, whose upwind flank is no trough); saturating, x 1.5 km / (1.5 km + lift);
//   y the lift the air needs to condense (m): mix(1400, 300, "lens moisture" (oro1.x) x the wave-cloud-day gate: two slow
//     waves that open it over ~a fifth of the land at a time, turning over in days) x the wind's dryness factor (oro1.y);
//   z the relief's envelope (the ~5 km DEM, mip 1, + 1.5 x its excess over the massif, m above sea level), w its
//     prominence over the ~20 km ground the low bases ride on (0..1).
// The mid layer reads x / y (cv2MidSigma), the low field z / w (cv2Field). Zero (the default) = no terrain effect, so flat
// land and every shader without the DEM are unchanged. The march computes it ONCE at its main sample (CV2_ORO_EXTERNAL)
// and the light / other reads keep it: computed inside every inlined cv2Field copy it cost the 128-register cliff
// (2026-11-05, the lens object: 251).
vec4 gCv2Oro = vec4(0.0);
#if defined(CV2_ELEV_BINDING) && !defined(SKY_LITE)
#define CV2_ORO 1
layout(set = 0, binding = CV2_ELEV_BINDING) uniform sampler2D cv2ElevTex;
vec4 cv2OroField(CV2Pos q)
{
    if (cv2.oro0.x <= 0.0) return vec4(0.0);
    float gG = cv2Ground(q.dirE);
    if (gG < 250.0 || q.h > gG + 9500.0) return vec4(0.0);
    vec3  d   = q.dirE;
    float lat = asin(clamp(d.z, -1.0, 1.0));
    float lon = atan(d.y, d.x);
    vec2  uv  = vec2((lon + PI) / (2.0 * PI), (0.5 * PI - lat) / PI);
    // the DEM's uv per metre along the wind (upwind = minus)
    vec2  duv = vec2(cv2.oro0.z / (2.0 * PI * R_EARTH * max(cos(lat), 0.05)), -cv2.oro0.w / (PI * R_EARTH)) * cv2.oro0.y;
    const float kEr = 9000.0, kEo = 15.0 / 255.0 * 9000.0;        // terrain.glsl's decode (15/255 = sea level)
    // The lift reads the relief at ~6 km over the ~19 km massif (mips 1.2 / 2.8; 2026-11-06, issue 20261105_201521): the
    // air's response to a ridge is a wave at the lee wavelength's scale, not the crest line. At the 5 km relief (mip 1) the
    // lifted layer bent into a sharp inverted V over each ridge.
    float hRL = textureLod(cv2ElevTex, uv, 2.8).r * kEr;                              // the ~19 km massif
    float eC  = max(0.0, textureLod(cv2ElevTex, uv - duv * 0.1, 1.2).r * kEr - hRL);
    float eT  = max(0.0, textureLod(cv2ElevTex, uv - duv * 0.5, 1.2).r * kEr - hRL);
    float eL  = max(0.0, textureLod(cv2ElevTex, uv - duv,       1.2).r * kEr - hRL);
    // Wave-cloud days (2026-11-06, issue 20261105_201331 "too uniform and persistent"): the moist, stable layer a lens needs
    // is a regional, passing condition, not the climate. Two slow waves (~1500 km, drifting west, turning over in ~3 days)
    // open it over ~a fifth of the land at a time; elsewhere the condensation lift is the dry air's 1400 m, which no relief
    // reaches (the lift saturates near 1.5 km): no lenses. (It was 1 +- 0.5 x one wave: lenses over every range, always.)
    float wv  = 0.6 * sin(lon * 23.0 + cv2.oro1.z) * sin(lat * 29.0 + cv2.oro1.w) + 0.4 * sin(lon * 37.0 - lat * 19.0 - 1.3 * cv2.oro1.z + 2.0);
    float mo  = cv2.oro1.x * smoothstep(0.2, 0.6, wv);
    // The lift saturates (x 1.5 km / (1.5 km + lift)): the Himalaya's 2-7 km excesses lifted a fifth of the range past the
    // condensation level, Fuji's ~2 km a few percent; compressed, ~8% and ~2%.
    float lf  = eC + 0.7 * eL - 0.6 * max(eT - eC, 0.0);
    // The envelope the low cloud parts round is the ~5 km relief (mip 1) + 1.5 x its excess over the ~19 km massif
    // (2026-11-06, issue 20261105_201521): at the 2.7 km DEM + 0.8 x its excess the gap's roof followed every crest line,
    // a sharp inverted V over the ridge seen from under the deck; now a smooth arch, a little higher over the summits (the
    // bare DEM under-reads the peaks the terrain's detail draws; at +0.8 x they poked ~1 km through a deck 900 m over it).
    // Its prominence over the ~20 km ground (w) from the same read: at the 2.7 km DEM the gap's sides followed the spurs.
    float hS  = max(0.0, textureLod(cv2ElevTex, uv, 1.0).r * kEr - kEo);
    return vec4(lf * 1500.0 / (1500.0 + max(lf, 0.0)), mix(1400.0, 300.0, mo) * cv2.oro1.y, hS + 1.5 * max(hS + kEo - hRL, 0.0),
                smoothstep(150.0, 700.0, hS - gG));
}
#endif

// ── Where a base sits (2026-11-05, vertical) ───────────────────────────────────────────────────────────────────────────
// x: the REGIONAL spread, the cluster Perlin (cl.a, 0.50 +- 0.057) normalised as the fog and the mid layer read it, x the
// type's "base variation" (alt.w): +-1.5 alt.w at the 8-64 km scale. Until 2026-11-05 the term was (cl.a - 0.5) x 2 x alt.w,
// so a 300 m setting moved a base by about +-34 m: every base in a view sat on one line.
// y: a lifting-condensation-level proxy (LCL ~ 125 m per K of dewpoint depression: ~500 m over a warm sea, 2-3 km over a
// dry afternoon continent). Lower over the sea (low land counts: the sea fog's own test), in rain and under a full cover;
// higher over dry land by day (the dust's dryness: the ~20 km cover fraction covF, no rain), most on convective types.
// The near field (cv2LowA) and the far field (cv2FarColumn) both take it, from the same inputs, so the bases agree at
// every distance. The top follows (cv2BaseTopShift); anvil3.zw's bound carries the margin (CPU).
vec2 cv2BaseShift(CV2Type ty, float clA, vec4 w, float cov, float covF, float gF, vec3 dirE)
{
    float reg   = clamp((clA - 0.5) * 8.8, -1.5, 1.5) * ty.alt.w * cv2.vert.z;
    float sea   = 1.0 - smoothstep(5.0, 60.0, gF);
    float wet   = clamp(w.b * 3.0, 0.0, 1.0);
    float dry   = (1.0 - smoothstep(0.02, 0.35, covF)) * (1.0 - sea) * (1.0 - wet);
    float day   = smoothstep(0.0, 0.5, dot(dirE, cv2.sunE.xyz)) * (1.0 - sea);
    float conv  = ty.look.z;
    float lcl   = conv * (-350.0 * sea - 250.0 * wet - 200.0 * (cov - 0.5) + 1400.0 * dry * day + 300.0 * day)
                + (1.0 - conv) * (-150.0 * sea - 150.0 * wet);
    return vec2(reg, lcl * cv2.vert.x);
}
// The top moves with it: a lower condensation level (sea, rain) moves the whole cloud down (marine cumulus are low AND
// capped low; only lowering the base deepened every puff and grew the cover seen from above), a higher one raises the top
// by half (desert cumulus are high-based and tall), the regional spread by 0.7 (the cloud keeps most of its depth).
// THE FIELD AT ZERO COVERAGE (2026-11-14, cloudflip; issue_20261114_112011 "Clouds flickering on and off?"): the low field
// draws cloud where field > 1 - covT, and its cells, morphology and the small-cumulus lift take the field past 1 over much
// of any region, so ANY coverage over 0 drew a whole fair-weather cumulus field, while 0 itself is an early out (nothing):
// a step at zero. A clear map region's coverage is the imagery's noise floor (the JPEG's 0-10/255 under "Clear below" 0)
// plus the evolution's growth offset, and the ~20-km fraction there (mip 2) crossed 0 back and forth as the advected copies
// slid sub-texel through the 6-min window: the whole sky switched between cumulus and clear every ~2-3 sim minutes (paused,
// deterministic). The threshold now rises by cloudflip.y (0.75: past the field's largest value) and the cloud's margin
// falls by cloudflip.z (2.7 x the same: past the lobes', bubbles' and turrets' reach, which stand on the margin) at zero,
// both back to their own over cloudflip.x of coverage ("zero_cover_fade", 0.02): cloud grows from nothing as the
// coverage grows, and a region at the noise floor is clear. cv2FarColumn takes the threshold's lift (kept in step).
float cv2ZeroCoverLift(float covT)
{
    return cv2.cloudflip.x > 0.0 ? cv2.cloudflip.y * (1.0 - smoothstep(0.0, cv2.cloudflip.x, covT)) : 0.0;
}
float cv2BaseTopShift(vec2 bSh) { return min(bSh.y, 0.0) + 0.5 * max(bSh.y, 0.0) + 0.7 * bSh.x; }

// The ray a thread works for (the cyclone maps' per-ray dither): the staged march sets it (cv2_rays.glsl).
#ifndef CV2_RAY_ID
#define CV2_RAY_ID gl_GlobalInvocationID.xy
#endif
struct CV2Field {
    float sigma;     // extinction (1/m)
    float hf;        // height fraction within this column's cloud (0 base .. 1 top)
    float msBright;  // the type's multiple-scattering brightness
    float ambient;   // the type's ambient multiplier
    float deck;      // 0..1: a sheet wide enough that light at a grazing angle crosses its whole
                     // width (the march shadows it by the path to its top, not the light march alone)
    float topH;      // altitude of this column's top (m)
    float thin;      // share of the extinction that is the optically thin high layer (cheap lighting)
    float rain;      // share of the extinction that is rain (its phase carries the rainbows)
    float soft;      // share that is the mid layer's sheet (its SHADOW is delta-scaled: mid2.z)
};

void cv2Add(inout CV2Field f, float s, float hf, float topH, float deck)
{
    if (f.sigma <= 0.0) { f.hf = hf; f.msBright = 1.0; f.ambient = 1.0; f.topH = topH; f.deck = deck; f.thin = 0.0; f.rain = 0.0; f.soft = 0.0; }
    // The deck flag by density share: with max(), a thin anvil sheet crossing a dense tower gave the
    // whole sample the deck's path-to-top shadow at the tower's density — a black band across the
    // tower at the anvil's height (user snap 2, pass 18).
    else                { f.topH = max(f.topH, topH); f.deck = (f.deck * f.sigma + deck * s) / max(f.sigma + s, 1e-9); }
    f.sigma += s;
}

// Mip level of a noise volume for a footprint of fpM metres (128 texels per period, w = 1/period).
float cv2Lod(float fpM, float invPeriod) { return max(0.0, log2(max(fpM * invPeriod * 128.0, 1e-6))); }

#ifdef CV2_MORPH_BINDING
// Review 17: cloud MORPHOLOGY — how cloud fields organise at 3-100 km (tools/make_cloud_morph.py): R closed
// cells (stratocumulus decks), G open cells (cold-air outbreaks over the sea), B streets (convective rolls),
// A clustered cumulus. Each channel is uniform on [0, 1], so 2.6 (u - 0.5) has the far field's quantile
// scale (zThr = 2.6 (0.5 - cov)): thresholded it covers the coverage the map asks for. Read on the drifted
// sphere through the cube projection, blended near face edges (triplanar, weights ^8). The types pick the
// morphology: decks the closed cells; convective cloud over the sea poleward of ~30 deg the open cells;
// elsewhere streets in some regions (the cluster field), clustered cumulus in the rest. Weighted normal
// deviates are renormalised by sqrt(sum w^2), so a blend keeps unit spread.
float cv2MorphZ(vec3 wd, vec3 mpF, float fpM, float strat, float sea, float region)
{
    vec3  a  = cv2.anchorMorph.xyz + mpF * cv2.anchorMorph.w;
    vec3  nw = abs(wd) / max(length(wd), 1e-6);
    nw *= nw; nw *= nw; nw *= nw;
    nw /= (nw.x + nw.y + nw.z);
    float lod = cv2Lod(fpM, cv2.anchorMorph.w) + 3.0;   // 1024 texels a period, not 128
    vec4  m = vec4(0.0);
    float ws = 0.0;
    if (nw.x > 0.02) { m += nw.x * textureLod(cv2MorphTex, a.yz, lod);               ws += nw.x; }
    if (nw.y > 0.02) { m += nw.y * textureLod(cv2MorphTex, a.xz + vec2(0.37), lod);  ws += nw.y; }
    if (nw.z > 0.02) { m += nw.z * textureLod(cv2MorphTex, a.xy + vec2(0.71), lod);  ws += nw.z; }
    vec4  z    = (m / max(ws, 1e-3) - 0.5) * 2.6;
    // The granular field below ~10 km (review 17, measured against MODIS imagery: the far field's spectrum fell
    // as k^-3.1 where real cloud fields fall as k^-1.4..-2.3, and its outlines were too smooth): the clustered-
    // cumulus channel again at a quarter of the period (~1.3 km puffs in 5-80 km clumps), on the dominant face.
    float zFine;
    {
        vec3  aw = abs(wd);
        vec2  uvF = (aw.x >= aw.y && aw.x >= aw.z) ? a.yz : (aw.y >= aw.z ? a.xz + vec2(0.37) : a.xy + vec2(0.71));
        zFine = (textureLod(cv2MorphTex, uvF * 4.0 + vec2(0.13, 0.57), lod + 2.0).a - 0.5) * 2.6;
    }
    float conv = 1.0 - strat;
    float latA = abs(wd.z) / max(length(wd), 1e-6);              // sin(latitude): the drift turns about z
    float wC   = strat;
    float wO   = conv * sea * smoothstep(0.42, 0.7, latA);       // ~25-45 deg
    float wS   = conv * (1.0 - wO) * smoothstep(0.48, 0.58, region) * (1.0 - 0.5 * sea);
    float wP   = max(conv - wO - wS, 0.0);
    float wF   = mix(0.5, 0.8, conv);
    return (wC * z.r + wO * z.g + wS * z.b + wP * z.a + wF * zFine)
         / sqrt(max(wC * wC + wO * wO + wS * wS + wP * wP + wF * wF, 1e-4));
}
#endif

// The mesoscale volume's G (the cells) at a COARSE mip, C1-smooth: the fractional texel coordinate is
// smoothstep-remapped before one hardware fetch, so the field has no creases along the texel grid.
// Linear filtering of a 4-16 texel-per-period mip is piecewise-linear — flat facets and straight
// creases — and extruded up a 10 km storm column those were planar walls and fins (user snaps 7-8,
// pass 13; the v1 warp bake met the same faceting). A fractional lod blends two integer mips.
float cv2MesoSmoothAtG(vec3 uvw, float lodI)
{
    vec3 sz = vec3(textureSize(cv2MesoTex, int(lodI)));
    vec3 u  = uvw * sz - 0.5;
    vec3 i  = floor(u), f = u - i;
    f = f * f * (3.0 - 2.0 * f);
    return textureLod(cv2MesoTex, (i + f + 0.5) / sz, lodI).g;
}
// The weather cube at mip 0, C1-smooth (the same remap, per cube face). Its 5 km texels, linearly
// filtered, made the coverage a patchwork of flat bilinear facets with straight creases (and the
// JPEG's block edges), and a storm column extruded them 10 km up into planar walls and fins
// (user snaps 7-10, pass 13).
// Review 17: the weather mip the GROUND SHADOW reads (cloud_march.comp sets it; 0 everywhere else, and the
// march never writes it, so its code folds away there). A low Sun's shadow ray runs ~100 km through the shell:
// any coverage over the clear threshold anywhere along it is full shadow, so the shadow became a binary map
// of the source JPEG's 8x8 blocks (~40 km) on the 5-km mip — stair-stepped, blocky shadows on the far sea at
// sunset (they read as blocky reflections). A coarser, C1 read gives them the soft outlines a grazing
// shadow (a penumbra tens of km wide) really has.
float gCv2WxLod = 0.0;
// Review 18: how much a view sample's ground footprint is stretched by a grazing view (1 / |dir . up|, capped;
// the view march sets it, every other consumer leaves 1). The far field's 2D reads are filtered by the
// stretched footprint: near the limb from MEO an isotropic footprint under-filtered them along the view's
// ground direction, and the history drew the aliasing as alternating half-res columns.
float gCv2Stretch = 1.0;
vec4 cv2WeatherSmoothAt(vec3 d, int lod);
vec4 cv2WeatherSmooth(vec3 d)
{
    if (gCv2WxLod > 0.0) {   // (logical mips: the shadow's coarse reads keep the scale they were tuned at)
        float l0 = floor(gCv2WxLod);
        return mix(cv2WeatherSmoothAt(d, int(l0) + 1), cv2WeatherSmoothAt(d, int(l0) + 2), gCv2WxLod - l0);
    }
    return cv2WeatherSmoothAt(d, 0);
}
vec4 cv2WeatherSmoothAt(vec3 d, int lod)
{
    vec3  a  = abs(d);
    float sz = float(textureSize(cv2WeatherTex, lod).x);
    // The face's two in-plane coordinates in [-1, 1], and the major axis.
    vec2 uv; vec3 axis;
    if (a.x >= a.y && a.x >= a.z)      { uv = d.yz / a.x; axis = vec3(sign(d.x), 0.0, 0.0); }
    else if (a.y >= a.z)               { uv = d.xz / a.y; axis = vec3(0.0, sign(d.y), 0.0); }
    else                               { uv = d.xy / a.z; axis = vec3(0.0, 0.0, sign(d.z)); }
    vec2 t = (uv * 0.5 + 0.5) * sz - 0.5;
    vec2 i = floor(t), f = t - i;
#ifdef CV2_WX_BSPLINE
    // Cubic B-spline (C2) from four bilinear fetches: the one-fetch smoothstep remap below flattens the field at every
    // texel centre, and thresholded coverage then draws the 10-km texels as rounded squares and stair-stepped edges
    // from orbit. (Hardware bilinear's 8-bit sub-texel weights step ~40 m here: harmless for coverage.)
    vec2 f2 = f * f, f3 = f2 * f;
    vec2 w0 = (1.0 - 3.0 * f + 3.0 * f2 - f3) / 6.0, w1 = (4.0 - 6.0 * f2 + 3.0 * f3) / 6.0;
    vec2 w2 = (1.0 + 3.0 * f + 3.0 * f2 - 3.0 * f3) / 6.0, w3 = f3 / 6.0;
    vec2 g0 = w0 + w1, g1 = w2 + w3;
    vec2 c0 = ((i - 0.5 + w1 / g0 + 0.5) / sz) * 2.0 - 1.0, c1 = ((i + 1.5 + w3 / g1 + 0.5) / sz) * 2.0 - 1.0;
    vec4 acc = vec4(0.0);
    [[dont_unroll]] for (int k = 0; k < 4; ++k) {
        vec2 c = vec2((k & 1) == 0 ? c0.x : c1.x, (k >> 1) == 0 ? c0.y : c1.y);
        float w = ((k & 1) == 0 ? g0.x : g1.x) * ((k >> 1) == 0 ? g0.y : g1.y);
        vec3 ds = (axis.x != 0.0) ? vec3(axis.x, c.x, c.y)
                : (axis.y != 0.0) ? vec3(c.x, axis.y, c.y)
                                  : vec3(c.x, c.y, axis.z);
        acc += w * textureLod(cv2WeatherTex, ds, float(lod));
    }
    return acc;
#else
    f  = f * f * (3.0 - 2.0 * f);
    uv = ((i + f + 0.5) / sz) * 2.0 - 1.0;
    vec3 ds = (axis.x != 0.0) ? vec3(axis.x, uv.x, uv.y)
            : (axis.y != 0.0) ? vec3(uv.x, axis.y, uv.y)
                              : vec3(uv.x, uv.y, axis.z);
    return textureLod(cv2WeatherTex, ds, float(lod));
#endif
}

// The shape volume at an integer mip, C1-smooth (the same remap as cv2WeatherSmooth, one fetch). At
// its finest mip (150 m texels at the storm scale) a threshold cutting through linear filtering drew
// the texel lattice on a lit anvil wall as a regular waffle of cubes (user snap 2, pass 17).
vec4 cv2ShapeSmooth(vec3 uvw, float lod)
{
    float l  = floor(lod + 0.5);
    vec3  sz = vec3(textureSize(cv2ShapeTex, int(l)));
    vec3  t  = uvw * sz - 0.5;
    vec3  i  = floor(t), f = t - i;
    f = f * f * (3.0 - 2.0 * f);
    return textureLod(cv2ShapeTex, (i + f + 0.5) / sz, l);
}

// The weather cube at an integer mip, bilinear in FLOAT (C1: smoothstep weights) from four texel-centre
// fetches. Hardware filtering blends with 8-bit sub-texel weights, so a mip-3 read (~40 km texels)
// moves in ~150 m steps; a tower's 11 km radius scaled by it came out as vertical flutes every few
// hundred metres up the whole wall (user snaps, pass 18). The four texels stay on this face (clamped):
// towers already fade out near cube-face edges.
vec4 cv2WeatherBilinear(vec3 d, float lodL)
{
    float lod = CV2_WX_LOD(lodL);   // (callers name the logical mip)
    vec3  a  = abs(d);
    float sz = float(textureSize(cv2WeatherTex, int(lod)).x);
    vec2 uv; int fc;
    if (a.x >= a.y && a.x >= a.z)      { uv = d.yz / a.x; fc = 0; }
    else if (a.y >= a.z)               { uv = d.xz / a.y; fc = 1; }
    else                               { uv = d.xy / a.z; fc = 2; }
    float sg = (fc == 0) ? sign(d.x) : ((fc == 1) ? sign(d.y) : sign(d.z));
    vec2 t = (uv * 0.5 + 0.5) * sz - 0.5;
    vec2 i = clamp(floor(t), vec2(0.0), vec2(sz - 2.0)), f = clamp(t - i, 0.0, 1.0);
    f = f * f * (3.0 - 2.0 * f);
    vec4 r[4];
    // Not unrolled (nor the field's other fixed loops): the march inlines the field at every call
    // site, and its binary (225 KB) overflows the GPU's instruction cache — code size is the cost
    // that matters in this shader (perf sprint 2026-09-29, `shaders reload` reports Binary Size).
    [[dont_unroll]] for (int k = 0; k < 4; ++k) {
        vec2 c  = ((i + vec2(k & 1, k >> 1) + 0.5) / sz) * 2.0 - 1.0;
        vec3 ds = (fc == 0) ? vec3(sg, c.x, c.y) : ((fc == 1) ? vec3(c.x, sg, c.y) : vec3(c.x, c.y, sg));
        r[k] = textureLod(cv2WeatherTex, ds, lod);
    }
    return mix(mix(r[0], r[1], f.x), mix(r[2], r[3], f.x), f.y);
}

// THE CELL VOLUME IN THE SHAPE FRAME (2026-11-07, issue_20261107_125245 "noise repetition" from orbit): the cumulus cells
// (32-km tile) were read unrotated, and since Weather v2 removed the drift the map frame is the Earth's. Wherever the local
// horizontal plane holds a short lattice direction of the tile (the whole equator holds its z axis; the axes' and diagonals'
// great circles elsewhere) the sphere's slice repeated along it every 1-1.7 periods: from orbit the cumulus field stood in
// straight rows, streaks and a lattice ~100 km across (-2.5 146.7, -1 -150, 35 -150). Read now through the low shape
// volume's frame (shapeRotA, chosen at the observer clear of such alignments) and, while a frame change fades, a ray's
// share in the old one (shapeB), as cv2FieldLow's shape read: a frame change moves the cells, and the history eases it.
bool cv2ShapeUseB()
{
    return cv2.shapeB[0].w > 0.0
        && fract(52.9829189 * fract(dot(vec2(CV2_RAY_ID), vec2(0.06711056, 0.00583715))) + 0.6180340 * cv2.frame.x)
           < cv2.shapeB[0].w;
}
vec3 cv2CellRot(vec3 v)
{
    return cv2ShapeUseB() ? mat3(cv2.shapeB[0].xyz, cv2.shapeB[1].xyz, cv2.shapeB[2].xyz) * v
                          : mat3(cv2.shapeRotA[0].xyz, cv2.shapeRotA[1].xyz, cv2.shapeRotA[2].xyz) * v;
}
vec3 cv2CellUV(vec3 mp) { return (cv2ShapeUseB() ? cv2.cellB.xyz : cv2.cellA.xyz) + cv2CellRot(mp) * cv2.anchorCell.w; }
float cv2MesoSmoothG(vec3 uvw, float lod)
{
    float l0 = floor(lod), fl = lod - l0;
    float a  = cv2MesoSmoothAtG(uvw, l0);
    return fl < 0.001 ? a : mix(a, cv2MesoSmoothAtG(uvw, l0 + 1.0), fl);
}

// FLOW: a large, smooth displacement (m, tangent to the sphere) that the low cloud's mesoscale
// fields are read through, and half of it the weather map itself, so systems bend into curved bands
// and swirls. ANALYTIC since pass 13: the curl of a potential of eight smooth waves on the drifted
// sphere, evaluated in float. It was the Perlin channel of the (RGBA8) mesoscale volume at a coarse
// mip, and hardware filtering interpolates with 8-bit sub-texel weights: at ~375 km texels the
// displacement moved in steps every ~1.5 km, each step shifting the clouds by hundreds of metres —
// blocks of shifted cloud with straight seams, aligned to the texture grid (anchored at the observer),
// worse the stronger the warp (user, pass 12; the v1 distortion showed the same). A curl field is also
// divergence-free: it swirls the noise around, without the converging flow that bunched it into
// folds. The shear (|grad D|) is ~flow.x x 2 pi / wavelength: keep it well under 1.
// wd: the drifted direction. flow.x = the rms displacement (m); anchorFlow.w = 1 / the period (1/m).
// cv2Field evaluates the flow ONCE per sample and every layer reads it (four layers each paid the
// eight waves, and the Cb columns a fifth time). Outside cv2Field (debug views, the eye's rain) the
// flag is off and each call evaluates its own.
bool gCv2FlowSet = false;
vec3 gCv2FlowD   = vec3(0.0);
vec3 cv2FlowDisp(vec3 wd, vec3 sP)
{
    if (gCv2FlowSet) return gCv2FlowD;
    if (cv2.flow.x <= 0.0) return vec3(0.0);
    // Wave vectors (unit directions x k), fixed; k = 2 pi R / period (radians of the sphere per rad).
    const vec3 kd[8] = vec3[8](vec3( 0.62,  0.48,  0.62), vec3(-0.71,  0.30,  0.64), vec3( 0.18, -0.93,  0.32),
                               vec3( 0.85,  0.21, -0.48), vec3(-0.34, -0.55, -0.76), vec3( 0.05,  0.77, -0.64),
                               vec3(-0.90, -0.40,  0.17), vec3( 0.44, -0.29,  0.85));
    const float ks[8] = float[8](1.0, 1.13, 0.87, 1.31, 0.74, 1.52, 0.93, 1.21);
    const float ph[8] = float[8](0.3, 2.1, 4.4, 1.7, 5.6, 3.2, 0.9, 2.7);
    float k0 = 6.2831853 * R_EARTH * cv2.anchorFlow.w;
    vec3  g  = vec3(0.0);
    [[dont_unroll]] for (int i = 0; i < 8; ++i) {
        vec3 kv = normalize(kd[i]) * (k0 * ks[i]);
        g += kv * cos(dot(kv, wd) + ph[i] + cv2.anchorFlow.x * 6.2831853) / ks[i];   // grad of sin / k
    }
    // Rotate the tangential gradient by 90 degrees about the vertical: the curl, i.e. the stream
    // function's flow. Normalised so each component is ~N(0,1): 8 waves, gradient ~k0 each.
    vec3 v = cross(wd, g) / (k0 * 2.0);
    return v * cv2.flow.x;
}
// The weather-map direction the low cloud reads at q (half the flow). Every layer that follows the
// low cloud's weather (mid, high, anvils, the far-field early outs) must read it here too, or with
// the flow on those layers sit up to ~100 km from the systems they belong to.
vec3 cv2FlowWeatherDir(vec3 wd, vec3 flowD) { return normalize(wd + flowD * (1.0 / R_EARTH)); }
vec3 cv2FlowWeatherDirAt(CV2Pos q)
{
    vec3 wd = cv2Drift(q.dirE);
    return cv2FlowWeatherDir(wd, cv2FlowDisp(wd, cv2Drift(q.seaProjE)));
}

// THE CYCLONE FLOW MAP (2026-11-10, flowmaps; issue_20261109_184801 "Hurricane rotation", 20261106_172424 shot 7 "the arms
// teleport", 20261105_232743 shot 3 "storm movements do not work well with cloud drift"). The cloud TEXTURE round a tropical
// cyclone -- every noise read of the low, mid and high layers: the cells, the cluster field, the shape, storm and detail
// volumes -- is read through a displacement about the storm's centre, so it turns with the circulation while the weather
// cube (the bands, the deck, the eye: the storm's ENVELOPE, quasi-stationary in its frame) stays put and the texture streams
// through it, as the cloud elements of a real rainband stream along the band. Differential: a modified Rankine vortex, the
// angular rate vmax / rmw x "Hurricane rotation" inside the radius of maximum wind and x (r / rmw)^-1.5 outside, fading to
// 0 over the outer half of the reach; cyclonic (counter-clockwise in the north). Plus the STORM LOCK: the noise frame drifts
// with the map (clouds.drift_rate) and the storm follows its own track through it, so the clouds slid through every storm at
// ~25 m/s; within the reach the texture is dragged along with the centre instead (its velocity through the noise frame,
// e.zw), as far as the reach's fade band keeps its shear under ~0.5.
// A rotation by rate x time winds up without bound, so it is a FLOW MAP like the cirrus fibres' (cv2CirrusFlow): two phases
// half a window apart, each a rotation by the rate x its own age (plus the lock and a jitter per renewal), renewed in
// turn; the window is "Hurricane flow winding" over the rate at the RMW (5 min .. 2 h, SatelliteSimWeather.cpp), its clock
// integrated on the CPU (e.x), and the renewal is staggered by a smooth field of (angle, ln r) in the storm's frame so no
// ring or disc renews at once. Within the blend (flowP.z of the window each side of a renewal) the phases are DITHERED per
// ray (the pixel-and-frame hash cv2ShapeUseB uses) and the resolve's history averages the rays into the cross-fade: a
// density blend costs a second field evaluation at every sample in the band (~2 x blend of the storm's samples), and a
// blend of the two ANGLES turns the texture backward through every renewal. The winding per window is SMALL (0.25 turn at
// the RMW) and the blend narrow (0.12): two phases half a window apart are two copies of the texture turned by half the
// winding, and dithered together they are a double exposure -- at 0.75 turn a sector of the CDO's top was smeared along
// arcs in every settled view. At 0.25 a feature turns ~90 deg at the RMW, then morphs over ~2 min into the next: a
// boiling top. The bakes (the clipmap, the Sun volume, the
// far field) take the dominant phase: a dithered bake would be a half-filled occupancy. The weather bake's own differential
// swirl (cloud_v2_weather.comp cycloneSwirl) stays: it shapes the map's own cloud, statically in the storm's frame.
// wd: the sample's drifted direction. Returns the displacement (m, the drifted frame) the noise reads add (the sea-level
// point's; a point at height h takes x (1 + h / R)). cv2Field evaluates it once per sample and folds it into q (the only
// site: the layers hold no state for it); the resolve reprojects the rate's and the lock's motion for one cyclone
// (cv2.flowA / flowB / flowC, SatelliteSimCloudsV2.cpp).
vec3 gCv2CycD = vec3(0.0);   // the march's main sample sets it (CV2_CYC_EXTERNAL); every cv2Field of that step reads it
bool gCv2HurrNear = true;    // a cyclone's 1.3 CDO radii can touch this ray (the march sets it per ray; cv2HurrAt is skipped otherwise)
bool gCv2FlowNear = true;    // a cyclone's bands' reach can touch this cell (the clipmap bake sets it per cell; the loop below is skipped otherwise)
float gCv2FarKeep = -1.0;    // per-ray far-layer thinning share (march sets via cv2FarShareAt; < 0 falls back to cloud.auroraLight.w)
vec3 cv2CycFlowAt(vec3 wd)
{
    vec3 D = vec3(0.0);
#if defined(CV2_STORM_BINDING) && !defined(SKY_LITE)
    // (flowP.w: the cyclones whose reach meets the view's cap, counted on the CPU: with none, one uniform test per sample.)
    if (cv2.flowP.x <= 0.0 || cv2.flowP.w <= 0.0 || !gCv2FlowNear) return D;
    float best = 0.0;
    // (cv2CycHead.y: the cyclones and, after them, the supercells' MESOCYCLONES (SatelliteSimWeather.cpp): the same vortex
    // on a 2-3 km RMW at 20-35 m/s -- the wall cloud and the base turn under the updraft; reach 5 RMW.)
    [[dont_unroll]] for (uint i = 0u; i < min(cv2CycHead.y, kCv2CycloneMax); ++i) {
        CV2Cyclone cy = cv2Cyclones[i];
        float outer = max(cy.c.z, 1000.0);
        vec3  a     = cy.a.xyz;
        vec3  ax    = cross(a, wd);                                   // |ax| = sin(r / R)
        float r     = length(ax) * R_EARTH;
        if (r >= outer || dot(a, wd) <= 0.0) continue;
        float fade  = 1.0 - smoothstep(0.5 * outer, outer, r);
        if (fade <= best) continue;                                   // (overlapping reaches: the one this point is deepest in)
        best = fade;
        float rmw   = max(cy.d.x, 2000.0);
        float P     = max(cy.e.y, 60.0);
        // The phase: the clock + the stagger, a smooth field of the offset in RMW units (three waves ~3-6 RMW long; no
        // atan / log: the clean A/B put this loop at +4.6 ms over the eye with them, and a stagger needs only to be smooth).
        vec3  eW    = vec3(-a.y, a.x, 0.0) * inversesqrt(max(dot(a.xy, a.xy), 1e-6));
        vec3  nW    = cross(a, eW);
        vec3  off   = wd - a;
        vec2  uv    = vec2(dot(off, eW), dot(off, nW)) * (R_EARTH / rmw);
        float st    = 0.2 * sin(1.1 * uv.x + 0.7 * uv.y) + 0.15 * sin(0.9 * uv.y - 0.5 * uv.x + 2.0) + 0.1 * sin(0.6 * uv.x - 1.3 * uv.y + 4.0);
        float fT    = cy.e.x + st;
        float f     = fract(fT);
        float b     = clamp(cv2.flowP.z, 0.01, 0.49);
        float wA    = smoothstep(0.0, b, f) * (1.0 - smoothstep(1.0 - b, 1.0, f));
#if defined(CV2_FLOW_DITHER)
        bool  pA    = fract(52.9829189 * fract(dot(vec2(CV2_RAY_ID), vec2(0.06711056, 0.00583715))) + 0.6180340 * cv2.frame.x) < wA;
#elif defined(CV2_FLOW_POINT_DITHER)
        // (The occupancy clipmap's bake: its cell is the max over 9 points, so a hash per POINT makes the cell cover both
        // phases through the blend; the dominant phase alone flipped whole cells' occupancy at wA = 0.5.)
        bool  pA    = fract(sin(dot(wd, vec3(12.9898, 78.233, 37.719))) * 43758.5453) < wA;
#else
        bool  pA    = wA >= 0.5;
#endif
        float fS    = pA ? f : fract(f + 0.5);
        float kS    = pA ? floor(fT) : floor(fT + 0.5) + 0.5;
        float age   = fS * P;
        float ix    = min(rmw / r, 1.0);
        float g     = ix * sqrt(ix) * fade;                               // (r / rmw)^-1.5 outside the RMW, 1 inside
        float thR   = -cy.b.w * (cv2.flowP.x * cy.d.y / rmw) * g * age;   // the READ turn: the content turns the other way, cyclonic
        float sn = sin(thR), cs = cos(thR);
        vec3  Dr    = (sn * ax + (1.0 - cs) * cross(a, ax)) * R_EARTH;
        // The storm lock (e.zw: the centre's velocity through the noise frame x the lock share the CPU set: as much as keeps
        // the fade band's shear under ~0.5), and a jitter per renewal (<= 0.12 CDO radii) so a stationary storm does not
        // show the same unwound clouds every window.
        vec2  jit   = (fract(vec2(kS * 0.7548777, kS * 0.5698402) * 7.0 + kS * vec2(0.1031, 0.2971)) - 0.5) * min(0.12 * max(cy.c.y, 1000.0), 30000.0);
        vec2  T     = -cy.e.zw * age + jit;   // (read behind the storm's motion: the content rides with it)
        D = Dr + (eW * T.x + nW * T.y) * fade;
    }
#endif
    return D;
}

#endif // SATLIGHTSIM_CLOUDS_V2_SAMPLERS_GLSL
