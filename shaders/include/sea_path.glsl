#ifndef SATLIGHTSIM_SEA_PATH_GLSL
#define SATLIGHTSIM_SEA_PATH_GLSL
// A lamp's path of light on water (water_points.comp lists them, sea_lamps.vert / .frag draw them): docs/subsystems/terrain.md
// "Lights on water".
struct SeaPath {
    vec4 P;    // the lamp from the eye (m, ENU), w its magnitude
    vec4 b;    // x the eye's height over that water (m), y the waves' slope (sd on an axis), z how many of them the path reaches,
               // w its colour (packUnorm4x8's bits; alpha: the ripples a calm lake is given, sd / 0.1)
};
const uint kSeaPaths = 16384u;      // the list's length (== SatelliteSim::kMaxSeaPaths)
const int  kPathSteps = 12;         // the drawn strip's pieces
#endif
