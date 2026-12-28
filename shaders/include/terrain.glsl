#ifndef SATLIGHTSIM_TERRAIN_GLSL
#define SATLIGHTSIM_TERRAIN_GLSL

// Terrain / DEM sampling and observer-frame helpers, shared by sat_sky.frag (full-res terrain
// march + shading), scene_depth.comp (half-res depth-only march), and cloud_march.comp.
//
// Requires common.glsl (PI, R_EARTH) — include that first.
//
// Textures are passed as PARAMETERS rather than referenced by name, because each consuming
// shader binds them at a different index (sat_sky.frag and cloud_march.comp do not agree). That
// keeps this header binding-agnostic; the caller owns its own descriptor layout.

// ── Elevation texture encoding — READ THIS BEFORE CHANGING ANY TERRAIN CODE ────────────────
//
// assets/textures/earth_elevation.png is R8_UNORM, 14999x7500 (not 21600x10800 as this comment long
// said), LAND-ONLY. It is NOT ETOPO1 and
// has NO bathymetry. Do not assume pixel=0 means sea level:
//
//   0-14/255    compression noise in ocean regions — treat as sea level
//   15/255      ocean / sea-level baseline
//   16-255/255  land elevation, linearly scaled above sea level
//   255/255     ~8848 m (Everest)
//
// Failing to subtract kElevOffset makes every coastline on Earth read as a ~530 m vertical cliff,
// because sea-level land decodes to 529 m above the ocean sphere. This bug has been introduced
// and re-introduced across multiple sessions — having exactly one decode function is much of the
// point of this header. The ocean sphere sits at exactly R_EARTH, so the height formula must
// produce 0 m for ocean-baseline pixels.
const float kElevRange  = 9000.0;
const float kMaxTerrain = 9000.0;                        // terrain shell height (m), just above Everest
const float kElevOffset = 15.0 / 255.0 * kElevRange;     // DEM ocean baseline (~529 m)

// Equirectangular UV for a unit ECEF direction. Longitude wraps at ±PI; latitude maps top-down
// so v=0 is the north pole.
vec2 dirToUV(vec3 dirECEF) {
    float lat = asin(clamp(dirECEF.z, -1.0, 1.0));
    float lon = atan(dirECEF.y, dirECEF.x);
    return vec2((lon + PI) / (2.0 * PI), (0.5 * PI - lat) / PI);
}

// Same, for a non-unit ECEF position.
vec2 posToUV(vec3 pECEF) {
    float len = length(pECEF);
    float lat = asin(clamp(pECEF.z / len, -1.0, 1.0));
    float lon = atan(pECEF.y, pECEF.x);
    return vec2((lon + PI) / (2.0 * PI), (0.5 * PI - lat) / PI);
}

// Terrain height in metres above sea level at an equirectangular UV.
//
// Every elevation read is gated by the ocean mask: where specMask > 0.5 the texel is water and
// the height is forced to exactly 0 regardless of what the elevation pixel says. That gate is
// load-bearing — JPEG compression puts 1-4/255 of DCT ringing (34-140 m) into ocean texels, which
// without the mask produces false terrain hits out at sea.
//
// LOD is a parameter and callers should pass 0.0. It exists because a previous session found the
// beam occlusion test sampling at mip 2.0 while the terrain actually being drawn sampled mip 0.0
// — an undocumented mismatch that let beams clip through hills the test could not see. If you
// pass anything other than 0.0 here, be explicit about why.
//
// ── Water (terrain v2 P2, tools/make_water_map.py) ─────────────────────────────────────────────
// The "specular" binding is the WATER MAP, R8G8: R = a smoothed signed distance to the shore
// (0.5 + d / (2 kShoreSdfMaxM), d > 0 in water — so `r > 0.5` is still "water" for every consumer of
// the old binary mask, and the filtered field draws a smooth shoreline where the filtered binary mask
// drew its 5 km staircase); G = the level of the nearest water body, in DEM units (15 = sea level).
// Each lake takes the DEM's value over it (the DEM stores its flat surface).
//
// A water texel's height is its body's LEVEL (0 for the sea): the flat surface the march hits. Land
// meets it exactly at the shoreline: within kShoreBankM of it, land is lifted to at least the level
// (a bank, no wall of water standing above a dip), and within kShoreRampM it is capped by a ramp
// rising kShoreSlope per metre from the shore (the DEM's 35-m land baseline was a step at every
// coast). The cap lets go between kShoreRampM and twice that: everywhere it applied, a mountain
// rising from a lake was flattened to 0.25 m/m for kilometres.
//
// G = 0 means the map was not baked (the plain mask, SatelliteSim.cpp's fallback): then the old rule,
// water only where the DEM itself is near sea level (kWaterMaskMaxM) — it marks INLAND lakes too,
// and forcing those to 0 m dug a sea-level pit into every lake above sea level.
const float kWaterMaskMaxM = 160.0;
const float kShoreSdfMaxM  = 4.0 * PI * R_EARTH / 4096.0;  // 4 mask texels (~19.5 km) = full scale
const float kShoreSlope    = 0.25;                          // m of land per m from the shore
const float kShoreBankM    = 3000.0;
const float kShoreRampM    = 1500.0;
const float kTdWaterMark   = -1.0e4;                        // hMip3 on water (terrain_detail.glsl)

// Height of the ground (or water surface) given the DEM height and the water map texel(s) wm.
// dOff (metres) moves the shoreline: terrain_detail.glsl's coves and headlands (tdShoreOffset).
// Storm surge (2026-10-23, terrain_detail.glsl tdSurgeAt): surge = the sea's rise at the coast here (m), dShift = how far
// inland (m) the sea's shoreline moves. Only the SEA (and sea-level water) rises: the sea takes the surge's level, tapered
// to 0 from ~9 to ~19 km offshore (a coastal rise: the open ocean beyond is drawn exactly as before), and the shore moves
// inland by dShift, so the land between becomes water at that level; the bank and the ramp follow the new shore.
// (Not in the Planetarium tier's SKY_LITE shader: its compiled size is budgeted, and it draws no relief.)
#ifndef SKY_LITE
// Shore cliffs (2026-11-03, issue_20261030_204632). The ramp below is there for the coastal ARTIFACT: the DEM's
// value where the map draws the shore (its 35-m land baseline, or a coast ~1 km off the map's). Applied as a cap
// it also flattened every steep shore the DEM gets right into a 0.25 m/m shelf for 1.5 km (a Chilean fjord wall:
// 937 m drawn at 338 m, 1.35 km from the water). So within kShoreCliffM the land is never pushed lower than the
// DEM minus that artifact, hS = the DEM at this point's shore (found down the distance field's gradient) above
// the level, faded out over kShoreCliffM: the shore still meets the water, and the wall keeps the DEM's shape
// (steeper by hS / kShoreCliffM). Flat coasts never reach it (there the ramp is already above the DEM - hS).
const float kShoreCliffM = 800.0;
// need = how far the land here stands over the level: what a shore no gradient points at takes.
float shoreDemAbove(sampler2D elevTex, sampler2D specTex, vec2 uv, float r0, float d, float level, float need) {
    // Forward differences one water texel east and south of the field here (r0): continuous, unlike the
    // bilinear field's own gradient, which jumps at texel edges.
    vec2  ts = 1.0 / vec2(textureSize(specTex, 0));
    float gx = textureLod(specTex, uv + vec2(ts.x, 0.0), 0.0).r - r0;
    float gy = textureLod(specTex, uv + vec2(0.0, ts.y), 0.0).r - r0;
    float cl = max(sin(PI * uv.y), 0.05);                             // cos(latitude)
    vec2  gm = vec2(gx / (ts.x * 2.0 * PI * cl), gy / (ts.y * PI));   // per metre east / south (common scale)
    float gl = length(gm);
    if (gl < 1e-9) return need;
    // Near the field's ridge (land between two shores) the gradient fades and flips: the shore found jumps from one
    // side to the other. There hS goes over to `need` with the gradient's size (1 m/m on a clean slope, ~0 on the ridge),
    // so it is continuous and the plain ramp takes over on narrow spits. (2026-12-19, issue_20261219_124207 "Odd
    // shorelines": it faded to 0 instead, which keeps the whole DEM: between the arms of Lake Powell the canyon's rough
    // DEM stood at the waterline as spikes and walls up to ~450 m high.)
    float gn = gl * 2.0 * kShoreSdfMaxM / R_EARTH;
    vec2  sh = (gm / gl) * (-d);                                      // metres to the shore, toward the water
    vec2  su = uv + vec2(sh.x / (2.0 * PI * R_EARTH * cl), sh.y / (PI * R_EARTH));
    // Mip 0: a coarser mip averages a fjord's walls into its floor (Puyuhuapi: hS +300 m at mip 1).
    float hS = min(max(0.0, textureLod(elevTex, su, 0.0).r * kElevRange - kElevOffset - level), need);
    return mix(need, hS, smoothstep(0.25, 0.6, gn));
}
float smaxShore(float a, float b, float k) {
    float h = clamp(0.5 + 0.5 * (a - b) / k, 0.0, 1.0);
    return mix(b, a, h) + k * h * (1.0 - h);
}
float waterAdjustHeightSurge(float hDem, vec2 wm, float dOff, float surge, float dShift,
                             sampler2D elevTex, sampler2D specTex, vec2 uv, out bool water) {
#else
float waterAdjustHeight(float hDem, vec2 wm, float dOff, out bool water) {
#endif
    if (wm.g < 14.5 / 255.0) {                     // not baked: the old mask rule
        water = hDem < kWaterMaskMaxM && wm.r > 0.5;
        return water ? 0.0 : hDem;
    }
    float level = max(0.0, wm.g * kElevRange - kElevOffset);
    // Review 19: the sea's level (15/255) decodes to ~2e-5 m in float, not 0, so the open ocean was a "lake"
    // 23 microns above the sea sphere — taken as one wherever the march resolved it (a hard disc around the
    // nadir from 8 km, drawn without the sea's reflections). Levels come in DEM steps of ~35 m.
    level = level < 1.0 ? 0.0 : level;
    float d     = (wm.r - 0.5) * 2.0 * kShoreSdfMaxM + dOff;   // metres, > 0 in water
#ifndef SKY_LITE
    if (surge > 0.0 && level == 0.0) {
        level = surge * (1.0 - smoothstep(0.45 * kShoreSdfMaxM, 0.95 * kShoreSdfMaxM, d));
        d    += dShift;
    }
#endif
    water = d > 0.0;
    if (water) return level;
    float land = mix(max(hDem, level), hDem, smoothstep(0.0, kShoreBankM, -d));
    float cap  = level - kShoreSlope * d + 1.0e4 * smoothstep(kShoreRampM, 2.0 * kShoreRampM, -d);
#ifndef SKY_LITE
    // Only where the ramp would cut the land (the result is the same either side of that test: the smooth max
    // is >= the cap, and the land is the min there anyway).
    if (land > cap) {
        float keep = land;   // past kShoreCliffM the DEM stands as it is (the ramp's own release starts at 1.5 km)
        if (-d < kShoreCliffM) {
            float hS = shoreDemAbove(elevTex, specTex, uv, wm.r, d, level, max(land - level, 0.0));
            keep -= hS * (1.0 - smoothstep(0.0, kShoreCliffM, -d));
        }
        cap = smaxShore(cap, keep, 20.0);
    }
#endif
    return min(land, cap);
}
#ifndef SKY_LITE
float waterAdjustHeight(float hDem, vec2 wm, float dOff, sampler2D elevTex, sampler2D specTex, vec2 uv,
                        out bool water) {
    return waterAdjustHeightSurge(hDem, wm, dOff, 0.0, 0.0, elevTex, specTex, uv, water);
}

// Sheltered sea (2026-12-22): 1 = a harbour, a fjord, a sound .. 0 = an open coast and the open sea. d = metres offshore.
// The mean of the shore distance over ~30 km: 0.5 on a straight coast, under it where land closes round the water (New York
// 0.38-0.42, San Francisco 0.45, Vancouver 0.39, Milford 0.44; Nice 0.56, Big Sur 0.71).
#ifndef SHELTER_LOD    // (a phone's water map is half the size in the browser: the level as wide there)
#define SHELTER_LOD 2.5
#endif
float seaShelter(sampler2D specTex, vec2 uv, float d) {
    return (1.0 - smoothstep(0.45, 0.51, textureLod(specTex, uv, SHELTER_LOD).r)) * (1.0 - smoothstep(4000.0, 14000.0, d));
}
// Its breeze (sat_sky.frag gSeaBreeze) with the Sun at sine sunS: like a lake's, the wind drops at dusk; less than a lake's.
const float kShelterNight = 0.08;
float shelterBreeze(float shelter, float sunS, float seaState) {
    return mix(1.0, max(mix(kShelterNight, 1.0, smoothstep(-0.1, 0.2, sunS)), smoothstep(1.3, 2.2, seaState)), shelter);
}
#endif

// Where city lights may stand (2026-09-30, the user: lights should follow the terrain's contours, with
// altitudes and slopes they never reach). hLoc = the ground (DEM + water, tdDemAt's h0), dens01 = the
// night map's density there. A city fills its valley floor and lower slopes: its lights end at a CONTOUR
// a few hundred metres above the ~40 km mean ground (higher where the map is brighter, wobbled +-90 m so
// the edge is not one level), instead of the night map's 5-km blur spilling up every mountainside; and
// none above ~4.5 km. sat_sky.frag (the surface) and city_sprites.comp (the far points) share it.
float cityTerrainLimit(sampler2D elevTex, vec2 uv, float hLoc, float dens01) {
    float hM  = max(0.0, textureLod(elevTex, uv, 4.5).r * kElevRange - kElevOffset);
    float wob = 90.0 * sin(uv.x * 4100.0 + 1.3) * sin(uv.y * 2900.0 + 0.7);
    float thr = 150.0 + 330.0 * dens01 + wob;
    return (1.0 - smoothstep(thr, thr + 120.0, hLoc - hM)) * (1.0 - smoothstep(4200.0, 4900.0, hLoc));
}

float terrainHeightAtUV(sampler2D elevTex, sampler2D specTex, vec2 uv, float lod) {
    float h = max(0.0, textureLod(elevTex, uv, lod).r * kElevRange - kElevOffset);
    bool water;
#ifndef SKY_LITE
    return waterAdjustHeight(h, textureLod(specTex, uv, lod).rg, 0.0, elevTex, specTex, uv, water);
#else
    return waterAdjustHeight(h, textureLod(specTex, uv, lod).rg, 0.0, water);
#endif
}

float terrainHeightAtDir(sampler2D elevTex, sampler2D specTex, vec3 dirECEF) {
    return terrainHeightAtUV(elevTex, specTex, dirToUV(dirECEF), 0.0);
}

// ── Observer frame ────────────────────────────────────────────────────────────
// ENU basis in ECEF, built from the observer's ECEF up-direction. Identical construction in
// sat_sky.frag, cloud_march.comp and cloud_shadow.comp — the East axis is derived from the
// world Z axis, which is degenerate exactly at the poles and fine everywhere else.
void enuBasis(vec3 obsECEFDir, out vec3 enuX, out vec3 enuY, out vec3 enuZ) {
    enuZ = normalize(obsECEFDir);                         // Up
    enuX = normalize(cross(vec3(0.0, 0.0, 1.0), enuZ));   // East
    enuY = cross(enuZ, enuX);                             // North
}

// Observer height above sea level, resolved on the GPU.
//
// A single fetch at the observer's own lat/lon, maxed against the CPU's value (obsECEFDir.w =
// obsTerrainH + user altitude offset). Using the GPU value means the observer can never sink
// into terrain regardless of what the CPU computed, because this uses the exact same decode as
// the terrain march itself; taking the max preserves user-controlled altitude offsets.
//
// This MUST be the single definition. cloud_march.comp previously took a CPU-computed obsEffH
// via push constant while sat_sky.frag did this lookup, so the two disagreed on where the
// observer was — harmless while they only compared against themselves, but not once they share
// a depth buffer whose distances one produces and the other consumes.
float observerEffHeight(sampler2D elevTex, sampler2D specTex, vec4 obsECEFDir) {
    float groundH = terrainHeightAtDir(elevTex, specTex, normalize(obsECEFDir.xyz));
    return max(groundH, max(0.0, obsECEFDir.w));
}

// Observer position in the local ENU frame (+2 m eye height above ground).
vec3 observerPos(float obsEffH) {
    return vec3(0.0, 0.0, R_EARTH + obsEffH + 2.0);
}

#endif // SATLIGHTSIM_TERRAIN_GLSL
