#pragma once
// The cars on the real streets (SatelliteSimCars.cpp; docs/subsystems/terrain.md "Cars"): what the streets' decoder keeps of a near tile's
// roads, joined into runs a car can drive.
#include <cstdint>
#include <functional>
#include <vector>

namespace cars
{
struct Pt { float x, y, s, under; };  // of the tile (0 .. 1), metres along the run, 1 = in a tunnel
struct Line { const float *xy; int n, cls, way, ramp; bool under; };   // way 1 / -1: one way, along it or against it
struct Path
{
    uint32_t first = 0, n = 0, seed = 0;
    uint8_t cls = 0, oneWay = 0, ramp = 0, open = 0;       // open: bit 0 / 1, its start / end is cut by the tile's edge and goes on in the next tile
    float len = 0.0f, town = 0.0f;                         // m; 0 .. 1: how much of a town is round it
    float x0, y0, x1, y1;
};
struct Tile
{
    std::vector<Pt> pt;
    std::vector<Path> path;
    bool left = false;               // they drive on the left here
    size_t bytes() const { return pt.capacity() * sizeof(Pt) + path.capacity() * sizeof(Path); }
};
constexpr int kClasses = 6;          // motorway, trunk, primary, secondary, tertiary, minor (kRoads' first)
// tileM = the tile's side (m).
void build(Tile &out, const std::vector<Line> &lines, float tileM, int tx, int ty, const std::function<float(float, float)> &town);
void at(const Pt *pt, uint32_t n, float S, float &x, float &y, float &dx, float &dy, float &under);
bool leftHand(double latDeg, double lonDeg);
}
