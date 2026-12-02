#pragma once
// SatLobeMap.h — the lobe explorer's brightness map (2026-12-01, .plans/LOBE_EXPLORER_PLAN.md): how bright one
// satellite looks from every direction around it, for its Sun, earthshine and pose at one instant, split by lobe.
//
// Everything is in the satellite's ROOT BODY FRAME (group 0's rest frame, posed by its attitude law): the bus's
// faces stay put on the map while the Sun, the Earth and the observer move over it. The map does not depend on the
// observer at all (they are a dot on it), only on the Sun's direction, the joints, the earthshine and the toggles.
//
// The scene comes from satPhotGeometry(), the first half of evalSatPhotometry(), and each lobe is evaluated with the
// same functions as evalSatLobesPosed() / evalSatLobesEarthPosed(), so the map at the observer's direction IS the
// selection panel's magnitude (satLobeMapEval vs evalSatPhotometry; the harness `lobex` reports the difference).
//
// Grid: equirectangular, row 0 at the top. Latitude is measured toward body -Z (lat = asin(-z): -Z is zenith for
// a nadir-pointing bus, body +Z = nadir), longitude from +X (0, the map's centre) toward +Y (to the right).
#include "SatModel.h"
#include "SatPhotometry.h"

#include <glm/glm.hpp>
#include <vector>

struct SatLobeMapScene
{
    bool ok = false;           // false: no model, or a ground-site type without its aim
    int nLobes = 0;
    std::vector<GpuSatLobe> lobes;
    std::vector<glm::dvec3> nBody; // each lobe's posed normal, body frame
    std::vector<double> weight;    // presence (unfolding, build date) x the type's area scale; 0 = absent
    glm::dmat3 R0{1.0};            // body -> world (ECI)
    glm::dvec3 sunBody{1.0, 0.0, 0.0}, nadirBody{0.0, 0.0, 1.0}, obsBody{0.0, 0.0, 1.0}, velBody{1.0, 0.0, 0.0};
    double litFactor = 1.0;        // the Earth's shadow on the Sun (1 = full sunlight)
    SatEarthLight earth;           // earthshine, body frame
    double rangeM = 0.0;           // to the observer
    double earthAngRadius = 0.0;   // the Earth's angular radius seen from the satellite (rad)
    bool useSun = true, useEarth = true;
};

// The scene of satellite `orbit` at time t (inputs as evalSatPhotometry's).
SatLobeMapScene satLobeMapScene(const std::vector<AttitudeGroup> &groups, const std::vector<GpuSatLobe> &lobes,
                                const SatOrbitElems &orbit, double tJ2000, const SatPhotInputs &in);

// Each lobe's intensity toward body-frame direction o (unit), per unit solar irradiance (m^2/sr), into perLobe
// (nLobes values; sun and earthshine as the scene's toggles). Returns their sum.
double satLobeMapEval(const SatLobeMapScene &s, const glm::dvec3 &o, double *perLobe, double *sunPart = nullptr,
                      double *earthPart = nullptr);

struct SatLobeMapGrid
{
    int nLat = 0, nLon = 0, nLobes = 0;
    std::vector<float> I;     // [lobe * nLat * nLon + row * nLon + col]
    std::vector<float> total; // [row * nLon + col]
    std::vector<int16_t> top; // brightest lobe per cell (-1: dark)
    double computeMs = 0.0;
};
// Fills `out` (threads <= 0: the hardware's share). Pure: safe on a worker thread with its own scene copy.
void satLobeMapCompute(const SatLobeMapScene &s, int nLat, int nLon, SatLobeMapGrid &out, int threads = 0);

// Cell centre (row, col may be fractional) -> body direction; and a body direction -> (u, v) in [0, 1] (u right,
// v down), the map's texture coordinates.
glm::dvec3 satLobeMapDir(double u, double v);
glm::dvec2 satLobeMapUV(const glm::dvec3 &dBody);

// The standard magnitude (at 1000 km) of an intensity per unit solar irradiance; +inf when dark.
double satLobeMapMag1000(double intensity);

// What each lobe of `m` baked at `budget` is made of: "<material>: <component>[, <component>] [+n]", " (haze)" on a
// hazy material's second lobe. Re-bakes the model (deterministic: the same lobes as the type's, which may have come
// from the bake cache without their triangles); empty if the count does not match `nLobes`. A few ms; cache it.
std::vector<std::string> satLobeLabels(const SatModel &m, int budget, size_t nLobes);
