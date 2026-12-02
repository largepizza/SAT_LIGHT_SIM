#pragma once
// SatLobeMap.h — the lobe explorer's brightness map (2026-12-01, .plans/LOBE_EXPLORER_PLAN.md): how bright one
// satellite looks from every direction around it, for its Sun, earthshine and pose at one instant, split by lobe.
//
// Everything is in the satellite's ROOT BODY FRAME (group 0's rest frame, posed by its attitude law): the bus's
// faces stay put on the map while the Sun, the Earth and the observer move over it. The map does not depend on the
// observer at all (they are a dot on it), only on the Sun's direction, the joints, the earthshine and the toggles.
//
// The scene comes from satPhotGeometry(), the first half of evalSatPhotometry(), and each lobe is evaluated with the
// same functions as evalSatLobesPosed() / evalSatLobesEarthPosed() (part occlusion: satLobeVisibility, or its
// posed form for the grid), so the map at the observer's direction IS the selection panel's magnitude
// (satLobeMapEval vs evalSatPhotometry; the harness `lobex` reports the difference).
//
// Grid: equirectangular, row 0 at the top. Latitude is measured toward body -Z (lat = asin(-z): -Z is zenith for
// a nadir-pointing bus, body +Z = nadir), longitude from +X (0, the map's centre) toward +Y (to the right).
#include "SatModel.h"
#include "SatPhotometry.h"

#include <glm/glm.hpp>
#include <memory>
#include <string>
#include <vector>

struct SatLobeMapScene
{
    bool ok = false;           // false: no model, or a ground-site type without its aim
    int nLobes = 0;
    std::vector<GpuSatLobe> lobes;
    std::vector<glm::dvec3> nBody; // each lobe's posed normal, body frame
    std::vector<double> weight;    // presence (unfolding, build date) x the type's area scale; 0 = absent
    std::vector<GroupPose> poses;  // every attitude group, posed (world = ECI), for part occlusion
    glm::dmat3 R0{1.0};            // body -> world (ECI)
    glm::dvec3 sunBody{1.0, 0.0, 0.0}, nadirBody{0.0, 0.0, 1.0}, obsBody{0.0, 0.0, 1.0}, velBody{1.0, 0.0, 0.0};
    glm::dvec3 satEci{0.0};        // the satellite (m)
    glm::dvec3 sunEci{1.0, 0.0, 0.0};
    double litFactor = 1.0;        // the Earth's shadow on the Sun (1 = full sunlight)
    SatEarthLight earth;           // earthshine, body frame
    SatEarthLight earthWorld;      // the same, world frame (its direction is the occlusion's earthshine ray)
    double rangeM = 0.0;           // to the observer
    double earthAngRadius = 0.0;   // the Earth's angular radius seen from the satellite (rad)
    bool useSun = true, useEarth = true;
    // Part occlusion (the type's SatOcclusion, shared, never copied per frame); used when useOcc.
    std::shared_ptr<const SatOcclusion> occ;
    bool useOcc = false;
};

// The scene of satellite `orbit` at time t (inputs as evalSatPhotometry's).
SatLobeMapScene satLobeMapScene(const std::vector<AttitudeGroup> &groups, const std::vector<GpuSatLobe> &lobes,
                                const SatOrbitElems &orbit, double tJ2000, const SatPhotInputs &in);

// Each lobe's intensity toward body-frame direction o (unit), per unit solar irradiance (m^2/sr), into perLobe
// (nLobes values; sun and earthshine as the scene's toggles, part occlusion when useOcc: exact, satLobeVisibility).
// Returns their sum.
double satLobeMapEval(const SatLobeMapScene &s, const glm::dvec3 &o, double *perLobe, double *sunPart = nullptr,
                      double *earthPart = nullptr);

struct SatLobeMapGrid
{
    int nLat = 0, nLon = 0, nLobes = 0;
    std::vector<float> I;          // [lobe * nLat * nLon + row * nLon + col] (part occlusion applied when on)
    std::vector<float> total;      // [row * nLon + col]
    std::vector<float> totalNoOcc; // the same without part occlusion (only when the scene's useOcc)
    std::vector<int16_t> top;      // brightest lobe per cell (-1: dark)
    int occStepDeg = 0;            // the occlusion grid's cell (degrees; 1 = every cell), 0 = no occlusion
    double computeMs = 0.0;
};
// Fills `out` (threads <= 0: the hardware's share). Pure: safe on a worker thread with its own scene copy. With
// occlusion, the visibility is computed on a grid of occStepDeg chosen so the ray tests stay near a fixed budget
// (1 degree for a simple model, coarser for a station) and interpolated onto the 1-degree light grid.
void satLobeMapCompute(const SatLobeMapScene &s, int nLat, int nLon, SatLobeMapGrid &out, int threads = 0);

// Cell centre (row, col may be fractional) -> body direction; and a body direction -> (u, v) in [0, 1] (u right,
// v down), the map's texture coordinates.
glm::dvec3 satLobeMapDir(double u, double v);
glm::dvec2 satLobeMapUV(const glm::dvec3 &dBody);

// The standard magnitude (at 1000 km) of an intensity per unit solar irradiance; +inf when dark.
double satLobeMapMag1000(double intensity);

// Is the ground point seen along body direction d (from the satellite) in darkness, the Sun below `sunElDeg`
// there? False when d misses the Earth.
bool satLobeMapGroundDark(const SatLobeMapScene &s, const glm::dvec3 &dBody, double sunElDeg = -6.0);

// What each lobe of `m` baked at `budget` is made of, and the colour-by-lobe table for the 3D view. Re-bakes the model
// (deterministic: the same lobes as the type's, which may have come from the bake cache without their triangles);
// empty if the count does not match `nLobes`. A few ms; cache it per type.
//   labels: "<material>: <component>[, <component>] [+n]", " (haze)" on a hazy material's second lobe.
//   tint:   SatMeshRenderer::setLobeTint's layout: `components` headers (x = first entry, y = count), then entries
//           (xyz = the lobe's area-weighted rest-pose normal on that component, w = the lobe; haze lobes left out).
struct SatLobeInfo
{
    std::vector<std::string> labels;
    std::vector<glm::vec4> tint;
    int components = 0;
};
SatLobeInfo satLobeInfo(const SatModel &m, int budget, size_t nLobes);
