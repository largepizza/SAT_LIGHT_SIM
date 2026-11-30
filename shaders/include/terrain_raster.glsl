#ifndef SATLIGHTSIM_TERRAIN_RASTER_GLSL
#define SATLIGHTSIM_TERRAIN_RASTER_GLSL
// ── The rasterized terrain depth (render backend phase 3) ───────────────────────────────────────────────────────────
// Shared by terrain_raster.vert (which writes the depth) and scene_depth.comp -DSD_RASTER (which reads it).
// docs/subsystems/terrain.md "The rasterized terrain depth".
//
// The projection is reverse-Z with the far plane at infinity: depth = kTrNearM / (distance along the view axis),
// cleared to 0 (nothing), compare GREATER. A D32 float then holds a relative precision of ~6e-8 at every range, from
// the ground under a 2-m eye to the limb 3600 km away, with no far plane to choose.
const float kTrNearM = 0.05;

// The mesh: a polar grid round the observer's nadir. kTrAzCols columns of azimuth, drawn as instanced sectors of
// kTrSectorCols columns (instance = sector, so the CPU draws only the sectors the frustum holds); the rings' radii are
// a sinh(c k), so a ring's spacing is c x the distance from an eye a metres above the ground.
const int kTrAzCols     = 512;
const int kTrSectorCols = 16;

// The distance (m) along a pixel's view ray for a stored depth d > 0. camDir = the pixel's ray in camera space with
// z = -1 (sat_sky.vert's / scene_depth.comp's).
float trDistance(float d, vec3 camDir) { return kTrNearM / d * length(camDir); }

#endif // SATLIGHTSIM_TERRAIN_RASTER_GLSL
