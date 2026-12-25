#pragma once
// Frame profile: named, scoped wall-clock sections of the MAIN thread's frame, kept per frame so that a
// frame that hitches can say where its time went (2026-10-20, the "hangs at a high time rate" pass).
//
//   FPROF_SCOPE("kessler.sync");          // adds this scope's wall time to the section
//   fprof::beginFrame(nowSeconds);        // App::drawFrame, first thing: publishes the previous frame
//
// Sections are INCLUSIVE (a nested section is also inside its parent): read them as a tree by name.
// Calls from any thread other than the one that first called beginFrame are ignored, so a section
// inside code that also runs on a worker is harmless. A frame longer than the threshold (default 50 ms,
// env SATLIGHTSIM_HITCH_MS, 0 = off) is logged to satlight_log.txt with its largest sections and kept in a
// ring of the last 256 hitches; the last 4096 frames' wall times are kept for statistics (harness
// `hitches`). Cost: a steady_clock read per scope and a short linear search of the frame's sections.

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <string>
#include <thread>
#include <vector>
#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

namespace fprof
{
    // The clock, ms. In a browser each reading is a call out of the program (a steady_clock's goes through three layers), and
    // a frame made about 500 of them: a fifth of its own work on a phone, where the sections are off unless somebody reads them.
    inline bool quiet = false;
    inline double nowMs()
    {
        if (quiet)
            return 0.0;
#ifdef __EMSCRIPTEN__
        return emscripten_get_now();
#else
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
#endif
    }
    struct Entry
    {
        const char *name;
        float ms;
        int calls;
    };
    struct Frame
    {
        uint64_t index = 0;
        double wallMs = 0.0;
        double netMs = 0.0;  // wallMs less the harness's own work (section "harnessTick"): what a player's frame took
        double simT = 0.0;  // sim time (s since J2000) as tagged by the sim, for the log
        float timeScale = 0; // the sim's warp that frame
        std::vector<Entry> e;
    };
    struct State
    {
        std::thread::id mainId{};
        bool haveMain = false;
        std::vector<Entry> cur;
        double lastBegin = 0.0;
        uint64_t frame = 0;
        float thresholdMs = 50.0f;
        double curSimT = 0.0;
        float curScale = 0.0f;
        std::deque<Frame> hitches; // the last 256 frames over the threshold
        std::deque<float> walls;   // the last 4096 frames' wall times
        uint64_t logged = 0;
        uint64_t warmupFrames = 1; // the very first frame is not reported (its interval includes init)
        // Every frame since the last look at it, summed (off until somebody looks: a phone's report, every 10 s).
        struct Window
        {
            bool on = false;
            std::vector<float> walls;
            std::vector<Entry> sum;
            Frame worst;
        } win;
    };
    inline State &st()
    {
        static State s;
        return s;
    }
    inline bool onMain()
    {
        State &s = st();
        return s.haveMain && std::this_thread::get_id() == s.mainId;
    }
    inline void add(const char *name, float ms)
    {
        if (quiet || !onMain())
            return;
        State &s = st();
        for (Entry &e : s.cur)
            if (e.name == name || std::strcmp(e.name, name) == 0)
            {
                e.ms += ms;
                ++e.calls;
                return;
            }
        s.cur.push_back({name, ms, 1});
    }
    inline void tag(double simT, float timeScale)
    {
        st().curSimT = simT;
        st().curScale = timeScale;
    }
    // Splits: fprof::mark("x") adds the time since the previous mark (or markReset) to section x (2026-10-21).
    inline double markT = 0.0;
    inline void markReset() { markT = nowMs(); }
    inline void mark(const char *name)
    {
        const double now = nowMs();
        add(name, (float)(now - markT));
        markT = now;
    }
    struct Scope
    {
        const char *name;
        double t0;
        explicit Scope(const char *n) : name(n), t0(nowMs()) {}
        // Ends the section early (a function's stretch without a block of its own); the destructor then adds nothing.
        void end()
        {
            if (name && t0 > 0.0) // (0: begun while quiet)
                add(name, (float)(nowMs() - t0));
            name = nullptr;
        }
        ~Scope() { end(); }
        Scope(const Scope &) = delete;
        Scope &operator=(const Scope &) = delete;
    };
    // Sorted copy of a frame's sections, largest first.
    inline std::vector<Entry> sorted(const std::vector<Entry> &e)
    {
        std::vector<Entry> v = e;
        std::sort(v.begin(), v.end(), [](const Entry &a, const Entry &b) { return a.ms > b.ms; });
        return v;
    }
    // Returns true (and fills `out`) when the frame just finished was a hitch to log.
    inline bool beginFrame(double nowS, Frame *out)
    {
        State &s = st();
        if (!s.haveMain)
        {
            s.mainId = std::this_thread::get_id();
            s.haveMain = true;
            if (const char *ev = std::getenv("SATLIGHTSIM_HITCH_MS"))
                s.thresholdMs = (float)std::atof(ev);
        }
        bool hitch = false;
        if (s.lastBegin > 0.0)
        {
            Frame f;
            f.index = s.frame;
            f.wallMs = (nowS - s.lastBegin) * 1000.0;
            f.simT = s.curSimT;
            f.timeScale = s.curScale;
            // (2026-10-21) The frame's time outside every top-level "app.*" section (App's own phases are siblings):
            // a hitch that sums to far less than its wall time was spent somewhere nothing is scoped yet.
            {
                double app = 0.0;
                for (const Entry &e : s.cur)
                    if (std::strncmp(e.name, "app.", 4) == 0)
                        app += e.ms;
                const double other = f.wallMs - app;
                if (other > 0.0)
                    s.cur.push_back({"app.other", (float)other, 1});
            }
            // (2026-10-21) Statistics and the hitch test use the frame less the harness's own work (harnessTick: every
            // command's result line is written with an fsync, ~10-15 ms each on a busy disk, so a ladder step's
            // `time scale; time play; hitches clear` frame read 50-60 ms that no player ever pays).
            f.netMs = f.wallMs;
            for (const Entry &e : s.cur)
                if (std::strcmp(e.name, "harnessTick") == 0)
                    f.netMs = std::max(0.0, f.wallMs - e.ms);
            s.walls.push_back((float)f.netMs);
            if (s.win.on)
            {
                s.win.walls.push_back((float)f.netMs);
                for (const Entry &e : s.cur)
                {
                    auto it = std::find_if(s.win.sum.begin(), s.win.sum.end(), [&](const Entry &w) { return w.name == e.name; });
                    if (it == s.win.sum.end())
                        s.win.sum.push_back(e);
                    else
                        it->ms += e.ms, it->calls += e.calls;
                }
                if (f.netMs > s.win.worst.netMs)
                    s.win.worst = f, s.win.worst.e = sorted(s.cur);
            }
            if (s.walls.size() > 4096)
                s.walls.pop_front();
            if (s.thresholdMs > 0.0f && f.netMs > s.thresholdMs && s.frame >= s.warmupFrames)
            {
                f.e = sorted(s.cur);
                s.hitches.push_back(f);
                if (s.hitches.size() > 256)
                    s.hitches.pop_front();
                if (out)
                    *out = f;
                hitch = true;
            }
        }
        s.cur.clear();
        s.lastBegin = nowS;
        ++s.frame;
        return hitch;
    }
    // "wall 123.4 ms (frame 812, x3600): kessler.sync 80.1, launch.window 20.3, ..."
    inline std::string describe(const Frame &f, int top = 10)
    {
        char buf[256];
        if (f.netMs < f.wallMs - 0.05)
            std::snprintf(buf, sizeof(buf), "wall %.1f ms, %.1f without the harness (frame %llu, warp x%g, sim t %.0f):",
                          f.wallMs, f.netMs, (unsigned long long)f.index, (double)f.timeScale, f.simT);
        else
            std::snprintf(buf, sizeof(buf), "wall %.1f ms (frame %llu, warp x%g, sim t %.0f):", f.wallMs,
                          (unsigned long long)f.index, (double)f.timeScale, f.simT);
        std::string out = buf;
        int n = 0;
        for (const Entry &e : f.e)
        {
            if (n++ >= top || e.ms < 0.5f)
                break;
            std::snprintf(buf, sizeof(buf), " %s %.1f%s", e.name, e.ms, n < top ? "," : "");
            out += buf;
        }
        return out;
    }
}

#define FPROF_CAT2(a, b) a##b
#define FPROF_CAT(a, b) FPROF_CAT2(a, b)
#define FPROF_SCOPE(name) ::fprof::Scope FPROF_CAT(fprofScope_, __LINE__)(name)
