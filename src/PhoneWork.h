// How long the program's other threads worked, by what for, since the last line of the log (SatelliteSim::phoneReport): a phone has a few
// quick cores, and what works beside the frame takes them, and the heat they may make, from it.
#pragma once
#include <atomic>
#include <chrono>

namespace phone
{
enum class Work { Tiles, Launches, Refraction, Weather, Clouds, Count };
inline constexpr const char *kWorkNames[(int)Work::Count] = {"tiles", "launches", "refraction", "weather", "clouds"};
inline std::atomic<int> gWorkUs[(int)Work::Count]{};
struct Working // in a thread's scope while it works
{
    Work w;
    int threads;
    std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
    explicit Working(Work what, int n = 1) : w(what), threads(n) {}
    ~Working() { gWorkUs[(int)w] += threads * (int)std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count(); }
    Working(const Working &) = delete;
};
} // namespace phone
