#pragma once
// Cinematic camera paths (review 17). A Cinematic is a list of SHOTS; a shot is a spline through camera
// keyframes (observer lat/lon/altitude, camera azimuth/elevation/FOV, optionally sim time) plus an optional
// settings patch applied at its first frame (a cut). The harness's `path` commands edit the current shot,
// the Cinematics window edits the same data, and both play and export it the same way
// (SatelliteSimCinematic.cpp). Saved as JSON under <user data>/cinematics/.
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

struct CineKey
{
    double t = 0.0;                                             // seconds into the shot
    double lat = 0.0, lon = 0.0, alt = 0.0, az = 0.0, el = 0.0, fov = 60.0;   // alt: m above sea level
    bool hasSim = false;
    double simT = 0.0;                                          // sim time, seconds since J2000
    double ox = 0.0, oy = 0.0, oz = 0.0;                        // a FOLLOW shot's camera offset from the satellite
                                                                // (m: along-track, cross-track, radial)
    // A follow key's view direction in the same frame (2026-10-03). Without it (older files) the camera is aimed
    // at the satellite; with it the framing is the one the key was taken with (follow mode's aim is free).
    bool hasView = false;
    double vx = 0.0, vy = 0.0, vz = 0.0;
    // The camera's up in the same frame (2026-12-21). With it the pose is the whole orientation: an azimuth and an
    // elevation lose the heading looking straight down, where a pull-out to the globe spun and shook. Without it
    // (older files) the camera is level.
    bool hasUp = false;
    double ux = 0.0, uy = 0.0, uz = 0.0;
    bool hasOffset = false;                                     // ox/oy/oz were taken while following (follow shots)
};

struct CineShot
{
    std::string name;
    std::vector<CineKey> keys;
    // Sim time when no key sets it: the time at the shot's start (simStartValid) advancing at simRate x real
    // time (0 = frozen). Keys with sim time override it (linear between them).
    bool simStartValid = false;
    double simStart = 0.0;
    double simRate = 1.0;
    double ease = 0.5;                                          // 0 = constant speed through the ends, 1 = the shot
                                                                // eases in and out (smoothstep of its time)
    nlohmann::json settings;                                    // null = leave the settings alone
    // The cloud map's drift (session state, like a snapshot's view): with the look, so a shot reloaded in another
    // session shows the same clouds. Stored with "Store look" / `cine shot look`.
    bool hasDrift = false;
    double driftOffset = 0.0, driftRate = 0.0;
    int followSat = -1;                                         // >= 0: ride with this satellite (roster index):
                                                                // keys move the camera in its frame (ox/oy/oz)
    double duration() const { return keys.empty() ? 0.0 : keys.back().t - keys.front().t; }
};

struct Cinematic
{
    std::string name = "untitled";
    std::vector<CineShot> shots;
    double fps = 30.0;
    double duration() const;
    // The shot and its local time at global time t (shots play back to back).
    int shotAt(double t, double &local) const;
};

// Cubic Hermite with Catmull-Rom tangents per channel (log altitude, log FOV, unwrapped azimuth); sim
// time linear between the keys that set it.
CineKey cineEval(const std::vector<CineKey> &keys, double t);

nlohmann::json cineToJson(const Cinematic &c);
bool cineFromJson(const nlohmann::json &j, Cinematic &c, std::string &err);
