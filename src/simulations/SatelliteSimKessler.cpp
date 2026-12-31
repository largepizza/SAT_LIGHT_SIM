// Kessler syndrome, the sim side: "The Sun's Fury" (branch kessler, 2026-10-16; plan .plans/KESSLER_PLAN.md).
//
// kessler::World (Kessler.cpp) holds the deterministic history — the storm's scripted deaths, the dead
// formation members' bumps, the player's breakups and the engine's collisions — and runs on a worker
// thread. This file builds it from the roster, mirrors what it produces (pool records, end seconds,
// events) on the main thread, uploads that to kesslerBuf for sat_orbit.comp, and keeps an event cache
// so a later launch replays instead of re-simulating.
#include "../FrameProfile.h"
#include "SatelliteSim.h"
#include "../Log.h"
#include "../Paths.h"
#include "../Phone.h"
#include "../VulkanContext.h"
#include "../UIRenderer.h"
#include "UIPalette.h"
#include "clay.h"

#include <deque>
#include <condition_variable>
#include <nlohmann/json.hpp>

#include <cstring>
#include <filesystem>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <psapi.h>
#endif
#include <fstream>
#include <cstdio>
#ifndef _WIN32
#include <sys/types.h>
#endif

namespace
{
// A 64-bit fseek on every platform (_fseeki64 is MSVC-only; GCC / Clang have fseeko with a 64-bit off_t).
inline int kesslerSeek64(FILE *f, long long off, int whence)
{
#ifdef _WIN32
    return _fseeki64(f, off, whence);
#else
    return fseeko(f, (off_t)off, whence);
#endif
}

// 2041-05-28 09:30 UTC the flare, 2041-05-29 03:00 UTC the CME's arrival (17.5 h: Carrington's transit). The great
// sunspot group was on the disc at the total solar eclipse of 2041-04-30 (11:52 UTC, Africa); the arrival is 28.6 days
// = one solar rotation after it, and half an hour after the Great Comet's closest approach to the Earth (Comets.cpp
// makeGreat, 02:30 UTC: the meteor storm's peak, ZHR still ~6600 at the arrival). Until 2026-12-10 the story ran four years
// earlier (flare 2037-07-14, arrival 2037-07-15, two days after the 2037-07-13 eclipse).
constexpr double kFuryFlareT = 1306618200.0;
constexpr double kFuryArriveT = 1306681200.0;
constexpr double kFuryPeakKp = 11.0;
constexpr uint64_t kStormSeed = 0x5EEDF0221ull;
// (2026-11-24, issue_20261124_194453) The share of the sun-reflecting mirrors (Reflect Orbital's 55-m, 500-kg film
// sails at 500 km) the Sun's Fury takes out of control. Drag torque: the storm lifts the density at 500 km ~8x
// (stormDensityGain 7) to ~4e-12 kg/m^3; at 7.6 km/s that is q ~1e-4 Pa on up to ~2800 m^2 of film, ~0.3 N, and a
// centre-of-pressure offset of ~1 m (sag, asymmetric unfolding, the canted face aimed at a site) gives ~0.3 N m: a
// small satellite's wheels (~1-5 N m s) saturate in seconds to minutes on a face-on pass, and the magnetorquers
// that would dump the momentum fight a field disturbed by hundreds of nT. A face-on sail cannot ride that out: only
// a mirror that is already feathered edge-on to the flow (a few percent of the drag torque), or in the Earth's shadow
// and safed, when the surge arrives keeps control through the ~13-h main phase: taken as one in twenty (2026-11-25,
// the user: 95%; it was 0.8). The hash draw (stormSeedEvents channel 11) is a threshold, so the 95% lost include
// every mirror the 80% lost. Lost = dead to the engine (passive, tumbling, no avoidance); drag then brings the sail
// down (cdAm ~3 m^2/kg: weeks, not years).
constexpr double kFuryMirrorLossP = 0.95;
constexpr uint32_t kCacheMagic = 0x4B534C52u; // "RLSK"
constexpr uint32_t kCacheVersion = 23; // (23: clusters drift, dissolve, cascade and cross by their members' own orbits, operators close ranks and spread, issue_20261229_212049, 2026-12-30; 22: the Sun's Fury takes kFuryMirrorLossP of the sun-reflecting mirrors out of control, issue_20261124_194453, 2026-11-24; 21: a ballistic piece (perigee <= 120 km) dies where its arc reaches 100 km, not at the breakup, issue_20261104_015233, 2026-11-04; 20: momentum kept exactly: a catastrophic pair collision's records and small population shifted to the centre-of-mass velocity, its dust at that velocity, 2026-11-03; 19: a catastrophic pair collision's fragments keep a share of their parent's velocity relative to the centre of mass (beta = 1 - 0.8 u^1.5), 2026-10-30; 18: a catastrophic pair collision's fragments move toward the centre-of-mass velocity, 2026-10-29; 17: an engine pair collision's projectile placed on the target at the spread event time, 2026-10-24; 16: the 2020 benchmark shells left out of the deployment era by default, 2026-10-21; 15: the deployment era: roster born / gone seconds, 2026-10-20; 14: the GEO belt joins the roster, 2026-10-20; 13: an explosion's fragment count scales with a parent over 2 t) bump whenever the world's logic changes (4: round 2, large pieces + grid;
                                       // 12: steps on a fixed grid, seeded by their index; a step's events ordered)

uint64_t fnv(uint64_t h, const void *p, size_t n)
{
    const unsigned char *b = static_cast<const unsigned char *>(p);
    for (size_t i = 0; i < n; ++i)
        h = (h ^ b[i]) * 1099511628211ull;
    return h;
}
template <class T> uint64_t fnvv(uint64_t h, const T &v) { return fnv(h, &v, sizeof(T)); }

// Masses (kg) for the shipped models when a type gives no "mass_kg": published or estimated.
double defaultMassKg(const std::string &model, const std::string &name)
{
    static const struct
    {
        const char *id;
        double kg;
    } kM[] = {{"starlink_v1_5", 306},   {"starlink_v2_mini", 800},    {"starlink_v3", 1900},
              {"starlink_v2_mini_dtc", 970}, {"oneweb", 150},       {"amazon_leo", 600},
              {"guowang", 800},         {"iss", 420000},             {"tiangong", 100000},
              {"haven1", 14000},        {"haven2", 60000},           {"axiom_station", 60000},
              {"orbital_reef", 100000}, {"ross", 50000},             {"bharatiya_station", 52000},
              {"starlab", 90000},       {"starship_depot", 200000},  {"spacex_ai_sat", 3000},
              {"reflect_orbital", 500}, {"debris_fragment", 1},      {"hubble", 11110},
              {"starlink_v1_0", 260},   {"starlink_visorsat", 260}};
    for (const auto &m : kM)
        if (model == m.id)
            return m.kg;
    if (name.find("Debris") != std::string::npos)
        return 1.0;
    return 300.0;
}
} // namespace

// The process's working set (the benchmark's memory figure).
static double kesslerWorkingSetMB()
{
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS pmc{};
    if (K32GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc)))
        return (double)pmc.WorkingSetSize / (1024.0 * 1024.0);
#endif
    return 0.0;
}

// ── Snapshots (2026-10-29, workstream A) ────────────────────────────────────────────────────────────
// A jump far ahead replays the cascade from its start (the prebake's events, every breakup applied again: ~30 s to the
// supernova's day 170, minutes for dates years out), and so does going back past the mirror's 7 days of slot history.
// For the default history (no player breakups, the world starting at the CME: a pure function of the settings, keyed by
// the world hash like the event cache) the worker therefore keeps, in the user cache:
//  - the STREAM ARCHIVE, suns_fury_<hash>.streams: every small-fragment re-entry stream in the order the world made
//    them (24 B each, appended at publish). The world does not keep them (the mirror does, near the shown time), and a
//    restored mirror needs those made before its snapshot whose windows are still to come.
//  - WORLD SNAPSHOTS, suns_fury_<hash>_dNNNNN.snap: the world's whole state at a frontier on a 30-day grid (World::
//    saveState: pool, generations, free list, roster seconds, grid, death buckets, the compact event log), with the
//    archive's stream count then. Written while the player waits for a catch-up (time held at the frontier), at the last
//    30-day mark at least 8 days before the player's time, never within 60 days of another; at most kMaxSnaps a hash
//    (the least recently used goes). ~1.2-1.6 GB each (the pool's 5M slots are ~0.5 GB of it).
// A jump to a time past a snapshot (by more than kSnapJumpS beyond the mirrored frontier), and a replay after going back,
// restart the world from the latest snapshot at or before the player's time: its state is read whole, the mirror rebuilt
// from it (kesslerRestartInstall), and the worker replays only from there. Same history: the fingerprint is the same.
namespace
{
constexpr uint32_t kSnapMagic = 0x4E534B53u; // "SKSN"
#ifdef __EMSCRIPTEN__
constexpr bool kSnapsKept = false; // (343 MB at day 60: a page would put them into the visitor's browser storage and read them back at every start)
#else
constexpr bool kSnapsKept = true;
#endif
constexpr uint32_t kSnapVersion = 1;
constexpr uint32_t kArchMagic = 0x52414B53u; // "SKAR"
constexpr uint32_t kArchVersion = 1;
constexpr double kSnapGridS = 30.0 * 86400.0;
constexpr double kSnapMinGapS = 60.0 * 86400.0;
constexpr double kSnapJumpS = 30.0 * 86400.0;
constexpr size_t kMaxSnaps = 4;
constexpr size_t kArchHead = 16; // magic, version, hash

std::filesystem::path snapFileName(const std::filesystem::path &dir, uint64_t hash, double frontier, double epoch)
{
    char b[96];
    snprintf(b, sizeof(b), "suns_fury_%016llx_d%05lld.snap", (unsigned long long)hash,
             (long long)std::llround((frontier - epoch) / 86400.0));
    return dir / b;
}
std::filesystem::path archFileName(const std::filesystem::path &dir, uint64_t hash)
{
    char b[96];
    snprintf(b, sizeof(b), "suns_fury_%016llx.streams", (unsigned long long)hash);
    return dir / b;
}
struct SnapHead
{
    std::filesystem::path path;
    double frontier = 0.0;
    uint64_t streams = 0, pendingNext = 0;
};
bool readSnapHead(const std::filesystem::path &p, uint64_t hash, SnapHead &out)
{
    std::FILE *f = std::fopen(p.string().c_str(), "rb");
    if (!f)
        return false;
    uint32_t magic = 0, ver = 0;
    uint64_t h = 0;
    bool ok = std::fread(&magic, 4, 1, f) == 1 && std::fread(&ver, 4, 1, f) == 1 && std::fread(&h, 8, 1, f) == 1 &&
              std::fread(&out.frontier, 8, 1, f) == 1 && std::fread(&out.streams, 8, 1, f) == 1 &&
              std::fread(&out.pendingNext, 8, 1, f) == 1;
    std::fclose(f);
    out.path = p;
    return ok && magic == kSnapMagic && ver == kSnapVersion && h == hash;
}
std::vector<SnapHead> listSnaps(const std::filesystem::path &dir, uint64_t hash)
{
    std::vector<SnapHead> v;
    std::error_code ec;
    char pre[48];
    snprintf(pre, sizeof(pre), "suns_fury_%016llx_d", (unsigned long long)hash);
    for (const auto &de : std::filesystem::directory_iterator(dir, ec))
    {
        const std::string fn = de.path().filename().string();
        if (de.path().extension() != ".snap" || fn.rfind(pre, 0) != 0)
            continue;
        SnapHead h;
        if (readSnapHead(de.path(), hash, h))
            v.push_back(h);
    }
    std::sort(v.begin(), v.end(), [](const SnapHead &a, const SnapHead &b) { return a.frontier < b.frontier; });
    return v;
}
uint64_t archCountOf(const std::filesystem::path &p, uint64_t hash)
{
    std::error_code ec;
    const uintmax_t sz = std::filesystem::file_size(p, ec);
    if (ec || sz < kArchHead)
        return 0;
    std::FILE *f = std::fopen(p.string().c_str(), "rb");
    if (!f)
        return 0;
    uint32_t magic = 0, ver = 0;
    uint64_t h = 0;
    const bool ok = std::fread(&magic, 4, 1, f) == 1 && std::fread(&ver, 4, 1, f) == 1 && std::fread(&h, 8, 1, f) == 1;
    std::fclose(f);
    if (!ok || magic != kArchMagic || ver != kArchVersion || h != hash)
        return 0;
    return (uint64_t)((sz - kArchHead) / sizeof(kessler::SmallStream));
}
} // namespace

// ── The worker ───────────────────────────────────────────────────────────────────────────────────
static bool readCachePak(const std::filesystem::path &p, kessler::EngineEventReader &reader, std::string &why);
struct SatelliteSim::KesslerWorker
{
    kessler::World w;
    std::vector<kessler::Event> pending; // seeds + user + cached engine events, by time
    size_t pendingNext = 0;
    double replayUntil = 0.0; // engine sampling resumes here (the cache's frontier)
    double tEnd = 0.0;
    std::atomic<double> wantUntil{0.0}; // lazy: simulate only this far (the main thread moves it with sim time)
    std::atomic<double> simNow{0.0};    // the player's sim time: checkpoints are kept from just before it (rollback)
    std::atomic<bool> userWaiting{false}; // time is held at the frontier (the banner): the engine takes every core
    std::thread th;
    std::mutex mx;
    std::condition_variable cv; // (2026-10-21) wakes an idle worker to stop (a 30-ms sleep cost a breakup ~50 ms)
    bool stop = false;
    std::atomic<bool> done{false};
    // The outbox (under mx): what the main thread has not taken yet.
    size_t pubEvents = 0;
    // Pool changes in order: a record placed in a slot (with its generation) or a record's death changed.
    struct OutPoolChange
    {
        uint32_t slot, gen;
        int32_t deathSec;
        uint8_t isRecord;
        kessler::PoolRec rec;
    };
    std::vector<OutPoolChange> outPool;
    size_t outEventsEnd = 0; // the world's event count at the last publish (the main thread's view reads up to it)
    int32_t outPrunedUntil = INT32_MIN; // generations dropped at publish (pruneOldGenerations): no history before this
    std::atomic<size_t> syncBacklog{0};
    uint64_t droppedTotal = 0; // pool changes dropped at publish (harness `kessler mem`) // pool changes the main thread has taken and not mirrored yet (backpressure)
    std::vector<kessler::SmallStream> outStreams;
    struct RosterChange
    {
        uint32_t sat;
        int32_t dead, end, decay;
        kessler::RosterLaw law;
    };
    std::vector<RosterChange> outRoster;
    double outFrontier = 0.0;
    // The main thread's queue of what it took from the outbox and has not mirrored yet (main thread only, no lock):
    // worked through within a time budget a frame (kesslerSyncProcess, 2026-10-20).
    struct SyncBatch
    {
        std::vector<OutPoolChange> pool;
        size_t next = 0;
        size_t evEnd = 0; // the events up to here (the world's own storage)
        int32_t prunedUntil = INT32_MIN;
        std::vector<kessler::SmallStream> st;
        std::vector<RosterChange> rd;
        double frontier = 0.0;
        // (2026-10-21) The rest of a batch is also taken within the budget, where it stopped: roster changes, events,
        // small-fragment streams (at 1 yr/s a batch held hundreds of thousands of each: 6-14 ms in one go).
        size_t rdNext = 0, stNext = 0;
    };
    std::deque<SyncBatch> syncQ;
    double syncQFrontier = 0.0;
    size_t syncQEvEnd = 0;

    // (2026-10-28, the memory audit) The pool changes of this publish that belong to generations ended long before the
    // player's time: a generation is dropped when a LATER generation of its slot, placed in this same publish, was born
    // more than kGenKeepS before the player's time (so it ended, and its slot changed hands, before that too). Exactly
    // what the mirror's own prune (kHistKeepS, 7 days) would drop on arrival: only the generations not drawn at any
    // time the mirror can still show without a replay. Its deaths go with it (a death of a generation from an earlier
    // publish is kept). prunedUntil = the latest birth of a generation that replaced a dropped one: going back before it
    // replays (kHistPrunedUntil). Off with SATLIGHTSIM_KESSLER_PUBLISH_PRUNE=0 (the A/B).
    static constexpr int32_t kGenKeepS = 8 * 86400; // the mirror's 7 days + a day of margin
    // Events keep their detail this long before the player's time: past the mirror's own 30-day index window
    // (kesslerPruneOldIndexes, which makes going back further a replay anyway), so dropping it adds no replay.
    static constexpr double kDetailKeepS = 31.0 * 86400.0;
    bool publishPrune = true;
    std::vector<uint8_t> pruneOldGenerations(int32_t &prunedUntil, size_t &dropped) const
    {
        dropped = 0;
        std::vector<uint8_t> drop;
        const size_t n = w.poolChanges.size();
        if (!publishPrune || n < 4096)
            return drop;
        const int32_t cut = w.secOf(simNow.load()) - kGenKeepS;
        const size_t nSlots = w.pool.size();
        std::vector<int32_t> laterBorn(nSlots, INT32_MAX);
        std::vector<uint32_t> keepFrom(nSlots, 0u), firstGen(nSlots, UINT32_MAX);
        drop.assign(n, 0);
        for (size_t i = n; i-- > 0;)
        {
            const kessler::World::PoolChange &c = w.poolChanges[i];
            if (!c.isRecord || c.slot >= nSlots)
                continue;
            firstGen[c.slot] = c.gen;
            if (laterBorn[c.slot] < cut)
            {
                drop[i] = 1;
                ++dropped;
                prunedUntil = std::max(prunedUntil, laterBorn[c.slot]);
                keepFrom[c.slot] = std::max(keepFrom[c.slot], c.gen + 1);
            }
            else
                laterBorn[c.slot] = c.rec.bornSec;
        }
        if (dropped == 0)
            return {};
        for (size_t i = 0; i < n; ++i)
        {
            const kessler::World::PoolChange &c = w.poolChanges[i];
            if (!c.isRecord && c.slot < nSlots && c.gen >= firstGen[c.slot] && c.gen < keepFrom[c.slot])
            {
                drop[i] = 1;
                ++dropped;
            }
        }
        return drop;
    }

    void publish()
    {
        // (2026-10-21) Built outside the lock, then handed over under it (a swap when the main thread has taken the
        // last batch, which it does every frame): built under the lock, a replay's publish of ~4.7M pool changes held
        // the mutex ~300 ms, and the main thread's kesslerSync waited on it for a whole frame.
        // (2026-10-28) Generations that ended long before the player's time are dropped here (pruneOldGenerations): the
        // mirror would only prune them again, and a jump far ahead replayed tens of millions of them through it.
        int32_t prunedUntil = INT32_MIN;
        size_t dropped = 0;
        std::vector<uint8_t> drop = pruneOldGenerations(prunedUntil, dropped);
        droppedTotal += dropped;
        std::vector<OutPoolChange> pool;
        pool.reserve(w.poolChanges.size() - dropped);
        for (size_t i = 0; i < w.poolChanges.size(); ++i)
        {
            // Every generation goes, in order (one that lived and was replaced between two publishes too: its
            // fireball and its stretch of the timeline need it) - but those dropped above.
            if (!drop.empty() && drop[i])
                continue;
            const kessler::World::PoolChange &c = w.poolChanges[i];
            pool.push_back({c.slot, c.gen, c.deathSec, c.isRecord, c.rec});
        }
        w.poolChanges.clear();
        if (w.poolChanges.capacity() > (size_t(1) << 18))
            w.poolChanges.shrink_to_fit(); // (a replay's 30-day chunk left ~600 MB of capacity behind for good)
        pubEvents = w.events.size();
        {
            // (2026-10-29) Old events keep only their compact core (Kessler.h EventLog): the detail of whole segments
            // older than kDetailKeepS before the player's time, and before every rollback checkpoint, is dropped. Going
            // back there replays (prunedUntil: the dust clouds' window of 3 h after the newest dropped one), as going
            // back past the mirror's 30-day index window already does.
            size_t before = w.events.size();
            for (const kessler::World::Checkpoint &ck : w.checkpoints)
                before = std::min(before, ck.events);
            const double until = w.events.dropDetails(before, simNow.load() - kDetailKeepS);
            if (until > -1e299)
                prunedUntil = std::max(prunedUntil, w.secOf(until) + 4 * 3600);
        }
        std::vector<kessler::SmallStream> st;
        st.swap(w.smallStreams);
        archAppend(st);
        std::vector<RosterChange> rd;
        rd.reserve(w.rosterChanged.size());
        for (uint32_t i : w.rosterChanged)
            rd.push_back({i, w.rosterDead[i], w.rosterEnd[i], w.rosterDecay[i], w.law[i]});
        w.rosterChanged.clear();
        auto give = [](auto &out, auto &v) {
            if (out.empty())
                out.swap(v);
            else
                out.insert(out.end(), std::make_move_iterator(v.begin()), std::make_move_iterator(v.end()));
        };
        std::lock_guard<std::mutex> lk(mx);
        give(outPool, pool);
        outEventsEnd = pubEvents;
        outPrunedUntil = std::max(outPrunedUntil, prunedUntil);
        give(outStreams, st);
        give(outRoster, rd);
        outFrontier = w.frontier;
    }

#ifdef __EMSCRIPTEN__
    // A page has 4 GB, address space and all: a 30-day chunk of the cascade's worst months is 4.7M changes, held twice while handed over.
    static constexpr size_t kBacklogCap = 400000;
    static constexpr double kReplayChunkS = 3.0 * 86400.0;
#else
    static constexpr size_t kBacklogCap = 3000000; // pool changes (~112 B each)
    static constexpr double kReplayChunkS = 30.0 * 86400.0;
#endif
    std::filesystem::path prebakePath; // a compact log to replay (the cache, or the shipped prebake): opened by run()
    // Snapshots (above): the default history only (snapOn); the archive appended at publish, a snapshot written when the
    // frontier reaches snapWant (set by the main thread while the player waits for a catch-up).
    std::atomic<bool> snapOn{false}; // (cleared from the main thread by a player breakup)
    uint64_t snapHash = 0;
    std::filesystem::path snapDir;
    std::FILE *arch = nullptr;
    uint64_t archCount = 0;            // streams in the archive file
    std::atomic<double> snapWant{0.0}; // the frontier to write a snapshot at (0 = none)
    std::atomic<int> snapsWritten{0};
    std::vector<double> snapHave;      // the snapshots on disk (frontiers), kept by the worker
    ~KesslerWorker()
    {
        if (snapWriter.joinable())
            snapWriter.join();
        if (arch)
            std::fclose(arch);
    }
    void archOpen()
    {
        const std::filesystem::path p = archFileName(snapDir, snapHash);
        std::error_code ec;
        std::filesystem::create_directories(snapDir, ec);
        archCount = archCountOf(p, snapHash);
        if (archCount == 0)
        {
            arch = std::fopen(p.string().c_str(), "wb");
            if (arch)
            {
                const uint32_t m = kArchMagic, v = kArchVersion;
                std::fwrite(&m, 4, 1, arch);
                std::fwrite(&v, 4, 1, arch);
                std::fwrite(&snapHash, 8, 1, arch);
            }
        }
        else
        {
            arch = std::fopen(p.string().c_str(), "r+b");
            if (arch)
                kesslerSeek64(arch, (long long)(kArchHead + archCount * sizeof(kessler::SmallStream)), SEEK_SET);
        }
        if (arch)
            std::setvbuf(arch, nullptr, _IOFBF, 4u << 20);
        if (!arch)
            snapOn = false;
    }
    // The streams this publish hands over were made [first, first + n): those past the archive's end go to it.
    void archAppend(const std::vector<kessler::SmallStream> &st)
    {
        if (!snapOn || !arch || st.empty())
            return;
        const uint64_t first = w.smallStreamsMade - st.size();
        if (first > archCount)
        {
            // (a gap: never expected; the archive cannot serve snapshots past it)
            snapOn = false;
            return;
        }
        const uint64_t skip = archCount - first;
        if (skip >= st.size())
            return;
        const size_t n = st.size() - (size_t)skip;
        if (std::fwrite(st.data() + skip, sizeof(kessler::SmallStream), n, arch) != n)
        {
            snapOn = false;
            return;
        }
        archCount += n; // (flushed before a snapshot names it, and at close)
    }
    // The world at its frontier (between steps, just published: its outbox is empty).
    // The world at its frontier (between steps, just published: its outbox is empty): built in memory here (the worker
    // pauses ~0.3-0.6 s), written to disk by a thread of its own (1-1.5 GB: seconds) while the worker goes on.
    std::thread snapWriter;
    std::atomic<double> lastSnapMsA{0.0}, lastSnapMBA{0.0};
    void writeSnapshot()
    {
        if (!snapOn || !arch || archCount < w.smallStreamsMade)
            return;
        if (snapWriter.joinable())
            snapWriter.join();
        std::fflush(arch); // (the archive covers what the snapshot names)
        const auto t0 = std::chrono::steady_clock::now();
        auto img = std::make_shared<std::vector<uint8_t>>();
        const uint32_t m = kSnapMagic, v = kSnapVersion;
        const uint64_t streams = w.smallStreamsMade, pn = pendingNext;
        auto put = [&](const void *q, size_t n) { img->insert(img->end(), (const uint8_t *)q, (const uint8_t *)q + n); };
        put(&m, 4);
        put(&v, 4);
        put(&snapHash, 8);
        put(&w.frontier, 8);
        put(&streams, 8);
        put(&pn, 8);
        w.saveState(*img);
        const double buildMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        const std::filesystem::path p = snapFileName(snapDir, snapHash, w.frontier, w.s.epoch);
        snapHave.push_back(w.frontier);
        const double day = (w.frontier - w.s.epoch) / 86400.0;
        const std::filesystem::path dir = snapDir;
        const uint64_t hash = snapHash;
        snapWriter = std::thread([this, img, p, dir, hash, day, buildMs, t0]() {
            const std::filesystem::path tmp = p.string() + ".tmp";
            std::error_code ec;
            std::FILE *f = std::fopen(tmp.string().c_str(), "wb");
            bool ok = f && std::fwrite(img->data(), 1, img->size(), f) == img->size();
            if (f)
                ok = std::fclose(f) == 0 && ok;
            if (!ok)
            {
                std::filesystem::remove(tmp, ec);
                Log::lineDeferred("kessler: snapshot NOT written (disk?)");
                return;
            }
            std::filesystem::rename(tmp, p, ec);
            // At most kMaxSnaps for this hash: the least recently used goes (a restore touches its file).
            std::vector<std::pair<std::filesystem::file_time_type, std::filesystem::path>> all;
            for (const SnapHead &h : listSnaps(dir, hash))
                all.push_back({std::filesystem::last_write_time(h.path, ec), h.path});
            std::sort(all.begin(), all.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
            for (size_t k = kMaxSnaps; k < all.size(); ++k)
                std::filesystem::remove(all[k].second, ec);
            const double mb = (double)img->size() / (1024.0 * 1024.0);
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            lastSnapMsA = buildMs;
            lastSnapMBA = mb;
            ++snapsWritten;
            char msg[260];
            snprintf(msg, sizeof(msg), "kessler: snapshot %s written: day %.0f, %.0f MB, built in %.0f ms (the worker's pause), on disk after %.0f ms",
                     p.filename().string().c_str(), day, mb, buildMs, ms);
            Log::lineDeferred(msg);
        });
    }

    void run()
    {
        kessler::lowerThreadPriority();
#ifdef __EMSCRIPTEN__
        // The log is a download and memory: not before the Fury is two months away.
        while (!prebakePath.empty() && !stop && simNow.load() < kFuryArriveT - 60.0 * 86400.0)
        {
            std::unique_lock<std::mutex> lk(mx);
            cv.wait_for(lk, std::chrono::milliseconds(250), [&] { return stop; });
        }
        if (stop)
            return;
#endif
        const auto t0 = std::chrono::steady_clock::now();
        if (!prebakePath.empty() && !reader)
        {
            // Read here, off the main thread (tens of MB inflated at boot).
            reader = std::make_unique<kessler::EngineEventReader>();
            std::string why;
            if (!readCachePak(prebakePath, *reader, why))
            {
                Log::line("kessler: cache " + prebakePath.string() + " unreadable (" + why + "): sampling");
                reader.reset();
                replayUntil = std::min(replayUntil, w.frontier);
            }
            else
            {
                char m[200];
                snprintf(m, sizeof(m), "kessler: compact log opened: %zu engine events, %.0f ms", reader->eventsLeft(),
                         std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
                Log::line(m);
            }
            prebakePath.clear();
        }
        double lastLog = w.frontier;
        // Replay (no sampling) up to the cache's frontier, then simulate. A day of sim time per chunk,
        // published after each.
        while (!stop && w.frontier < tEnd)
        {
            keepCheckpoints();
            const double want = std::min(wantUntil.load(), tEnd);
            if (w.frontier >= want)
            {
                std::unique_lock<std::mutex> lk(mx);
                cv.wait_for(lk, std::chrono::milliseconds(30), [&] { return stop; });
                continue;
            }
            {
                // (2026-10-28) Backpressure: the mirror works through the published pool changes within a time budget a
                // frame, and a replay ran far ahead of it (a jump to the supernova held ~10 GB of copies in the queue).
                std::unique_lock<std::mutex> lk(mx);
                if (outPool.size() + syncBacklog.load() > kBacklogCap)
                {
                    const auto wq = std::chrono::steady_clock::now();
                    cv.wait_for(lk, std::chrono::milliseconds(15), [&] { return stop; });
                    profWaitS += std::chrono::duration<double>(std::chrono::steady_clock::now() - wq).count();
                    continue;
                }
            }
            const bool sampling = w.frontier >= replayUntil;
            const double chunk = sampling ? 86400.0 : kReplayChunkS;
            double to = std::min({w.frontier + chunk, tEnd, std::max(want, w.frontier + w.s.stepS)});
            // Chunks end on the step grid: the steps, and so the history, do not depend on when the worker paused.
            to = std::min(w.s.epoch + std::ceil((to - w.s.epoch) / w.s.stepS - 1e-9) * w.s.stepS, tEnd);
            if (!sampling)
                to = std::min(to, replayUntil);
            const double sw = snapWant.load();
            if (snapOn && sw > w.frontier)
                to = std::min(to, sw); // (the snapshot's mark is on the step grid)
            kessler::setEngineThreadsWide(!sampling || userWaiting.load());
            const auto c0 = std::chrono::steady_clock::now();
            simulateChunk(to, sampling);
            profChunkS += std::chrono::duration<double>(std::chrono::steady_clock::now() - c0).count();
            kessler::setEngineThreadsWide(false);
            const auto p0 = std::chrono::steady_clock::now();
            publish();
            profPublishS += std::chrono::duration<double>(std::chrono::steady_clock::now() - p0).count();
            if (snapOn && snapWant.load() > 0.0 && std::abs(w.frontier - snapWant.load()) < 1.0)
            {
                bool close = false;
                for (double f : snapHave)
                    close = close || std::abs(f - w.frontier) < kSnapMinGapS;
                if (!close)
                    writeSnapshot();
                snapWant = 0.0;
            }
            // Throughput log every 10 simulated days (the benchmark reads these).
            if (w.frontier - lastLog >= 10.0 * 86400.0)
            {
                lastLog = w.frontier;
                size_t live = 0;
                const int32_t sec = w.secOf(w.frontier);
                for (const kessler::PoolRec &r : w.pool)
                    live += (sec >= r.bornSec && sec < r.deathSec);
                char m[700];
                snprintf(m, sizeof(m),
                         "kessler: bench day %.0f wall %.1f s: %zu events, %zu records (%zu live), %zu death buckets, "
                         "%.3g small fragments (%llu re-entry streams), %.0f MB working set; engine refs %.1f states %.1f pairs %.1f "
                         "apply %.1f (all applies %.1f: serial prep %.1f, commit %.1f, parallel prep %.1f, deposits %.1f, prepared %llu/%llu; %s)",
                         (w.frontier - w.s.epoch) / 86400.0,
                         std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(), w.events.size(),
                         w.pool.size(), live, (size_t)w.deathBuckets.size(), w.grid.total(), (unsigned long long)w.smallStreamsMade,
                         kesslerWorkingSetMB(), w.profRefs,
                         w.profState, w.profPairs, w.profApply, w.profAllApply, w.profFrag, w.profSmall, w.profPrep, w.profFlush,
                         (unsigned long long)w.prepHits, (unsigned long long)(w.prepHits + w.prepMisses),
                         sampling ? "sampling" : "replay");
                Log::line(m);
                snprintf(m, sizeof(m),
                         "kessler: bench day %.0f split: chunks %.1f s (seeds %.1f, retire %.1f, log read %.1f, grid hits %.1f, "
                         "batches %.1f), publish %.1f s, waiting for the mirror %.1f s, %llu pool changes dropped at publish",
                         (w.frontier - w.s.epoch) / 86400.0, profChunkS, profSeedS, profRetireS, profReadS, profFillS,
                         profBatchS, profPublishS, profWaitS,
                         (unsigned long long)droppedTotal);
                Log::line(m);
            }
        }
        const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        char msg[200];
        snprintf(msg, sizeof(msg), "kessler: worker %s at %.0f days after the CME: %zu events, %zu records, %.1f s",
                 stop ? "stopped" : "done", (w.frontier - w.s.epoch) / 86400.0, w.events.size(), w.pool.size(), s);
        Log::line(msg);
        snprintf(msg, sizeof(msg), "kessler: engine time: refs %.1f s, states + grid %.1f s, pairs %.1f s, apply %.1f s",
                 w.profRefs, w.profState, w.profPairs, w.profApply);
        Log::line(msg);
        done = !stop;
    }

    void simulateChunk(double to, bool sampling)
    {
        if (sampling)
        {
            w.simulate(to, pending, pendingNext, &stop);
            return;
        }
        // Replay: apply the events only (no sampling), step by step as World::simulate does: the step's scripted
        // events, the retirement of the small fragments at its sample time, its engine events (from `pending`, or the
        // compact log: grid hits drawn here, from the world as the sampling step saw it, and checked), the player's.
        while (w.frontier < to && !stop)
        {
            const double t0 = w.frontier, t1 = std::min(w.stepStart(w.frontier) + w.s.stepS, to);
            if (w.frontier == w.stepStart(w.frontier) && w.wantCheckpoints && w.frontier >= w.checkpointFrom)
                w.checkpoint(w.frontier, pendingNext);
            const auto s0 = std::chrono::steady_clock::now();
            if (t0 == w.stepStart(t0))
                w.stepBegin(t0); // (the clusters' operators)
            while (pendingNext < pending.size() && pending[pendingNext].t <= t1 &&
                   pending[pendingNext].origin == kessler::ORIGIN_SEED)
                w.apply(pending[pendingNext++]);
            const auto s1 = std::chrono::steady_clock::now();
            w.retireParticles(0.5 * (t0 + t1));
            profSeedS += std::chrono::duration<double>(s1 - s0).count();
            profRetireS += std::chrono::duration<double>(std::chrono::steady_clock::now() - s1).count();
            const int64_t K = w.stepIndex(w.stepStart(t0));
            stepEv.clear();
            while (reader && !reader->done() && reader->peekStep() < K)
            {
                uint32_t ck;
                bool hc;
                reader->next(w, stepEv, ck, hc); // (a step before the replay's start: not this world's)
                stepEv.clear();
            }
            if (reader && !reader->done() && reader->peekStep() == K && t0 + w.s.stepS <= replayUntil)
            {
                uint32_t ck = 0;
                bool hasCheck = false;
                const auto q0 = std::chrono::steady_clock::now();
                reader->next(w, stepEv, ck, hasCheck);
                const auto q1 = std::chrono::steady_clock::now();
                const uint32_t got = w.fillGridHits(stepEv.data(), stepEv.size(), t0, t0 + w.s.stepS);
                profReadS += std::chrono::duration<double>(q1 - q0).count();
                profFillS += std::chrono::duration<double>(std::chrono::steady_clock::now() - q1).count();
                if (hasCheck && got != ck)
                {
                    // Not the history the log was made from (it never should be): sample from here on.
                    char m[200];
                    snprintf(m, sizeof(m), "kessler: the compact log's grid hits do not match at day %.2f: sampling from here",
                             (t0 - w.s.epoch) / 86400.0);
                    Log::line(m);
                    reader.reset();
                    replayUntil = t0;
                    w.frontier = t0;
                    return;
                }
            }
            // (a rollback's: kesslerBreakupInPlace put the step's own events back into `pending`)
            while (pendingNext < pending.size() && pending[pendingNext].t <= t1 &&
                   pending[pendingNext].origin == kessler::ORIGIN_ENGINE)
                stepEv.push_back(pending[pendingNext++]);
            // The step's events and what follows from them inside the clusters (also with none: contacts are due).
            const auto a0 = std::chrono::steady_clock::now();
            w.stepEvents(stepEv, t0, t1);
            profBatchS += std::chrono::duration<double>(std::chrono::steady_clock::now() - a0).count();
            while (pendingNext < pending.size() && pending[pendingNext].t <= t1)
                w.apply(pending[pendingNext++]);
            ++w.sampleCount;
            w.frontier = t1;
            w.capJournal();
        }
    }
    std::unique_ptr<kessler::EngineEventReader> reader; // the compact log being replayed (the cache, the prebake)
    double profReadS = 0.0, profFillS = 0.0, profPublishS = 0.0, profWaitS = 0.0; // (the bench line)
    double profSeedS = 0.0, profRetireS = 0.0, profBatchS = 0.0, profChunkS = 0.0;
    std::vector<kessler::Event> stepEv;

    // Rollback checkpoints: one per step from a step before the player's time on; older ones go.
    void keepCheckpoints()
    {
        const double now = simNow.load();
        w.wantCheckpoints = true;
        w.checkpointFrom = w.stepStart(now) - w.s.stepS;
        w.dropCheckpointsBefore(now - w.s.stepS);
    }

    void startThread()
    {
        stop = false;
        done = false;
        th = std::thread([this] { run(); });
    }
    void stopThread()
    {
        {
            std::lock_guard<std::mutex> lk(mx);
            stop = true;
        }
        cv.notify_all();
        if (th.joinable())
            th.join();
        stop = false; // the main thread may step the world itself now (kesslerBreakupInPlace)
    }
};

void SatelliteSim::KesslerWorkerDelete::operator()(KesslerWorker *w) const { delete w; }

double SatelliteSim::kesslerEpoch() const { return kFuryArriveT; }

uint32_t SatelliteSim::kesslerRefOfSat(uint32_t sat) const
{
    if (sat < activeSatCount)
        return sat;
    if (sat < poolIdx0())
        return kessler::kNoRef; // a launch record (not in the world)
    const uint32_t j = sat - poolIdx0();
    return j < kPool.size() ? (j | kessler::kPoolBit) : kessler::kNoRef;
}

// ── Building the world ───────────────────────────────────────────────────────────────────────────
static void buildWorld(const SatelliteSim &sim, kessler::World &w, const std::vector<SatOrbit> &orbits,
                       uint32_t rosterCount, const std::vector<ConstellationConfig> &consts,
                       const std::vector<SatelliteType> &types, double raanAnchorT, double epoch, float rateMult,
                       float avoidance, float horizonYears, uint32_t debrisType, int debrisConst,
                       const int (&kit)[3][3])
{
    (void)sim;
    w.s = kessler::WorldSettings{};
    w.s.epoch = epoch;
    w.s.raanAnchorT = raanAnchorT;
    w.s.horizonS = std::max(1.0f, horizonYears) * 365.25 * 86400.0;
    w.s.engine.rateMultiplier = rateMult;
    w.s.engine.avoidance = avoidance;
    w.s.debrisType = debrisType;
    w.s.debrisConst = (uint8_t)std::max(debrisConst, 0);
    w.types.resize(types.size());
    for (size_t t = 0; t < types.size(); ++t)
    {
        const SatelliteType &ty = types[t];
        kessler::TypeInfo &ti = w.types[t];
        ti.massKg = ty.massKg > 0.0f ? ty.massKg : defaultMassKg(ty.modelId, ty.name);
        ti.areaM2 = (ty.meshRadiusM > 0.0f && ty.meshFill > 0.0f)
                        ? (double)ty.meshFill * glm::pi<double>() * ty.meshRadiusM * ty.meshRadiusM
                        : std::max(0.01f, ty.crossSectionM2);
        ti.radiusM = std::sqrt(ti.areaM2 / glm::pi<double>());
        ti.passive = ty.modelId == "debris_fragment" || ty.name.find("Debris") != std::string::npos;
        ti.sizeM = ty.sizeM > 0.0f ? (double)ty.sizeM : 2.0 * ti.radiusM;
        ti.arrayShare = ty.debrisArrayShare;
        ti.radiatorShare = ty.debrisRadiatorShare;
        // (2026-11-24, issue_20261124_194453) A sun-reflecting mirror (its attitude aims a ground site): the Sun's
        // Fury takes most of them out of control (Kessler.cpp stormSeedEvents; kessler.md "Reflect Orbital mirrors
        // under the Fury").
        if (ty.isModel() && attUsesGroundSite(ty.groups))
            ti.stormLossP = kFuryMirrorLossP;
    }
    // The debris kit: which types the large pieces are drawn with, and the area each class snaps to.
    for (int k = 0; k < 3; ++k)
        for (int c = 0; c < 3; ++c)
        {
            const int t = kit[k][c];
            if (t < 0 || t >= (int)types.size() || types[t].meanAreaM2 <= 0.0f)
                continue;
            w.s.kitType[k][c] = t;
            w.s.kitArea[k][c] = types[t].meanAreaM2;
            w.types[t].kitKind = k;
        }
    w.s.debrisModelArea = w.types.empty() ? 0.03 : w.types[debrisType].areaM2;
    w.roster.resize(rosterCount);
    for (uint32_t i = 0; i < rosterCount; ++i)
    {
        const SatOrbit &o = orbits[i];
        kessler::RosterObj &r = w.roster[i];
        r.raan = o.raan;
        r.incl = o.incl;
        r.u0 = o.u0;
        r.R = o.R_sat;
        r.n = o.meanMot;
        r.sso = o.alignTerminator;
        r.formation = o.formation;
        r.formP = o.formP;
        r.formQ = o.formQ;
        r.formK = o.formK;
        r.type = (uint16_t)o.typeIdx;
        // A brightness-mitigated variant (photometry.brightness_mitigation) is the same satellite to the cascade: its
        // base type here. The engine reads a roster object's type for its mass, area and debris shares only
        // (Kessler.cpp), and a coating and a 4 deg bus pitch change none of them: the variants' measured mesh areas
        // differ by 0.2-1.6% (the models' triangulation). With the variant's own index the world hash moved with the
        // setting and the shipped prebake never matched a player who had it on (issue_20261211_121804: the whole
        // cascade computed live on a jump to Betelgeuse).
        if (o.constIdx < consts.size())
        {
            const ConstellationConfig &cm = consts[o.constIdx];
            if (cm.typeIdxMitigated >= 0 && cm.typeIdxBase >= 0 && (int)o.typeIdx == cm.typeIdxMitigated)
                r.type = (uint16_t)cm.typeIdxBase;
        }
        r.constIdx = (uint8_t)o.constIdx;
        if (o.formation && o.constIdx < consts.size())
        {
            const ConstellationConfig &cc = consts[o.constIdx];
            const uint32_t C = (uint32_t)std::clamp(cc.clusterSize, 1, 255);
            r.clusterSize = (uint8_t)C;
            r.clusterSlot = (uint8_t)((i - cc.orbitStart) % C);
            // A short last cluster: the neighbour must exist in it.
            if (i - r.clusterSlot + C > cc.orbitStart + cc.orbitCount)
                r.clusterSize = (uint8_t)std::max<uint32_t>(1, cc.orbitStart + cc.orbitCount - (i - r.clusterSlot));
        }
    }
    // The deployment era (2026-10-20): when each roster satellite is there (rosterLife: born, gone).
    w.rosterBorn.clear();
    w.rosterGone.clear();
    if (sim.rosterLifeTable().size() >= 2ull * rosterCount && rosterCount > 0)
    {
        w.rosterBorn.resize(rosterCount);
        w.rosterGone.resize(rosterCount);
        for (uint32_t i = 0; i < rosterCount; ++i)
        {
            w.rosterBorn[i] = sim.rosterLifeTable()[2ull * i];
            w.rosterGone[i] = sim.rosterLifeTable()[2ull * i + 1];
        }
    }
    w.reset();
}

// baseTypes: the types before the roster sets' (SatelliteSim::firstSetType). A set's type is hashed only when a
// roster object flies it, so the main roster's hash (the shipped prebake's key) is the same whichever set files
// are installed.
// parts (optional, 4): the hash after the settings, the deployment era, the types and the roster - logged at a
// restart, so a log shows WHICH of them moved when a prebake goes stale.
static uint64_t worldHash(const kessler::World &w, size_t baseTypes, uint64_t *parts = nullptr)
{
    uint64_t h = 1469598103934665603ull;
    h = fnvv(h, kCacheVersion);
    h = fnvv(h, w.s.epoch);
    h = fnvv(h, w.s.raanAnchorT);
    h = fnvv(h, w.s.stepS);
    h = fnvv(h, w.s.LcMin);
    h = fnvv(h, w.s.maxRecordsPerEvent);
    h = fnvv(h, w.s.poolCapacity);
    h = fnvv(h, w.s.activeSample);
    h = fnvv(h, w.s.stormDensityGain);
    h = fnvv(h, w.s.debrisType);
    h = fnvv(h, w.s.engine.cubeM);
    h = fnvv(h, w.s.engine.avoidance);
    h = fnvv(h, w.s.engine.rateMultiplier);
    h = fnvv(h, w.s.LcRecord);
    h = fnvv(h, w.s.dustShare);
    h = fnvv(h, w.s.stormBlindS);
    h = fnvv(h, w.s.cascadeReachM);
    h = fnvv(h, w.s.cascadeDurS);
    h = fnvv(h, w.s.spreadHitsPerYear);
    h = fnvv(h, w.s.operatorReactMinS);
    h = fnvv(h, w.s.operatorReactMaxS);
    h = fnv(h, w.s.kitType, sizeof(w.s.kitType));
    h = fnv(h, w.s.kitArea, sizeof(w.s.kitArea));
    h = fnvv(h, kFuryArriveT);
    h = fnvv(h, kFuryPeakKp);
    {
        // The deployment era: who is there from the CME on (born seconds before it are all alike to the cached
        // engine; a gone second matters).
        uint64_t m = 0x9E3779B97F4A7C15ull;
        for (size_t i = 0; i < w.rosterBorn.size(); ++i)
        {
            const uint64_t v = ((uint64_t)(uint32_t)std::max(w.rosterBorn[i], -1) << 32) | (uint32_t)w.rosterGone[i];
            m = (m ^ (v + i * 0xC2B2AE3D27D4EB4Full)) * 0x100000001B3ull;
            m ^= m >> 29;
        }
        h = fnvv(h, m);
        if (parts)
        {
            parts[0] = h ^ m; // (the settings alone would need a second pass: this moves with them, not with m)
            parts[1] = m;
        }
    }
    std::vector<uint8_t> setTypeFlown(w.types.size() > baseTypes ? w.types.size() - baseTypes : 0, 0);
    if (!setTypeFlown.empty())
        for (const kessler::RosterObj &r : w.roster)
            if (r.type >= baseTypes && r.type < w.types.size())
                setTypeFlown[r.type - baseTypes] = 1;
    for (size_t ti = 0; ti < w.types.size(); ++ti)
    {
        if (ti >= baseTypes && !setTypeFlown[ti - baseTypes])
            continue;
        const kessler::TypeInfo &t = w.types[ti];
        h = fnvv(h, t.massKg);
        h = fnvv(h, t.areaM2);
        h = fnvv(h, t.passive);
        h = fnvv(h, t.sizeM);
        h = fnvv(h, t.arrayShare);
        h = fnvv(h, t.radiatorShare);
        h = fnvv(h, t.kitKind);
        h = fnvv(h, t.stormLossP);
    }
    if (parts)
        parts[2] = h;
    if (!w.roster.empty())
        h = fnv(h, w.roster.data(), w.roster.size() * sizeof(kessler::RosterObj));
    if (parts)
        parts[3] = w.roster.empty() ? 0 : fnv(1469598103934665603ull, w.roster.data(), w.roster.size() * sizeof(kessler::RosterObj));
    return h;
}

static std::string cacheName(uint64_t h, const char *ext = ".pak")
{
    char b[64];
    snprintf(b, sizeof(b), "suns_fury_%016llx%s", (unsigned long long)h, ext);
    return b;
}

// The event cache (2026-10-28: the compact log, deflated, ".pak"; the shipped prebake is the same file next to the exe,
// in kessler/). Older ".bin" caches (whole 80-byte events) are still read.
constexpr uint32_t kPakMagic = 0x3346534Bu; // "KSF3" (Rice-coded grid hits)

extern "C" char *stbi_zlib_decode_malloc_guesssize(const char *buffer, int len, int initial_size, int *outlen);

struct KesslerCacheHead
{
    std::filesystem::path path;
    bool pak = false;
    double frontier = 0.0;
};

static bool readCacheHead(const std::filesystem::path &p, uint64_t hash, KesslerCacheHead &out)
{
#ifdef __EMSCRIPTEN__
    // Opening the shipped log fetches all of it (44 MB): its first bytes are a file of their own (web/tools/files.py).
    std::ifstream f(p.string() + ".head", std::ios::binary);
    if (!f)
        f.open(p, std::ios::binary);
#else
    std::ifstream f(p, std::ios::binary);
#endif
    if (!f)
        return false;
    uint32_t magic = 0, ver = 0;
    uint64_t h = 0;
    double fr = 0.0;
    f.read((char *)&magic, 4).read((char *)&ver, 4).read((char *)&h, 8).read((char *)&fr, 8);
    if (!f || (magic != kCacheMagic && magic != kPakMagic) || ver != kCacheVersion || h != hash)
        return false;
    out.path = p;
    out.pak = magic == kPakMagic;
    out.frontier = fr;
    return true;
}

// The old format: the engine's events whole.
static bool readCacheBin(const std::filesystem::path &p, std::vector<kessler::Event> &engineEvents)
{
    std::ifstream f(p, std::ios::binary);
    if (!f)
        return false;
    uint32_t magic = 0, ver = 0;
    uint64_t h = 0, n = 0;
    double fr = 0.0;
    f.read((char *)&magic, 4).read((char *)&ver, 4).read((char *)&h, 8).read((char *)&fr, 8).read((char *)&n, 8);
    if (!f || magic != kCacheMagic || n > 100000000ull)
        return false;
    engineEvents.resize((size_t)n);
    f.read((char *)engineEvents.data(), (std::streamsize)(n * sizeof(kessler::Event)));
    return (bool)f;
}

static bool readCachePak(const std::filesystem::path &p, kessler::EngineEventReader &reader, std::string &why)
{
    std::ifstream f(p, std::ios::binary);
    if (!f)
    {
        why = "cannot open";
        return false;
    }
    uint32_t magic = 0, ver = 0;
    uint64_t h = 0, rawN = 0, compN = 0;
    double fr = 0.0;
    f.read((char *)&magic, 4).read((char *)&ver, 4).read((char *)&h, 8).read((char *)&fr, 8);
    f.read((char *)&rawN, 8).read((char *)&compN, 8);
    if (!f || magic != kPakMagic || compN > 0x7FFFFFF0ull || rawN > 0x7FFFFFF0ull)
    {
        why = "header";
        return false;
    }
    if (compN == 0)
    {
        std::vector<uint8_t> v((size_t)rawN);
        f.read((char *)v.data(), (std::streamsize)rawN);
        if (!f)
        {
            why = "truncated";
            return false;
        }
        return reader.open(std::move(v), &why);
    }
    std::vector<char> comp((size_t)compN);
    f.read(comp.data(), (std::streamsize)compN);
    if (!f)
    {
        why = "truncated";
        return false;
    }
    int outLen = 0;
    char *raw = stbi_zlib_decode_malloc_guesssize(comp.data(), (int)compN, (int)rawN, &outLen);
    if (!raw || (uint64_t)outLen != rawN)
    {
        free(raw);
        why = "inflate";
        return false;
    }
    std::vector<uint8_t> v((uint8_t *)raw, (uint8_t *)raw + outLen);
    free(raw);
    return reader.open(std::move(v), &why);
}

static void writeCache(const std::filesystem::path &p, uint64_t hash, const kessler::World &w, double frontier)
{
    const auto c0 = std::chrono::steady_clock::now();
    std::vector<uint8_t> raw;
    kessler::packEngineEvents(w, w.events, raw);
    std::error_code ec;
    std::filesystem::create_directories(p.parent_path(), ec);
    const std::filesystem::path tmp = p.string() + ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f)
        {
            Log::line("kessler: cannot write " + tmp.string());
            return;
        }
        // compN 0: the payload is stored as is (the release archive's zip deflates it a little; deflate in-app did not).
        const uint64_t rawN = raw.size(), cN = 0;
        f.write((const char *)&kPakMagic, 4).write((const char *)&kCacheVersion, 4).write((const char *)&hash, 8);
        f.write((const char *)&frontier, 8).write((const char *)&rawN, 8).write((const char *)&cN, 8);
        f.write((const char *)raw.data(), (std::streamsize)raw.size());
    }
    std::filesystem::rename(tmp, p, ec);
    // Keep the three newest caches (each set of settings has its own).
    {
        std::vector<std::pair<std::filesystem::file_time_type, std::filesystem::path>> all;
        for (const auto &de : std::filesystem::directory_iterator(p.parent_path(), ec))
            if ((de.path().extension() == ".bin" || de.path().extension() == ".pak") &&
                de.path().filename().string().rfind("suns_fury_", 0) == 0)
                all.push_back({de.last_write_time(ec), de.path()});
        std::sort(all.begin(), all.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
        for (size_t k = 3; k < all.size(); ++k)
            std::filesystem::remove(all[k].second, ec);
    }
    size_t nEng = 0;
    for (const kessler::Event &e : w.events)
        nEng += e.origin == kessler::ORIGIN_ENGINE;
    char m[300];
    snprintf(m, sizeof(m), "kessler: cache %s %s, %zu engine events to day %.1f, %.2f MB, %.0f ms",
             p.filename().string().c_str(), ec ? "NOT written" : "written", nEng, (frontier - kFuryArriveT) / 86400.0,
             raw.size() / 1e6,
             std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - c0).count());
    Log::line(m);
}

// ── Start / stop ────────────────────────────────────────────────────────────────────────────────
void SatelliteSim::kesslerInit(VulkanContext &ctx)
{
    if (kFireBuf == VK_NULL_HANDLE)
    {
        // By dirty range (kesslerRecordFireballs: the header and the points filled this frame).
        kFireMapped = createMirrored(ctx, 16 + sizeof(GpuFireball) * kFireballMax, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                     kFireBuf, kFireMem, false, "fireballs");
    }
    spaceWeatherSetScriptedStorm(kesslerEnabled, kFuryArriveT, kFuryPeakKp);
    // (a phone: the world's build, ~1 s of its core, on a thread behind the rest of the start, as after a player's breakup)
    kesslerRestart(ctx, kUserEvents, -1.0, -1.0, phone::active());
    kInitDone = true;
}

void SatelliteSim::kesslerShutdown()
{
    kesslerRestartPoll(true); // a restart still building on its thread: joined (and installed) first
    if (kDisposeThread.joinable())
        kDisposeThread.join();
    if (!kWorker)
        return;
    {
        std::lock_guard<std::mutex> lk(kWorker->mx);
        kWorker->stop = true;
    }
    kWorker->cv.notify_all();
    if (kWorker->th.joinable())
        kWorker->th.join();
    // Cache what was simulated (only while the player has caused nothing: their breakups are session state).
    // (A roster set other than the main one is never cached: its history is computed live when asked for, and its
    // files would push the main roster's out of the three the cache folder keeps.)
    if (kUserEvents.empty() && kesslerWorldSet_.empty() && kWorker->w.frontier > kCacheFrontier + 1.0)
        writeCache(std::filesystem::path(Paths::userDataDir()) / "kessler" / cacheName(kHash), kHash, kWorker->w,
                   kWorker->w.frontier);
    kEvents.clear();
    ++kEventsRev; // (the dust rings' cache rebuilds)
    kEvents.src = nullptr; // (the view reads the world's log)
    kWorker.reset();
}

#ifdef __EMSCRIPTEN__
static constexpr bool kPoolGrowsInSteps = true;
#else
static constexpr bool kPoolGrowsInSteps = false;
#endif
const VkDeviceSize SatelliteSim::kStageBytes = phone::active() ? 2ull << 20 : 16ull << 20;

// The cache written now (harness `kessler savecache`; the prebake). Returns the ms it took, or < 0 (why in `where`).
double SatelliteSim::kesslerSaveCacheNow(const std::string &copyTo, std::string &where)
{
    if (!kWorker)
    {
        where = "no world";
        return -1.0;
    }
    if (!kUserEvents.empty())
    {
        where = "the history has player breakups (the cache is the settings' history alone)";
        return -1.0;
    }
    const auto c0 = std::chrono::steady_clock::now();
    kWorker->stopThread();
    const std::filesystem::path p = std::filesystem::path(Paths::userDataDir()) / "kessler" / cacheName(kHash);
    writeCache(p, kHash, kWorker->w, kWorker->w.frontier);
    kCacheFrontier = std::max(kCacheFrontier, kWorker->w.frontier);
    where = p.string();
    if (!copyTo.empty())
    {
        std::error_code ec;
        std::filesystem::path dst = copyTo;
        if (std::filesystem::is_directory(dst, ec))
            dst /= cacheName(kHash);
        std::filesystem::create_directories(dst.parent_path(), ec);
        std::filesystem::copy_file(p, dst, std::filesystem::copy_options::overwrite_existing, ec);
        if (ec)
        {
            kWorker->startThread();
            where = "copy to " + dst.string() + ": " + ec.message();
            return -1.0;
        }
        where = dst.string();
    }
    kWorker->startThread();
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - c0).count();
}

// (Re)starts the world from scratch: the storm's seeds, the user's events and the engine events before
// keepEngineBefore (< 0: everything the cache holds) are replayed, then the engine simulates on.
void SatelliteSim::kesslerRestart(VulkanContext &ctx, const std::vector<kessler::Event> &userEvents,
                                  double keepEngineBefore, double syncUntil, bool async)
{
    FPROF_SCOPE("kesslerRestart");
    launchJoinBuildJob(); // (the background launch build reads the roster: satOrbits is resized below)
    kesslerRestartPoll(true); // one still building: finished (and replaced) first
    kRestartQueue.clear();    // (their events are in userEvents: this world has them)
    std::vector<kessler::Event> keptEngine;
    std::vector<uint8_t> keptPak; // the run being replaced's engine events (a compact log)
    // The world starts at the CME, or at the step of the player's first breakup before it (2026-10-19).
    double startT = kFuryArriveT;
    {
        const double stepS = kessler::WorldSettings{}.stepS;
        for (const kessler::Event &e : userEvents)
            startT = std::min(startT, kFuryArriveT + std::floor((e.t - kFuryArriveT) / stepS) * stepS);
    }
    double keptFrontier = startT;
    if (kWorker)
    {
        FPROF_SCOPE("kr.stopWorker");
        kWorker->stopThread();
        if (kWorker->arch)
        {
            // (the stream archive closed here, not on the dispose thread: the next worker appends to the same file)
            std::fclose(kWorker->arch);
            kWorker->arch = nullptr;
        }
        if (keepEngineBefore >= 0.0)
        {
            // (2026-10-29) As a compact log (packEngineEvents, replayed like the prebake): the event log keeps compact
            // cores and drops old events' detail, and a list of whole events was ~80 B each (2.4 GB at day 1100).
            FPROF_SCOPE("kr.packKept");
            kessler::packEngineEvents(kWorker->w, kWorker->w.events, keptPak, keepEngineBefore);
            keptFrontier = std::min(keepEngineBefore, kWorker->w.frontier);
        }
        if (async)
        {
            // (2026-10-21) The old world (the 1.4M-satellite roster's arrays, its events and grids) freed off the
            // main thread.
            if (kDisposeThread.joinable())
                kDisposeThread.join();
            kDisposeThread = std::thread([old = std::move(kWorker)]() mutable { old.reset(); });
        }
        kWorker.reset();
    }
    const std::filesystem::path snapRestore = kSnapRestore;
    kSnapRestore.clear(); // (consumed: the job below takes it)
    FPROF_SCOPE("kr.mirrorReset");
    // The main thread's mirror starts empty; the pool tail of satOrbits goes with it.
    kPool.clear();
    kEvents.clear();
    ++kEventsRev; // (the dust rings' cache rebuilds)
    kEvents.src = nullptr; // (the old world's log goes with it)
    kRosterWords.assign(2ull * activeSatCount, kessler::kNever);
    kRosterDecay.assign(activeSatCount, kessler::kNever);
    kRosterLaw.assign(phone::active() ? 0 : activeSatCount, kessler::RosterLaw{}); // (the world's own from kesslerRestartInstall on)
    kTrimKnots.clear();
    kTrimSent.clear();
    kTrimSrc = nullptr;
    kReentries.clear();
    kSmallStreams.clear();
    kSmallStreamCount = 0;
    kSmallReHours.clear();
    kPoolGen.clear();
    kPoolHist.clear();
    kGenBounds.clear();
    kFirstBounds.clear();
    kPoolUnborn.clear();
    kPoolHidden.clear();
    kRosterHolds.clear();
    kShownSec = kHistPrunedUntil = kHistPrunedAt = INT32_MIN;
    kHistPruneFrontier = 0.0;
    kReplayPending = false;
    satOrbits.resize(poolIdx0()); // the roster and the launch block; the pool tail goes
    satOrbits.bindPool(&kPool, poolIdx0()); // (its entries are made on read from kPool: SatOrbitTable)
    // (2026-10-20) Room for the whole pool now, during the load: as a cascade fills it, growing satOrbits (with the 1.4M
    // roster in front of the pool) and kPool meant copying hundreds of MB, 50+ ms frames. Address space only: the
    // pages are touched as the pool fills.
    // (A browser's program pays for it: memory.grow is real there, 600 MB of it, and killed a phone's tab. It grows in steps.)
    if (kesslerEnabled && activeSatCount > 0 && !kPoolGrowsInSteps && !phone::active())
    {
        const size_t cap = kessler::WorldSettings{}.poolCapacity;
        satOrbits.reserve(poolIdx0() + cap);
        kPool.reserve(cap);
        kPoolGen.reserve(cap);
    }
    {
        // The launch block's entries (empty) and the launch state (async: a player breakup; the roster and so the
        // launch planes are unchanged and kept).
        FPROF_SCOPE("kr.launchInitBlock");
        launchInitBlock(async);
    }
    kPoolGpu = 0;
    kPoolSpan_ = {INT32_MAX, INT32_MIN};
    kDirtyPool.clear();
    kDirtyPoolHead = 0;
    kDirtyRoster.clear();
    kDirtyRosterSorted = 0;
    kRosterFullUpload = true;
    kFrontier = startT;
    kWorldStart = startT;
    kWorkerDone = false;
    if (selectedSatIndex >= (int)poolIdx0())
        selectedSatIndex = -1;
    if (followActive && followSatIndex >= (int)poolIdx0()) // its piece may not exist in the new history
        stopFollowHere("Go to ended: followed debris is being recomputed.");
    if (!kesslerEnabled || activeSatCount == 0)
    {
        kWorkerDone = true;
        return;
    }

    const double raanAnchorT = (double)simInitDayJ2000 * 86400.0 + simInitSecInDay;
    {
        FPROF_SCOPE("kr.rosterLifeCapacity");
        rosterLifeEnsure(); // the deployment era: who is there when (the world needs it)
        kLifeHashKey = rosterLifeKey;
        kesslerEnsureCapacity(ctx, std::max<size_t>(16384, kPoolCap));
    }
    const double tNow = (double)simDayJ2000 * 86400.0 + simSecInDay;
    // The world's build, its cache read and (a breakup before the CME) its first step: a pure function of these
    // inputs. On the main thread (async false), or (2026-10-21, a player breakup with no rollback point: ~220 ms) on a
    // thread of its own while sim time holds; kesslerRestartPoll installs the worker when it is done.
    auto job = [this, mainSet = kesslerWorldSet_.empty(), baseTypes = firstSetType_, userEvents, keepEngineBefore, keptEngine = std::move(keptEngine), keptPak = std::move(keptPak), snapPath = snapRestore, snapOk = kesslerSnapshots && kSnapsKept, snapDir = kesslerSnapDir(), pool0 = poolIdx0(), nRoster = activeSatCount, keptFrontier, startT, syncUntil,
                raanAnchorT, tNow]() mutable -> RestartOut {
        RestartOut out;
        std::unique_ptr<KesslerWorker, KesslerWorkerDelete> wk(new KesslerWorker());
        buildWorld(*this, wk->w, satOrbits, activeSatCount, constellations, satTypes, raanAnchorT, kFuryArriveT,
                   kesslerRateMult, kesslerAvoidance, kesslerHorizonYears, kDebrisType, kDebrisConst, kDebrisKit);
        uint64_t hashParts[4] = {};
        out.hash = worldHash(wk->w, baseTypes, hashParts);
        {
            char hb[200];
            snprintf(hb, sizeof(hb), "kessler: world %016llx (settings^era %016llx, era %016llx, +types %016llx, roster %016llx, pool %u)",
                     (unsigned long long)out.hash, (unsigned long long)hashParts[0], (unsigned long long)hashParts[1],
                     (unsigned long long)hashParts[2], (unsigned long long)hashParts[3], (unsigned)wk->w.s.poolCapacity);
            Log::line(hb);
        }
        const std::filesystem::path ex = std::filesystem::path(Paths::exeDir()) / "kessler_prebake";
        // (2026-11-18, h01) The staleness check: which prebakes ship next to the exe, whether one is this world's
        // (a stale one made every Sun's Fury past the user's own cache compute live, ~1 s per simulated day).
        {
            std::error_code ec;
            out.prebakeChecked = true;
            out.prebakeShipped.clear();
            for (const auto &de : std::filesystem::directory_iterator(ex, ec))
            {
                const std::string fn = de.path().filename().string();
                if (fn.rfind("suns_fury_", 0) == 0 && de.path().extension() == ".pak" && fn.size() == 30)
                    out.prebakeShipped.push_back(fn.substr(10, 16));
            }
            std::sort(out.prebakeShipped.begin(), out.prebakeShipped.end());
            KesslerCacheHead ph;
            out.prebakeMatches = readCacheHead(ex / cacheName(out.hash), out.hash, ph);
            out.prebakeFrontier = out.prebakeMatches ? ph.frontier : 0.0;
            static std::atomic<uint64_t> warnedFor{0}; // (once per world, not at every restart)
            // (a roster set other than the main one has no prebake by design: computed live, no warning)
            if (!out.prebakeMatches && mainSet && warnedFor.exchange(out.hash) != out.hash)
            {
                std::string sh;
                for (const std::string &s : out.prebakeShipped)
                    sh += (sh.empty() ? "" : ", ") + s;
                Log::line("kessler: WARNING the shipped prebake (kessler_prebake/: " + (sh.empty() ? std::string("none") : sh) +
                          ") is not this world's (" + cacheName(out.hash) +
                          "): past the user cache the Sun's Fury is computed live (~1 s per day). Settings that "
                          "differ from the defaults do this; at the defaults the prebake is stale: "
                          "tools/make_kessler_prebake.py");
            }
        }
        if (const char *e = std::getenv("SATLIGHTSIM_KESSLER_PARALLEL"))
            wk->w.parallelApply = std::atoi(e) != 0;
        if (const char *e = std::getenv("SATLIGHTSIM_KESSLER_PREP"))
            wk->w.prepAhead = std::atoi(e) != 0;
        if (const char *e = std::getenv("SATLIGHTSIM_KESSLER_BLAST")) // 0: a player breakup alone (before / after)
            wk->w.s.blast = std::atoi(e) != 0;
        if (const char *e = std::getenv("SATLIGHTSIM_KESSLER_DEFER"))
            wk->w.deferInBatch = std::atoi(e) != 0;
        wk->w.s.startT = startT;
        wk->w.reset();
        wk->tEnd = kFuryArriveT + wk->w.s.horizonS;
#ifdef __EMSCRIPTEN__
        // (a page's 4 GB end between day 78 and day 125, and the page with them; later on the debris there is keeps its orbits)
        wk->tEnd = std::min(wk->tEnd, kFuryArriveT + 60.0 * 86400.0);
#endif

        // The engine's events: those kept from the run being replaced, else the cache: the longest of the user's own
        // (user data) and the prebake shipped next to the exe (kessler/, 2026-10-28), else none. Without player events
        // the history is a pure function of the settings, so the cache serves a replay after time went back too. With
        // them, it serves only up to the first one's step (past it the history is another).
        double replayUntil = startT;
        bool usedCache = false;
        if (keepEngineBefore >= 0.0)
        {
            replayUntil = keptFrontier;
            if (!keptPak.empty())
            {
                wk->reader = std::make_unique<kessler::EngineEventReader>();
                std::string why;
                if (!wk->reader->open(std::move(keptPak), &why))
                {
                    Log::line("kessler: the kept events do not read back (" + why + "): sampling");
                    wk->reader.reset();
                    replayUntil = startT;
                }
            }
        }
        if (startT >= kFuryArriveT && (keepEngineBefore < 0.0 || userEvents.empty())) // a pre-CME breakup: no cache
        {
            KesslerCacheHead best, h;
            const std::filesystem::path ud = std::filesystem::path(Paths::userDataDir()) / "kessler";
            int bestSrc = 0; // 1 user cache, 2 shipped prebake
            for (const std::filesystem::path &c : {ud / cacheName(out.hash), ex / cacheName(out.hash),
                                                   ud / cacheName(out.hash, ".bin")})
                if (readCacheHead(c, out.hash, h) && h.frontier > best.frontier)
                {
                    best = h;
                    bestSrc = c.parent_path() == ex ? 2 : 1;
                }
            double cap = 1e300;
            for (const kessler::Event &e : userEvents)
                cap = std::min(cap, wk->w.stepStart(e.t));
            const double useTo = std::min(best.frontier, cap);
            if (!best.path.empty() && useTo > replayUntil)
            {
                std::vector<kessler::Event> cached;
                usedCache = true;
                if (best.pak)
                {
                    keptEngine.clear();
                    wk->reader.reset();
                    wk->prebakePath = best.path;
                    replayUntil = useTo;
                }
                else if (readCacheBin(best.path, cached))
                {
                    wk->reader.reset();
                    keptEngine = std::move(cached);
                    replayUntil = useTo;
                }
                Log::line("kessler: cache " + best.path.string() + ": " + std::to_string((int)((best.frontier - kFuryArriveT) / 86400.0)) +
                          " days");
                out.cacheSource = bestSrc == 2 ? "prebake" : "user";
            }
            else if (keepEngineBefore < 0.0)
                Log::line("kessler: no cache " + cacheName(out.hash) + " - simulating from the storm");
        }
        // Align the replay boundary to the engine's steps.
        replayUntil = kFuryArriveT + std::floor((replayUntil - kFuryArriveT) / wk->w.s.stepS) * wk->w.s.stepS;
        std::vector<kessler::Event> pend = kessler::stormSeedEvents(wk->w, kFuryArriveT, kStormSeed);
        for (const kessler::Event &e : userEvents)
            pend.push_back(e);
        for (const kessler::Event &e : keptEngine)
            if (e.t < replayUntil)
                pend.push_back(e);
        kessler::sortPending(pend, 0, wk->w);
        wk->pending = std::move(pend);
        wk->replayUntil = replayUntil;
        // (2026-10-29) Snapshots: the default history only (no player events, the world starting at the CME).
        wk->snapOn = snapOk && userEvents.empty() && startT == kFuryArriveT;
        if (wk->snapOn)
        {
            wk->snapHash = out.hash;
            wk->snapDir = snapDir;
            wk->archOpen();
            if (wk->snapOn)
                for (const SnapHead &h : listSnaps(snapDir, out.hash))
                    wk->snapHave.push_back(h.frontier);
        }
        if (wk->snapOn && !snapPath.empty())
        {
            const auto q0 = std::chrono::steady_clock::now();
            SnapHead sh;
            bool ok = readSnapHead(snapPath, out.hash, sh) && wk->archCount >= sh.streams &&
                      sh.pendingNext <= wk->pending.size();
            if (ok)
            {
                std::FILE *f = std::fopen(snapPath.string().c_str(), "rb");
                ok = f != nullptr;
                std::string why;
                if (ok)
                {
                    std::vector<char> buf(8u << 20);
                    std::setvbuf(f, buf.data(), _IOFBF, buf.size());
                    kesslerSeek64(f, 40, SEEK_SET); // (the head: magic, version, hash, frontier, streams, pendingNext)
                    ok = wk->w.loadState(f, why) && wk->w.frontier == sh.frontier;
                    std::fclose(f);
                }
                // The scripted events applied by then are the first pendingNext (sortPending's order: by step).
                for (size_t k = 0; ok && k < wk->pending.size(); ++k)
                    ok = (k < sh.pendingNext) == (wk->pending[k].t <= sh.frontier);
                if (ok)
                {
                    wk->pendingNext = (size_t)sh.pendingNext;
                    // The streams made before it whose windows the mirror can still show (it keeps 30 days back, and a
                    // day's streams serve 12 days: kesslerPruneOldIndexes).
                    const int32_t cutSec = wk->w.secOf(std::min(tNow, sh.frontier)) - 30 * 86400;
                    const int32_t dayCut = (int32_t)std::floor(cutSec / 86400.0) - 12;
                    std::FILE *a = std::fopen(archFileName(snapDir, out.hash).string().c_str(), "rb");
                    ok = a != nullptr;
                    if (ok)
                    {
                        kesslerSeek64(a, (long long)kArchHead, SEEK_SET);
                        std::vector<kessler::SmallStream> chunk(1u << 16);
                        uint64_t left = sh.streams;
                        while (ok && left > 0)
                        {
                            const size_t n = (size_t)std::min<uint64_t>(left, chunk.size());
                            ok = std::fread(chunk.data(), sizeof(kessler::SmallStream), n, a) == n;
                            for (size_t q = 0; ok && q < n; ++q)
                            {
                                const int32_t w0 = chunk[q].deathSec - chunk[q].halfS();
                                const int32_t day = (w0 >= 0 ? w0 : w0 - 86399) / 86400; // (kesslerAddStreams' key)
                                if (day >= dayCut)
                                {
                                    out.snapStreams[day].push_back(chunk[q]);
                                    ++out.snapStreamCount;
                                }
                            }
                            left -= n;
                        }
                        std::fclose(a);
                    }
                }
                if (!ok)
                    Log::line("kessler: snapshot " + snapPath.filename().string() + " not usable (" + why + "): replaying from the start");
            }
            if (ok)
            {
                // The mirror's pool, generations and re-entry index, made here (kesslerRestartInstall swaps them in).
                const kessler::World &w = wk->w;
                out.snapPool = w.pool;
                out.snapGen = w.poolGen;
                auto idx = [&](uint32_t sat, int32_t sec) {
                    if (sec != kessler::kNever)
                        out.snapReentries[(int32_t)std::floor(sec / 3600.0)].push_back({sat, sec});
                };
                for (uint32_t j = 0; j < (uint32_t)w.pool.size(); ++j)
                    idx(pool0 + j, w.pool[j].decaySec);
                for (uint32_t i = 0; i < nRoster && i < w.rosterDecay.size(); ++i)
                    idx(i, w.rosterDecay[i]);
                out.fromSnap = true;
                std::error_code ec;
                std::filesystem::last_write_time(snapPath, std::filesystem::file_time_type::clock::now(), ec); // (recently used)
                out.snapLoadMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - q0).count();
                char msg[240];
                snprintf(msg, sizeof(msg), "kessler: restored snapshot %s: day %.0f, %zu events, %zu records, %zu streams, %.0f ms",
                         snapPath.filename().string().c_str(), (sh.frontier - kFuryArriveT) / 86400.0,
                         wk->w.events.size(), wk->w.pool.size(), out.snapStreamCount, out.snapLoadMs);
                Log::line(msg);
            }
            else
            {
                // (a failed read left the world half loaded: back to its start)
                wk->w.reset();
                wk->pendingNext = 0;
                out.snapStreams.clear();
                out.snapStreamCount = 0;
            }
        }
        out.cacheFrontier = (keepEngineBefore >= 0.0 && !usedCache) ? kFuryArriveT : replayUntil;
        out.replayUntil = replayUntil; // (2026-11-18) replayed, not computed: the cache's or the kept events' end
        wk->wantUntil = startT < kFuryArriveT ? tNow + 86400.0 : std::max(kFuryArriveT + 2.0 * 86400.0, tNow + 86400.0);
        wk->simNow = tNow;
        {
            char msg[200];
            snprintf(msg, sizeof(msg), "kessler: world %016llx: %u satellites, %zu pending events (replay to day %.1f)",
                     (unsigned long long)out.hash, activeSatCount, wk->pending.size(), (replayUntil - kFuryArriveT) / 86400.0);
            Log::line(msg);
        }
        // A breakup in the world's first steps (one before the CME starts the world at its own step): computed here,
        // so its debris is up as soon as the worker is.
        if (syncUntil > 0.0)
        {
            kessler::World &w = wk->w;
            const double to = w.stepStart(syncUntil) + w.s.stepS;
            if (to - w.frontier <= 2.0 * w.s.stepS)
            {
                const auto c0 = std::chrono::steady_clock::now();
                wk->keepCheckpoints();
                wk->simulateChunk(to, w.frontier >= wk->replayUntil);
                wk->publish();
                char msg[160];
                snprintf(msg, sizeof(msg), "kessler: breakup step computed in place (%.0f ms)",
                         std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - c0).count());
                Log::line(msg);
            }
        }
        out.wk = std::move(wk);
        return out;
    };
    if (!async)
    {
        RestartOut out = job();
        kesslerRestartInstall(out);
        return;
    }
    // On a phone the world (90 MB for the roster's 1.4 million satellites, and a thread) waits until it can matter:
    // until the storm nothing happens in it, and a player's breakup starts another. While kRestartLater is set there is
    // no worker, which every reader knows from the time a restart takes; sim time does not hold for it.
    if (phone::active() && userEvents.empty() && !kesslerWorldNeeded())
        kRestartLater = std::move(job);
    else
        kesslerRestartLaunch(std::move(job));
}

bool SatelliteSim::kesslerWorldNeeded() const
{
    // The worker keeps the world a minute of the warp ahead (kesslerSync), at least two days: four times that and a week.
    const double t = (double)simDayJ2000 * 86400.0 + simSecInDay;
    const double ahead = 7.0 * 86400.0 + 240.0 * std::abs((double)kTimeScales[timeScaleIdx]);
    return std::max(t + ahead, kWantFloor) > kWorldStart;
}

void SatelliteSim::kesslerRestartLaunch(std::function<RestartOut()> job)
{
    kRestartReady = false;
    kRestartBusy = true;
    kRestartT0 = std::chrono::steady_clock::now();
    kRestartThread = std::thread([this, job = std::move(job)] {
        kRestartOut = job();
        kRestartReady = true;
    });
}

void SatelliteSim::kesslerRestartInstall(RestartOut &out)
{
    kHash = out.hash;
    kCacheFrontier = out.cacheFrontier;
    kCacheSource = out.cacheSource;
    kReplayUntil = out.replayUntil;
    if (out.prebakeChecked)
    {
        kPrebakeShipped = out.prebakeShipped;
        kPrebakeMatches = out.prebakeMatches;
        kPrebakeFrontier = out.prebakeFrontier;
        kPrebakeChecked = true;
    }
    kWorker = std::move(out.wk);
    kEvents.src = &kWorker->w.events;
    if (out.fromSnap)
    {
        // (2026-10-29) Restored from a snapshot: the mirror at its frontier, from the world (before the worker starts).
        // Every slot shows its record at the snapshot (all born by then); going back before it replays (kHistPrunedUntil).
        const auto q0 = std::chrono::steady_clock::now();
        kessler::World &w = kWorker->w;
        kPool.swap(out.snapPool);
        kPoolGen.swap(out.snapGen);
        std::vector<kessler::PoolRec>().swap(out.snapPool);
        std::vector<uint32_t>().swap(out.snapGen);
        kPoolHist.clear();
        kGenBounds.clear();
        kFirstBounds.clear();
        kPoolUnborn.clear();
        kPoolHidden.clear();
    kRosterHolds.clear();
        kReentries.swap(out.snapReentries);
        for (uint32_t i = 0; i < activeSatCount && i < w.rosterDead.size(); ++i)
        {
            if (2ull * i + 1 >= kRosterWords.size())
                break;
            kRosterWords[2ull * i] = w.rosterDead[i];
            kRosterWords[2ull * i + 1] = w.rosterEnd[i];
            if (i < kRosterDecay.size())
                kRosterDecay[i] = w.rosterDecay[i];
        }
        kSmallStreams.swap(out.snapStreams);
        kSmallReHours.clear();
        kSmallStreamCount = out.snapStreamCount;
        kEvents.n = w.events.size();
        ++kEventsRev; // (the dust rings' cache rebuilds)
        kWorker->pubEvents = kWorker->outEventsEnd = kWorker->syncQEvEnd = kEvents.n;
        kFrontier = w.frontier;
        kWorker->syncQFrontier = kFrontier;
        kHistPrunedUntil = w.secOf(w.frontier);
        kHistPrunedAt = kShownSec = INT32_MIN;
        kPoolGpu = 0;
        kPoolSpan_ = {INT32_MAX, INT32_MIN};
        kDirtyPool.clear();
        kDirtyPoolHead = 0;
        if (ctx_)
            kesslerEnsureCapacity(*ctx_, kPool.size());
        ++kSnapRestores;
        kLastSnapLoadMs = out.snapLoadMs;
        kLastSnapInstallMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - q0).count();
        char msg[160];
        snprintf(msg, sizeof(msg), "kessler: mirror rebuilt from the snapshot in %.0f ms", kLastSnapInstallMs);
        Log::line(msg);
    }
    if (!phone::active())
    {
        kRosterLaw = kWorker->w.law; // (each satellite's kick and drag are made with the world: World::reset)
        kRosterLaw.resize(activeSatCount);
        kRosterFullUpload = true;
    }
    kWorker->publishPrune = !(std::getenv("SATLIGHTSIM_KESSLER_PUBLISH_PRUNE") &&
                              std::atoi(std::getenv("SATLIGHTSIM_KESSLER_PUBLISH_PRUNE")) == 0);
    kesslerBlastCollect();
    kWorker->startThread();
}

// The hits of the player's latest breakup, and of any other in its step (a rollback re-made them), from the world's log;
// those of earlier breakups are kept as they were read (the log behind them can hold millions of events).
void SatelliteSim::kesslerBlastCollect()
{
    if (!kWorker || kUserEvents.empty())
    {
        kBlastSeen.clear();
        return;
    }
    const kessler::World &w = kWorker->w;
    const double cut = w.stepStart(kUserEvents.back().t);
    kBlastSeen.erase(std::remove_if(kBlastSeen.begin(), kBlastSeen.end(), [&](const KBlastSeen &h) { return h.tRoot >= cut; }),
                     kBlastSeen.end());
    size_t k0 = w.events.size();
    while (k0 > 0 && w.events.tUpper(k0 - 1) >= cut)
        --k0;
    double tRoot = 0.0;
    for (size_t k = k0; k < w.events.size(); ++k)
    {
        if (!w.events.spilled(k))
            continue;
        const kessler::Event &e = w.events.spill(k);
        if (e.origin != kessler::ORIGIN_USER)
            continue;
        if (e.pad != kessler::kEvBlast)
        {
            tRoot = e.t; // (its hits follow it in the log)
            continue;
        }
        if (tRoot < cut)
            continue;
        const bool broke = e.kind == kessler::EV_EXPLOSION || e.catastrophic;
        const bool died = e.a < w.rosterDead.size() && w.rosterDead[e.a] == w.secOf(e.t);
        kBlastSeen.push_back({e.t, tRoot, e.a, (uint8_t)(broke ? 2 : died ? 1 : 0)});
    }
    std::sort(kBlastSeen.begin(), kBlastSeen.end(), [](const KBlastSeen &a, const KBlastSeen &b) { return a.t < b.t; });
}

int SatelliteSim::kesslerBlastCount(double tRoot, double tNow) const
{
    std::vector<uint32_t> s;
    for (const KBlastSeen &h : kBlastSeen)
        if (h.tRoot == tRoot && h.t <= tNow && std::find(s.begin(), s.end(), h.sat) == s.end())
            s.push_back(h.sat);
    return (int)s.size();
}

// Debris takes half a minute to the nearest satellite of a formation, minutes to the others: the toast says it when a hit
// lands (time running forward over it; a jump says nothing).
void SatelliteSim::kesslerBlastTell(double tNow)
{
    const double t0 = kBlastPrevT;
    kBlastPrevT = tNow;
    if (kBlastSeen.empty() || !(tNow > t0) || tNow - t0 > 120.0)
        return;
    const KBlastSeen *last = nullptr;
    int n = 0;
    for (const KBlastSeen &h : kBlastSeen)
        if (h.t > t0 && h.t <= tNow)
        {
            ++n;
            if (!last || h.what >= last->what)
                last = &h;
        }
    if (last)
        kesslerHitToast(*last, n);
}

void SatelliteSim::kesslerHitToast(const KBlastSeen &h, int n)
{
    const KBlastSeen *last = &h;
    std::string name = satLabel((int)last->sat);
    const size_t p = name.find(tx(Txt::TxtDead));
    if (p != std::string::npos)
        name.erase(p);
    if (n > 1)
        snprintf(screenshotToastText, sizeof(screenshotToastText), tx(Txt::FmtBlastHitMany), n);
    else
        snprintf(screenshotToastText, sizeof(screenshotToastText),
                 tx(last->what == 2 ? Txt::FmtBlastBroke : last->what == 1 ? Txt::FmtBlastDisabled : Txt::FmtBlastDamaged), name.c_str());
    screenshotToastTimer = 4.0f;
    screenshotToastWarn = false;
    Log::line(std::string("kessler: ") + screenshotToastText);
}

// An asynchronous restart: wait = true joins it now (another restart, shutdown, a roster rebuild); else installs it
// when it is done. True while one is still running.
bool SatelliteSim::kesslerRestartPoll(bool wait)
{
    if (kRestartLater)
    {
        if (wait) // (nobody needed it, and another comes or the app ends)
            kRestartLater = nullptr;
        else if (kesslerWorldNeeded())
        {
            kLifeHashKey = rosterLifeKey; // (the job reads the table of now)
            kesslerRestartLaunch(std::exchange(kRestartLater, nullptr));
        }
    }
    if (!kRestartBusy)
        return false;
    if (!wait && !kRestartReady.load())
        return true;
    kRestartThread.join();
    kRestartBusy = false;
    kesslerRestartInstall(kRestartOut);
    kRestartOut = RestartOut{};
    char msg[120];
    snprintf(msg, sizeof(msg), "kessler: restart on its thread done in %.0f ms",
             std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - kRestartT0).count());
    Log::line(msg);
    return false;
}

std::filesystem::path SatelliteSim::kesslerSnapDir() const
{
    return std::filesystem::path(Paths::userDataDir()) / "kessler";
}

bool SatelliteSim::kesslerSnapEligible() const
{
    return kesslerSnapshots && kSnapsKept && kesslerEnabled && kUserEvents.empty() && kWorldStart == kFuryArriveT && kHash != 0;
}

std::filesystem::path SatelliteSim::kesslerBestSnapshot(double lo, double hi) const
{
    std::filesystem::path best;
    double bestF = -1e300;
    const uint64_t have = archCountOf(archFileName(kesslerSnapDir(), kHash), kHash);
    for (const SnapHead &h : listSnaps(kesslerSnapDir(), kHash))
        if (h.frontier > lo && h.frontier <= hi && h.frontier > bestF && h.streams <= have)
        {
            best = h.path;
            bestF = h.frontier;
        }
    return best;
}

// ── Per frame ───────────────────────────────────────────────────────────────────────────────────
void SatelliteSim::kesslerWant(double tJ2000)
{
    kWantFloor = std::max(kWantFloor, tJ2000);
    if (kWorker && tJ2000 > kWorker->wantUntil.load())
        kWorker->wantUntil = tJ2000;
}

void SatelliteSim::kesslerSync(VulkanContext &ctx)
{
    FPROF_SCOPE("kesslerSync");
    kesslerRetireTick(ctx.device); // (after this frame's fence wait: buffers a growth replaced two frames ago go)
    if (kWorker)
        kWorker->w.events.reclaim(); // (old events' detail the worker dropped: freed here, between the main thread's reads)
    if (kRestartPending)
    {
        kRestartPending = false;
        spaceWeatherSetScriptedStorm(kesslerEnabled, kFuryArriveT, kFuryPeakKp);
        kesslerRestart(ctx, kUserEvents, -1.0);
    }
    if (kReplayPending && kWorker)
    {
        // Back past the retained generations of reused slots: rebuild the world by replaying its events (no sampling)
        // up to the current time. (2026-10-29) From the latest snapshot at or before it when there is one.
        kReplayPending = false;
        const double tNowJ = (double)simDayJ2000 * 86400.0 + simSecInDay;
        kSnapRestore = kesslerSnapEligible() ? kesslerBestSnapshot(kFuryArriveT, tNowJ) : std::filesystem::path();
        Log::line(std::string("kessler: time went back past the kept history of reused slots: replaying the cascade") +
                  (kSnapRestore.empty() ? "" : " from " + kSnapRestore.filename().string()));
        kesslerRestart(ctx, kUserEvents, kFrontier, -1.0, !kSnapRestore.empty());
    }
    if (kWorker && !kRestartBusy && kesslerSnapEligible())
    {
        // (2026-10-29) A jump far past the frontier: from the latest snapshot on the way, if one is far enough ahead.
        const double tNowJ = (double)simDayJ2000 * 86400.0 + simSecInDay;
        if (tNowJ > kFrontier + kSnapJumpS)
        {
            const std::filesystem::path sp = kesslerBestSnapshot(std::max(kFrontier, kWorker->syncQFrontier) + kSnapJumpS, tNowJ);
            if (!sp.empty())
            {
                kSnapRestore = sp;
                Log::line("kessler: jump past the frontier: restarting from " + sp.filename().string());
                kesslerRestart(ctx, kUserEvents, -1.0, -1.0, true);
            }
        }
        // While the player waits for a catch-up, a snapshot at the last 30-day mark 8 days before their time (once).
        if (kWorker && kWorker->snapOn && kWorker->userWaiting.load())
        {
            const double m = kFuryArriveT + std::floor((tNowJ - 8.0 * 86400.0 - kFuryArriveT) / kSnapGridS) * kSnapGridS;
            if (m >= kFuryArriveT + kSnapGridS && m > kFrontier && m != kSnapLastMarkT)
            {
                kSnapLastMarkT = m;
                kWorker->snapWant = m;
            }
        }
    }
    if (kesslerRestartPoll(false)) // a breakup's world still building on its thread (time holds meanwhile)
        return;
    if (!kRestartQueue.empty())
    {
        // (2026-10-21c) Breakups clicked while that world was building (they waited ~150 ms on the main thread for it):
        // now that it is in, each is applied as if clicked now - in place where it can be, else one more rebuild with
        // every player event in it (kUserEvents holds them all).
        FPROF_SCOPE("kessler.queuedBreakups");
        std::vector<kessler::Event> q;
        q.swap(kRestartQueue);
        for (const kessler::Event &ev : q)
            if (!kesslerBreakupInPlace(ev))
            {
                kesslerRestart(ctx, kUserEvents, ev.t, ev.t, true);
                return;
            }
    }
    if (!kWorker)
        return;
    kWorker->simNow = (double)simDayJ2000 * 86400.0 + simSecInDay;
    {
        // Lazy: keep the world a minute of the CURRENT time warp ahead of sim time (at least two days, and always the
        // storm's first two days), not the whole horizon at once. The target follows the warp DOWN too: it only grew,
        // so one burst at a fast warp (60 s x 1 week/s, capped at 400 days) left the worker computing hundreds of days
        // at full tilt long after the player was back at 1x — the late-cascade lag (issue 20261016_155342: frontier
        // day 342 at sim day 165). Explicit asks (harness waits) stay as a floor.
        const double t = (double)simDayJ2000 * 86400.0 + simSecInDay;
        const double ahead = std::clamp(60.0 * (double)kTimeScales[timeScaleIdx], 2.0 * 86400.0, 400.0 * 86400.0);
        const double want = std::max({kWorldStart < kFuryArriveT ? t + ahead : kFuryArriveT + 2.0 * 86400.0, t + ahead,
                                      kWantFloor});
        kWorker->wantUntil = want;
    }
    {
        // (2026-10-20) The worker's output goes into a queue the main thread works through within a time budget
        // (kesslerSyncProcess): at a fast warp a frame took up to ~200 ms here (hundreds of thousands of pool changes
        // at once). kFrontier is the frontier of what has been mirrored, so sim time holds (the banner) rather than
        // the frame freezing.
        KesslerWorker &W = *kWorker;
        // (2026-10-21) Never wait for the worker: if it is handing over a batch right now, take it next frame.
        std::unique_lock<std::mutex> lk(W.mx, std::try_to_lock);
        if (lk.owns_lock() &&
            (!W.outPool.empty() || W.outEventsEnd != W.syncQEvEnd || !W.outStreams.empty() || !W.outRoster.empty() ||
             (W.outFrontier > 0.0 && W.outFrontier != W.syncQFrontier)))
        {
            KesslerWorker::SyncBatch b;
            b.pool.swap(W.outPool);
            b.evEnd = W.outEventsEnd;
            W.syncQEvEnd = b.evEnd;
            b.prunedUntil = W.outPrunedUntil;
            W.outPrunedUntil = INT32_MIN;
            b.st.swap(W.outStreams);
            b.rd.swap(W.outRoster);
            b.frontier = W.outFrontier > 0.0 ? W.outFrontier : kFrontier;
            W.syncQFrontier = b.frontier;
            W.syncQ.push_back(std::move(b));
        }
    }
    const double tNow = (double)simDayJ2000 * 86400.0 + simSecInDay;
    const int32_t nowSec = (int32_t)std::clamp(std::floor(tNow - kFuryArriveT), -2147483000.0, 2147483000.0);
    {
        // (2026-10-28) While time is held at the mirrored frontier (the banner: the player is waiting for it, e.g. after a
        // jump past the CME replaying the prebake), the mirror takes a larger share of the frame.
        const double leadH = std::clamp(2.0 * (double)kTimeScales[timeScaleIdx], 2.0, 6.0 * 3600.0);
        const bool held = tNow >= kWorldStart && tNow + 1.0 >= kFrontier + leadH;
        kWorker->userWaiting = held;
        kesslerSyncProcess(nowSec, tNow, held ? kSyncBudgetHeldMs : kSyncBudgetMs);
        size_t backlog = 0;
        for (const auto &b : kWorker->syncQ)
            backlog += b.pool.size() - b.next;
        kWorker->syncBacklog = backlog;
        kWorker->cv.notify_all();
    }
    if (kWorker->done && !kWorkerDone && kWorker->syncQ.empty())
    {
        kWorkerDone = true;
        if (kUserEvents.empty() && kesslerWorldSet_.empty() && kWorker->w.frontier > kCacheFrontier + 1.0)
            writeCache(std::filesystem::path(Paths::userDataDir()) / "kessler" / cacheName(kHash), kHash, kWorker->w,
                       kWorker->w.frontier);
    }
    // Sim time moved: slots whose hands changed between the shown second and now show the other generation.
    // (2026-11-04, issue_20261030_180204 re-check: scrubbing back) A step BACK also revisits the generations born in the
    // second it lands in, whose event may be ahead of the new time again: with the old (lo, hi] range a jump from
    // te + 0.5 s (or the next second) back to te - 0.05 s left the breakup's pieces shown 50 ms early, a white starburst
    // of the collision's own debris before the impact. kFirstBounds is kept (pruned with the indexes after 30 days),
    // not dropped once its second was entered, so a rewind and a step forward gate the first records again too.
    const bool stepBack = tNow < kShownT;
    if (nowSec != kShownSec || stepBack)
    {
        const int32_t lo = std::min(kShownSec, nowSec), hi = std::max(kShownSec, nowSec);
        if (kShownSec != INT32_MIN)
        {
            FPROF_SCOPE("kessler.showGens");
            auto from = [&](const std::multimap<int32_t, uint32_t> &m) {
                return stepBack ? m.lower_bound(lo) : m.upper_bound(lo);
            };
            for (auto it = from(kGenBounds); it != kGenBounds.end() && it->first <= hi; ++it)
                kesslerShowGen(it->second, nowSec, tNow, kEvents.n);
            // A slot's first record has no history, so kGenBounds does not hold it: kFirstBounds does.
            for (auto it = from(kFirstBounds); it != kFirstBounds.end() && it->first <= hi; ++it)
                kesslerShowGen(it->second, nowSec, tNow, kEvents.n);
        }
    }
    kShownT = tNow;
    if (nowSec != kShownSec)
    {
        kShownSec = nowSec;
        if (nowSec < kHistPrunedUntil)
            kReplayPending = true;
        // Once a simulated day: drop generations that ended more than kHistKeepS ago (a reversal beyond replays).
        // (2026-10-20) ... and at most every 2 s of wall time: at 1 yr/s a simulated day passes every frame, and the walk
        // over every slot's history took ~40 ms late in a cascade. Pruning later only keeps more history.
        const auto nowWall = std::chrono::steady_clock::now();
        if (kPruneBucket == SIZE_MAX && (int64_t)nowSec - (int64_t)kHistPrunedAt > 86400 &&
            nowWall - kHistPruneWall > std::chrono::seconds(2))
        {
            kHistPruneWall = nowWall;
            kHistPrunedAt = nowSec;
            kPruneBucket = 0; // a pass starts (below, a few buckets a frame)
            kesslerPruneOldIndexes();
        }
    }
    // A generation born inside the shown second is shown once its own event's time (not the second's) arrives.
    kesslerShowUnborn(tNow);
    // ... and a roster satellite killed by a collision is drawn whole, in its own attitude, until the impact itself.
    kesslerTrimTick(tNow);
    kesslerRosterHold(nowSec, tNow);
    kesslerBlastTell(tNow);
    // (2026-10-28) ... and while sim time stands still (held at the frontier after a jump, paused) whenever the mirrored
    // frontier has moved a day since the last pass: generations keep arriving and all of them are older than "now". With
    // the shown second fixed the prune never ran, and a jump to day 600 held the mirror at ~33 GB.
    if (kPruneBucket == SIZE_MAX && kShownSec != INT32_MIN && kFrontier - kHistPruneFrontier > 86400.0)
    {
        const auto nowWall = std::chrono::steady_clock::now();
        if (nowWall - kHistPruneWall > std::chrono::seconds(2))
        {
            kHistPruneWall = nowWall;
            kHistPruneFrontier = kFrontier;
            kPruneBucket = 0;
            kesslerPruneOldIndexes();
        }
    }
    // (2026-10-21) The prune is a pass over kPoolHist's buckets, within ~1 ms a frame: in one go it was 16-48 ms late in
    // a cascade (millions of reused slots). A rehash between frames (slots added) moves entries between buckets, so a
    // pass may skip or revisit a few: pruning less only keeps more history, and kHistPrunedUntil is raised only for what
    // is dropped. The cut follows sim time (never older than now - kHistKeepS).
    if (kPruneBucket != SIZE_MAX)
    {
        FPROF_SCOPE("kessler.prune");
        const auto p0 = std::chrono::steady_clock::now();
        const int32_t cut = kShownSec - kHistKeepS;
        std::vector<uint32_t> keys;
        size_t steps = 0;
        while (kPruneBucket < kPoolHist.bucket_count())
        {
            keys.clear();
            for (auto lit = kPoolHist.begin(kPruneBucket); lit != kPoolHist.end(kPruneBucket); ++lit)
                keys.push_back(lit->first);
            ++kPruneBucket;
            for (uint32_t slot : keys)
            {
                auto it = kPoolHist.find(slot);
                if (it == kPoolHist.end())
                    continue;
                std::vector<KGen> &hist = it->second;
                size_t drop = 0;
                while (drop + 1 < hist.size() && hist[drop].rec.deathSec < cut && hist[drop + 1].rec.bornSec < cut)
                    ++drop;
                for (size_t d = 1; d <= drop; ++d)
                {
                    // hist[d] has no earlier generation any more: before its birth this slot cannot be shown.
                    kHistPrunedUntil = std::max(kHistPrunedUntil, hist[d].rec.bornSec);
                    auto range = kGenBounds.equal_range(hist[d].rec.bornSec);
                    for (auto b2 = range.first; b2 != range.second; ++b2)
                        if (b2->second == slot)
                        {
                            kGenBounds.erase(b2);
                            break;
                        }
                }
                if (drop > 0)
                    hist.erase(hist.begin(), hist.begin() + (ptrdiff_t)drop);
                if (hist.size() <= 1)
                    kPoolHist.erase(it);
            }
            if ((++steps & 255u) == 0u &&
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - p0).count() > 1.0)
                break;
        }
        if (kPruneBucket >= kPoolHist.bucket_count())
            kPruneBucket = SIZE_MAX; // the pass is done
    }
}

// Works through the queue of the worker's output, in order, for up to budgetMs of wall time (1e30: all of it).
void SatelliteSim::kesslerSyncProcess(int32_t nowSec, double tNow, double budgetMs)
{
    if (!kWorker)
        return;
    FPROF_SCOPE("kessler.syncPool");
    KesslerWorker &W = *kWorker;
    const auto t0 = std::chrono::steady_clock::now();
    auto over = [&] {
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() > budgetMs;
    };
    bool grew = false;
    bool stopped = false;
    while (!W.syncQ.empty() && !stopped)
    {
        KesslerWorker::SyncBatch &sb = W.syncQ.front();
        // The batch's events are in the log before its records are published: a record's event time is readable now.
        const size_t evSeen = std::max(kEvents.n, sb.evEnd);
        while (sb.next < sb.pool.size())
        {
            const KesslerWorker::OutPoolChange &c = sb.pool[sb.next];
            const uint32_t j = c.slot;
            // (2026-10-27) A new record past the GPU pool's capacity: the growth takes the buffers allocated ahead on a
            // worker (kesslerPreallocTick). While they are not ready the sync stops HERE (sim time holds at the mirrored
            // frontier, the banner), instead of the frame waiting on the allocation: at 1 d/s after the CME the pool went
            // from 40% to full in a few frames and the frame waited 24-59 ms (122 ms worst, hitch_check D). An unbounded
            // drain (a player breakup's rewind) still grows at once.
            if (c.isRecord && j >= kPoolCap && budgetMs < 1e29 && !kesslerGrowReady(j))
            {
                stopped = true;
                ++kGrowHolds;
                break;
            }
            ++sb.next;
            if (c.isRecord)
            {
                if (j >= kPool.size() || kPoolGen[j] == UINT32_MAX)
                {
                    // A new slot (or one skipped past earlier in this batch: a slot filled and reused before the next new
                    // one was appended). Slots in between stay empty (never alive) until their record arrives.
                    if (j >= kPool.size())
                    {
                        FPROF_SCOPE("kessler.syncGrow");
                        kessler::PoolRec empty{};
                        empty.bornSec = kessler::kNever;
                        empty.deathSec = kessler::kNever;
                        empty.decaySec = kessler::kNever;
                        const size_t old = kPool.size();
                        // (2026-10-20) Room in two steps: 128k records (a player's breakups), then the whole pool once
                        // a cascade passes that (it fills it to its cap). Grown a slot at a time, satOrbits (the 1.4M
                        // roster in front of the pool) was reallocated and copied again and again, 50+ ms each time,
                        // while a fast warp filled the pool.
                        // (kPool's own room: satOrbits makes the pool's entries on read, its capacity never counts them.)
                        if (kPool.capacity() < j + 1)
                        {
                            const size_t cap = std::max<size_t>(
                                j + 1, j + 1 <= 131072   ? 131072
                                       : kPoolGrowsInSteps || phone::active() ? std::min<size_t>(j + 1 + (j + 1) / 2, kessler::WorldSettings{}.poolCapacity)
                                                         : (size_t)kessler::WorldSettings{}.poolCapacity);
                            satOrbits.reserve(poolIdx0() + cap);
                            kPool.reserve(cap);
                            kPoolGen.reserve(cap);
                        }
                        kPool.resize(j + 1, empty);
                        kPoolGen.resize(j + 1, UINT32_MAX);
                        satOrbits.resize(poolIdx0() + j + 1);
                        for (size_t q = old; q < j; ++q)
                            kesslerSetPoolOrbit((uint32_t)q);
                    }
                    kPool[j] = c.rec;
                    kPoolGen[j] = c.gen;
                    kesslerSetPoolOrbit(j);
                    if (j < kPoolGpu)
                        kDirtyPool.push_back(j);
                    // The first record of a slot has no history: index its birth second (kGenBounds cannot), and gate
                    // it now if that second is the shown one (the shader's born gate is the whole second).
                    kFirstBounds.insert({c.rec.bornSec, j}); // (kept: a step back revisits it)
                    if (c.rec.bornSec == nowSec)
                        kesslerShowGen(j, nowSec, tNow, evSeen);
                    grew = true;
                }
                else
                {
                    // A reused slot: a later generation. Keep the earlier ones (the window) and show the right one now.
                    std::vector<KGen> &hist = kPoolHist[j];
                    if (hist.empty())
                        hist.push_back({kPoolGen[j], kPool[j]}); // without history the shown record is the latest
                    hist.push_back({c.gen, c.rec});
                    kGenBounds.insert({c.rec.bornSec, j});
                    if (selectedSatIndex == (int)(poolIdx0() + j) && c.rec.bornSec <= nowSec)
                        selectedSatIndex = -1; // that piece is gone; its slot holds another now
                    kesslerShowGen(j, nowSec, tNow, evSeen);
                }
                if (c.rec.decaySec != kessler::kNever)
                    kesslerIndexReentry(poolIdx0() + j, c.rec.decaySec);
            }
            else if (j < kPool.size())
            {
                // A death: of the shown generation, or of one kept in the history.
                auto it = kPoolHist.find(j);
                if (it != kPoolHist.end())
                    for (KGen &g : it->second)
                        if (g.gen == c.gen)
                            g.rec.deathSec = c.deathSec;
                if (kPoolGen[j] == c.gen)
                {
                    kPool[j].deathSec = c.deathSec;
                    if (j < kPoolGpu)
                        kDirtyPool.push_back(j);
                }
            }
            // (every 128: a reused slot's change — its history, kGenBounds, the re-entry index — is several us, and 1024 of
            // them overran the 3-ms budget to ~10 ms at 1 d/s after the CME; perf4-cpu 2026-10-24)
            if ((sb.next & 127u) == 0u && over())
            {
                stopped = true;
                break;
            }
        }
        if (stopped)
            break;
        FPROF_SCOPE("kessler.syncRosterEvents");
        // Roster changes, events and streams in pieces, each piece followed by a look at the clock. The batch's
        // frontier is taken only once all of it is in, so sim time holds (the banner) while a batch is half applied,
        // and what is shown at any second stays the same function of sim time as before.
        constexpr size_t kPiece = 4096;
        while (sb.rdNext < sb.rd.size() && !stopped)
        {
            const size_t e = std::min(sb.rd.size(), sb.rdNext + kPiece);
            for (; sb.rdNext < e; ++sb.rdNext)
            {
                const auto &d = sb.rd[sb.rdNext];
                if (2ull * d.sat + 1 < kRosterWords.size())
                {
                    kRosterWords[2 * d.sat] = d.dead;
                    kRosterWords[2 * d.sat + 1] = d.end;
                    if (d.sat < kRosterDecay.size())
                        kRosterDecay[d.sat] = d.decay;
                    if (d.sat < kRosterLaw.size())
                        kRosterLaw[d.sat] = d.law;
                    if (d.decay != kessler::kNever)
                        kesslerIndexReentry(d.sat, d.decay);
                    kDirtyRoster.push_back(d.sat);
                }
            }
            stopped = over();
        }
        // The events are the world's own storage (EventLog): the view's count moves (2026-10-28: no copy). The
        // generations dropped at publish make going back before their replacements' births a replay.
        kEvents.src = &W.w.events;
        kEvents.n = std::max(kEvents.n, sb.evEnd);
        kHistPrunedUntil = std::max(kHistPrunedUntil, sb.prunedUntil);
        while (sb.stNext < sb.st.size() && !stopped)
        {
            const size_t e = std::min(sb.st.size(), sb.stNext + kPiece);
            kesslerAddStreams(sb.st.data() + sb.stNext, e - sb.stNext);
            sb.stNext = e;
            stopped = over();
        }
        if (stopped)
            break;
        kFrontier = sb.frontier;
        W.syncQ.pop_front();
        if (over())
            break;
    }
    if (grew && ctx_)
    {
        satOrbits.reserve(poolIdx0() + kPool.size());
        kesslerEnsureCapacity(*ctx_, kPool.size(), true);
        kesslerPreallocTick(*ctx_);
    }
}

// ── Small fragments coming down (round 4) ──────────────────────────────────────────────────────────
void SatelliteSim::kesslerAddStreams(const kessler::SmallStream *v, size_t n)
{
    FPROF_SCOPE("kesslerAddStreams");
    for (size_t i = 0; i < n; ++i)
    {
        const kessler::SmallStream &ss = v[i];
        const int32_t w0 = ss.deathSec - ss.halfS();
        kSmallStreams[(w0 >= 0 ? w0 : w0 - 86399) / 86400].push_back(ss);
        // An hour already expanded that this stream reaches is out of date: the hours h with (h + 1) 3600 > w0 and
        // h 3600 < its end. (2026-10-21: found by range from the first such hour; it scanned every expanded hour per
        // stream.)
        if (kSmallReHours.empty())
            continue;
        const int64_t end = (int64_t)ss.deathSec + ss.halfS();
        int64_t h0 = (int64_t)w0 >= 0 ? (int64_t)w0 / 3600 : -((-(int64_t)w0 + 3599) / 3600); // floor(w0 / 3600)
        if ((h0 + 1) * 3600 <= (int64_t)w0)
            ++h0;
        for (auto it = kSmallReHours.lower_bound((int32_t)std::max<int64_t>(h0, INT32_MIN));
             it != kSmallReHours.end() && (int64_t)it->first * 3600 < end;)
            it = kSmallReHours.erase(it);
    }
    kSmallStreamCount += n;
}

// The small re-entries in hour hr (seconds from the epoch): each stream overlapping it spreads its fragments evenly over
// its window, so the hour holds count x overlap / width of them (the fraction rounded by a hash), each at a hashed
// second, point of its orbit and RAAN spread (the fragments' planes drift apart under differential J2 over ~a month).
const std::vector<SatelliteSim::KSmallRe> &SatelliteSim::kesslerSmallReHour(int32_t hr)
{
    FPROF_SCOPE("kesslerSmallReHour");
    auto found = kSmallReHours.find(hr);
    if (found != kSmallReHours.end())
        return found->second;
    std::vector<KSmallRe> &out = kSmallReHours[hr];
    const int64_t h0 = (int64_t)hr * 3600, h1 = h0 + 3600;
    const int32_t dLast = (int32_t)((h1 >= 0 ? h1 : h1 - 86399) / 86400);
    for (int32_t d = dLast - 11; d <= dLast; ++d) // windows are at most 10 days wide
    {
        auto it = kSmallStreams.find(d);
        if (it == kSmallStreams.end())
            continue;
        for (const kessler::SmallStream &ss : it->second)
        {
            const int64_t w0 = (int64_t)ss.deathSec - ss.halfS(), w1 = (int64_t)ss.deathSec + ss.halfS();
            const int64_t o0 = std::max(w0, h0), o1 = std::min(w1, h1);
            if (o1 <= o0)
                continue;
            const double lambda = (double)ss.count * (double)(o1 - o0) / (double)(w1 - w0);
            const uint64_t sd = ((uint64_t)ss.seed() << 32) ^ (uint64_t)(uint32_t)hr;
            const int n = (int)std::min(std::floor(lambda + kessler::hash01(sd, 0, 1)), 4000.0);
            for (int i = 0; i < n; ++i)
            {
                KSmallRe r;
                r.sec = (int32_t)(o0 + (int64_t)std::floor(kessler::hash01(sd, (uint64_t)i + 1, 2) * (double)(o1 - o0)));
                const double age = std::max((double)(r.sec - ss.bornSec), 0.0);
                const double spread = kessler::kTwoPi * std::min(age / (30.0 * 86400.0), 1.0);
                r.raan = (float)std::fmod(ss.raan() + (double)ss.raanDot * age +
                                              spread * (kessler::hash01(sd, (uint64_t)i + 1, 3) - 0.5),
                                          kessler::kTwoPi);
                r.incl = (float)ss.incl();
                r.u = (float)(kessler::kTwoPi * kessler::hash01(sd, (uint64_t)i + 1, 4));
                r.massKg = (float)(ss.massKg() * std::exp(0.5 * kessler::hashNormal(sd, (uint64_t)i + 1, 5)));
                r.seed = (uint32_t)(sd * 0x9E3779B97F4A7C15ull >> 32) ^ (uint32_t)i * 0x85EBCA6Bu;
                out.push_back(r);
            }
        }
    }
    // By second: a frame takes its 200-s window by binary search (tens of thousands an hour late in the cascade).
    std::sort(out.begin(), out.end(), [](const KSmallRe &x, const KSmallRe &y) { return x.sec < y.sec || (x.sec == y.sec && x.seed < y.seed); });
    return out;
}

// (2026-10-27) The sets that bind the pool's buffers, re-pointed at the new ones during a frame: swapped for fresh copies
// (no drain of the frames in flight), else written in place (which drains them).
void SatelliteSim::kesslerGrowDescriptors(VulkanContext &ctx)
{
    FPROF_SCOPE("kessler.growDescriptors");
    if (!swapSatRosterDescriptors(ctx))
        writeSatRosterDescriptors(ctx);
}

void SatelliteSim::kesslerEnsureCapacity(VulkanContext &ctx, size_t records, bool inFrame)
{
    FPROF_SCOPE("kesslerEnsureCapacity");
    if (records <= kPoolCap && kesslerBuf != VK_NULL_HANDLE)
        return;
    // Grow by quadrupling, but never past the world's cap (records beyond it are never made).
    const uint32_t maxCap = kessler::WorldSettings{}.poolCapacity;
    uint32_t cap = kPoolCap;
    while (cap < records)
        cap = (uint32_t)std::min<uint64_t>((uint64_t)cap * 4, 0x7FFFFFF0ull); // (x4 since 2026-10-20)
    if (records <= maxCap)
        cap = std::min(cap, maxCap);
    // (2026-10-21) Growing during a frame (the mirror's sync, kesslerSyncProcess): no device wait and no synchronous
    // re-upload. The new buffers are made, this frame's command buffer copies the old ones' contents into them on the
    // GPU (kesslerRecordUploads, before anything reads them), and the old buffers are destroyed once that frame's fence
    // has passed (kesslerRetireTick). Every record already up stays up (kPoolGpu kept), the launch block too. Each
    // growth stalled the frame 20-30 ms on vkDeviceWaitIdle + the synchronous roster upload + re-sending every record.
    if (inFrame && kesslerBuf != VK_NULL_HANDLE && kPoolBaseBuf != VK_NULL_HANDLE && satVisibleBuf != VK_NULL_HANDLE &&
        kGrowCopy.oldK == VK_NULL_HANDLE)
    {
        const VkDeviceSize oldK = 4ull * ((VkDeviceSize)kPoolWord0 + 16ull * kPoolCap), oldB = 16ull * kPoolCap;
        kGrowCopy.oldK = kesslerBuf;
        kGrowCopy.oldB = kPoolBaseBuf;
        kGrowCopy.bytesK = oldK;
        kGrowCopy.bytesB = oldB;
        kRetired.push_back({kesslerBuf, kesslerMem, kRetireFrame});
        kRetired.push_back({kPoolBaseBuf, kPoolBaseMem, kRetireFrame});
        kRetired.push_back({satVisibleBuf, satVisibleMem, kRetireFrame});
        kRetired.push_back({satVisibleIdxBuf, satVisibleIdxMem, kRetireFrame});
        // The buffers the worker allocated ahead (kesslerPreallocTick), when they are big enough.
        if (kPreFut.valid())
        {
            KPrealloc p;
            {
                FPROF_SCOPE("kessler.growWaitPrealloc"); // (the allocation itself; the descriptors are timed apart)
                p = kPreFut.get();
            }
            if (p.cap >= cap && p.poolWord0 == kPoolWord0 && p.k != VK_NULL_HANDLE)
            {
                kPoolCap = p.cap;
                satVisibleBuf = p.vis;
                satVisibleMem = p.visM;
                satVisibleIdxBuf = p.idx;
                satVisibleIdxMem = p.idxM;
                kesslerBuf = p.k;
                kesslerMem = p.kM;
                kPoolBaseBuf = p.b;
                kPoolBaseMem = p.bM;
                kesslerGrowDescriptors(ctx);
                char msg[200];
                snprintf(msg, sizeof(msg),
                         "kessler: GPU pool capacity %u records (%.0f MB; allocated ahead in %.1f ms, copied on the GPU)",
                         kPoolCap, (double)kPoolCap * (64 + 16 + sizeof(GpuSatVisible) + 4) / (1024.0 * 1024.0), p.ms);
                Log::line(msg);
                return;
            }
            for (auto [bb, mm] : {std::pair{p.vis, p.visM}, {p.idx, p.idxM}, {p.k, p.kM}, {p.b, p.bM}})
                if (bb != VK_NULL_HANDLE)
                    kRetired.push_back({bb, mm, kRetireFrame}); // (never used: destroyed with the others)
        }
        kPoolCap = cap;
        const VkDeviceSize slots = visibleCapacity();
        {
            FPROF_SCOPE("kessler.growAlloc");
            ctx.createBuffer(sizeof(GpuSatVisible) * (VkDeviceSize)visibleRecords(),
                             VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                             VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, satVisibleBuf, satVisibleMem);
            ctx.createBuffer(sizeof(uint32_t) * (slots + phoneNearWords()), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                             VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, satVisibleIdxBuf, satVisibleIdxMem);
            ctx.createBuffer(4ull * ((VkDeviceSize)kPoolWord0 + 16ull * kPoolCap),
                             VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                                 VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                             VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, kesslerBuf, kesslerMem);
            ctx.createBuffer(16ull * kPoolCap,
                             VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                                 VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                             VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, kPoolBaseBuf, kPoolBaseMem);
        }
        kesslerGrowDescriptors(ctx);
        char msg[200];
        snprintf(msg, sizeof(msg), "kessler: GPU pool capacity %u records (%.0f MB; grown in frame, copied on the GPU)",
                 kPoolCap, (double)kPoolCap * (64 + 16 + sizeof(GpuSatVisible) + 4) / (1024.0 * 1024.0));
        Log::line(msg);
        return;
    }
    vkDeviceWaitIdle(ctx.device);
    kGrowCopy = {}; // (an in-frame growth's copy not recorded yet: everything is uploaded again below)
    kesslerPreallocDrop(ctx.device, false); // (sized for the old layout or capacity)
    // The visible list holds every satellite: it grows with the pool. Its contents are per frame.
    VkBuffer bufs[] = {satVisibleBuf, satVisibleIdxBuf, kesslerBuf, kPoolBaseBuf};
    VmaAllocation mems[] = {satVisibleMem, satVisibleIdxMem, kesslerMem, kPoolBaseMem};
    for (int i = 0; i < 4; ++i)
    {
        vkDestroyBuffer(ctx.device, bufs[i], nullptr);
        vmaFreeMem(ctx.device, mems[i], nullptr);
    }
    kPoolCap = cap;
    const VkDeviceSize slots = visibleCapacity();
    ctx.createBuffer(sizeof(GpuSatVisible) * (VkDeviceSize)visibleRecords(), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                     VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, satVisibleBuf, satVisibleMem);
    ctx.createBuffer(sizeof(uint32_t) * (slots + phoneNearWords()), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                     VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, satVisibleIdxBuf, satVisibleIdxMem);
    // Roster words: dead / end seconds (2 per satellite), then the deployment era's born / gone seconds (2 more,
    // rosterLife), then what each one's orbit does over time (kLawWords: kessler::RosterLaw and its trim; none on a phone,
    // where nothing dies: sat_orbit.comp rosterLawAt), then the launch block.
    kLawWord0 = (4u * std::max<uint32_t>(activeSatCount, 1) + 3u) & ~3u;
    kLaunchWord0 = phone::active() ? kLawWord0 : (kLawWord0 + kLawWords * std::max<uint32_t>(activeSatCount, 1) + 3u) & ~3u;
    kPoolWord0 = kLaunchWord0 + 16u * kLaunchCap;
    ++kesslerBufGen;
    ctx.createBuffer(4ull * ((VkDeviceSize)kPoolWord0 + 16ull * kPoolCap),
                     VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                     VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, kesslerBuf, kesslerMem);
    ctx.createBuffer(16ull * kPoolCap,
                     VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                     VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, kPoolBaseBuf, kPoolBaseMem);
    writeSatRosterDescriptors(ctx);
    kesslerUploadAllSync(ctx);
    char msg[160];
    snprintf(msg, sizeof(msg), "kessler: GPU pool capacity %u records (%.0f MB)", kPoolCap,
             (double)kPoolCap * (64 + 16 + sizeof(GpuSatVisible) + 4) / (1024.0 * 1024.0));
    Log::line(msg);
}

// After (re)allocating: the roster's end seconds now (synchronously), the records progressively
// (kesslerRecordUploads, from record 0).
void SatelliteSim::kesslerUploadAllSync(VulkanContext &ctx)
{
    kPoolGpu = 0;
    kPoolSpan_ = {INT32_MAX, INT32_MIN};
    kDirtyPool.clear();
    kDirtyPoolHead = 0;
    kDirtyRoster.clear();
    kDirtyRosterSorted = 0;
    kRosterFullUpload = false;
    if (kRosterWords.size() < 2ull * activeSatCount)
        kRosterWords.resize(2ull * activeSatCount, kessler::kNever);
    const VkDeviceSize deadBytes = 8ull * std::max<uint32_t>(activeSatCount, 1),
                       lawBytes = 4ull * (kLaunchWord0 - kLawWord0), bytes = deadBytes + lawBytes;
    VkBuffer st;
    VmaAllocation sm;
    ctx.createBuffer(bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                     VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, st, sm);
    void *m = nullptr;
    vmaMapMem(ctx.device, sm, 0, bytes, 0, &m);
    if (activeSatCount > 0)
        memcpy(m, kRosterWords.data(), 8ull * activeSatCount);
    else
        memset(m, 0x7F, deadBytes);
    if (lawBytes > 0)
    {
        uint32_t *w = (uint32_t *)((char *)m + deadBytes);
        memset(w, 0, lawBytes);
        for (uint32_t i = 0; i < activeSatCount; ++i)
            kesslerLawWords(i, w + (size_t)kLawWords * i);
    }
    vmaUnmapMem(ctx.device, sm);
    VkCommandBuffer cmd = ctx.beginOneTimeCommands();
    const VkBufferCopy region[2] = {{0, 0, deadBytes}, {deadBytes, 4ull * kLawWord0, lawBytes}};
    vkCmdCopyBuffer(cmd, st, kesslerBuf, lawBytes > 0 ? 2 : 1, region);
    // The launch records: all zero = hidden (born = death = 0) until SatelliteSimLaunches.cpp writes them.
    vkCmdFillBuffer(cmd, kesslerBuf, 4ull * kLaunchWord0, 64ull * kLaunchCap, 0u);
    ctx.endOneTimeCommands(cmd);
    vkDestroyBuffer(ctx.device, st, nullptr);
    vmaFreeMem(ctx.device, sm, nullptr);
    rosterLifeUpload(ctx); // the deployment era's born / gone words
    if (kStageBuf == VK_NULL_HANDLE)
    {
        // One per frame slot (frames in flight): the frame's copies read this slot's staging.
        ctx.slotted(&kStageBuf, &kStageMem, &kStageMapped, kStageBytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, "kesslerStage");
    }
}

// (2026-10-21) Allocates the next growth's buffers on a worker once the pool passes 40% of its capacity (one at a time).
void SatelliteSim::kesslerPreallocTick(VulkanContext &ctx, bool force)
{
    const uint32_t maxCap = kessler::WorldSettings{}.poolCapacity;
    if (kPreFut.valid() || kesslerBuf == VK_NULL_HANDLE || kPoolCap >= maxCap ||
        (!force && kPool.size() * 5 < (size_t)kPoolCap * 2))
        return;
    const uint32_t cap = (uint32_t)std::min<uint64_t>((uint64_t)kPoolCap * 4, maxCap);
    const VkDeviceSize slots = (VkDeviceSize)std::max<uint32_t>(activeSatCount, 1u) + kLaunchCap + cap + kCitySpriteMax;
    const uint32_t word0 = kPoolWord0;
    VulkanContext *c = &ctx;
    kPreCap = cap;
    kPreFut = std::async(std::launch::async, [c, cap, slots, word0, nearW = phoneNearWords(), more = visibleRecords() - visibleCapacity()]() {
        const auto t0 = std::chrono::steady_clock::now();
        KPrealloc p;
        p.cap = cap;
        p.poolWord0 = word0;
        c->createBuffer(sizeof(GpuSatVisible) * (slots + more), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                        VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, p.vis, p.visM);
        c->createBuffer(sizeof(uint32_t) * (slots + nearW), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                        VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, p.idx, p.idxM);
        c->createBuffer(4ull * ((VkDeviceSize)word0 + 16ull * cap),
                        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                        VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, p.k, p.kM);
        c->createBuffer(16ull * cap,
                        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                        VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, p.b, p.bM);
        p.ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        return p;
    });
}

// (2026-10-27) Whether the sync may append record slot (at or past kPoolCap) now. Ready: the allocation made ahead is
// done; the pool grows here, mid-sync, onto it (copied on the GPU this frame). Not ready (or none started: one is
// started now): false, and the caller holds the sync (sim time holds at the frontier) until a later frame.
bool SatelliteSim::kesslerGrowReady(uint32_t slot)
{
    if (!ctx_ || kesslerBuf == VK_NULL_HANDLE)
        return true;
    if (kGrowCopy.oldK != VK_NULL_HANDLE)
        return false; // grown once this frame already: the copy is recorded with this frame's uploads
    if (!kPreFut.valid())
    {
        kesslerPreallocTick(*ctx_, true);
        return !kPreFut.valid(); // (none possible: at the world's cap, the sync's own growth handles it)
    }
    if (kPreFut.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
        return false;
    if ((size_t)slot + 1 > kPreCap)
        return true; // (cannot happen: the sync stops at every capacity; the growth then allocates in the frame)
    kesslerEnsureCapacity(*ctx_, (size_t)slot + 1, true);
    return true;
}

// Waits for an allocation in flight and gets rid of it (destroyed now, or with the retired buffers).
void SatelliteSim::kesslerPreallocDrop(VkDevice device, bool retire)
{
    if (!kPreFut.valid())
        return;
    const KPrealloc p = kPreFut.get();
    for (auto [bb, mm] : {std::pair{p.vis, p.visM}, {p.idx, p.idxM}, {p.k, p.kM}, {p.b, p.bM}})
        if (bb != VK_NULL_HANDLE)
        {
            if (retire)
                kRetired.push_back({bb, mm, kRetireFrame});
            else
            {
                vkDestroyBuffer(device, bb, nullptr);
                vmaFreeMem(device, mm, nullptr);
            }
        }
}

// (2026-10-21) Buffers a grown pool replaced: destroyed once the frame that last used them (the one that copied out of
// them) has finished, i.e. from the next frame on (one frame in flight; this runs after the frame's fence wait).
void SatelliteSim::kesslerRetireTick(VkDevice device, bool all)
{
    FPROF_SCOPE("kessler.retire");
    ++kRetireFrame;
    // (2026-10-21c) Freed on a thread: vmaFreeMem of the old pool's ~140-550 MB took 10-25 ms of the frame two frames
    // after each growth (1 yr/s after the CME). The buffers are no longer used by any command buffer; freeing other
    // objects from another thread is allowed (only the objects themselves need external synchronisation).
    std::vector<KRetired> due;
    for (size_t i = 0; i < kRetired.size();)
        // Once every frame that could use them has finished (frames in flight: the frame that retired them and
        // the one before it may still be on the GPU).
        if (all || kRetired[i].frame + (ctx_ ? ctx_->framesInFlight : 1u) < kRetireFrame)
        {
            due.push_back(kRetired[i]);
            kRetired[i] = kRetired.back();
            kRetired.pop_back();
        }
        else
            ++i;
    if (kRetireThread.joinable() && (all || !due.empty()))
        kRetireThread.join();
    if (due.empty())
        return;
    auto freeAll = [device, due = std::move(due)]() {
        for (const KRetired &r : due)
        {
            vkDestroyBuffer(device, r.buf, nullptr);
            vmaFreeMem(device, r.mem, nullptr);
        }
    };
    if (all)
        freeAll();
    else
        kRetireThread = std::thread(std::move(freeAll));
}

// A roster satellite's words in the buffer's law block (sat_orbit.comp rosterLaw).
void SatelliteSim::kesslerLawWords(uint32_t i, uint32_t *w) const
{
    if (i < kRosterLaw.size())
        memcpy(w, &kRosterLaw[i], sizeof(kessler::RosterLaw));
    else
    {
        const kessler::RosterLaw none{};
        memcpy(w, &none, sizeof(none));
    }
    const auto it = kTrimSent.find(i);
    const float trim = it != kTrimSent.end() ? it->second : 0.0f;
    memcpy(w + 4, &trim, 4);
}

void SatelliteSim::kesslerRecordUploads(VkCommandBuffer cmd)
{
    FPROF_SCOPE("kesslerRecordUploads");
    if (kesslerBuf == VK_NULL_HANDLE || !kStageMapped)
        return;
    if (kGrowCopy.oldK != VK_NULL_HANDLE)
    {
        // A pool grown this frame: the old buffers' contents (roster words, deployment era, launch block, the records
        // and their phase bases) into the new ones, before this frame's uploads and anything that reads them.
        const VkBufferCopy rk{0, 0, kGrowCopy.bytesK}, rb{0, 0, kGrowCopy.bytesB};
        vkCmdCopyBuffer(cmd, kGrowCopy.oldK, kesslerBuf, 1, &rk);
        vkCmdCopyBuffer(cmd, kGrowCopy.oldB, kPoolBaseBuf, 1, &rb);
        VkMemoryBarrier gb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        gb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        gb.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_SHADER_READ_BIT |
                           VK_ACCESS_SHADER_WRITE_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &gb, 0, nullptr,
                             0, nullptr);
        kGrowCopy = {};
    }
    if (kRosterFullUpload)
    {
        // A restart: every roster end second again (the GPU still holds the replaced world's).
        kDirtyRoster.clear();
        for (uint32_t i = 0; i < activeSatCount; ++i)
            kDirtyRoster.push_back(i);
        kRosterFullUpload = false;
    }
    const size_t newRecs = kPool.size() > kPoolGpu ? kPool.size() - kPoolGpu : 0;
    if (newRecs == 0 && kDirtyPoolHead >= kDirtyPool.size() && kDirtyRoster.empty())
        return;
    char *stage = static_cast<char *>(kStageMapped);
    VkDeviceSize off = 0;
    std::vector<VkBufferCopy> toK, toB;
    fprof::mark("rc.seg2a_kessler_sync"); // (a split: since the previous mark, recordCompute)
    // Roster dead / end seconds: runs of consecutive satellites, a quarter of the staging a frame (a long run,
    // e.g. the whole roster after a restart, goes up in pieces over several frames).
    // (2026-10-21c) Only the entries added since the last frame are sorted, then merged into the sorted backlog (a
    // full sort of a backlog of up to the whole roster every frame).
    if (kDirtyRosterSorted > kDirtyRoster.size())
        kDirtyRosterSorted = 0;
    if (kDirtyRosterSorted < kDirtyRoster.size())
    {
        auto mid = kDirtyRoster.begin() + (ptrdiff_t)kDirtyRosterSorted;
        if (!std::is_sorted(mid, kDirtyRoster.end()))
            std::sort(mid, kDirtyRoster.end());
        std::inplace_merge(kDirtyRoster.begin(), mid, kDirtyRoster.end());
        kDirtyRoster.erase(std::unique(kDirtyRoster.begin(), kDirtyRoster.end()), kDirtyRoster.end());
    }
    size_t takenRoster = 0;
    const VkDeviceSize rosterBudget = kStageBytes / (phone::active() ? 2 : 4); // (1 MB there: Kessler's pool is empty)
    for (size_t k = 0; k < kDirtyRoster.size();)
    {
        size_t e = k + 1;
        while (e < kDirtyRoster.size() && kDirtyRoster[e] == kDirtyRoster[e - 1] + 1)
            ++e;
        const VkDeviceSize each = kLaunchWord0 > kLawWord0 ? 8 + 4 * kLawWords : 8; // (its seconds, and its law)
        const size_t avail = (size_t)((rosterBudget - off) / each);
        const size_t take = std::min(e - k, avail);
        if (take == 0)
            break;
        const VkDeviceSize bytes = 8ull * take;
        memcpy(stage + off, &kRosterWords[2ull * kDirtyRoster[k]], (size_t)bytes);
        toK.push_back({off, 8ull * kDirtyRoster[k], bytes});
        off += bytes;
        if (each > 8)
        {
            for (size_t q = 0; q < take; ++q)
                kesslerLawWords(kDirtyRoster[k] + (uint32_t)q, (uint32_t *)(stage + off) + kLawWords * q);
            toK.push_back({off, 4ull * (kLawWord0 + (VkDeviceSize)kLawWords * kDirtyRoster[k]), 4ull * kLawWords * take});
            off += 4ull * kLawWords * take;
        }
        k += take;
        takenRoster = k;
        if (k < e)
            break; // the budget ran out inside this run
    }
    kDirtyRoster.erase(kDirtyRoster.begin(), kDirtyRoster.begin() + (ptrdiff_t)takenRoster);
    phoneNear_.stale |= takenRoster > 0 && !phone::active();
    kDirtyRosterSorted = kDirtyRoster.size();
    // A record as the GPU reads it, its phases at the CURRENT orbit epoch (as sat_rebake.comp would make them).
    const double T = (double)orbitEpochDay * 86400.0 + orbitEpochSec;
    auto gpuRec = [&](uint32_t j) {
        const kessler::PoolRec &r = kPool[j];
        auto ph = [&](float x0, float rate) {
            double v = std::fmod((double)x0 + (double)rate * T, glm::two_pi<double>());
            return (float)(v < 0.0 ? v + glm::two_pi<double>() : v);
        };
        GpuKepOrbit g{};
        g.M = ph(r.M0, r.n);
        g.argp = ph(r.argp0, r.argpDot);
        g.raan = ph(r.raan0, r.raanDot);
        g.n = r.n;
        g.a = (float)r.a;
        g.e = (float)r.e;
        g.cosI = (float)std::cos(r.incl);
        g.sinI = (float)std::sin(r.incl);
        g.argpDot = r.argpDot;
        g.raanDot = r.raanDot;
        g.tumbleRate = r.tumbleRate;
        g.tumblePhase = ph(r.tumble0, r.tumbleRate);
        g.flux = r.flux;
        // Not yet at its event's time (kesslerHideUnborn): a birth that never arrives keeps the shader's whole-second
        // born gate closed, so the fragments are not drawn at t < te.
        g.bornSec = j < kPoolHidden.size() && kPoolHidden[j] ? kessler::kNever : r.bornSec;
        g.deathSec = r.deathSec;
        g.typeConst = (uint32_t)r.type | ((uint32_t)r.constIdx << 16) | ((uint32_t)(r.flags & kessler::kRecDead) << 24);
        return g;
    };
    fprof::mark("kru.roster");
    // Deaths (and shown-generation changes) of records already up. (2026-10-21c) In arrival order from a head index,
    // at most kDeathsPerFrame and ~2 ms a frame: it sorted the whole backlog and re-sent up to 131k records (each a
    // few fmods and a sin / cos), 6-16 ms frames at 1 yr/s after the CME. Unsorted, a slot dirtied twice is sent twice
    // (the same latest record): harmless. The GPU shows a death a few frames late at most; the CPU mirror (and so
    // everything counted) is not affected.
    {
        constexpr size_t kDeathsPerFrame = 24576;
        const auto d0 = std::chrono::steady_clock::now();
        size_t sent = 0;
        while (kDirtyPoolHead < kDirtyPool.size() && sent < kDeathsPerFrame && off + 64 <= kStageBytes / 2)
        {
            const uint32_t j = kDirtyPool[kDirtyPoolHead++];
            if (j >= kPoolGpu)
                continue;
            const GpuKepOrbit g = gpuRec(j);
            kPoolSpan_ = {std::min(kPoolSpan_[0], g.bornSec), std::max(kPoolSpan_[1], g.deathSec)};
            memcpy(stage + off, &g, 64);
            toK.push_back({off, 4ull * kPoolWord0 + 64ull * j, 64});
            off += 64;
            if ((++sent & 1023u) == 0u &&
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - d0).count() > 2.0)
                break;
        }
        if (kDirtyPoolHead >= kDirtyPool.size())
        {
            kDirtyPool.clear();
            kDirtyPoolHead = 0;
        }
        else if (kDirtyPoolHead > 65536 && kDirtyPoolHead * 2 > kDirtyPool.size())
        {
            kDirtyPool.erase(kDirtyPool.begin(), kDirtyPool.begin() + (ptrdiff_t)kDirtyPoolHead);
            kDirtyPoolHead = 0;
        }
    }
    fprof::mark("kru.deaths");
    // New records (and their J2000 phases), as many as the staging holds.
    // At most 16k new records a frame (~1 ms): building one costs a few fmods and a sin / cos.
    const size_t room = (size_t)((kStageBytes - off) / 80);
    // (2026-10-29: 128k a frame while the backlog is a restored snapshot's millions)
    const size_t n = std::min({newRecs, room, (size_t)(kPoolCap - kPoolGpu), newRecs > 262144 ? (size_t)131072 : (size_t)16384});
    if (n > 0)
    {
        const VkDeviceSize recOff = off;
        for (size_t k = 0; k < n; ++k)
        {
            const GpuKepOrbit g = gpuRec(kPoolGpu + (uint32_t)k);
            kPoolSpan_ = {std::min(kPoolSpan_[0], g.bornSec), std::max(kPoolSpan_[1], g.deathSec)};
            memcpy(stage + off + 64 * k, &g, 64);
        }
        off += 64 * n;
        toK.push_back({recOff, 4ull * kPoolWord0 + 64ull * kPoolGpu, 64ull * n});
        const VkDeviceSize baseOff = off;
        for (size_t k = 0; k < n; ++k)
        {
            const kessler::PoolRec &r = kPool[kPoolGpu + k];
            const float b[4] = {r.M0, r.argp0, r.raan0, r.tumble0};
            memcpy(stage + off + 16 * k, b, 16);
        }
        off += 16 * n;
        toB.push_back({baseOff, 16ull * kPoolGpu, 16ull * n});
        kPoolGpu += (uint32_t)n;
    }
    fprof::mark("kru.new");
    if (!toK.empty())
        vkCmdCopyBuffer(cmd, kStageBuf, kesslerBuf, (uint32_t)toK.size(), toK.data());
    if (!toB.empty())
        vkCmdCopyBuffer(cmd, kStageBuf, kPoolBaseBuf, (uint32_t)toB.size(), toB.data());
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0,
                         nullptr, 0, nullptr);
}

// ── The player's breakups ───────────────────────────────────────────────────────────────────────
bool SatelliteSim::kesslerUserEvent(uint8_t kind, uint32_t satA, uint32_t satB, std::string *why)
{
    auto no = [&](const char *m) {
        if (why)
            *why = m;
        return false;
    };
    if (phone::active())
        return no("satellites cannot be broken up on a phone");
    if (!ctx_ || activeSatCount == 0)
        return no("the simulation is not ready");
    auto isLaunchObj = [&](uint32_t s) { return s >= activeSatCount && s < poolIdx0(); };
    if (isLaunchObj(satA) || (kind == kessler::EV_COLLISION && isLaunchObj(satB)))
        return no("rockets, raising trains and retiring satellites cannot be broken up");
    if (satA >= satOrbits.size() || (kind == kessler::EV_COLLISION && satB >= satOrbits.size()))
        return no("no such satellite");
    const double t = (double)simDayJ2000 * 86400.0 + simSecInDay;
    const int32_t nowSec = (int32_t)std::clamp(std::floor(t - kFuryArriveT), -2147483000.0, 2147483000.0);
    // Already gone at this time (destroyed, re-entered; a debris slot not holding a piece now)?
    auto existsNow = [&](uint32_t s) {
        if (s < activeSatCount && rosterFateAt(s, t) >= 4) // the deployment era: not launched yet / retired
            return false;
        if (s < activeSatCount)
            return 2ull * s + 1 >= kRosterWords.size() || nowSec < kRosterWords[2ull * s + 1];
        const uint32_t j = s - poolIdx0();
        return j < kPool.size() && nowSec >= kPool[j].bornSec && nowSec < kPool[j].deathSec;
    };
    if (!existsNow(satA) || (kind == kessler::EV_COLLISION && !existsNow(satB)))
        return no("it no longer exists at this time");
    // A breakup starts the Kessler scenario (2026-10-19, the user: "if the user clicks the explode button, we presume
    // we want to start the Kessler situation"), at any time, before the CME too.
    if (!kesslerEnabled)
    {
        kesslerEnabled = true;
        spaceWeatherSetScriptedStorm(true, kFuryArriveT, kFuryPeakKp);
        kEvents.clear();
        ++kEventsRev; // (the dust rings' cache rebuilds)
        kEvents.src = nullptr;
        kWorker.reset(); // a fresh world below (it cannot be running while disabled)
    }
    kessler::Event ev;
    ev.t = t;
    ev.kind = kind;
    ev.origin = kessler::ORIGIN_USER;
    ev.a = kesslerRefOfSat(satA);
    ev.b = satB == 0xFFFFFFFFu ? kessler::kNoRef : kesslerRefOfSat(satB);
    ev.seed = (uint32_t)(fnvv(fnvv(1469598103934665603ull, t), (uint64_t)kUserEvents.size()) & 0xFFFFFFFFu);
    if (ev.a == kessler::kNoRef || (kind == kessler::EV_COLLISION && ev.b == kessler::kNoRef))
        return no("no such satellite");
    kUserEvents.push_back(ev);
    if (kWorker)
        kWorker->snapOn = false; // (2026-10-29) no longer the default history: no snapshots, no stream archive
    if (kRestartBusy)
    {
        // (2026-10-21c) A rebuild is still running on its thread: queued, applied when it is in (kesslerSync). Joining
        // it here held the click frame ~150 ms.
        kRestartQueue.push_back(ev);
        kLastBreakupMs = 0.0;
        kLastBreakupFast = false;
        Log::line("kessler: player breakup queued behind the rebuild in progress");
        return true;
    }
    const auto c0 = std::chrono::steady_clock::now();
    const bool fast = !kForceRebuildOnce && kesslerBreakupInPlace(ev);
    kForceRebuildOnce = false;
    if (!fast)
    {
        // No rollback point (a breakup before the world's start, time played back past the kept checkpoints, the
        // journal over its cap, or no world yet): rebuild the history with this breakup in it.
        // (2026-10-21) Built on a thread of its own (~220 ms that froze the click frame): sim time holds at the
        // breakup's step until it is installed (kesslerSync), the banner says so. Same events, same world.
        kesslerRestart(*ctx_, kUserEvents, t, t, true);
    }
    kLastBreakupMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - c0).count();
    kLastBreakupFast = fast;
    char msg[200];
    snprintf(msg, sizeof(msg), "kessler: player breakup at day %.3f: %s in %.0f ms", (t - kFuryArriveT) / 86400.0,
             fast ? "rolled back and re-ran its step" : "rebuilt the world", kLastBreakupMs);
    Log::line(msg);
    return true;
}

SatelliteSim::ExplodeResult SatelliteSim::explodeSatellite(int satIndex, BreakupKind kind)
{
    ExplodeResult r;
    if (satIndex < 0)
    {
        r.reason = "no satellite selected";
        return r;
    }
    if (satIndex < (int)activeSatCount)
    {
        // (2026-10-20) A slot whose satellite is not launched yet, or whose group is retired, is not there.
        const int fate = rosterFateAt((uint32_t)satIndex, (double)simDayJ2000 * 86400.0 + simSecInDay);
        if (fate >= 4)
        {
            r.reason = std::string("that satellite is ") + rosterFateName(fate);
            return r;
        }
    }
    std::string why;
    r.ok = kesslerUserEvent(kind == BreakupKind::Asat ? kessler::EV_ASAT : kessler::EV_EXPLOSION, (uint32_t)satIndex,
                            0xFFFFFFFFu, &why);
    r.reason = r.ok ? (kind == BreakupKind::Asat ? "ASAT strike: " : "Explosion: ") + satLabel(satIndex) : why;
    return r;
}

// The fast path (2026-10-19): rewind the running world to its last checkpoint at or before the breakup's time, re-run
// up to the end of the breakup's step here (the debris is up this frame), rewind the main thread's mirror to the
// same moment, and let the worker carry on from there. False when there is no checkpoint to rewind to.
bool SatelliteSim::kesslerBreakupInPlace(const kessler::Event &ev)
{
    if (!kWorker || !ctx_)
        return false;
    KesslerWorker &W = *kWorker;
    if (ev.t < W.w.s.startT) // before the world's start: the caller rebuilds it (no need to stop and sync first)
        return false;
    W.stopThread();
    // The mirror must hold everything taken from the outbox before it is rewound (the queue, all of it, now).
    const double tNowSync = (double)simDayJ2000 * 86400.0 + simSecInDay;
    kesslerSyncProcess((int32_t)std::clamp(std::floor(tNowSync - kFuryArriveT), -2147483000.0, 2147483000.0),
                       tNowSync, 1e30);
    kessler::World &w = W.w;
    const double t = ev.t;
    const double stepEnd = w.stepStart(t) + w.s.stepS;
    if (t < w.s.startT)
    {
        W.startThread();
        return false;
    }
    if (w.frontier > w.stepStart(t))
    {
        const int k = w.checkpointAtOrBefore(t);
        if (k < 0)
        {
            W.startThread();
            return false;
        }
        const kessler::World::Checkpoint ck = w.checkpoints[(size_t)k];
        // The engine's own events since the checkpoint, up to the end of the breakup's step: replayed as they were
        // (the past does not change; the engine samples the next step with the debris in it).
        std::vector<kessler::Event> eng;
        for (size_t i = ck.events; i < w.events.size(); ++i)
        {
            // (what followed from them inside the clusters is made again: World::stepEvents)
            const kessler::Event e = w.events[i];
            if (e.origin == kessler::ORIGIN_ENGINE && e.t < stepEnd && !kessler::World::derived(e))
                eng.push_back(w.keyOf(e));
        }
        // The mirror's events up to the checkpoint (identical in both histories): what was published, and what the
        // worker published that the main thread has not taken yet. Its unsynced records and roster changes are taken
        // from the rewound world itself (kesslerMirrorRewind); its small-fragment streams from before the checkpoint
        // are kept.
        {
            std::lock_guard<std::mutex> lk(W.mx);
            kEvents.src = &w.events;
            kEvents.n = std::max(kEvents.n, W.outEventsEnd);
            std::vector<kessler::SmallStream> keep;
            const int32_t ckSec = w.secOf(ck.t);
            for (const kessler::SmallStream &ss : W.outStreams)
                if (ss.bornSec < ckSec)
                    keep.push_back(ss);
            if (!keep.empty())
                kesslerAddStreams(keep.data(), keep.size());
            W.outPool.clear();
            W.outStreams.clear();
            W.outRoster.clear();
        }
        W.pendingNext = w.rollback(k);
        // The pending tail: no engine events (those past the breakup's step are another future now), then the kept ones.
        std::vector<kessler::Event> &P = W.pending;
        P.erase(std::remove_if(P.begin() + (ptrdiff_t)W.pendingNext, P.end(),
                               [](const kessler::Event &e) { return e.origin == kessler::ORIGIN_ENGINE; }),
                P.end());
        P.insert(P.end(), eng.begin(), eng.end());
        P.push_back(ev);
        kessler::sortPending(P, W.pendingNext, w);
        W.replayUntil = stepEnd;
        W.pubEvents = w.events.size();
        kEvents.src = &w.events;
        kEvents.n = w.events.size();
        ++kEventsRev; // (the dust rings' cache rebuilds)
        W.outEventsEnd = W.syncQEvEnd = kEvents.n;
        kesslerMirrorRewind(ck.t);
    }
    else
    {
        // The world has not reached the breakup's step (time ran a little past the frontier): add it; engine events
        // (a cache being replayed) past its step are another future now.
        std::vector<kessler::Event> &P = W.pending;
        P.erase(std::remove_if(P.begin() + (ptrdiff_t)W.pendingNext, P.end(),
                               [&](const kessler::Event &e) { return e.origin == kessler::ORIGIN_ENGINE && e.t >= stepEnd; }),
                P.end());
        P.push_back(ev);
        kessler::sortPending(P, W.pendingNext, w);
        W.replayUntil = std::min(W.replayUntil, stepEnd);
    }
    // Up to the end of the breakup's step, here: replayed from its engine events (or sampled, if the world had not
    // got there).
    W.keepCheckpoints();
    if (w.frontier < stepEnd && w.frontier < W.replayUntil)
        W.simulateChunk(std::min(W.replayUntil, stepEnd), false);
    if (w.frontier < stepEnd)
        W.simulateChunk(stepEnd, true);
    W.publish();
    kFrontier = w.frontier;
    {
        const kessler::World::BlastStats &b = w.blastStats;
        char m[220];
        snprintf(m, sizeof(m), "kessler: its debris: %u satellites within %.0f km, %.2f hits expected, %u made (%u disabled, %u broken up), %.1f ms",
                 b.inReach, w.s.blastReachM / 1000.0, b.expected, b.hits, b.killed, b.burst, b.ms);
        Log::line(m);
    }
    kesslerBlastCollect();
    W.startThread();
    if (ctx_)
        kesslerSync(*ctx_); // the mirror takes the step's records now (the debris is drawn this frame)
    return true;
}

// The main thread's mirror rewound to the world's state at checkpoint time tCk (after World::rollback): every slot
// shows the world's generation, the history keeps only generations from before, the roster's seconds are the world's.
void SatelliteSim::kesslerMirrorRewind(double tCk)
{
    kessler::World &w = kWorker->w;
    const int32_t ckSec = w.secOf(tCk);
    const size_t n = w.pool.size();
    const size_t old = kPool.size();
    // Pool slots past the checkpoint's end: gone.
    for (size_t j = n; j < old; ++j)
        kPoolHist.erase((uint32_t)j);
    kPool.resize(n);
    kPoolGen.resize(n, UINT32_MAX);
    satOrbits.resize(poolIdx0() + n);
    for (uint32_t j = 0; j < (uint32_t)n; ++j)
    {
        const uint32_t g = w.poolGen[j];
        auto it = kPoolHist.find(j);
        if (it != kPoolHist.end())
        {
            std::vector<KGen> &h = it->second;
            h.erase(std::remove_if(h.begin(), h.end(), [&](const KGen &x) { return x.gen >= g; }), h.end());
            h.push_back({g, w.pool[j]});
            if (h.size() <= 1)
                kPoolHist.erase(it);
        }
        else if (j < old && kPoolGen[j] != UINT32_MAX && kPoolGen[j] < g && kPool[j].bornSec < ckSec)
            kPoolHist[j] = {{kPoolGen[j], kPool[j]}, {g, w.pool[j]}};
        const bool same = j < old && kPoolGen[j] == g && memcmp(&kPool[j], &w.pool[j], sizeof(kessler::PoolRec)) == 0;
        if (!same)
        {
            kPool[j] = w.pool[j];
            kPoolGen[j] = g;
            kesslerSetPoolOrbit(j);
            if (j < kPoolGpu)
                kDirtyPool.push_back(j);
            if (w.pool[j].decaySec != kessler::kNever)
                kesslerIndexReentry(poolIdx0() + j, w.pool[j].decaySec);
        }
    }
    kPoolGpu = std::min<uint32_t>(kPoolGpu, (uint32_t)n);
    kGenBounds.clear();
    kFirstBounds.clear();
    kPoolUnborn.clear();
    kPoolHidden.clear();
    kRosterHolds.clear();
    for (const auto &kv : kPoolHist)
        for (size_t q = 1; q < kv.second.size(); ++q)
            kGenBounds.insert({kv.second[q].rec.bornSec, kv.first});
    kShownSec = INT32_MIN; // re-pick the shown generations at the next sync
    for (uint32_t i = 0; i < activeSatCount && i < w.rosterDead.size(); ++i)
    {
        if (2ull * i + 1 >= kRosterWords.size())
            break;
        if (kRosterWords[2ull * i] != w.rosterDead[i] || kRosterWords[2ull * i + 1] != w.rosterEnd[i] ||
            kRosterDecay[i] != w.rosterDecay[i] ||
            (i < kRosterLaw.size() && memcmp(&kRosterLaw[i], &w.law[i], sizeof(kessler::RosterLaw)) != 0))
        {
            if (i < kRosterLaw.size())
                kRosterLaw[i] = w.law[i];
            kRosterWords[2ull * i] = w.rosterDead[i];
            kRosterWords[2ull * i + 1] = w.rosterEnd[i];
            kRosterDecay[i] = w.rosterDecay[i];
            kDirtyRoster.push_back(i);
            if (w.rosterDecay[i] != kessler::kNever)
                kesslerIndexReentry(i, w.rosterDecay[i]);
        }
    }
    // Small-fragment streams made since the checkpoint belong to the other future.
    kSmallStreamCount = 0;
    for (auto it = kSmallStreams.begin(); it != kSmallStreams.end();)
    {
        std::vector<kessler::SmallStream> &v = it->second;
        v.erase(std::remove_if(v.begin(), v.end(), [&](const kessler::SmallStream &s) { return s.bornSec >= ckSec; }), v.end());
        kSmallStreamCount += v.size();
        it = v.empty() ? kSmallStreams.erase(it) : std::next(it);
    }
    kSmallReHours.clear();
    // A selection or follow of a piece that is no longer the same object.
    if (selectedSatIndex >= (int)poolIdx0() && (size_t)(selectedSatIndex - (int)poolIdx0()) >= n)
        selectedSatIndex = -1;
}


// Shared by the dust's bands and rings (kesslerFillDust, kesslerDustRings).
namespace
{
// A big parent's cloud is brighter, but not in proportion (kesslerFillDust's kAmpKnee).
constexpr double kDustAmpKnee = 7.0e5;
// An event's dust is a band until its HOUR's centre is 11 h old, a ring from 14 h (shellRamp between), and gone at 30 d.
constexpr double kShellT0 = 11.0 * 3600.0, kShellT1 = 14.0 * 3600.0;
constexpr double kShellTau = 3.0 * 86400.0; // the dust's light: exp(-age / tau)
constexpr double kShellLife = 30.0 * 86400.0;
// The ring's share of an event of time te at time t (the band takes the rest): by the age of its hour's centre, so
// whole hours of events move between the two.
double shellRamp(double t, double te)
{
    const double hc = (std::floor(te / 3600.0) + 0.5) * 3600.0;
    return glm::smoothstep(kShellT0, kShellT1, t - hc);
}
} // namespace

// ── The dust RINGS (2026-11-03, issue_20261030_175418 round 2: "dust clouds disperse as rings around the Earth") ──
// A breakup's dust spreads along its orbit within hours (the bands, kesslerFillDust: a full ring by ~2 h at a 500 m/s
// kick, ~8 h at 80 m/s); then the DIFFERENCE of the J2 node rates between the fragments (their kicks change a and i;
// the pool's records carry exactly this relative J2) spreads the ring's plane, so it widens across the track over
// weeks into a broad band (a shell where many planes overlap). Drawn here from ~12 h to 30 days old as full rings,
// every breakup's dust merged by its orbit's plane (bins of 25 km in a, 1 deg in i, 4 deg in the node): a late cascade
// has hundreds of breakups an hour, tens of thousands in the window, in far fewer planes.
// Light: the event's own (the tube's amp) x exp(-age / 3 d) (fine dust is lost to drag and the Sun's pressure; the
// time-lapse visual keeps it ~a week), knee'd per ring (kShellKnee); spread over the ring's clumps in the point
// sources' units (as the bands). Widths: the fragments' orbit-averaged radial (2.55 sv / n) and cross-track (sv / (n sqrt 2))
// sigmas, plus the spread of a and of the planes within the bin, plus the node spread k x age (k = a sin i x the rms
// difference of the node rates / sqrt 2: ~60 km a day at 53 deg and 200 m/s), capped at 1 500 km.
// Cost: sums per bin over whole HOURS of events, the weights referenced to t0 (amp x exp((te - t0) / tau)), so as sim
// time runs only the hour coming in (centre age 11 -> 14 h, faded in by exactly what the bands fade out) and the hour
// leaving (30 d) are scanned; all is rebuilt when the log is rolled back or cleared, the gain changes, time jumps or t0
// is 5 days old. Drawing: the brightest rings by surface brightness, 24-64 clumps each (a straight clump's bow under
// half the ring's radial width), kShellBudget Gaussians in all, the ring at the budget's cut fading by priority.
namespace
{
constexpr double kShellWidMax = 1500.0e3; // the cross-track sigma at most (m): a broad band, not a fog
constexpr double kShellGain = 120.0;      // in the point sources' units (the bands' kRingGain is 2; see kessler.md)
// A ring's light is knee'd harder than a cloud's (kDustAmpKnee 7e5): a late cascade's plane bin holds hundreds of
// breakups (raw ~6e6 at x1000) and a lone satellite's ring ~1e4, so above the knee it grows as the square root.
constexpr double kShellKnee = 2.0e4;
constexpr uint32_t kShellBudget = 256;    // Gaussians
constexpr double kShellAeqBin = 25.0e3, kShellIncBin = 1.0, kShellNodeBin = 4.0;
} // namespace

namespace
{
glm::dvec3 gShellTopN{0.0, 0.0, 1.0}; // the brightest drawn ring's normal (ECI), harness `kessler state`
}

void SatelliteSim::DustRingAcc::add(const DustRingAcc &h, double s)
{
    W += s * h.W;
    Nx += s * h.Nx;
    Ny += s * h.Ny;
    Nz += s * h.Nz;
    A += s * h.A;
    A2 += s * h.A2;
    wR2 += s * h.wR2;
    wW2 += s * h.wW2;
    K2 += s * h.K2;
    K2d += s * h.K2d;
    K2d2 += s * h.K2d2;
    Wd += s * h.Wd;
    cnt += s * h.cnt;
}

void SatelliteSim::kesslerDustRings(GpuDustCloud *out, uint32_t &n, uint32_t nMax, double t, double toSky,
                                    float pixelAngle)
{
    struct Timer
    {
        SatelliteSim *s;
        std::chrono::steady_clock::time_point c0 = std::chrono::steady_clock::now();
        ~Timer() { s->kShellMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - c0).count(); }
    } timer{this};
    kShellBins = kShellDrawn = kShellPieces = 0;
    kShellLight = 0.0;
    kShellDbg.clear();
    DustRingCache &C = kDustRings;
    if (kEvents.empty() || !kEvents.src)
    {
        C.tot.clear();
        C.ramp.clear();
        C.src = nullptr;
        return;
    }
    const double gain = (double)kesslerDustGain;
    // One event's contribution (weights referenced to C.t0): false = no dust to draw.
    auto contrib = [&](const kessler::Event &e, uint64_t &key, DustRingAcc &c) -> bool {
        if (e.dustKg <= 0.5f && e.nSmall < 50.0f)
            return false;
        const double mass = 5.6 * (double)e.dustKg + 0.02 * (double)e.nSmall;
        if (mass < 1.0)
            return false;
        const double ampLin = 0.25 * mass * gain;
        const double amp = ampLin / std::sqrt(1.0 + ampLin / kDustAmpKnee);
        const kessler::State s0{{e.pos[0], e.pos[1], e.pos[2]}, {e.vel[0], e.vel[1], e.vel[2]}};
        if (glm::length(s0.r) < 1.0)
            return false;
        const kessler::Elems el = kessler::elemsFromState(s0);
        // a ring is drawn as a circle of radius a: only near-circular orbits whose perigee is above the air (a breakup
        // on a re-entering or sub-orbital path had a ~3 600-km "ring" inside the Earth, and as the narrowest it ranked
        // first and took the budget)
        if (!(el.a > 0.0) || el.e > 0.1 || el.a * (1.0 - el.e) < kessler::kReq + 150.0e3)
            return false;
        const glm::dvec3 N = glm::normalize(glm::cross(s0.r, s0.v));
        const double a = el.a, nb = std::sqrt(kessler::kGM / (a * a * a)), vC = nb * a;
        const double sv = std::clamp((double)e.dvSmall, 80.0, 500.0);
        const double wR = std::clamp(2.55 * sv / nb, 20.0e3, 250.0e3);
        const double wW = std::clamp(0.7071 * sv / nb, 20.0e3, 250.0e3);
        const double cJ = 1.5 * nb * kessler::kJ2 * (kessler::kReq / a) * (kessler::kReq / a);
        const double ci = std::cos(el.i), si = std::sin(el.i);
        // the rms node-rate difference: d(raanDot)/da x sigma_a (sigma_a / a = 2 sv / v) and d(raanDot)/di x sigma_i
        // (sv / (v sqrt 2)), raanDot = -cJ cos i
        const double sigOm = cJ * sv / vC * std::sqrt(49.0 * ci * ci + 0.5 * si * si);
        const double k = a * std::abs(si) * sigOm * 0.7071;
        const double d = e.t - C.t0;
        const double W = amp * std::exp(d / kShellTau);
        c.W = W;
        c.Nx = W * N.x;
        c.Ny = W * N.y;
        c.Nz = W * N.z;
        c.A = W * a;
        c.A2 = W * a * a;
        c.wR2 = W * wR * wR;
        c.wW2 = W * wW * wW;
        c.K2 = W * k * k;
        c.K2d = c.K2 * d;
        c.K2d2 = c.K2d * d;
        c.Wd = W * d;
        c.cnt = 1.0;
        double node = std::fmod(el.raan * 180.0 / glm::pi<double>(), 360.0);
        if (node < 0.0)
            node += 360.0;
        const uint64_t nNode = (uint64_t)std::llround(360.0 / kShellNodeBin);
        const uint64_t ia = (uint64_t)std::llround(a / kShellAeqBin) & 0xFFFFFu;
        const uint64_t ii = (uint64_t)std::llround(el.i * 180.0 / glm::pi<double>() / kShellIncBin) & 0x3FFu;
        const uint64_t io = (uint64_t)std::llround(node / kShellNodeBin) % nNode;
        key = (ia << 20) | (ii << 10) | io;
        return true;
    };
    // Every event of hours [hA, hB] (J2000 s / 3600) as f(key, acc). Events are in time order to within one engine
    // step (6 h).
    auto scanHours = [&](int64_t hA, int64_t hB, auto &&f) {
        if (hB < hA)
            return;
        const double tA = (double)hA * 3600.0, tB = (double)(hB + 1) * 3600.0;
        size_t k = kEvents.lowerBound(tA - 6.0 * 3600.0, [](const kessler::Event &e, double x) { return e.t < x; });
        C.hoursScanned += (uint64_t)(hB - hA + 1);
        for (; k < kEvents.size(); ++k)
        {
            const double te = kEvents.tOf(k);
            if (te > tB + 6.0 * 3600.0)
                break;
            if (te < tA || te >= tB)
                continue;
            const kessler::Event e = kEvents[k];
            ++C.eventsScanned;
            uint64_t key;
            DustRingAcc c;
            if (contrib(e, key, c))
                f(key, c);
        }
    };
    // The hours summed whole (centre age kShellT1 .. kShellLife) and the ones fading in (kShellT0 .. kShellT1); an hour
    // is used only once the mirror's frontier is a step past it (all its events are in).
    const int64_t hFront = (int64_t)std::floor((kFrontier - 6.0 * 3600.0) / 3600.0) - 1;
    const int64_t nHi = std::min((int64_t)std::floor((t - kShellT1) / 3600.0 - 0.5), hFront);
    const int64_t nLo = (int64_t)std::ceil((t - kShellLife) / 3600.0 - 0.5);
    const int64_t rTop = std::min((int64_t)std::ceil((t - kShellT0) / 3600.0 - 0.5) - 1, hFront);
    auto addRange = [&](int64_t hA, int64_t hB, double s) {
        scanHours(hA, hB, [&](uint64_t key, const DustRingAcc &c) { C.tot[key].add(c, s); });
    };
    const bool stale = C.src != (const void *)kEvents.src || C.rev != kEventsRev || C.gain != kesslerDustGain ||
                       std::abs(t - C.t0) > 5.0 * 86400.0;
    const bool overlap = C.hHi >= C.hLo && !(nHi < C.hLo || nLo > C.hHi);
    if (stale || !overlap)
    {
        C.src = kEvents.src;
        C.rev = kEventsRev;
        C.gain = kesslerDustGain;
        C.t0 = t;
        C.tot.clear();
        C.ramp.clear();
        ++C.rebuilds;
        addRange(nLo, nHi, 1.0);
        C.hLo = nLo;
        C.hHi = nHi;
    }
    else if (nLo != C.hLo || nHi != C.hHi)
    {
        // old \ new taken away, new \ old added (whole hours: exactly what was added is taken away)
        addRange(C.hLo, std::min(C.hHi, nLo - 1), -1.0);
        addRange(std::max(C.hLo, nHi + 1), C.hHi, -1.0);
        addRange(nLo, std::min(nHi, C.hLo - 1), 1.0);
        addRange(std::max(nLo, C.hHi + 1), nHi, 1.0);
        C.hLo = nLo;
        C.hHi = nHi;
        for (auto it = C.tot.begin(); it != C.tot.end();)
            it = (it->second.cnt < 0.5) ? C.tot.erase(it) : std::next(it); // bins emptied by the removals
    }
    // The fading-in hours (cached per hour; dropped once out of the ramp).
    for (auto it = C.ramp.begin(); it != C.ramp.end();)
        it = (it->first <= nHi || it->first > rTop) ? C.ramp.erase(it) : std::next(it);
    for (int64_t h = std::max(nHi + 1, nLo); h <= rTop; ++h)
        if (!C.ramp.count(h))
        {
            std::unordered_map<uint64_t, DustRingAcc> m;
            scanHours(h, h, [&](uint64_t key, const DustRingAcc &c) { m[key].add(c, 1.0); });
            C.ramp[h].assign(m.begin(), m.end());
        }

    // The fading-in hours' sums, x each hour's ramp (a few hundred bins).
    std::unordered_map<uint64_t, DustRingAcc> rampSum;
    for (const auto &hv : C.ramp)
    {
        const double w = shellRamp(t, (double)hv.first * 3600.0);
        if (w > 0.0)
            for (const auto &kv : hv.second)
                rampSum[kv.first].add(kv.second, w);
    }
    const double tau = t - C.t0;
    const double decay = std::exp(-tau / kShellTau);
    struct Geo
    {
        double a = 0.0, wR = 0.0, wW = 0.0, ageD = 0.0;
        glm::dvec3 N{0.0, 0.0, 1.0};
        int nP = 16;
    };
    auto geoOf = [&](const DustRingAcc &s) {
        Geo g;
        g.a = s.A / s.W;
        g.wR = std::min(std::sqrt(std::max(s.wR2 / s.W + std::max(s.A2 / s.W - g.a * g.a, 0.0), 0.0)), 400.0e3);
        const glm::dvec3 Ns(s.Nx, s.Ny, s.Nz);
        const double m = std::min(glm::length(Ns) / s.W, 1.0);
        const double node = std::max((s.K2 * tau * tau - 2.0 * tau * s.K2d + s.K2d2) / s.W, 0.0);
        g.wW = std::min(std::sqrt(s.wW2 / s.W + node + g.a * g.a * (1.0 - m)), kShellWidMax);
        g.N = glm::length(Ns) > 0.0 ? Ns / glm::length(Ns) : glm::dvec3(0.0, 0.0, 1.0);
        g.ageD = (tau - s.Wd / s.W) / 86400.0;
        // clumps: spacing D, along-track sigma 0.6 D, so a straight clump's bow at 2 sigma ((1.2 D)^2 / 2a, in the
        // ring's plane: radial) is under half the radial width: D = 0.8 sqrt(a wR) (with 0.8 D sigmas and
        // D = sqrt(4 a w) the ring's edge was a zig-zag of straight segments, a star around the Earth)
        const double D = 0.8 * std::sqrt(g.a * g.wR);
        g.nP = std::clamp((int)std::ceil(2.0 * glm::pi<double>() * g.a / D), 24, 64);
        return g;
    };
    struct Ring
    {
        uint64_t key = 0;
        DustRingAcc s;
        double pri = 0.0, L = 0.0;
    };
    // A ring's light (knee'd) and rank: surface brightness, a hash of the bin breaking exact ties.
    auto rank = [&](Ring &r) {
        r.pri = 0.0;
        if (!(r.s.W > 0.0) || !(r.s.cnt > 0.0))
            return;
        const double L = r.s.W * decay;
        r.L = L / std::sqrt(1.0 + L / kShellKnee);
        const Geo g = geoOf(r.s);
        r.pri = r.L / (2.0 * glm::pi<double>() * g.a * std::sqrt(g.wR * g.wW)) * (1.0 + 1e-9 * (double)(r.key % 997u));
    };
    // The full ranking (thousands of bins in a late cascade: ~1-2 ms) only when the sums changed or sim time moved
    // 10 min, at most every 0.25 s of wall time (a rebuild re-ranks at once); in between the kept top 64 are re-ranked
    // each frame. The rank moves slowly (the decay is common to all; the node spread grows over days), and the rings
    // near the budget's cut fade by priority, so the gap does not pop.
    const auto wallNow = std::chrono::steady_clock::now();
    const bool changed = C.rebuilds != C.rankedRebuilds || C.hLo != C.rankedLo || C.hHi != C.rankedHi ||
                         C.ramp.size() != C.rankedRamp || std::abs(t - C.tRank) > 600.0;
    if (C.rebuilds != C.rankedRebuilds || (changed && wallNow - C.wallRank > std::chrono::milliseconds(250)))
    {
        std::vector<std::pair<double, uint64_t>> pr;
        pr.reserve(C.tot.size() + rampSum.size());
        Ring r;
        for (const auto &kv : C.tot)
        {
            r.key = kv.first;
            r.s = kv.second;
            auto it = rampSum.find(kv.first);
            if (it != rampSum.end())
                r.s.add(it->second, 1.0);
            rank(r);
            if (r.pri > 0.0)
                pr.push_back({r.pri, r.key});
        }
        for (const auto &kv : rampSum)
            if (!C.tot.count(kv.first))
            {
                r.key = kv.first;
                r.s = kv.second;
                rank(r);
                if (r.pri > 0.0)
                    pr.push_back({r.pri, r.key});
            }
        const size_t nTop = std::min<size_t>(pr.size(), 64);
        std::partial_sort(pr.begin(), pr.begin() + (ptrdiff_t)nTop, pr.end(),
                          [](const auto &x, const auto &y) { return x.first > y.first; });
        C.topKeys.clear();
        for (size_t q = 0; q < nTop; ++q)
            C.topKeys.push_back(pr[q].second);
        C.binsRanked = (uint32_t)pr.size();
        C.rankedRebuilds = C.rebuilds;
        C.rankedLo = C.hLo;
        C.rankedHi = C.hHi;
        C.rankedRamp = C.ramp.size();
        C.tRank = t;
        C.wallRank = wallNow;
        ++C.ranks;
    }
    kShellBins = C.binsRanked;
    std::vector<Ring> rings;
    rings.reserve(C.topKeys.size());
    for (uint64_t key : C.topKeys)
    {
        Ring r;
        r.key = key;
        auto it = C.tot.find(key);
        if (it != C.tot.end())
            r.s = it->second;
        auto jt = rampSum.find(key);
        if (jt != rampSum.end())
            r.s.add(jt->second, 1.0);
        rank(r);
        if (r.pri > 0.0)
            rings.push_back(r);
    }
    if (rings.empty() || n >= nMax)
        return;
    const size_t top = rings.size();
    std::sort(rings.begin(), rings.end(), [](const Ring &x, const Ring &y) { return x.pri > y.pri; });
    uint32_t used = 0;
    double priCut = 0.0;
    for (size_t q = 0; q < top; ++q)
    {
        const int nP = geoOf(rings[q].s).nP;
        if (used + (uint32_t)nP > kShellBudget)
        {
            priCut = rings[q].pri;
            break;
        }
        used += (uint32_t)nP;
    }
    const glm::dvec3 ex(eci2enuX), ey(eci2enuY), ez(eci2enuZ);
    auto toEnu = [&](const glm::dvec3 &v) { return glm::dvec3(glm::dot(v, ex), glm::dot(v, ey), glm::dot(v, ez)); };
    const glm::dvec3 eye = glm::dvec3(obsECI);
    used = 0;
    const uint32_t n0 = n;
    for (size_t q = 0; q < top && n < nMax; ++q)
    {
        const Ring &r = rings[q];
        const Geo g = geoOf(r.s);
        if (used + (uint32_t)g.nP > kShellBudget || n + (uint32_t)g.nP > nMax)
            break;
        used += (uint32_t)g.nP;
        // (from the cut to 1.5x it: a late cascade's bins rank within a few tens of % of each other, and a 2x fade drew
        // three rings of a 256-Gaussian budget)
        const double cutK = priCut <= 0.0 ? 1.0 : glm::smoothstep(priCut, 1.5 * priCut, r.pri);
        if (cutK <= 1e-3)
            continue;
        glm::dvec3 R0 = glm::cross(g.N, glm::dvec3(0.0, 0.0, 1.0));
        R0 = glm::length(R0) < 1e-6 ? glm::dvec3(1.0, 0.0, 0.0) : glm::normalize(R0);
        const glm::dvec3 S0 = glm::cross(g.N, R0);
        const double D = 2.0 * glm::pi<double>() * g.a / g.nP;
        const double sS = 0.6 * D;
        const double light = r.L * kShellGain * (double)kesslerDustRingGain * cutK / (double)g.nP;
        kShellLight += r.L * cutK;
        ++kShellDrawn;
        if (kShellDbg.empty())
            gShellTopN = g.N; // (harness: the brightest ring's plane, to frame it face-on)
        if (kShellDbg.size() < 16)
            kShellDbg.push_back({g.a / 1000.0, std::acos(std::clamp(g.N.z, -1.0, 1.0)) * 180.0 / glm::pi<double>(), r.L,
                                 g.wR / 1000.0, g.wW / 1000.0, (double)g.nP, g.ageD, r.s.cnt, cutK, r.pri});
        for (int j = 0; j < g.nP && n < nMax; ++j)
        {
            const double th = 2.0 * glm::pi<double>() * (double)j / (double)g.nP;
            const glm::dvec3 Rj = std::cos(th) * R0 + std::sin(th) * S0;
            const glm::dvec3 Sj = glm::cross(g.N, Rj);
            const glm::dvec3 rel = toEnu(g.a * Rj - eye);
            const double rng = std::max(glm::length(rel), 1.0);
            const double sMin = 2.5 * (double)pixelAngle * rng; // never under ~2.5 full-res pixels (as the bands)
            const double sR = std::max(g.wR, sMin), sW = std::max(g.wW, sMin), sSu = std::max(sS, sMin);
            const glm::dvec3 ea = toEnu(Rj), eb = toEnu(Sj), ec = toEnu(g.N);
            const double iR = 1.0 / (sR * sR), iS = 1.0 / (sSu * sSu), iW = 1.0 / (sW * sW);
            auto M = [&](int i, int jj) { return iR * ea[i] * ea[jj] + iS * eb[i] * eb[jj] + iW * ec[i] * ec[jj]; };
            GpuDustCloud &d = out[n++];
            const double rad = 4.0 * std::max({sR, sSu, sW});
            d.cone = rng > 1.05 * rad ? glm::vec4(glm::vec3(rel / rng), (float)std::sqrt(1.0 - (rad / rng) * (rad / rng)))
                                      : glm::vec4(0.0f);
            d.c = glm::vec4(glm::vec3(rel), (float)(light * toSky));
            d.ia = glm::vec4((float)M(0, 0), (float)M(1, 1), (float)M(2, 2),
                             (float)(1.0 / (std::pow(2.0 * glm::pi<double>(), 1.5) * sR * sSu * sW)));
            d.ib = glm::vec4((float)M(0, 1), (float)M(0, 2), (float)M(1, 2), 0.0f);
            d.col = glm::vec4(0.96f, 0.92f, 0.86f, 0.0f);
        }
    }
    kShellPieces = n - n0;
}

void SatelliteSim::sym3Principal(const glm::dmat3 &M, double lam[3], glm::dvec3 vec[3])
{
    double A[3][3], V[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            A[i][j] = 0.5 * (M[j][i] + M[i][j]);
    for (int sweep = 0; sweep < 12; ++sweep)
        for (int pq = 0; pq < 3; ++pq)
        {
            const int pI = pq == 2 ? 1 : 0, qI = pq == 0 ? 1 : 2;
            if (std::abs(A[pI][qI]) <= 1e-12 * (std::abs(A[pI][pI]) + std::abs(A[qI][qI])))
                continue;
            const double th = 0.5 * std::atan2(2.0 * A[pI][qI], A[qI][qI] - A[pI][pI]);
            const double cth = std::cos(th), sth = std::sin(th);
            for (int k = 0; k < 3; ++k)
            {
                const double akp = A[k][pI], akq = A[k][qI];
                A[k][pI] = cth * akp - sth * akq;
                A[k][qI] = sth * akp + cth * akq;
            }
            for (int k = 0; k < 3; ++k)
            {
                const double apk = A[pI][k], aqk = A[qI][k];
                A[pI][k] = cth * apk - sth * aqk;
                A[qI][k] = sth * apk + cth * aqk;
            }
            for (int k = 0; k < 3; ++k)
            {
                const double vkp = V[k][pI], vkq = V[k][qI];
                V[k][pI] = cth * vkp - sth * vkq;
                V[k][qI] = sth * vkp + cth * vkq;
            }
        }
    int o[3] = {0, 1, 2};
    std::sort(o, o + 3, [&](int x, int y) { return A[x][x] > A[y][y]; });
    for (int i = 0; i < 3; ++i)
    {
        lam[i] = A[o[i]][o[i]];
        vec[i] = glm::normalize(glm::dvec3(V[0][o[i]], V[1][o[i]], V[2][o[i]]));
    }
}

// ── The dust clouds (round 2)───────────────────────────────────────────────────────────────────
// Each breakup of the last few hours leaves a cloud of fine dust and small fragments that follows its parent's
// orbit, expands at the fragments' spread speed and shears along-track (a fragment thrown forward climbs and falls
// behind, 3 x its kick per unit time). Drawn as a tube of Gaussian ellipsoids along the parent's orbit (the
// Clohessy-Wiltshire spread of the fragments' kicks: see below). cloud_march.comp integrates them.
//
// Brightness: a physical estimate (dustShare of the broken-up mass as ~100 um grains, 5.6 m^2/kg, plus the small
// fragments' area, albedo 0.25) x "Dust cloud brightness". Physically a cloud fades below the dark sky within
// minutes (it expands at hundreds of m/s); the default gain keeps it visible for an hour or so.
// The dust fill's events, unpacked (DustEventCache): from index i0 up to the first event past tMax (where the fill's own
// scans stop). Time moving on trims the front and appends; a jump, a roll-back or another world starts over.
void SatelliteSim::kesslerDustEvents(size_t i0, double tMax)
{
    FPROF_SCOPE("kesslerDustEvents");
    DustEventCache &C = kDustEv;
    if (C.src != (const void *)kEvents.src || C.rev != kEventsRev || i0 < C.first || i0 > C.first + C.ev.size() ||
        C.first + C.ev.size() > kEvents.size())
    {
        C.src = (const void *)kEvents.src;
        C.rev = kEventsRev;
        C.first = i0;
        C.ev.clear();
        C.te.clear();
        ++C.rebuilds;
    }
    // (the front is trimmed in bulk: a vector's erase moves everything behind it)
    if (i0 - C.first > std::max<size_t>(C.ev.size() / 4, 4096))
    {
        C.ev.erase(C.ev.begin(), C.ev.begin() + (ptrdiff_t)(i0 - C.first));
        C.te.erase(C.te.begin(), C.te.begin() + (ptrdiff_t)(i0 - C.first));
        C.first = i0;
    }
    const size_t k0 = C.first + C.ev.size();
    size_t k1 = k0;
    if (C.te.empty() || C.te.back() <= tMax) // (the last one held may be past it after time ran back)
        for (; k1 < kEvents.size(); ++k1)
        {
            const double te = kEvents.tOf(k1);
            if (te > tMax)
                break;
            C.te.push_back(te);
        }
    if (k1 == k0)
        return;
    C.ev.resize(k1 - C.first);
    C.unpacked += k1 - k0;
    DustEvent *const out = C.ev.data() + (k0 - C.first);
    kesslerDustChunks(k1 - k0, [&](size_t, size_t a, size_t b) {
        for (size_t q = a; q < b; ++q)
        {
            DustEvent &d = out[q];
            d.e = kEvents[k0 + q];
            const kessler::State s0{{d.e.pos[0], d.e.pos[1], d.e.pos[2]}, {d.e.vel[0], d.e.vel[1], d.e.vel[2]}};
            d.rm = glm::length(s0.r);
            d.el = d.rm < 1.0 ? kessler::Elems{} : kessler::elemsFromState(s0);
        }
    });
}

size_t SatelliteSim::kesslerDustChunks(size_t n, const std::function<void(size_t, size_t, size_t)> &fn)
{
    FPROF_SCOPE("dust.scan");
    const size_t nc = (n + kDustChunk - 1) / kDustChunk;
    auto one = [&](size_t c) { fn(c, c * kDustChunk, std::min(n, (c + 1) * kDustChunk)); };
    if (stormCatalog && nc > 2)
        stormCatalog->parallelFor(nc, one);
    else
        for (size_t c = 0; c < nc; ++c)
            one(c);
    return nc;
}

void SatelliteSim::kesslerFillDust(float pixelAngle)
{
    FPROF_SCOPE("kesslerFillDust");
    kDustCount = 0;
    kDustDbg.clear();
    kDustAxisDbg.clear();
    kRingPieces = 0;
    kRingArcDegMax = kRingArcDegSum = kRingWidthKm = 0.0;
    kRingDbg.clear();
    kShellBins = kShellDrawn = kShellPieces = 0;
    kShellLight = 0.0;
    kShellDbg.clear();
    ambUpSrc_.clear(); // refilled by everything drawn below (dust, fireballs, rockets); read by the next ambience update
    kesslerDropGoneSelection(); // (every frame; cheap)
    if (!kDustMapped)
        return;
    uint32_t *hdr = static_cast<uint32_t *>(kDustMapped);
    hdr[0] = 0;
    hdr[1] = 0; // the engine lights (engineLightsFlush)
    bricks_.clear(); // the plume bricks (launchFillVisuals; their flag is header word 1's bit 31)
    brickGauss_.clear();
    orbitalVents_.clear();
    orbitalColls_.clear();
    // the smoke Gaussians' curved-sheet data (weatherFillWildfires): 0 = flat, for whatever else lands in the smoke range
    std::memset(static_cast<char *>(kDustMapped) + 16 + sizeof(GpuDustCloud) * (kMaxDustClouds + kMaxEngineLights), 0,
                sizeof(GpuDustCloud) * kDustSideSlots);
    {
        // the frame's sky exposure (cloud_march.comp: the faint plumes' skip is in display units)
        const float ex = skyExposure();
        std::memcpy(&hdr[2], &ex, 4);
        // the plumes' billow contrast ("Plume billows", launches.plume_billows; cloud_march.comp dustPad2)
        const float bl = launchPlumeBillows;
        std::memcpy(&hdr[3], &bl, 4);
    }
    GpuDustCloud *out = reinterpret_cast<GpuDustCloud *>(static_cast<char *>(kDustMapped) + 16);
    uint32_t n = 0;
    // Physical radiance (per unit solar irradiance, 1/sr) -> the sky's units, through the point sources' scale: a
    // cloud of magnitude m carries the on-screen energy of a star of magnitude m. Per full-res pixel of solid angle
    // Omega its light is effectFlare = kFluxToFlare x brightnessScale x L x Omega; the point style shows a flare of
    // flareRef (pointRefMag) as a peak of 1 over a Gaussian of ~1.27 px^2; the sky is shown x skyExposure (whose
    // global EV the point style takes as the same gain).
    const double pixFull = 0.5 * (double)pixelAngle;
    const double flareRef = 0.008 * std::pow(10.0, 0.4 * (6.0 - (double)pointRefMag));
    const double baseExp = (double)skyExposure() / std::exp2((double)globalExposureEV());
    const double toSky = satphot::kFluxToFlare * (double)brightnessScale * pixFull * pixFull /
                         (flareRef * 1.27 * std::max(baseExp, 1e-3));
    // The re-entry fireballs' trails go in the same list, after the dust (which keeps at most 3/4 of it), on every
    // return path.
    struct Finish
    {
        SatelliteSim *s;
        GpuDustCloud *out;
        uint32_t &n;
        uint32_t *hdr;
        double toSky, pixFull;
        ~Finish()
        {
            s->selTransients.clear();
            s->kesslerFillFireballs(out, n, toSky, pixFull);
            s->kesslerFillCollisions(out, n, toSky, pixFull); // pair collisions up close: the approach, the flash
            s->meteorsFill(out, n, toSky, pixFull); // meteor showers (SatelliteSimMeteors.cpp): heads, streaks, trains
            {
                // Booked as launches, not as the cascade (this runs inside the dust fill's kessler timer).
                const auto l0 = std::chrono::steady_clock::now();
                s->launchFillVisuals(out, n, toSky, pixFull); // rockets, flames, plumes, the retirees' re-entries
                const uint32_t nWx0 = n;
                s->weatherFillTornadoes(out, n);              // tornadoes and waterspouts (SatelliteSimWeather.cpp)
                s->weatherFillHaboobs(out, n);                // haboob dust walls (SatelliteSimHaboob.cpp)
                const uint32_t nWx1 = n;
                s->weatherFillWildfires(out, n, pixFull);              // wildfire smoke + fronts (SatelliteSimWildfire.cpp)
                s->smokeLayerBuild(glm::dvec3(s->obsDir));             // the palls as the smoke layer (SatelliteSimSmokeLayer.cpp)
                {
                    // what the weather asks of the list (the launches leave it free next frame; 2026-11-17,
                    // issue_20261117_195951): eased down 3% a frame so the plumes' room does not follow every turn
                    const uint32_t flameFloor = s->flamesWantedLast > 0 ? std::min<uint32_t>(s->flamesWantedLast, s->wildfireFlameBand != 0 ? SatelliteSim::kWildfireFlameFloor : 96u) : 0u;
                    const uint32_t want = (nWx1 - nWx0) + s->smokeDemandLast + flameFloor;
                    s->weatherDustWant = std::max(want, (uint32_t)(0.97 * (double)s->weatherDustWant));
                }
                s->moonBasesFill();                                    // the lunar bases' glints (SatelliteSimMoonBases.cpp)
                s->cometsFillHeads();                                  // the comets' heads (SatelliteSimComets.cpp)
                s->supernovaFill();                                    // the 2041 Betelgeuse supernova (SatelliteSimStars.cpp)
                s->engineLightsFlush(); // the burning engines' and the pads' light (dust buffer tail, header word 1)
                const float ms = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - l0).count();
                s->cpuAccumMs[CPU_LAUNCHES] += ms;
                s->cpuAccumMs[CPU_KESSLER] -= ms;
            }
            s->selTransientUpdate();
            hdr[0] = n;
            s->kDustCount = n;
        }
    } finish{this, out, n, hdr, toSky, pixFull};
    if (!kesslerEnabled || kEvents.empty() || kesslerDustGain <= 0.0f)
        return;
    const double t = (double)simDayJ2000 * 86400.0 + simSecInDay;
    constexpr double kLife = 3.0 * 3600.0;
    // A big parent's cloud (a station: tens of tonnes of dust) is brighter, but not in proportion: the display gain
    // exists to lift the faint clouds of ordinary satellites, and at x100 a 420-t station's cloud blew out the whole
    // view (issue_20261019_231126). Linear up to ~5 t of dust at the default gain (a 100-t parent), then as its
    // square root. (The tube and the bands below share it.)
    constexpr double kAmpKnee = kDustAmpKnee;
    if (t < kWorldStart)
        return;
    // Events are in time order to within one engine step (6 h): start the scan that far before the window.
    const double tFrom = t - kLife - 6.0 * 3600.0;
    const auto evBefore = [](const kessler::Event &e, double x) { return e.t < x; };
    const size_t i0 = kEvents.lowerBound(tFrom, evBefore);
    // ... and the bands' window (the dispersed dust, at the end), which starts earlier: both scans read the same
    // unpacked events, in chunks on the catalog's pool, gathered in the log's order (the same lists a serial scan makes).
    constexpr double kRingAgeMin = 0.5 * 3600.0; // younger: the tube's cloud
    // older: handed to the rings (kesslerDustRings) by the event's HOUR (its centre's age through 11 -> 14 h), the
    // band fading by exactly the share the ring takes, so the light is the same through the hand-over
    const bool toRings = kesslerDustRingsOn; // (off: the bands of 2026-10-31 alone, faded out by 4 h)
    const double kRingAgeMax = toRings ? kShellT1 + 1800.0 : 4.0 * 3600.0;
    const size_t i0R = kEvents.lowerBound(t - kRingAgeMax - 6.0 * 3600.0, evBefore);
    const size_t iLo = std::min(i0, i0R);
    kesslerDustEvents(iLo, t + 6.0 * 3600.0);
    const DustEvent *const evs = kDustEv.ev.data();
    const size_t evBase = kDustEv.first, evEnd = kDustEv.first + kDustEv.ev.size();
    struct Cand
    {
        double pri;
        size_t ev;
        glm::dvec3 r, v;
        double amp, age;
        double rNear; // the nearest part's distance (m)
    };
    std::vector<Cand> cands;
    const glm::dvec3 eye = glm::dvec3(obsECI);
    auto candOf = [&](size_t k, std::vector<Cand> &into) {
        const DustEvent &de = evs[k - evBase];
        const kessler::Event &e = de.e;
        const double age = t - e.t;
        if (age < 0.0 || age > kLife || (e.dustKg <= 0.5f && e.nSmall < 50.0f))
            return;
        // Fades out over the last 40% of its life (it vanished at 3 h, still bright at a high gain).
        const double ageK = 1.0 - glm::smoothstep(0.6 * kLife, kLife, age);
        const double ampLin = 0.25 * (5.6 * (double)e.dustKg + 0.02 * (double)e.nSmall) * (double)kesslerDustGain;
        const double amp = ampLin / std::sqrt(1.0 + ampLin / kAmpKnee) * ageK;
        if (de.rm < 1.0)
            return;
        kessler::Elems el = de.el;
        if (el.a <= 0.0 || el.e >= 0.99)
            return;
        el.M += std::sqrt(kessler::kGM / (el.a * el.a * el.a)) * age;
        const kessler::State sc = kessler::stateFromElems(el);
        // Ranked by its SURFACE BRIGHTNESS (2026-10-20, issue 20261020_221525 "Dust doesn't seem to appear anymore").
        // Since the tube (issue 20261019_231126) the rank was amp / (distance to the nearest part, floored at 100 km)^2:
        // (1) in a late cascade dozens of clouds are strung past the eye, all floored at 100 km, and identical breakups
        // (Starmind on Starmind: the same dust, the same fragments) TIED, so the fade at the budget's cut (a smoothstep
        // from the cut's priority) drew every one at ~0: no dust at any gain; (2) those old clouds, hundreds of km wide
        // and thousands long, faint per pixel, outranked a fresh, bright one 1500 km away. A cloud's light per unit of
        // sky is ~ amp / (its along-track length x width) once resolved; a cloud smaller than ~1 deg ranks as if it
        // were that size (a point is not a cloud). A deterministic hash breaks exact ties.
        const double rmC = glm::length(sc.r);
        const double nC = std::sqrt(kessler::kGM / (rmC * rmC * rmC));
        const double ntC = nC * age;
        const double svC = std::clamp((double)e.dvSmall, 80.0, 500.0);
        const double syC = svC * std::hypot(2.0 * (std::cos(ntC) - 1.0) / nC, 4.0 * std::sin(ntC) / nC - 3.0 * age) + 30.0;
        const double ext = 3.5 * syC;
        const double wHalf = std::max(svC * std::min(age, 0.7 / nC), 500.0);
        const double rNear = std::max(glm::length(sc.r - eye) - std::min(ext, 2.0 * rmC), 0.0);
        constexpr double kCloudMinAng = 0.02; // rad
        const double areaEff = syC * wHalf + (rNear * kCloudMinAng) * (rNear * kCloudMinAng) + 1.0e6;
        const double pri = amp / areaEff * (1.0 + 1e-6 * kessler::hash01(e.seed, k, 97));
        into.push_back({pri, k, sc.r, sc.v, amp, age, rNear});
    };
    // (the cached window ends at the first event past t + 6 h, the step's slack: the scan ran to the END of the log once,
    // with the worker 100+ days ahead millions of future events a frame, 15-25 ms, issue 20261016_154921's "other")
    const size_t nCandEv = evEnd > i0 ? evEnd - i0 : 0;
    // A chunk hands on only what could still be drawn: its own best `keep` (none of the rest can be among the best of all).
    auto keepBest = [](auto &v, size_t keep) {
        using V = std::decay_t<decltype(v[0])>;
        if (v.size() <= keep)
            return;
        std::nth_element(v.begin(), v.begin() + (ptrdiff_t)keep, v.end(), [](const V &a, const V &b) { return a.pri > b.pri; });
        v.resize(keep);
    };
    std::vector<std::vector<Cand>> candParts(nCandEv / kDustChunk + 1);
    const size_t nCandParts = kesslerDustChunks(nCandEv, [&](size_t c, size_t a, size_t b) {
        for (size_t q = a; q < b; ++q)
            candOf(i0 + q, candParts[c]);
        keepBest(candParts[c], kDustMax);
    });
    for (size_t c = 0; c < nCandParts; ++c)
        cands.insert(cands.end(), candParts[c].begin(), candParts[c].end());
    // (no early return on an empty tube list: the bands below are drawn for older dust that has no tube left)
    const glm::dvec3 ex(eci2enuX), ey(eci2enuY), ez(eci2enuZ);
    auto toEnu = [&](const glm::dvec3 &v) { return glm::dvec3(glm::dot(v, ex), glm::dot(v, ey), glm::dot(v, ez)); };
    const glm::dvec3 sunDU = glm::normalize(glm::dvec3(sunDirECI));
    // The dispersed bands' share of the dust list (the ring pass at the end of this function): the tube's ranking is
    // surface brightness, so it would never keep a faint band over a fresh blob.
    constexpr uint32_t kRingBudget = 144;
    const uint32_t dustMax = kDustMax - kRingBudget - kShellBudget; // (and the rings' share: kesslerDustRings)
    {
        FPROF_SCOPE("dust.sort");
        // Only the clouds the budget can reach are put in order (each takes at least one piece).
        const size_t keep = std::min<size_t>(cands.size(), dustMax + 2);
        std::partial_sort(cands.begin(), cands.begin() + (ptrdiff_t)keep, cands.end(),
                          [](const Cand &a, const Cand &b) { return a.pri > b.pri; });
        cands.resize(keep);
    }
    // The cloud as a TUBE along its orbit (2026-10-20, issue 20261019_231126: a station's cloud was drawn as up to 12
    // straight Gaussians ~2000 km long, "beams" crossing the sky, and the count of them stepped with age (a ceil() of
    // the cloud's length), so its width jumped, and a hash per piece index reshuffled its lumps: "it stretches oddly
    // and glitches"). Now the fragments' spread follows the Clohessy-Wiltshire solution for velocity kicks dv ~ N(0,
    // sv^2 I) at the breakup (x radial, y along-track, z cross-track, n the mean motion):
    //   x = (sin nt / n) dvx + 2 (1 - cos nt) / n dvy
    //   y = 2 (cos nt - 1) / n dvx + (4 sin nt / n - 3 t) dvy
    //   z = (sin nt / n) dvz
    // The cloud is cut into pieces along y (arc length on the parent's orbit): each piece holds the fragments at that
    // y, Gaussian across with the conditional radial mean / spread given y, and cross-track sv |sin theta| / n, theta
    // = nt + y / r the angle those fragments travelled since the breakup (so the cloud pinches through the breakup
    // point and its antipode, where every fragment's orbit crosses, as real debris clouds do, and not at one time for
    // the whole cloud). Along y the pieces are Gaussians on a regular spacing D whose sum is the cloud's along-track
    // profile; D is a CONTINUOUS function of age (no counts that step): short enough that a piece's straight extent
    // stays inside the tube's width as the arc curves, and the pieces at the ends carry the profile's tails, so
    // pieces appear and leave with ~zero weight. Lumps: a smooth noise in the fragments' along-track kick (dvy given
    // y), which moves and stretches with them.
    struct Plan
    {
        double sy = 0.0;    // along-track profile sigma (m)
        double dWant = 0.0; // the spacing it asks for (m)
        double nWant = 0.0; // pieces at that spacing (real-valued: the budget share must not step)
        double nMin = 0.0;  // the pieces it is guaranteed (kMinPieces, fewer for a cloud small on screen)
        double nJet = 0.0;  // the pieces a young collision's streams take (below), reserved with nMin
    };
    auto cwParams = [](double nm, double tt, double &a, double &b) {
        const double nt = nm * tt;
        a = 2.0 * (std::cos(nt) - 1.0) / nm;
        b = 4.0 * std::sin(nt) / nm - 3.0 * tt;
    };
    // ── The collision's direction (2026-11-24, issue_20261124_193940 "Sat collision dust": "Dust explodes in a
    // spherical shape ... modelling the direction and energy vector of the collision") ──
    // A hypervelocity collision does not throw its dust out evenly: each body's material runs on along the
    // relative velocity. Most of a collision's dust is drawn as STREAMS along it (the share jetK), the rest (the
    // contact zone's vapour, at the centre of mass) as the tube below, its isotropic kick capped at 0.25 vrel.
    //  - A catastrophic pair collision: the two parents' debris, as the engine moves its records and small
    //    population (Kessler.cpp planFragments / planSmall): each side keeps a share beta of its velocity relative
    //    to the centre of mass (beta = 1 - 0.8 u^1.5: mean 0.68, sd 0.24), the projectile's side forward at
    //    beta mT / M vrel, the target's backward at beta mP / M vrel, each side's light its mass share (so the
    //    dust's momentum is the centre of mass's).
    //  - A cratering hit, or a grid hit (one of the small fragments; the engine keeps no direction: the one
    //    kesslerCollPair hashes from the seed): the target's ejecta, a forward spray along the projectile's travel
    //    (the debris cloud of a penetration runs on, as behind a Whipple shield) and a weaker back-spray toward it,
    //    faster with the specific energy.
    // The spread angle narrows with the specific energy (ejecta 40 deg at 1/100 of the catastrophic 40 J/g, 15 deg at
    // 100x it; a parent's own stream 30 -> 10 deg). Each stream is a chain of Gaussians along its speed distribution, every one placed by the
    // Clohessy-Wiltshire map of its mean kick and covariance (exact for a Gaussian of kicks: CW is linear) and bent
    // onto the arc as the tube's pieces are. The streams fade into the tube as they outgrow CW (their far end past
    // 1500 -> 3000 km, and by 20 -> 30 min): the tube and the bands carry the cloud from there. Render only: the
    // engine, its records and the cache are untouched (an explosion stays round: it has no direction).
    struct Stream
    {
        double w, mean, sd, tanC;
    };
    struct DustJet
    {
        Stream st[2];
        int n = 0;
        double k = 0.0;     // the light in the streams (0 .. 0.75)
        glm::dvec3 u{0.0};  // vrel's direction (the cloud's radial, along-track, normal at the breakup)
        double sv = 0.0;    // the tube's kick speed (the core's)
    };
    auto dustJet = [&](const Cand &c) {
        DustJet J;
        const kessler::Event &e = kEvents[c.ev];
        J.sv = std::clamp((double)e.dvSmall, 80.0, 500.0);
        if (!kesslerDustJets || e.kind != kessler::EV_COLLISION || c.age >= 1800.0)
            return J;
        KCollVis cv;
        if (!kesslerCollPair(c.ev, e, cv) || !(cv.vrel > 1.0) || glm::length(cv.vrelL) < 1e-6)
            return J;
        const double tA = std::max(c.age, 0.005);
        // (2026-12-11, issue_20261211_185501) vrel's direction in the CLOUD's own frame at the breakup (the centre of
        // mass's radial, along-track, normal: the frame the CW map below works in), from ECI. It took the TARGET's
        // components (vrelL) as the cloud's: the same frame for a slow pair, but a head-on pair's centre of mass moves
        // mostly across the target's track, so its along-track axis lies near the target's normal and the streams came
        // out 80 deg off the pieces (ev 29594: 15 km/s Starmind on Starmind).
        {
            const glm::dvec3 r0(e.pos[0], e.pos[1], e.pos[2]), v0(e.vel[0], e.vel[1], e.vel[2]);
            const glm::dvec3 R0 = glm::normalize(r0);
            const glm::dvec3 W0 = glm::normalize(glm::cross(r0, v0));
            const glm::dvec3 uE = glm::normalize(cv.vrelEci);
            J.u = glm::dvec3(glm::dot(uE, R0), glm::dot(uE, glm::cross(W0, R0)), glm::dot(uE, W0));
        }
        const double Mt = cv.mT + cv.mP;
        // J/kg (breakupCollision's: the smaller body's kinetic energy over the larger's mass)
        const double emr = 0.5 * std::min(cv.mT, cv.mP) * cv.vrel * cv.vrel / std::max(std::max(cv.mT, cv.mP), 1e-3);
        const double gE = std::clamp((std::log10(std::max(emr, 1.0) / 40000.0) + 2.0) / 4.0, 0.0, 1.0);
        // The core's kicks are a fraction of the closing speed (the breakup model's sv is a hypervelocity one: a
        // 0.9-km/s formation bump threw the "contact zone" out at 400 m/s, faster than its own streams).
        const double svCore = std::min(J.sv, std::max(0.25 * cv.vrel, 40.0));
        double k0;
        if (e.catastrophic && !cv.grid && Mt > 0.0)
        {
            const double tanC = std::tan(glm::radians(glm::mix(30.0, 10.0, gE))); // each parent's own material
            const double vB = cv.mT / Mt * cv.vrel, vA = cv.mP / Mt * cv.vrel;
            J.st[J.n++] = {cv.mP / Mt, 0.68 * vB, 0.24 * vB, tanC};
            J.st[J.n++] = {cv.mT / Mt, -0.68 * vA, 0.24 * vA, tanC};
            k0 = 0.75;
        }
        else
        {
            const double tanC = std::tan(glm::radians(glm::mix(40.0, 15.0, gE))); // ejecta
            const double sF = (1.5 + 2.5 * gE) * svCore, sB = (1.0 + 1.5 * gE) * svCore;
            J.st[J.n++] = {0.45 / 0.65, sF, 0.4 * sF, tanC};
            J.st[J.n++] = {0.20 / 0.65, -sB, 0.4 * sB, tanC};
            k0 = 0.65;
        }
        double reach = 0.0;
        for (int q = 0; q < J.n; ++q)
            reach = std::max(reach, (std::abs(J.st[q].mean) + 2.0 * J.st[q].sd) * tA);
        J.k = k0 * (1.0 - glm::smoothstep(1500.0e3, 3000.0e3, reach)) * (1.0 - glm::smoothstep(1200.0, 1800.0, tA));
        J.sv = glm::mix(J.sv, svCore, J.k / k0); // (back to the model's as the streams hand over: no step)
        return J;
    };
    constexpr int kMinPieces = 15;
    auto plan = [&](const Cand &c) {
        Plan p;
        const kessler::Event &e = kEvents[c.ev];
        const double rm = glm::length(c.r);
        const double nm = std::sqrt(kessler::kGM / (rm * rm * rm));
        const double sv = dustJet(c).sv;
        double a, b;
        cwParams(nm, std::max(c.age, 0.005), a, b);
        p.sy = sv * std::sqrt(a * a + b * b) + 3.0;
        // The tube's typical half-width: sv |sin| / n, at most the ballistic sv t.
        const double w = std::max(sv * std::min(c.age, 0.7 / nm), 500.0);
        // A piece's straight extent (+-2 x 0.8 D) bows out from the arc by (1.6 D)^2 / 2r: keep that under w / 3.
        const double dBend = std::sqrt(2.0 * rm * w / 3.0) / 1.6;
        p.dWant = std::min(dBend, 0.5 * p.sy);
        // (2026-10-20) Pieces never closer than ~3 half-res pixels at the cloud's nearest part: a young or distant
        // cloud a few pixels long needs one to a few Gaussians, not 15, which leaves the budget for many more clouds
        // (a late cascade has hundreds within 3 h; at 15 each only 25 could be drawn).
        p.dWant = std::max(p.dWant, std::min(3.0 * (double)pixelAngle * c.rNear, 7.0 * p.sy));
        p.nWant = 2.0 * 3.5 * p.sy / p.dWant + 1.0;
        p.nMin = std::min((double)kMinPieces, p.nWant);
        p.nJet = kesslerDustJets && e.kind == kessler::EV_COLLISION && c.age < 1800.0 ? 14.0 : 0.0;
        return p;
    };
    // The budget: every cloud (by priority) gets at least its nMin pieces; what is left is shared out in proportion to
    // what each wants beyond that. Clouds past the budget fade by priority (no popping as the view moves).
    fprof::Scope drawScope("dust.tubeDraw");
    std::vector<Plan> plans(cands.size());
    size_t nFit = 0;
    double extra = 0.0, minSum = 0.0;
    double priCut = 0.0;
    for (size_t q = 0; q < cands.size(); ++q)
    {
        const Plan pq = plan(cands[q]);
        if (minSum + std::ceil(pq.nMin) + pq.nJet > (double)dustMax)
        {
            priCut = cands[q].pri;
            break;
        }
        plans[q] = pq;
        minSum += std::ceil(pq.nMin) + pq.nJet;
        extra += std::max(0.0, pq.nWant - pq.nMin);
        ++nFit;
    }
    const double share = extra > 0.0 ? std::clamp(((double)dustMax - minSum) / extra, 0.0, 1.0) : 1.0;
    // Clouds near the budget's cut fade by priority (from the cut to 3x it), but never the first 60% of those kept:
    // when the priorities crowd within 3x of the cut (many similar clouds), the fade must not dim them all.
    const size_t nFull = (nFit * 6) / 10;
    const double priFull = priCut > 0.0 && nFull < nFit ? std::min(3.0 * priCut, cands[nFull].pri) : 3.0 * priCut;
    for (size_t q = 0; q < nFit && n < dustMax; ++q)
    {
        const Cand &c = cands[q];
        const Plan &P = plans[q];
        const kessler::Event &e = kEvents[c.ev];
        const double cutK = priCut <= 0.0 || q < nFull || c.pri >= priFull
                                ? 1.0
                                : glm::smoothstep(priCut, std::max(priFull, priCut * (1.0 + 1e-9)), c.pri);
        if (cutK <= 0.0)
            break;
        kDustDbg.push_back({(double)c.ev, (double)e.kind, (double)e.dustKg, (double)e.nSmall, c.age,
                            std::sqrt(c.amp / std::max(c.pri, 1e-300)) / 1000.0, c.amp, cutK});
        const uint32_t nCloud0 = n; // (this cloud's Gaussians: out[nCloud0, n) once drawn, for the diagnostic below)
        const double rm = glm::length(c.r);
        const double nM = std::sqrt(kessler::kGM / (rm * rm * rm));
        const DustJet J = dustJet(c);
        const double sv = J.sv; // (a young collision's core: capped by its closing speed, dustJet)
        const double tA = std::max(c.age, 0.005); // smooth physical expansion from t = 0 (was 0.2 s freeze)
        double ca, cb;
        cwParams(nM, tA, ca, cb);
        const double ab2 = ca * ca + cb * cb;
        // Pieces (continuous in age: the spacing grows when the budget binds, never by a step).
        const double nGot =
            std::min(P.nWant, P.nMin + share * std::max(0.0, P.nWant - P.nMin));
        const double D = std::max(P.dWant, 2.0 * 3.5 * P.sy / std::max(nGot - 1.0, 1.0));
        const double sp = std::min(0.8 * D, P.sy); // a piece's along-track sigma (one piece: the profile's own)
        const double vPos = std::max(P.sy * P.sy - sp * sp, 0.25 * P.sy * P.sy); // the centres' spread (deconvolved)
        const int K = (int)std::floor(3.5 * P.sy / D);
        const glm::dvec3 R = c.r / rm;
        const glm::dvec3 W = glm::normalize(glm::cross(c.r, c.v));
        const glm::dvec3 S0 = glm::cross(W, R);
        // Floors: a pinch never closes below a few km (the kicks' tails, J2, the fragments' different shapes) nor below
        // what the straight pieces' bow from the arc would show; never under ~a half-res pixel (below).
        const double bow = (1.6 * D) * (1.6 * D) / (2.0 * rm);
        const double lateFloor = 2.5 + 27.5 * glm::smoothstep(0.5, 5.0, tA);
        const double floorW = std::max(lateFloor + 0.02 * sv * std::min(tA, 1.0 / nM), 0.5 * bow);
        // Lumps along the cloud: a smooth noise in u = the fragments' along-track kick / sv at that y (material).
        auto lump = [&](double u) {
            const double x = u * 2.5 + 0.37;
            const double fl = std::floor(x), fr = x - fl;
            const double s = fr * fr * (3.0 - 2.0 * fr);
            const double h0 = kessler::hash01(e.seed, (uint64_t)(int64_t)fl, 71);
            const double h1 = kessler::hash01(e.seed, (uint64_t)(int64_t)(fl + 1.0), 71);
            return 0.55 + 0.9 * (h0 + (h1 - h0) * s); // mean ~1
        };
        const Stream *streams = J.st;
        const int nStreams = J.n;
        const double jetK = J.k;
        const glm::dvec3 uL = J.u; // the relative velocity's direction in (radial, along-track, normal)

        // Near-field sharp rotating/glittering micro-debris shards (orbital_fx, crossfading with volumetric dust)
        const double cRng = std::max(glm::length(c.r - eye), 1.0);
        double nearVolFade = 1.0;
        if (e.kind == kessler::EV_COLLISION && c.age > 0.0 && c.age < 60.0 && cRng < 150.0e3)
        {
            const double nearProx = 1.0 - glm::smoothstep(25.0e3, 120.0e3, cRng);
            // Smoothly ease close-up volumetric vapor in over 0..2.5 s so crisp glittering shards lead the impact!
            nearVolFade = glm::mix(1.0, glm::mix(0.18, 1.0, glm::smoothstep(0.0, 2.5, c.age)), nearProx);
            if (orbitalColls_.size() < kMaxOrbitalColls && nearProx > 1e-3)
            {
                const glm::dvec3 sunEci = glm::normalize((double)sunDirENU.x * ex + (double)sunDirENU.y * ey + (double)sunDirENU.z * ez);
                const double spE = glm::dot(c.r, sunEci);
                const double rEarth = satphot::kEarthRadiusM;
                const double litE = spE > 0.0 ? 1.0 : glm::smoothstep(rEarth * 0.995, rEarth * 1.01, glm::length(c.r - spE * sunEci));
                const glm::dvec3 uEci = uL.x * R + uL.y * S0 + uL.z * W;
                const glm::dvec3 uEnu = glm::length(uEci) > 1e-6 ? glm::normalize(toEnu(uEci)) : glm::normalize(toEnu(S0));
                const double fadeOut = (1.0 - glm::smoothstep(28.0, 60.0, c.age)) * nearProx;
                const double hotBoost = std::exp(-c.age / 0.18);
                const glm::vec3 hotCol = glm::mix(glm::vec3(1.0f, 0.62f, 0.30f), glm::vec3(1.0f, 0.96f, 0.90f),
                                                  (float)std::exp(-c.age / 0.12));
                const uint32_t seed32 = (uint32_t)e.seed | 1u;
                float seedBits = 0.0f;
                std::memcpy(&seedBits, &seed32, 4);

                GpuOrbitalColl gc{};
                gc.posAge = glm::vec4(glm::vec3(toEnu(c.r - eye)), (float)c.age);
                gc.uDirSv = glm::vec4(glm::vec3(uEnu), (float)sv);
                if (nStreams >= 1)
                    gc.st0 = glm::vec4((float)(jetK * streams[0].w), (float)streams[0].mean, (float)streams[0].sd, (float)streams[0].tanC);
                if (nStreams >= 2)
                    gc.st1 = glm::vec4((float)(jetK * streams[1].w), (float)streams[1].mean, (float)streams[1].sd, (float)streams[1].tanC);
                gc.cwAxis = glm::vec4(glm::vec3(toEnu(R)), (float)nM);
                gc.alongLit = glm::vec4(glm::vec3(toEnu(S0)), (float)litE);
                const float gainVis = (float)std::clamp(0.45 + 0.18 * std::log10(std::max((double)e.dustKg, 1.0)), 0.35, 1.4);
                gc.ampSeed = glm::vec4(gainVis, 3.0f, (float)fadeOut, seedBits);
                gc.flashCol = glm::vec4(hotCol, (float)hotBoost);
                orbitalColls_.push_back(gc);
            }
        }
        // The cloud's second moments (harness `kessler state` -> dust.clouds: axis ratios, the major axis vs vrel)
        double momW = 0.0;
        glm::dvec3 mom1(0.0);
        glm::dmat3 mom2(0.0);
        // One Gaussian into the list: centre (ECI), inverse covariance in ENU (xx, yy, zz, xy, xz, yz), the product of
        // its three sigmas, its largest and smallest sigma (the view cone, the resolved blend), its light (amp x weight).
        auto emitPiece = [&](const glm::dvec3 &ctr, const double *iE, double sProd, double sMax, double sMin,
                             double ampW) {
            const double rng = std::max(glm::length(ctr - eye), 1.0);
            GpuDustCloud &d = out[n++];
            const glm::dvec3 rel = toEnu(ctr - eye);
            // The directions it can reach (4 sigma): one dot product skips it on every other pixel.
            const double rad = 4.0 * sMax;
            const double dist = glm::length(rel);
            d.cone = dist > 1.05 * rad
                         ? glm::vec4(glm::vec3(rel / dist), (float)std::sqrt(1.0 - (rad / dist) * (rad / dist)))
                         : glm::vec4(0.0f);
            // Resolved, its light is its SURFACE brightness (2026-10-30, issue 20261029_213225 shot 2: from 790 m a
            // breakup's young cloud filled the view in flat grey-white). The light is in the point sources' units
            // (toSky, ~10 mag over a surface's physical brightness: a cloud of magnitude m carries what a star of m
            // shows), right for a piece a few pixels across and far too bright once it covers the screen; resolved it
            // is pi x the radiance per unit solar irradiance (the sky's units: a sunlit white face is 1) x "Dust cloud
            // brightness", geometric blend as the flames do (its smallest sigma 1.5 -> 8 half-res pixels). Distant
            // pieces (a pixel or two) are unchanged.
            double cwD = ampW * toSky;
            {
                const double sMinPx = sMin / std::max(rng * (double)pixelAngle, 1e-9);
                const double resK = glm::smoothstep(1.5, 8.0, sMinPx);
                if (resK > 0.0)
                    cwD = ampW * std::exp(glm::mix(std::log(std::max(toSky, 1e-30)), std::log(glm::pi<double>()), resK));
            }
            d.c = glm::vec4(glm::vec3(rel), (float)cwD);
            // The music's upwell: this piece's light at the eye as a magnitude (effectFlare = K amp / r^2: the
            // Gaussian's density integrates to 1), lit only where its centre is out of the Earth's shadow.
            const glm::dvec3 toC = ctr - eye;
            const double bE = glm::dot(eye, toC / rng), cE = glm::dot(eye, eye) - satphot::kEarthRadiusM * satphot::kEarthRadiusM;
            const double dE = bE * bE - cE;
            const bool behindEarth = dE > 0.0 && (-bE - std::sqrt(dE)) > 0.0 && (-bE - std::sqrt(dE)) < rng;
            if (!behindEarth && (glm::dot(ctr, sunDU) > 0.0 ||
                                 glm::length(ctr - glm::dot(ctr, sunDU) * sunDU) > satphot::kEarthRadiusM))
            {
                const double fl = satphot::kFluxToFlare * (double)brightnessScale * ampW / (rng * rng);
                if (fl > 1e-6)
                    ambUpwellSource(3, rel, std::max(dist - 2.0 * sMax, 1.0), 6.0 - 2.5 * std::log10(fl / 0.008));
            }
            d.ia = glm::vec4((float)iE[0], (float)iE[1], (float)iE[2],
                             (float)(1.0 / (std::pow(2.0 * glm::pi<double>(), 1.5) * sProd)));
            d.ib = glm::vec4((float)iE[3], (float)iE[4], (float)iE[5], 0.0f);
            d.col = glm::vec4(0.96f, 0.92f, 0.86f, 0.0f);
        };
        double wsum = 0.0;
        for (int k = -K; k <= K; ++k)
        {
            const double y = k * D;
            wsum += std::exp(-0.5 * y * y / vPos);
        }
        const double ampC = c.amp * cutK * nearVolFade * (1.0 - jetK) / std::max(wsum, 1e-30);
        const double sMinA = 0.6 * (double)pixelAngle; // the half-res pixel, x the range
        for (int k = -K; k <= K && n < dustMax && jetK < 1.0; ++k)
        {
            const double y = k * D;
            double w = std::exp(-0.5 * y * y / vPos);
            if (w < 1e-4)
                continue;
            // The fragments at y: their kick dvy given y, and the angle they travelled since the breakup.
            w *= lump(cb * y / (sv * ab2)); // E[dvy | y] / sv
            const double th = nM * tA + y / rm;
            const double p = std::sin(th) / nM, qq = 2.0 * (1.0 - std::cos(th)) / nM;
            const double mx = (p * ca + qq * cb) * y / ab2; // the radial mean given y
            const double vx = sv * sv * (p * cb - qq * ca) * (p * cb - qq * ca) / ab2;
            const double vz = sv * sv * p * p;
            const glm::dvec3 Rk = std::cos(y / rm) * R + std::sin(y / rm) * S0;
            const glm::dvec3 ctr = (rm + mx) * Rk;
            const double rng = std::max(glm::length(ctr - eye), 1.0);
            const double sR = std::max(std::sqrt(vx + floorW * floorW), sMinA * rng);
            const double sW = std::max(std::sqrt(vz + floorW * floorW), sMinA * rng);
            const double sS = std::max(sp, sMinA * rng);
            const glm::dvec3 Sk = glm::cross(W, Rk);
            const glm::dvec3 a = toEnu(Rk), bq = toEnu(Sk), cw = toEnu(W);
            const double iR = 1.0 / (sR * sR), iS = 1.0 / (sS * sS), iW = 1.0 / (sW * sW);
            auto M = [&](int i, int j) { return iR * a[i] * a[j] + iS * bq[i] * bq[j] + iW * cw[i] * cw[j]; };
            const double iE[6] = {M(0, 0), M(1, 1), M(2, 2), M(0, 1), M(0, 2), M(1, 2)};
            emitPiece(ctr, iE, sR * sS * sW, std::max({sR, sS, sW}), std::min({sR, sS, sW}), ampC * w);
            {
                // (the moments: the physical sigmas, without the pixel floor)
                const double pR2 = vx + floorW * floorW, pW2 = vz + floorW * floorW, pS2 = sp * sp;
                const glm::dvec3 d0 = ctr - c.r;
                const double aw = ampC * w;
                momW += aw;
                mom1 += aw * d0;
                mom2 += aw * (glm::outerProduct(d0, d0) + pR2 * glm::outerProduct(Rk, Rk) +
                              pS2 * glm::outerProduct(Sk, Sk) + pW2 * glm::outerProduct(W, W));
            }
        }
        // The streams (above): a chain of Gaussians along each one's speed distribution.
        if (jetK > 0.0)
        {
            const double sn = std::sin(nM * tA), cs = std::cos(nM * tA);
            glm::dmat3 Phi(0.0); // CW: position (radial, along, normal) = Phi x kick; glm is column-major: Phi[col][row]
            Phi[0][0] = sn / nM;
            Phi[1][0] = 2.0 * (1.0 - cs) / nM;
            Phi[0][1] = 2.0 * (cs - 1.0) / nM;
            Phi[1][1] = 4.0 * sn / nM - 3.0 * tA;
            Phi[2][2] = sn / nM;
            const glm::dmat3 uu = glm::outerProduct(uL, uL);
            const glm::dmat3 I3(1.0);
            constexpr int kJ = 7; // pieces a stream: centres at mean + z sd, z = -2.4 .. 2.4
            double wz[kJ], wzs = 0.0;
            for (int j = 0; j < kJ; ++j)
            {
                const double z = 0.8 * (j - kJ / 2);
                wz[j] = std::exp(-0.5 * z * z / 0.64); // the centres' spread 0.8 sd, a piece's own 0.6 sd: the sum is sd
                wzs += wz[j];
            }
            for (int s = 0; s < nStreams; ++s)
            {
                const Stream &st = streams[s];
                const double sa = std::hypot(0.6 * st.sd, 0.3 * sv); // a piece's kick spread along the stream
                for (int j = 0; j < kJ && n < dustMax; ++j)
                {
                    const double sj = st.mean + 0.8 * (j - kJ / 2) * st.sd;
                    const double sPerp = std::hypot(std::abs(sj) * st.tanC, 0.3 * sv); // the cone, and the kicks' floor
                    const glm::dmat3 Sig = sa * sa * uu + sPerp * sPerp * (I3 - uu);
                    const glm::dvec3 m = Phi * (sj * uL);
                    glm::dmat3 Cc = Phi * Sig * glm::transpose(Phi) + floorW * floorW * I3;
                    // Bent onto the arc as the tube's pieces are: the horizontal offset (along-track y and cross-track z)
                    // is arc length on the sphere of radius rm, the local axes turned with it. (2026-12-11: z was laid
                    // straight, off the sphere; a head-on pair's streams run mostly across the cloud's own track.)
                    const glm::dvec3 h = m.y * S0 + m.z * W;
                    const double hl = glm::length(h);
                    glm::dvec3 Rk = R, Sk = S0, Wk = W;
                    if (hl > 1e-6)
                    {
                        const glm::dvec3 k = glm::cross(R, h / hl); // the turn's axis (unit: R is normal to h)
                        const double cA = std::cos(hl / rm), sA = std::sin(hl / rm);
                        auto turn = [&](const glm::dvec3 &v) {
                            return v * cA + glm::cross(k, v) * sA + k * glm::dot(k, v) * (1.0 - cA);
                        };
                        Rk = turn(R), Sk = turn(S0), Wk = turn(W);
                    }
                    const glm::dvec3 ctr = (rm + m.x) * Rk;
                    const double aw = c.amp * cutK * nearVolFade * jetK * st.w * wz[j] / wzs;
                    {
                        const glm::dmat3 B(Rk, Sk, Wk); // columns: the local axes (ECI)
                        const glm::dvec3 d0 = ctr - c.r;
                        momW += aw;
                        mom1 += aw * d0;
                        mom2 += aw * (glm::outerProduct(d0, d0) + B * Cc * glm::transpose(B));
                    }
                    const double rng = std::max(glm::length(ctr - eye), 1.0);
                    Cc += (sMinA * rng) * (sMinA * rng) * I3; // never narrower than a half-res pixel
                    const double det = glm::determinant(Cc);
                    if (!(det > 0.0))
                        continue;
                    const glm::dmat3 Ci = glm::inverse(Cc);
                    const glm::dvec3 bE[3] = {toEnu(Rk), toEnu(Sk), toEnu(Wk)};
                    auto M = [&](int i, int jj) {
                        double v = 0.0;
                        for (int k = 0; k < 3; ++k)
                            for (int l = 0; l < 3; ++l)
                                v += Ci[l][k] * bE[k][i] * bE[l][jj];
                        return v;
                    };
                    const double iE[6] = {M(0, 0), M(1, 1), M(2, 2), M(0, 1), M(0, 2), M(1, 2)};
                    const double tr = Cc[0][0] + Cc[1][1] + Cc[2][2]; // >= the largest eigenvalue (the view cone)
                    const double maxDiagI = std::max({Ci[0][0], Ci[1][1], Ci[2][2]}); // <= 1 / the smallest
                    emitPiece(ctr, iE, std::sqrt(det), std::sqrt(tr), 1.0 / std::sqrt(std::max(maxDiagI, 1e-300)), aw);
                }
            }
        }
        // The cloud's shape: the principal axes of its light's second moments (Jacobi): the axis ratios from the
        // physical sigmas above (no pixel floor).
        double ax12 = 1.0, ax13 = 1.0, axDeg = -1.0;
        if (momW > 0.0)
        {
            const glm::dvec3 mu = mom1 / momW;
            double lam[3];
            glm::dvec3 vec[3];
            sym3Principal(mom2 / momW - glm::outerProduct(mu, mu), lam, vec);
            ax12 = std::sqrt(std::max(lam[0], 1e-30) / std::max(lam[1], 1e-30));
            ax13 = std::sqrt(std::max(lam[0], 1e-30) / std::max(lam[2], 1e-30));
        }
        // (2026-12-11, issue_20261211_185501) The major axis against vrel is measured on what is UPLOADED (this cloud's
        // Gaussians as the GPU gets them: centres, covariances from their inverse, light), in ECI, against the relative
        // velocity from the parents' own state vectors (KCollVis::vrelEci). It compared the moments with vrel rebuilt in
        // the same (wrong) basis the streams were placed in, so a basis mix-up read 0.05 deg.
        if (n > nCloud0)
        {
            const glm::dmat3 Q(ex, ey, ez); // columns: ENU -> ECI
            double wS = 0.0;
            glm::dvec3 m1(0.0);
            glm::dmat3 m2(0.0);
            for (uint32_t q = nCloud0; q < n; ++q)
            {
                const GpuDustCloud &d = out[q];
                const double w = std::max((double)d.c.w, 0.0);
                glm::dmat3 Ci(0.0);
                Ci[0][0] = d.ia.x, Ci[1][1] = d.ia.y, Ci[2][2] = d.ia.z;
                Ci[1][0] = Ci[0][1] = d.ib.x, Ci[2][0] = Ci[0][2] = d.ib.y, Ci[2][1] = Ci[1][2] = d.ib.z;
                if (!(w > 0.0) || !(glm::determinant(Ci) > 0.0))
                    continue;
                const glm::dvec3 x = eye + Q * glm::dvec3(d.c);
                wS += w;
                m1 += w * x;
                m2 += w * (glm::outerProduct(x - c.r, x - c.r) + Q * glm::inverse(Ci) * glm::transpose(Q));
            }
            if (wS > 0.0)
            {
                const glm::dvec3 mu = m1 / wS;
                double lam[3];
                glm::dvec3 vec[3];
                sym3Principal(m2 / wS - glm::outerProduct(mu - c.r, mu - c.r), lam, vec);
                KCollVis cv;
                if (e.kind == kessler::EV_COLLISION && kesslerCollPair(c.ev, e, cv) && glm::length(cv.vrelEci) > 1e-6)
                    axDeg = glm::degrees(std::acos(std::min(std::abs(glm::dot(vec[0], glm::normalize(cv.vrelEci))), 1.0)));
                kDustAxisDbg.push_back({mu, vec[0], std::sqrt(std::max(lam[0], 0.0))});
            }
        }
        if (kDustAxisDbg.size() < kDustDbg.size())
            kDustAxisDbg.push_back({});
        {
            auto &dbg = kDustDbg.back();
            dbg[8] = jetK;
            dbg[9] = ax12;
            dbg[10] = ax13;
            dbg[11] = axDeg;
        }
    }

    drawScope.end();
    // ── The dust BANDS (2026-10-31, issue_20261030_175418 "Dust Clouds from kessler") ─────────────────
    // A breakup's dust keeps spreading along its parent's orbit: the along-track sigma is sv x the Clohessy-Wiltshire
    // term |4 sin(nt)/n - 3t| (2 900 km after half an hour for a 500 m/s kick, a whole orbit by ~2 h). The tube above
    // draws the young cloud; past half an hour its pieces are long, thin and faint, its rank (surface brightness) falls
    // away, and in a late cascade the next breakups - hundreds an hour by day 60 - outrank it: every drawn cloud was
    // seconds to minutes old, so the debris read as glints and round blobs with no dispersed band (the report).
    // Each event from half an hour to four hours old is drawn as a BAND along its parent's orbit instead: a chain of
    // clumps spanning the fragments' along-track 3 sigma (wrapped into a full ring once that passes the orbit), each
    // with the fragments' radial / cross-track spread (capped: a band, not a fog). The event's own light is spread over
    // the clumps (the tube's Amp) x kRingGain: the clumps are resolved (hundreds of km across, so thousands of pixels
    // from orbit) and at a physical surface brightness the band would be ~6 orders of magnitude below the night sky -
    // the same reason "Dust cloud brightness" exists. The young cloud and its blobs, the fireballs and the point
    // debris (kFireBuf) are untouched. Its own budget (kRingBudget) so a faint band is drawn beside the fresh blobs.
    {
        constexpr double kRingFadeIn = 900.0;         // s, a band fades in over this after kRingAgeMin (no pop)
        constexpr double kClump = 400.0e3;            // a clump's along-track sigma (m)
        constexpr double kClumpStep = 1.5;            // clump spacing in clump sigmas (the band is continuous)
        constexpr double kWidMax = 250.0e3;           // the band's radial / cross-track sigma, at most (m)
        constexpr int kClumpsMax = 36;                // per band (26 until 2026-11-03: a wrapped band zig-zagged)
        constexpr double kRingGain = 2.0;             // the band's brightness in the point sources' units
        struct Band
        {
            double pri = 0.0, age = 0.0, amp = 0.0, half = 0.0, wR = 0.0, wW = 0.0;
            size_t ev = 0;
        };
        std::vector<Band> bands;
        const uint32_t nTube = n; // the tube's pieces (the ring's summary counts what follows)
        // The window's bands, ranked from what the event itself carries (its radius, so the mean motion; the dust mass;
        // its kick): the whole window - hundreds of breakups a minute by day 60 - is ranked at ~50 flops an event, and
        // only the few that can be drawn get the orbit propagated below.
        auto bandOf = [&](size_t k, std::vector<Band> &into) {
            const DustEvent &de = evs[k - evBase];
            const kessler::Event &e = de.e;
            const double age = t - e.t;
            if (age > kRingAgeMax || (toRings && shellRamp(t, e.t) >= 1.0))
                return;
            const double rm = de.rm;
            if (rm < 1.0)
                return;
            const double nb = std::sqrt(kessler::kGM / (rm * rm * rm));
            const double sv = std::clamp((double)e.dvSmall, 80.0, 500.0);
            const double nt = nb * age, ct = std::cos(nt), st = std::sin(nt);
            const double aa = 2.0 * (ct - 1.0) / nb, bb = 4.0 * st / nb - 3.0 * age;
            const double pp = st / nb, qq = 2.0 * (1.0 - ct) / nb;
            const double aS = sv * std::sqrt(aa * aa + bb * bb) + 30.0;
            // The arc it covers (3 sigma along the track; wrapped into a full ring).
            const double half = std::min(3.0 * aS, glm::pi<double>() * rm);
            // The fragments' spread across the band: the radial (marginal) and cross-track sigmas, capped.
            const double wR = std::clamp(sv * std::sqrt(pp * pp + qq * qq), 20.0e3, kWidMax);
            const double wW = std::clamp(sv * std::abs(pp), 20.0e3, kWidMax);
            const double ageK = glm::smoothstep(kRingAgeMin, kRingAgeMin + kRingFadeIn, age) *
                                (toRings ? (1.0 - shellRamp(t, e.t)) * std::exp(-age / kShellTau)
                                         : 1.0 - glm::smoothstep(0.75 * kRingAgeMax, kRingAgeMax, age));
            const double mass = 5.6 * (double)e.dustKg + 0.02 * (double)e.nSmall;
            if (mass < 1.0 || ageK <= 0.0)
                return;
            const double ampLin = 0.25 * mass * (double)kesslerDustGain;
            const double amp = ampLin / std::sqrt(1.0 + ampLin / kAmpKnee) * ageK;
            // The rank: the band's surface brightness (light over its arc x width), a hash breaking exact ties.
            const double pri = amp / (2.0 * half * wR + 1.0e6) * (1.0 + 1e-6 * kessler::hash01(e.seed, k, 53));
            into.push_back({pri, age, amp, half, wR, wW, k});
        };
        // (the scan ends at the first event younger than the bands, as the log is in time order to within a step)
        size_t i1R = i0R;
        while (i1R < evEnd && kDustEv.te[i1R - evBase] <= t - kRingAgeMin)
            ++i1R;
        std::vector<std::vector<Band>> bandParts((i1R - i0R) / kDustChunk + 1);
        const size_t nBandParts = kesslerDustChunks(i1R - i0R, [&](size_t c, size_t a, size_t b) {
            for (size_t q = a; q < b; ++q)
                bandOf(i0R + q, bandParts[c]);
            keepBest(bandParts[c], kRingBudget / 2 + 2); // (a band takes at least two of the budget's clumps)
        });
        for (size_t c = 0; c < nBandParts; ++c)
            bands.insert(bands.end(), bandParts[c].begin(), bandParts[c].end());
        if (!bands.empty() && n < kDustMax)
        {
            // (a band takes at least two of the budget's clumps: no later one can be drawn)
            const size_t keep = std::min<size_t>(bands.size(), kRingBudget / 2 + 2);
            std::partial_sort(bands.begin(), bands.begin() + (ptrdiff_t)keep, bands.end(),
                              [](const Band &a, const Band &b) { return a.pri > b.pri; });
            bands.resize(keep);
            // Pieces per band (from its arc), and the budget: the best bands take the ring share, the ones near the
            // cut fade by priority (as the tube's clouds do) so a view change does not pop them.
            auto piecesOf = [&](const Band &b) {
                const double D = kClumpStep * kClump;
                return (int)std::clamp((int)std::ceil(2.0 * b.half / D) + 1, 2, kClumpsMax);
            };
            uint32_t used = 0;
            double priCut = 0.0;
            for (size_t q = 0; q < bands.size(); ++q)
            {
                const int nP = piecesOf(bands[q]);
                if (used + (uint32_t)nP > kRingBudget)
                {
                    priCut = bands[q].pri;
                    break;
                }
                used += (uint32_t)nP;
            }
            used = 0;
            for (size_t q = 0; q < bands.size() && n < kDustMax; ++q)
            {
                const Band &b = bands[q];
                const int nP = piecesOf(b);
                if (used + (uint32_t)nP > kRingBudget || n + (uint32_t)nP > kDustMax)
                    break;
                // The band at the budget's cut fades to nothing by priority, so a band crossing the cut as time runs does
                // not pop (the rank does not depend on the view: camera motion never reorders them).
                const double cutK = priCut <= 0.0 ? 1.0 : glm::smoothstep(priCut, 2.0 * priCut, b.pri);
                if (cutK <= 1e-3)
                    continue;
                // The orbit propagated to now (only the bands that are drawn pay for it).
                const kessler::Event &e = kEvents[b.ev];
                kessler::State s0{{e.pos[0], e.pos[1], e.pos[2]}, {e.vel[0], e.vel[1], e.vel[2]}};
                kessler::Elems el = kessler::elemsFromState(s0);
                if (el.a <= 0.0 || el.e >= 0.99)
                    continue;
                el.M += std::sqrt(kessler::kGM / (el.a * el.a * el.a)) * b.age;
                const kessler::State sc = kessler::stateFromElems(el);
                const double rm = glm::length(sc.r);
                const glm::dvec3 R = sc.r / rm;
                const glm::dvec3 W = glm::normalize(glm::cross(sc.r, sc.v));
                const glm::dvec3 S0 = glm::cross(W, R);
                const double D = 2.0 * b.half / std::max(nP - 1, 1);
                // (2026-11-03) at least 0.8 of the spacing, so a long band is continuous: a wrapped band's 26 clumps sat
                // 1 660 km apart with a 400-km sigma, a string of beads around the orbit, not a ring
                const double sS = toRings ? std::max(std::min(kClump, b.half), std::min(0.8 * D, b.half))
                                          : std::min(kClump, b.half);
                const double light = b.amp * cutK * kRingGain / (double)nP;
                const double arcDeg = 360.0 * std::min(1.0, b.half / (glm::pi<double>() * rm));
                kRingArcDegMax = std::max(kRingArcDegMax, arcDeg);
                kRingArcDegSum += arcDeg;
                kRingWidthKm = std::max(kRingWidthKm, 2.0 * b.wR / 1000.0);
                kRingDbg.push_back({(double)b.ev, b.age, arcDeg, 2.0 * b.wR / 1000.0, (double)nP, b.amp * cutK});
                for (int j = 0; j < nP && n < kDustMax; ++j)
                {
                    const double th = (-b.half + j * D) / rm;
                    const glm::dvec3 Rj = std::cos(th) * R + std::sin(th) * S0;
                    const glm::dvec3 Sj = glm::cross(W, Rj);
                    const glm::dvec3 ctr = rm * Rj;
                    const glm::dvec3 rel = toEnu(ctr - eye);
                    const double rng = std::max(glm::length(rel), 1.0);
                    const double sMin = 2.5 * (double)pixelAngle * rng; // never under ~2.5 full-res pixels
                    const double sR = std::max(b.wR, sMin);
                    const double sW = std::max(b.wW, sMin);
                    const double sSu = std::max(sS, sMin);
                    // The clump's light in the point sources' units: the band's share of the event's light spread over
                    // the clump's volume (the same toSky the tube's point-like pieces use).
                    const double cwD = light * toSky;
                    const glm::dvec3 a = toEnu(Rj), bq = toEnu(Sj), cw = toEnu(W);
                    const double iR = 1.0 / (sR * sR), iS = 1.0 / (sSu * sSu), iW = 1.0 / (sW * sW);
                    auto M = [&](int i, int jj) { return iR * a[i] * a[jj] + iS * bq[i] * bq[jj] + iW * cw[i] * cw[jj]; };
                    GpuDustCloud &d = out[n++];
                    const double rad = 4.0 * std::max({sR, sSu, sW});
                    const double dist = glm::length(rel);
                    d.cone = dist > 1.05 * rad
                                 ? glm::vec4(glm::vec3(rel / dist), (float)std::sqrt(1.0 - (rad / dist) * (rad / dist)))
                                 : glm::vec4(0.0f);
                    d.c = glm::vec4(glm::vec3(rel), (float)cwD);
                    d.ia = glm::vec4((float)M(0, 0), (float)M(1, 1), (float)M(2, 2),
                                     (float)(1.0 / (std::pow(2.0 * glm::pi<double>(), 1.5) * sR * sSu * sW)));
                    d.ib = glm::vec4((float)M(0, 1), (float)M(0, 2), (float)M(1, 2), 0.0f);
                    d.col = glm::vec4(0.96f, 0.92f, 0.86f, 0.0f);
                }
                used += (uint32_t)nP;
            }
            kRingPieces = n - nTube;
        }
    }
    // The rings: every breakup's dust from ~12 h to 30 days old, merged by plane (kesslerDustRings).
    if (kesslerDustRingsOn)
    {
        FPROF_SCOPE("dust.rings");
        kesslerDustRings(out, n, kDustMax, t, toSky, pixelAngle);
    }
}


// ── Re-entry fireballs (round 3) ────────────────────────────────────────────────────────────────
// What a re-entry looks like (observations of Starlink, ATV-1, Hayabusa re-entries; ESA's re-entry campaigns): the
// object glows from ~100 km, brightening as the air thickens; its main breakup comes almost always at 75-80 km, a
// flash and then a train of many orange fragments, "some pieces leading the main body and others trailing it", each
// with its own glowing trail, flickering as they tumble, a few flaring as tanks or batteries burst; light pieces slow
// first and fall behind and below; nothing glows past ~45-50 km. Seen from the ground a pass crosses the sky in
// 20-60 s. Drawn at the second drag brings the object down (its re-entry), under where its orbit puts it then.
//
// The trajectory is in the frame of that point: up U0, along-track A (its horizontal velocity), cross C. Heads are
// point sprites (kessler_fireballs.comp appends them to the visible list: bloom and glare like any satellite), each
// fragment's trail and the main body's fading train emissive Gaussians in the dust list (cloud_march.comp).
namespace
{
constexpr double kFbV0 = 7600.0;      // entry speed (m/s)
constexpr double kFbH0 = 100000.0;    // glow starts (m)
constexpr double kFbHb = 78000.0;     // main breakup (m)
constexpr double kFbDur = 200.0;      // the whole event (s)
double fbBreakupT() { return (-150.0 + std::sqrt(150.0 * 150.0 + 4.0 * 1.5 * (kFbH0 - kFbHb))) / 3.0; } // ~81 s

struct FbFrag
{
    double s, h, lat;   // along-track distance (m), altitude (m), cross-track (m)
    double v;           // speed (m/s)
    double I;           // light relative to the main body at breakup (0 = dark)
    glm::vec3 col;
};

// The main body (k < 0) or fragment k at tau seconds after the glow starts.
// Fragment materials (each fragment hashes one): the temperature colour is tinted by what burns. Steel, soot and
// composites stay orange-red; aluminium burns bright white (AlO bands); copper (wiring, motors) green; titanium and
// magnesium blue-white sparks; sodium yellow-orange; lithium cells flare crimson. matK = the tint's strength.
FbFrag fbFrag(uint64_t seed, int k, int N, double tau, float matK = 0.0f)
{
    FbFrag f{};
    const double tb = fbBreakupT();
    if (k < 0 || tau < tb)
    {
        // Before the breakup: one body, brightening as it descends.
        const double t = std::min(tau, tb);
        f.s = kFbV0 * t - 2.0 * t * t;
        f.h = kFbH0 - 150.0 * t - 1.5 * t * t;
        f.v = kFbV0 - 4.0 * t;
        f.I = std::pow(10.0, -0.4 * 6.0 * (f.h - kFbHb) / (kFbH0 - kFbHb)); // 6 mag fainter at 100 km
        f.col = glm::vec3(1.0f, 0.86f, 0.62f);
        if (tau >= tb && k < 0)
            f.I = 0.0;
        return f;
    }
    const double tp = tau - tb;
    const double s0 = kFbV0 * tb - 2.0 * tb * tb;
    auto H = [&](int c) { return kessler::hash01(seed, (uint64_t)k * 16 + 7, (uint32_t)c); };
    // The remnant (k = 0) keeps its speed longest; light pieces slow within seconds.
    const double T = k == 0 ? 160.0 : 15.0 + 100.0 * H(1) * H(1);
    double dvA = (H(2) - 0.5) * 160.0;
    if (k > 0 && H(3) < 0.12)
        dvA += 150.0 + 200.0 * H(4); // a few lead the main body
    const double dvC = kessler::hashNormal(seed, (uint64_t)k * 16 + 7, 5) * 110.0;
    const double dvU = kessler::hashNormal(seed, (uint64_t)k * 16 + 7, 6) * 35.0;
    f.v = kFbV0 / (1.0 + tp / T);
    f.s = s0 + kFbV0 * T * std::log(1.0 + tp / T) + dvA * tp;
    f.h = kFbHb - 220.0 * tp - 1.5 * tp * tp - 400.0 * tp * (1.0 - f.v / kFbV0) + dvU * tp;
    f.lat = dvC * tp;
    // Its share of the light: the remnant 35%, the rest lognormal.
    // Together the fragments shine about as the body did (more surface, each ablating on its own).
    double w = k == 0 ? 0.35 : 1.0 / std::max(N - 1, 1) * std::exp(0.9 * kessler::hashNormal(seed, (uint64_t)k * 16 + 7, 8)) * 0.67;
    const double vr = f.v / kFbV0;
    const double dens = std::min(std::exp(-(f.h - kFbHb) / 7000.0), 3.0);
    double I = w * vr * vr * dens;
    const double sm1 = std::clamp((f.v - 1800.0) / 1500.0, 0.0, 1.0), sm2 = std::clamp((f.h - 42000.0) / 8000.0, 0.0, 1.0);
    I *= sm1 * sm1 * (3.0 - 2.0 * sm1) * sm2 * sm2 * (3.0 - 2.0 * sm2);
    // Tumbling flicker, and a quarter of them flare once (a tank, a battery).
    I *= 1.0 + 0.35 * std::sin(kessler::kTwoPi * (0.5 + 3.5 * H(9)) * tau + kessler::kTwoPi * H(10));
    if (H(11) < 0.25)
    {
        const double tf = 2.0 + 23.0 * H(12);
        I *= 1.0 + 4.0 * std::exp(-(tp - tf) * (tp - tf) / 0.15);
    }
    // The breakup flash.
    if (k == 0)
        I += 4.0 * std::exp(-tp / 0.5);
    f.I = std::max(I, 0.0);
    // Hot and fast: yellow-white; slowing: orange, then deep red-orange.
    const glm::vec3 hot(1.0f, 0.85f, 0.58f), orange(1.0f, 0.52f, 0.18f), red(1.0f, 0.33f, 0.10f);
    const float tv = (float)std::clamp(vr, 0.0, 1.0);
    f.col = tv > 0.7f ? glm::mix(orange, hot, (tv - 0.7f) / 0.3f) : glm::mix(red, orange, tv / 0.7f);
    if (H(13) < 0.2)
        f.col = glm::mix(f.col, hot, 0.5f);
    if (matK > 0.0f && (k > 0 || N <= 3)) // a big object's remnant (k 0) is the hull: temperature colour
    {
        const double m = H(14);
        glm::vec3 mc = f.col;
        float share = 0.75f;
        if (m < 0.38) // steel, soot, composites: the temperature colour
            share = 0.0f;
        else if (m < 0.63)
            mc = glm::vec3(1.0f, 0.96f, 0.88f); // aluminium
        else if (m < 0.75)
            mc = glm::vec3(0.42f, 1.0f, 0.52f); // copper
        else if (m < 0.83)
            mc = glm::vec3(0.78f, 0.88f, 1.0f); // titanium, magnesium
        else if (m < 0.93)
            mc = glm::vec3(1.0f, 0.74f, 0.28f); // sodium
        else
        {
            // A lithium cell: crimson, strongest while it flares.
            mc = glm::vec3(1.0f, 0.16f, 0.2f);
            const double base = std::max(w * vr * vr * dens, 1e-9);
            share = 0.55f + 0.4f * (float)std::clamp((f.I / base - 1.0) / 2.0, 0.0, 1.0);
        }
        f.col = glm::mix(f.col, mc, share * matK);
    }
    return f;
}
} // namespace

// (2026-10-28, the memory audit) The small-fragment streams, their expanded hours and the re-entry index for times
// more than kIndexKeepS before the shown second: only drawn when time goes back that far, which then replays (they were
// kept for ever: ~0.3 GB of streams by day 170, growing with the cascade).
void SatelliteSim::kesslerPruneOldIndexes()
{
    if (kShownSec == INT32_MIN)
        return;
    constexpr int32_t kIndexKeepS = 30 * 86400;
    const int32_t cut = kShownSec - kIndexKeepS;
    bool erased = false;
    // Streams by the day their window opens: a window is at most ~10 days wide, so a day's streams serve no hour after
    // day + 11 (kesslerSmallReHour reads days dLast - 11 .. dLast).
    const int32_t dayCut = (int32_t)std::floor(cut / 86400.0) - 12;
    for (auto it = kSmallStreams.begin(); it != kSmallStreams.end() && it->first < dayCut;)
    {
        kSmallStreamCount -= std::min(kSmallStreamCount, it->second.size());
        it = kSmallStreams.erase(it);
        erased = true;
    }
    const int32_t hrCut = (int32_t)std::floor(cut / 3600.0);
    // First records born over 30 days before now: a step back that far replays anyway (kHistKeepS is 7 days).
    kFirstBounds.erase(kFirstBounds.begin(), kFirstBounds.lower_bound(cut));
    for (auto it = kSmallReHours.begin(); it != kSmallReHours.end() && it->first < hrCut;)
        it = kSmallReHours.erase(it);
    for (auto it = kReentries.begin(); it != kReentries.end();)
    {
        if (it->first < hrCut)
        {
            it = kReentries.erase(it);
            erased = true;
        }
        else
            ++it;
    }
    if (erased)
        kHistPrunedUntil = std::max(kHistPrunedUntil, cut);
}

void SatelliteSim::kesslerIndexReentry(uint32_t sat, int32_t sec)
{
    if (sec == kessler::kNever)
        return;
    // By hour (floor: a breakup before the CME gives negative seconds).
    kReentries[(int32_t)std::floor(sec / 3600.0)].push_back({sat, sec});
}

// The CPU's SatOrbit for pool slot j (the shown generation).
void SatelliteSim::kesslerSetPoolOrbit(uint32_t j)
{
    (void)j; // (2026-10-29) satOrbits makes a pool slot's entry from kPool[j] when it is read (SatOrbitTable::poolOrbit)
}

// A generation's exact birth time: its event's time (a record keeps only the whole second). kEvents is the worker's own
// log, so the event is in it before the batch's records are published (evSeen: the batch's end). While the log does not
// reach it, the record is treated as born at the END of its second: late, never early.
double SatelliteSim::kesslerBornT(const kessler::PoolRec &r, size_t evSeen) const
{
    if (kEvents.src && r.event != UINT32_MAX && (size_t)r.event < evSeen && (size_t)r.event < kEvents.src->size())
        return kEvents.src->tOf(r.event);
    return (double)r.bornSec + kFuryArriveT + 1.0;
}

// Shows slot j's record: the slot's latest generation born by the continuous time tNow (sec = floor(tNow - epoch)).
// A generation whose own event is still ahead is NOT drawn, even inside its birth second (the GPU's born gate is the
// whole second): the slot stays empty, or keeps the earlier generation, until its time (kesslerShowUnborn).
void SatelliteSim::kesslerShowGen(uint32_t j, int32_t sec, double tNow, size_t evSeen)
{
    auto it = kPoolHist.find(j);
    if (it == kPoolHist.end() || it->second.empty())
    {
        // The slot's first record (kesslerSyncProcess sets kPool[j] directly, no history yet).
        if (j >= kPool.size() || j >= kPoolGen.size() || kPoolGen[j] == UINT32_MAX)
            return;
        const kessler::PoolRec &r = kPool[j];
        if (r.bornSec > sec)
            return; // a later second: the shader's own born gate hides it, and kFirstBounds revisits it then
        if (r.bornSec == sec)
        {
            const double bornT = kesslerBornT(r, evSeen);
            if (bornT > tNow)
            {
                kesslerHideUnborn(j, kPoolGen[j], bornT);
                return;
            }
        }
        kesslerSetShown(j, kPoolGen[j], r);
        return;
    }
    const KGen *pick = nullptr, *unborn = nullptr;
    for (const KGen &g : it->second)
    {
        if (g.rec.bornSec > sec)
            break; // (oldest first: everything later is later still)
        if (g.rec.bornSec < sec)
            pick = &g;
        else
        {
            const double bornT = kesslerBornT(g.rec, evSeen);
            if (bornT <= tNow)
                pick = &g;
            else
                unborn = &g; // (the latest one: history is oldest first)
        }
    }
    if (pick)
        kesslerSetShown(j, pick->gen, pick->rec);
    if (unborn)
    {
        // Its record arrived ahead of its event: switch to it (or, with no earlier generation, unhide the slot) only
        // when its own time comes.
        if (!pick)
            kesslerHideUnborn(j, unborn->gen, kesslerBornT(unborn->rec, evSeen));
        else
            kPoolUnborn.push_back({j, unborn->gen, kesslerBornT(unborn->rec, evSeen)});
    }
}

void SatelliteSim::kesslerSetShown(uint32_t j, uint32_t gen, const kessler::PoolRec &rec)
{
    const bool hidden = j < kPoolHidden.size() && kPoolHidden[j] != 0;
    if (kPoolGen[j] == gen && !hidden)
        return; // already that generation (its death updates kPool[j] in place; nothing to send)
    kPool[j] = rec;
    kPoolGen[j] = gen;
    if (hidden)
        kPoolHidden[j] = 0;
    kesslerSetPoolOrbit(j);
    if (j < kPoolGpu)
        kDirtyPool.push_back(j);
}

// Hides slot j until bornT: the GPU record is sent with a birth that never arrives (gpuRec), so the fragments are not
// evaluated at t < te (they would converge on the impact point).
void SatelliteSim::kesslerHideUnborn(uint32_t j, uint32_t gen, double bornT)
{
    if (j >= kPoolHidden.size())
        kPoolHidden.resize(j + 1, 0);
    if (kPoolGen[j] != gen || kPoolHidden[j])
        return;
    kPoolHidden[j] = 1;
    kPoolUnborn.push_back({j, gen, bornT});
    if (j < kPoolGpu)
        kDirtyPool.push_back(j);
}

// Per frame: a generation whose event time has arrived is shown (kesslerShowGen hid it, or kept the earlier one).
void SatelliteSim::kesslerShowUnborn(double tNow)
{
    if (kPoolUnborn.empty())
        return;
    const int32_t sec = (int32_t)std::clamp(std::floor(tNow - kFuryArriveT), -2147483000.0, 2147483000.0);
    size_t w = 0;
    for (size_t i = 0; i < kPoolUnborn.size(); ++i)
    {
        const KUnborn u = kPoolUnborn[i];
        if (tNow < u.bornT)
        {
            kPoolUnborn[w++] = u;
            continue;
        }
        if (u.slot < kPoolGen.size())
            kesslerShowGen(u.slot, sec, tNow, kEvents.n);
    }
    kPoolUnborn.resize(w);
}

// Slot j's generation that re-enters at decaySec (shown or kept), or null.
const kessler::PoolRec *SatelliteSim::kesslerPoolGenWithDecay(uint32_t j, int32_t decaySec) const
{
    if (j >= kPool.size())
        return nullptr;
    if (kPool[j].decaySec == decaySec)
        return &kPool[j];
    auto it = kPoolHist.find(j);
    if (it != kPoolHist.end())
        for (const KGen &g : it->second)
            if (g.rec.decaySec == decaySec)
                return &g.rec;
    return nullptr;
}

// One re-entry: the trajectory frame (up U0, along-track A), the main body's magnitude at breakup (m0, at 100 km),
// its fragment count and seed, tau seconds into the glow. Heads go to kFireBuf, trails to the dust list (out, n).
// Shared by the Kessler re-entries and the launches' (retirees, upper stages: SatelliteSimLaunches.cpp).
void SatelliteSim::fbDrawReentry(const glm::dvec3 &U0, const glm::dvec3 &A, double m0, int N, uint64_t seed, double tau,
                                 GpuDustCloud *out, uint32_t &n, double toSky, double pixFull, uint8_t tagKind,
                                 uint64_t tagA)
{
    if (!kFireMapped)
        return;
    GpuFireball *fo = reinterpret_cast<GpuFireball *>(static_cast<char *>(kFireMapped) + 16);
    const glm::dvec3 eye = glm::dvec3(obsECI);
    const glm::dvec3 ex(eci2enuX), ey(eci2enuY), ez(eci2enuZ);
    auto toEnu = [&](const glm::dvec3 &v) { return glm::dvec3(glm::dot(v, ex), glm::dot(v, ey), glm::dot(v, ez)); };
    const double R = satphot::kEarthRadiusM;
    const double dayness = glm::clamp(((double)sunDirENU.w + 0.1) / 0.3, 0.0, 1.0);
    const double K = satphot::kFluxToFlare * (double)brightnessScale;
    const glm::dvec3 C = glm::cross(A, U0);
    auto place = [&](const FbFrag &f) {
        const double a = f.s / R;
        return (R + f.h) * (std::cos(a) * U0 + std::sin(a) * A) + f.lat * C;
    };
    const bool broken = tau >= fbBreakupT();
    // The selected / followed object (or the one a selection or Go to waits for) is listed even where it is not drawn
    // (behind the Earth, too faint, in daylight): its stage's selection must not end because nobody sees it burn
    // (2026-10-20). Picking ignores a listing with no flare.
    const bool wanted = tagKind && transientWanted(tagKind, tagA);
    for (int k = broken ? 0 : -1; k < (broken ? N : 0); ++k)
    {
        const FbFrag f = fbFrag(seed, k, N, tau, kesslerFireColor);
        const bool mainBody = tagKind && k == (broken ? 0 : -1);
        if (f.I <= 1e-4 && !(wanted && mainBody))
            continue;
        const glm::dvec3 P = place(f);
        const glm::dvec3 rel = P - eye;
        const double range = glm::length(rel);
        // The Earth in the way?
        const double b = glm::dot(eye, rel / range), c = glm::dot(eye, eye) - R * R;
        const double disc = b * b - c;
        bool hidden = disc > 0.0 && (-b - std::sqrt(disc)) > 0.0 && (-b - std::sqrt(disc)) < range;
        if (hidden && !(wanted && mainBody))
            continue;
        // Magnitude at the eye: + distance, + the air between the eye and the fireball, x daylight. (A
        // 1 / sin(elevation) airmass clamped at 0.03 added 8 magnitudes to every fireball seen from above.)
        const glm::dvec3 dirE = toEnu(rel) / range;
        const double m = m0 - 2.5 * std::log10(f.I) + 5.0 * std::log10(range / 1.0e5) +
                         atmExtinctionMag(eye, rel / range, range, (double)extinctionCoeff);
        if (!hidden && f.I > 1e-4)
            ambUpwellSource(2, dirE * range, range, m); // the music's upwell (SatelliteSimAmbience.cpp)
        double flare = 0.008 * std::pow(10.0, 0.4 * (6.0 - m)) * (1.0 - 0.95 * dayness);
        if ((flare < 2e-4 || f.I <= 1e-4) && !(wanted && mainBody))
            continue;
        if (flare < 2e-4 || f.I <= 1e-4)
            hidden = true; // listed for the selection, not drawn
        if (hidden)
            flare = 0.0;
        if (!hidden && kFireCount < kFireballMax)
            fo[kFireCount++] = {glm::vec4(glm::vec3(dirE), (float)flare), glm::vec4(f.col, (float)range)};
        // The main body (the remnant once broken up) can be picked.
        if (tagKind && k == (broken ? 0 : -1))
        {
            SelTransient st;
            st.key = seed * 0x9E3779B97F4A7C15ull + tagKind;
            st.kind = tagKind;
            st.a = tagA;
            st.tau = tau;
            const glm::dvec3 P1 = place(fbFrag(seed, k, N, std::max(tau - 0.5, 0.0), kesslerFireColor));
            const glm::dvec3 P2 = place(fbFrag(seed, k, N, std::max(tau - 1.0, 0.0), kesslerFireColor));
            st.pos = P;
            st.vel = (P - P1) / 0.5;
            st.acc = (P - 2.0 * P1 + P2) / 0.25;
            if (tau < 1.0)
                st.acc = glm::dvec3(0.0);
            st.dirEnu = glm::vec3(dirE);
            st.flare = (float)flare;
            addSelTransient(st);
        }
        // Its trail: the path over the last 1.5 s (shorter as it slows), an emissive Gaussian along it.
        if (!hidden && n < kFireTrailMax && flare > 5e-3)
        {
            const FbFrag fp = fbFrag(seed, k, N, std::max(tau - 1.5, 0.0), kesslerFireColor);
            const glm::dvec3 Pp = place(fp);
            const glm::dvec3 axis = P - Pp;
            const double L = glm::length(axis);
            if (L > 1.0)
            {
                const glm::dvec3 a = toEnu(axis / L);
                glm::dvec3 b2 = glm::cross(a, glm::dvec3(0, 0, 1));
                b2 = glm::length(b2) > 1e-6 ? glm::normalize(b2) : glm::dvec3(1, 0, 0);
                const glm::dvec3 c2 = glm::cross(a, b2);
                const double sMin = 0.6 * range * 2.0 * pixFull;
                // Centred 0.55 L behind the head with sigma 0.28 L, so it ends AT the head (a Gaussian about the
                // path's midpoint with sigma 0.45 L reached ~0.4 L ahead of it: issue 20261018_205438).
                const double sA = std::max(0.28 * L, sMin), sP = std::max(150.0, sMin);
                const double iA = 1.0 / (sA * sA), iP = 1.0 / (sP * sP);
                auto M = [&](int p, int q) { return iA * a[p] * a[q] + iP * (b2[p] * b2[q] + c2[p] * c2[q]); };
                // Intensity (photometry units) from the flare: flare = K J / r^2.
                const double J = 0.7 * flare * range * range / K;
                GpuDustCloud &d = out[n++];
            d.cone = glm::vec4(0.0f); // no view cone: tested everywhere
                d.c = glm::vec4(glm::vec3(toEnu(P - 0.55 * axis - eye)), (float)(J * toSky));
                d.ia = glm::vec4((float)M(0, 0), (float)M(1, 1), (float)M(2, 2),
                                 (float)(1.0 / (std::pow(2.0 * glm::pi<double>(), 1.5) * sA * sP * sP)));
                d.ib = glm::vec4((float)M(0, 1), (float)M(0, 2), (float)M(1, 2), 0.0f);
                d.col = glm::vec4(glm::mix(f.col, glm::vec3(1.0f, 0.35f, 0.12f), 0.25f), 1.0f); // emissive, the material's tint
                ++kFireTrails;
            }
        }
    }
    // The main body's train: its glowing path, fading over ~10 s and spreading.
    for (int j = 1; j <= 6 && n < kFireTrailMax; ++j)
    {
        const double tj = std::min(tau, fbBreakupT()) - 3.0 * j;
        if (tj <= 0.0)
            break;
        const double age = tau - tj;
        const FbFrag a0 = fbFrag(seed, -1, N, tj), a1 = fbFrag(seed, -1, N, tj + 3.0);
        const glm::dvec3 P0 = place(a0), P1 = place(a1);
        const glm::dvec3 rel = 0.5 * (P0 + P1) - eye;
        const double range = glm::length(rel);
        const double mT = m0 - 2.5 * std::log10(std::max(a0.I, 1e-6)) + 5.0 * std::log10(range / 1.0e5) + 2.5 +
                          atmExtinctionMag(eye, rel / range, range, (double)extinctionCoeff);
        const double flare = 0.008 * std::pow(10.0, 0.4 * (6.0 - mT)) * std::exp(-age / 8.0) * (1.0 - 0.95 * dayness);
        if (flare < 1e-3)
            continue;
        const glm::dvec3 axis = P1 - P0;
        const double L = glm::length(axis);
        const glm::dvec3 a = toEnu(axis / std::max(L, 1.0));
        glm::dvec3 b2 = glm::cross(a, glm::dvec3(0, 0, 1));
        b2 = glm::length(b2) > 1e-6 ? glm::normalize(b2) : glm::dvec3(1, 0, 0);
        const glm::dvec3 c2 = glm::cross(a, b2);
        const double sMin = 0.6 * range * 2.0 * pixFull;
        const double sA = std::max(0.3 * L, sMin), sP = std::max(200.0 + 40.0 * age, sMin);
        const double iA = 1.0 / (sA * sA), iP = 1.0 / (sP * sP);
        auto M = [&](int p, int q) { return iA * a[p] * a[q] + iP * (b2[p] * b2[q] + c2[p] * c2[q]); };
        const double J = flare * range * range / K;
        GpuDustCloud &d = out[n++];
            d.cone = glm::vec4(0.0f); // no view cone: tested everywhere
        d.c = glm::vec4(glm::vec3(toEnu(rel)), (float)(J * toSky));
        d.ia = glm::vec4((float)M(0, 0), (float)M(1, 1), (float)M(2, 2),
                         (float)(1.0 / (std::pow(2.0 * glm::pi<double>(), 1.5) * sA * sP * sP)));
        d.ib = glm::vec4((float)M(0, 1), (float)M(0, 2), (float)M(1, 2), 0.0f);
        d.col = glm::vec4(1.0f, 0.55f, 0.25f, 1.0f);
        ++kFireTrails;
    }
}

void SatelliteSim::kesslerFillFireballs(GpuDustCloud *out, uint32_t &n, double toSky, double pixFull)
{
    FPROF_SCOPE("kesslerFillFireballs");
    kFireCount = 0;
    kFireTrails = 0;
    kReentriesNow = 0;
    if (!kFireMapped)
        return;
    uint32_t *fh = static_cast<uint32_t *>(kFireMapped);
    fh[0] = 0;
    if (!kesslerEnabled || kReentries.empty())
        return;
    const double t = (double)simDayJ2000 * 86400.0 + simSecInDay;
    const int32_t nowSec = (int32_t)std::floor(t - kFuryArriveT); // negative before the CME (a player's breakup)
    if (t < kWorldStart)
        return;
    GpuFireball *fo = reinterpret_cast<GpuFireball *>(static_cast<char *>(kFireMapped) + 16);
    const glm::dvec3 eye = glm::dvec3(obsECI);
    const glm::dvec3 ex(eci2enuX), ey(eci2enuY), ez(eci2enuZ);
    auto toEnu = [&](const glm::dvec3 &v) { return glm::dvec3(glm::dot(v, ex), glm::dot(v, ey), glm::dot(v, ez)); };
    const double R = satphot::kEarthRadiusM;
    const double dayness = glm::clamp(((double)sunDirENU.w + 0.1) / 0.3, 0.0, 1.0);
    const double K = satphot::kFluxToFlare * (double)brightnessScale;
    auto drawReentry = [&](const glm::dvec3 &U0, const glm::dvec3 &A, double m0, int N, uint64_t seed, double tau,
                           uint8_t kind = 6, uint64_t a = 0) {
        fbDrawReentry(U0, A, m0, N, seed, tau, out, n, toSky, pixFull, kind, a);
    };
    std::vector<uint32_t> seen;
    const auto hourOf = [](int64_t sec) { return (int32_t)std::floor((double)sec / 3600.0); };
    for (int32_t hr = hourOf((int64_t)nowSec - (int64_t)kFbDur); hr <= hourOf(nowSec); ++hr)
    {
        auto it = kReentries.find(hr);
        if (it == kReentries.end())
            continue;
        for (const auto &entry : it->second)
        {
            // Still a re-entry (a later collision may have ended it first), and now.
            const uint32_t sat = entry.first;
            int32_t dsec;
            double mass;
            const kessler::PoolRec *pr = nullptr;
            if (sat < activeSatCount)
            {
                if (2ull * sat + 1 >= kRosterWords.size() || sat >= kRosterDecay.size() ||
                    kRosterWords[2ull * sat + 1] != kRosterDecay[sat])
                    continue;
                dsec = kRosterDecay[sat];
                const SatOrbit &o = satOrbits[sat];
                mass = 800.0;
                if (o.typeIdx < satTypes.size())
                    mass = satTypes[o.typeIdx].massKg > 0.0f ? (double)satTypes[o.typeIdx].massKg
                                                             : defaultMassKg(satTypes[o.typeIdx].modelId, satTypes[o.typeIdx].name);
            }
            else
            {
                pr = kesslerPoolGenWithDecay(sat - poolIdx0(), entry.second);
                if (!pr || pr->deathSec != pr->decaySec)
                    continue;
                dsec = pr->decaySec;
                mass = pr->massKg;
            }
            const double tau = t - (kFuryArriveT + (double)dsec);
            if (tau < 0.0 || tau > kFbDur)
                continue;
            if (std::find(seen.begin(), seen.end(), sat) != seen.end())
                continue;
            seen.push_back(sat);
            const SatOrbitElems oe = pr ? kessler::poolOrbitElems(*pr, sat - poolIdx0())
                                       : orbitElemsAt(satOrbits[sat], kFuryArriveT + (double)dsec);
            ++kReentriesNow;
            // Where: under the orbit at the re-entry second.
            const SatOrbitState so = satOrbitStateAt(oe, kFuryArriveT + (double)dsec);
            const glm::dvec3 U0 = glm::normalize(so.posEci);
            if (glm::length(R * U0 - eye) > 3.0e6)
                continue; // well over the horizon
            glm::dvec3 A = so.velEci - glm::dot(so.velEci, U0) * U0;
            A = glm::length(A) > 1.0 ? glm::normalize(A) : glm::dvec3(1.0, 0.0, 0.0);
            // Brightness: the main body at breakup is magnitude m0 at 100 km (-7.5 for a 2.5-t Starmind, -4 for a
            // 100-kg piece: satellite re-entries are reported at -3 to -6 from a few hundred km). Fragments: 3 +
            // sqrt(mass) scaled, up to 80.
            const double m0 = -4.0 - 2.5 * std::log10(std::max(mass, 1.0) / 100.0);
            const int N = (int)std::clamp(3.0 + 40.0 * std::sqrt(std::max(mass, 1.0) / 2500.0), 3.0, 80.0);
            const uint64_t seed = (uint64_t)sat * 0x9E3779B97F4A7C15ull ^ (uint64_t)(uint32_t)dsec;
            drawReentry(U0, A, m0, N, seed, tau, 5, sat);
        }
    }
    // The small fragments (10 cm - 1 m) coming down: meteor-like, 1-3 pieces, magnitude -1.5 for 1 kg at 100 km (a
    // 10-cm, 0.1-kg piece +1). Not past 1 h/s of warp (a fireball lasts a frame there, and each hour costs a scan).
    kSmallReNow = 0;
    kSmallReHourCount = 0;
    if (kesslerSmallReGain > 0.0f && (kTimeScales[timeScaleIdx] <= 3600.0f || timePaused))
    {
        const int32_t hr0 = (int32_t)std::floor((nowSec - kFbDur) / 3600.0), hr1 = (int32_t)std::floor(nowSec / 3600.0);
        for (auto it = kSmallReHours.begin(); it != kSmallReHours.end();)
            it = (it->first < hr0 - 1 || it->first > hr1 + 1) ? kSmallReHours.erase(it) : std::next(it);
        kSmallReHourCount = (uint32_t)kesslerSmallReHour(hr1).size();
        const double secNow = t - kFuryArriveT;
        for (int32_t hr = hr0; hr <= hr1; ++hr)
        {
            const std::vector<KSmallRe> &hv = kesslerSmallReHour(hr);
            auto first = std::lower_bound(hv.begin(), hv.end(), secNow - kFbDur - 1.0,
                                          [](const KSmallRe &x, double v) { return (double)x.sec < v; });
            for (auto itR = first; itR != hv.end() && (double)itR->sec <= secNow; ++itR)
            {
                const KSmallRe &r = *itR;
                const double tau = t - (kFuryArriveT + (double)r.sec);
                if (tau < 0.0 || tau > kFbDur)
                    continue;
                ++kSmallReNow;
                const double cu = std::cos(r.u), su = std::sin(r.u), cO = std::cos(r.raan), sO = std::sin(r.raan);
                const double ci = std::cos(r.incl), si = std::sin(r.incl);
                const glm::dvec3 U0(cu * cO - su * ci * sO, cu * sO + su * ci * cO, su * si);
                if (glm::length(R * U0 - eye) > 3.0e6)
                    continue;
                const glm::dvec3 A(-su * cO - cu * ci * sO, -su * sO + cu * ci * cO, cu * si); // prograde
                const double mass = std::max((double)r.massKg, 1e-3);
                const double m0 = -1.5 - 2.5 * std::log10(mass) - 2.5 * std::log10((double)kesslerSmallReGain);
                const int N = mass > 3.0 ? 3 : mass > 0.5 ? 2 : 1;
                drawReentry(U0, A, m0, N, (uint64_t)r.seed * 0x9E3779B97F4A7C15ull + 0x51ull, tau);
            }
        }
    }
    fh[0] = kFireCount;
}

// The next re-entry after now (within 6 h) whose breakup is in darkness, the heaviest (dead satellites first).
bool SatelliteSim::kesslerNextReentry(uint32_t &satOut, double &tOut, glm::dvec3 &breakupEci, glm::dvec3 &velEci) const
{
    const double t = (double)simDayJ2000 * 86400.0 + simSecInDay;
    const int32_t nowSec = (int32_t)std::floor(t - kFuryArriveT);
    double best = -1.0;
    // Dead satellites (the spectacle) over the next 48 h, else the heaviest piece over the next 6.
    for (int32_t hr = (int32_t)std::floor(nowSec / 3600.0); hr <= (int32_t)std::floor(nowSec / 3600.0) + 48; ++hr)
    {
        if (best >= 1.0e6 && hr > (int32_t)std::floor(nowSec / 3600.0) + 6)
            break;
        auto it = kReentries.find(hr);
        if (it == kReentries.end())
            continue;
        for (const auto &entry : it->second)
        {
            const uint32_t sat = entry.first;
            int32_t dsec;
            double mass;
            const kessler::PoolRec *pr = nullptr;
            if (sat < activeSatCount)
            {
                if (2ull * sat + 1 >= kRosterWords.size() || sat >= kRosterDecay.size() ||
                    kRosterWords[2ull * sat + 1] != kRosterDecay[sat])
                    continue;
                dsec = kRosterDecay[sat];
                mass = 1.0e6; // a satellite beats any piece
            }
            else
            {
                if (hr > std::max(nowSec, 0) / 3600 + 6)
                    continue;
                pr = kesslerPoolGenWithDecay(sat - poolIdx0(), entry.second);
                if (!pr || pr->deathSec != pr->decaySec)
                    continue;
                dsec = pr->decaySec;
                mass = pr->massKg;
            }
            if (dsec <= nowSec + 30)
                continue;
            const double td = kFuryArriveT + (double)dsec;
            const SatOrbitState so = satOrbitStateAt(pr ? kessler::poolOrbitElems(*pr, sat - poolIdx0())
                                                        : orbitElemsAt(satOrbits[sat], td), td);
            const glm::dvec3 U0 = glm::normalize(so.posEci);
            if (glm::dot(U0, sunDirEciAt(td + fbBreakupT())) > -0.14) // sun above -8 deg there
                continue;
            const double score = mass - 1e-3 * (double)(dsec - nowSec); // the heaviest, then the soonest
            if (score > best)
            {
                best = score;
                satOut = sat;
                tOut = td;
                glm::dvec3 A = so.velEci - glm::dot(so.velEci, U0) * U0;
                A = glm::normalize(A);
                const double tb = fbBreakupT();
                const double sb = kFbV0 * tb - 2.0 * tb * tb, a = sb / satphot::kEarthRadiusM;
                breakupEci = (satphot::kEarthRadiusM + kFbHb) * (std::cos(a) * U0 + std::sin(a) * A);
                velEci = A;
            }
        }
    }
    return best >= 0.0;
}

// ── The fireball pass: kessler_fireballs.comp appends the heads to the finished visible list ─────────────────────
void SatelliteSim::kesslerCreateFireballPass(VulkanContext &ctx)
{
    VkDescriptorSetLayoutBinding b[5] = {
        {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {3, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}};
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = 5;
    li.pBindings = b;
    vkCreateDescriptorSetLayout(ctx.device, &li, nullptr, &kFireDescLayout);
    VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 4}, {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1}};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.poolSizeCount = 2;
    pi.pPoolSizes = ps;
    pi.maxSets = 1;
    vkCreateDescriptorPool(ctx.device, &pi, nullptr, &kFireDescPool);
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = kFireDescPool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &kFireDescLayout;
    vkAllocateDescriptorSets(ctx.device, &ai, &kFireDescSet);
    VkDescriptorBufferInfo vis{satVisibleBuf, 0, VK_WHOLE_SIZE}, idx{satVisibleIdxBuf, 0, VK_WHOLE_SIZE},
        lst{satListBuf, 0, VK_WHOLE_SIZE}, pst{pointStyleBuf, 0, VK_WHOLE_SIZE}, fire{kFireBuf, 0, VK_WHOLE_SIZE};
    VkWriteDescriptorSet w[5] = {};
    const VkDescriptorBufferInfo *infos[5] = {&vis, &idx, &lst, &pst, &fire};
    for (uint32_t i = 0; i < 5; ++i)
        w[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, kFireDescSet, i, 0, 1,
                i == 3 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, infos[i], nullptr};
    frameSafeUpdateDescriptorSets(ctx.device, 5, w, 0, nullptr);
    VkPushConstantRange pcr{VK_SHADER_STAGE_COMPUTE_BIT, 0, 16};
    VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pli.setLayoutCount = 1;
    pli.pSetLayouts = &kFireDescLayout;
    pli.pushConstantRangeCount = 1;
    pli.pPushConstantRanges = &pcr;
    vkCreatePipelineLayout(ctx.device, &pli, nullptr, &kFirePipeLayout);
    VkShaderModule mod = ctx.loadShader(phone::active() ? "shaders/kessler_fireballs_phone.comp.spv" : "shaders/kessler_fireballs.comp.spv");
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, mod, "main", nullptr};
    ci.layout = kFirePipeLayout;
    if (vkCreateComputePipelines(ctx.device, ctx.pipelineCache, 1, &ci, nullptr, &kFirePipeline) != VK_SUCCESS)
        throw std::runtime_error("SatelliteSim: failed to create kessler_fireballs pipeline");
    vkDestroyShaderModule(ctx.device, mod, nullptr);
}

void SatelliteSim::kesslerRecordFireballs(VkCommandBuffer cmd, VulkanContext &ctx)
{
    FPROF_SCOPE("kesslerRecordFireballs");
    ctx.mirrorDirty(kFireMapped, 0, 16 + sizeof(GpuFireball) * std::min<uint32_t>(kFireCount, kFireballMax));
    if (kFireCount == 0)
        return;
    if (kFirePipeline == VK_NULL_HANDLE)
        kesslerCreateFireballPass(ctx);
    VkBufferMemoryBarrier cb[2] = {};
    for (int i = 0; i < 2; ++i)
    {
        cb[i].sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
        cb[i].srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;
        cb[i].dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        cb[i].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        cb[i].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        cb[i].size = VK_WHOLE_SIZE;
    }
    cb[0].buffer = satVisibleBuf;
    cb[1].buffer = satListBuf;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 2,
                         cb, 0, nullptr);
    const uint32_t pc[4] = {visibleCapacity(), kFireCount, 0, 0};
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, kFirePipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, kFirePipeLayout, 0, 1, &kFireDescSet, 0, nullptr);
    vkCmdPushConstants(cmd, kFirePipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, 16, pc);
    vkCmdDispatch(cmd, (kFireCount + 63) / 64, 1, 1);
}

void SatelliteSim::kesslerDestroyFireballPass(VkDevice device)
{
    if (kFirePipeline)
        vkDestroyPipeline(device, kFirePipeline, nullptr);
    if (kFirePipeLayout)
        vkDestroyPipelineLayout(device, kFirePipeLayout, nullptr);
    if (kFireDescPool)
        vkDestroyDescriptorPool(device, kFireDescPool, nullptr);
    if (kFireDescLayout)
        vkDestroyDescriptorSetLayout(device, kFireDescLayout, nullptr);
    if (kFireBuf)
    {
        if (ctx_ && kFireMapped)
            ctx_->mirrorForget(kFireMapped);
        vkDestroyBuffer(device, kFireBuf, nullptr);
        vmaFreeMem(device, kFireMem, nullptr);
    }
    kFirePipeline = VK_NULL_HANDLE;
    kFirePipeLayout = VK_NULL_HANDLE;
    kFireDescPool = VK_NULL_HANDLE;
    kFireDescLayout = VK_NULL_HANDLE;
    kFireDescSet = VK_NULL_HANDLE;
    kFireBuf = VK_NULL_HANDLE;
    kFireMapped = nullptr;
}

bool SatelliteSim::kesslerGoToNextReentry(std::string &msg, bool watch)
{
    uint32_t sat = 0;
    double td = 0.0;
    glm::dvec3 B(0.0), A(0.0);
    if (!kesslerEnabled || !kesslerNextReentry(sat, td, B, A))
    {
        msg = "no re-entry over a dark sky soon (satellites: 48 h, pieces: 6 h; the cascade may not be computed that far yet)";
        return false;
    }
    if (followActive)
        stopFollow();
    if (trackActive)
        stopTrack();
    const double tb = td + fbBreakupT();
    const double t0 = watch ? td + 45.0 : tb - 25.0; // (a Watch: mid-glow, the breakup ~35 s on)
    const double days = std::floor(t0 / 86400.0);
    simDayJ2000 = (int64_t)days;
    simSecInDay = t0 - days * 86400.0;
    timePaused = false;
    timeScaleIdx = 0;
    timeDir = 1.0f;
    // The observer: 120 km to the side of the track and 80 km back along it (the train crosses the sky ~30 deg up).
    const double R = satphot::kEarthRadiusM;
    const glm::dvec3 U = glm::normalize(B);
    const glm::dvec3 C = glm::normalize(glm::cross(A, U));
    auto toEcef = [](const glm::dvec3 &v, double t) {
        const double era = earthRotationAngle(t), c = std::cos(era), s = std::sin(era);
        return glm::dvec3(v.x * c + v.y * s, -v.x * s + v.y * c, v.z);
    };
    // (a Watch: the side under the clearer sky)
    double side = 1.0;
    if (watch && cloudCoverAtEcef(toEcef(glm::normalize(U * R - C * 120000.0 - A * 80000.0), t0)) <
                     cloudCoverAtEcef(toEcef(glm::normalize(U * R + C * 120000.0 - A * 80000.0), t0)))
        side = -1.0;
    const glm::dvec3 G = glm::normalize(U * R + C * (side * 120000.0) - A * 80000.0);
    const glm::dvec3 g = toEcef(G, t0);
    setObserverLatLon(glm::degrees(std::asin(glm::clamp(g.z, -1.0, 1.0))), glm::degrees(std::atan2(g.y, g.x)));
    obsHeightOffset = 0.0f; // on the ground (a jump from orbit kept the old height: it looked down from 1000 km)
    // Look at the breakup point (Earth-fixed at the breakup).
    const glm::dvec3 up = glm::normalize(glm::dvec3(obsDir));
    const glm::dvec3 rel = toEcef(B, tb) - up * R;
    glm::dvec3 east = glm::cross(glm::dvec3(0, 0, 1), up);
    east = glm::length(east) > 1e-9 ? glm::normalize(east) : glm::dvec3(1, 0, 0);
    const glm::dvec3 north = glm::cross(up, east);
    const glm::dvec3 rn = glm::normalize(rel);
    aimCameraAzEl((float)glm::degrees(std::atan2(glm::dot(rn, east), glm::dot(rn, north))),
                  (float)glm::degrees(std::asin(glm::clamp(glm::dot(rn, up), -1.0, 1.0))));
    camera.fovYDeg = viewFov(watch ? 35.0f : 80.0f);
    updatePositions(t0);
    char b[200];
    if (watch)
    {
        selectedSatIndex = -1;
        selectedPlanetIndex = -1;
        selTransientKey = 0;
        selWantKind = 5; // its fireball (fbDrawReentry's tag), selected and tracked once listed
        selWantA = sat;
        selWantUntil = tb + 120.0;
        selWantViewer = false;
        selWantTrack = true;
        snprintf(b, sizeof(b), tx(Txt::FmtBurningUpOnReEntryKm), satLabel((int)sat).c_str(), glm::length(rel) / 1000.0);
    }
    else
        snprintf(b, sizeof(b), tx(Txt::FmtReEntersBreakupIn25S), satLabel((int)sat).c_str(),
                 glm::length(rel) / 1000.0);
    msg = b;
    return true;
}

// ── Readouts ────────────────────────────────────────────────────────────────────────────────────
int SatelliteSim::rosterFateAt(uint32_t idx, double t, double *whenT) const
{
    // The deployment era (2026-10-20): not launched yet (4), or retired with its group (5).
    if (idx < activeSatCount && 2ull * idx + 1 < rosterLife.size())
    {
        const int32_t sec = (int32_t)std::clamp(std::floor(t - kFuryArriveT), -2147483000.0, 2147483000.0);
        if (sec < rosterLife[2ull * idx])
        {
            if (whenT)
                *whenT = kFuryArriveT + (double)rosterLife[2ull * idx];
            return 4;
        }
        if (sec >= rosterLife[2ull * idx + 1])
        {
            if (whenT)
                *whenT = kFuryArriveT + (double)rosterLife[2ull * idx + 1];
            return 5;
        }
    }
    if (!kesslerEnabled || idx >= activeSatCount || 2ull * idx + 1 >= kRosterWords.size())
        return 0;
    const int32_t sec = (int32_t)std::clamp(std::floor(t - kFuryArriveT), -2147483000.0, 2147483000.0);
    const int32_t dead = kRosterWords[2ull * idx], end = kRosterWords[2ull * idx + 1];
    if (end != kessler::kNever && sec >= end)
    {
        if (whenT)
            *whenT = kFuryArriveT + (double)end;
        return (idx < kRosterDecay.size() && end == kRosterDecay[idx]) ? 3 : 2;
    }
    if (dead != kessler::kNever && sec >= dead)
    {
        if (whenT)
            *whenT = kFuryArriveT + (double)dead;
        return 1;
    }
    return 0;
}

const char *SatelliteSim::rosterFateName(int fate)
{
    switch (fate)
    {
    case 1: return "dead";
    case 2: return "destroyed";
    case 3: return "re-entered";
    case 4: return "not launched yet";
    case 5: return "retired";
    default: return "working";
    }
}

void SatelliteSim::kesslerDropGoneSelection()
{
    FPROF_SCOPE("kesslerDropGoneSelection");
    // A roster satellite the cascade (or the player) destroyed, or that re-entered, is not there to select: drop it
    // (the selection panel kept its reticle on the orbit it no longer flies: the user's "ghost", issue 20261019_231126).
    // Going back in time before its end does not bring the selection back.
    if (selectedSatIndex < 0 || selectedSatIndex >= (int)activeSatCount)
        return;
    const double t = (double)simDayJ2000 * 86400.0 + simSecInDay;
    if (rosterFateAt((uint32_t)selectedSatIndex, t) >= 2)
        selectedSatIndex = -1;
}

std::string SatelliteSim::satLabel(int idx) const
{
    if (idx < 0 || idx >= (int)satOrbits.size())
        return "?";
    char b[160];
    auto rosterName = [&](uint32_t i) {
        const SatOrbit &o = satOrbits[i];
        const char *member = rosterMemberName(i); // a List member's own name (the GEO belt), a station's
        if (member)
            snprintf(b, sizeof(b), "%s", member);
        else if (o.constIdx < constellations.size())
            snprintf(b, sizeof(b), "%s #%d", constellations[o.constIdx].name.c_str(),
                     (int)i - (int)constellations[o.constIdx].orbitStart);
        else
            snprintf(b, sizeof(b), tx(Txt::FmtSatellite), i);
        return std::string(b);
    };
    if (idx < (int)activeSatCount)
    {
        const double t = (double)simDayJ2000 * 86400.0 + simSecInDay;
        const int32_t sec = (int32_t)std::clamp(std::floor(t - kFuryArriveT), -2147483000.0, 2147483000.0);
        const bool isDead = 2ull * idx + 1 < kRosterWords.size() && sec >= kRosterWords[2ull * idx];
        return rosterName((uint32_t)idx) + (isDead ? " (dead)" : "");
    }
    if (idx < (int)poolIdx0())
        return launchLabel((uint32_t)idx - activeSatCount);
    const uint32_t j = (uint32_t)idx - poolIdx0();
    if (j >= kPool.size())
        return "?";
    const kessler::PoolRec &r = kPool[j];
    snprintf(b, sizeof(b), tx(Txt::FmtDebrisBreakup), j, r.event);
    return b;
}

std::string SatelliteSim::kesslerStatusLine() const
{
    if (!kesslerEnabled || kWorkerDone)
        return {};
    if (kRestartBusy)
        return "Computing the debris cascade: the breakup";
    const double t = (double)simDayJ2000 * 86400.0 + simSecInDay;
    // Only while time is actually held (SatelliteSim.cpp: it may lead the frontier by ~2 s of the warp).
    const double lead = std::clamp(2.0 * (double)kTimeScales[timeScaleIdx], 2.0, 6.0 * 3600.0);
    if (t < kWorldStart || t + 1.0 < kFrontier + lead)
        return {};
    char b[128];
    snprintf(b, sizeof(b), tx(Txt::FmtComputingTheDebrisCascadeDayOf),
             (kFrontier - kFuryArriveT) / 86400.0, kesslerHorizonYears * 365.25);
    return b;
}

const nlohmann::json &SatelliteSim::kesslerStateCached() const
{
    const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    if (kStateCacheWall < 0.0 || now - kStateCacheWall > 0.25)
    {
        kStateCache = kesslerStateJsonImpl(false);
        kStateCacheWall = now;
    }
    kCountsWantedWall = now;
    return kStateCache;
}

nlohmann::json SatelliteSim::kesslerStateJson() const { return kesslerStateJsonImpl(true); }

// (2026-10-28) Memory by structure: harness `kessler mem`. Vectors by capacity, maps with a node estimate (~32-48 B a
// node); read from the main thread while the worker may run (sizes only: a race is harmless here).
nlohmann::json SatelliteSim::kesslerMemJson()
{
    std::vector<std::pair<std::string, double>> v;
    auto vb = [](const auto &x) { return (double)x.capacity() * sizeof(x[0]); };
    if (kWorker)
    {
        KesslerWorker &W = *kWorker;
        W.w.memReport(v);
        v.push_back({"worker.pending", vb(W.pending)});
        v.push_back({"worker.reader", W.reader ? (double)W.reader->bytes() : 0.0});
        v.push_back({"worker.step_events", vb(W.stepEv)});
        double ob = vb(W.outPool) + vb(W.outStreams) + vb(W.outRoster);
        for (const auto &b : W.syncQ)
            ob += vb(b.pool) + vb(b.st) + vb(b.rd);
        v.push_back({"worker.outbox_syncq", ob});
    }
    v.push_back({"mirror.kPool", vb(kPool)});
    v.push_back({"mirror.kPoolGen", vb(kPoolGen)});
    v.push_back({"mirror.roster_words", vb(kRosterWords) + vb(kRosterDecay) + vb(kRosterLaw)});
    {
        double b = (double)kReentries.bucket_count() * 8.0;
        for (const auto &kv : kReentries)
            b += 48.0 + vb(kv.second);
        v.push_back({"mirror.kReentries", b});
    }
    {
        double b = (double)kPoolHist.bucket_count() * 8.0;
        for (const auto &kv : kPoolHist)
            b += 48.0 + vb(kv.second);
        v.push_back({"mirror.kPoolHist", b});
        v.push_back({"mirror.kGenBounds", (double)kGenBounds.size() * 48.0});
    }
    {
        double b = 0.0;
        for (const auto &kv : kSmallStreams)
            b += 64.0 + vb(kv.second);
        v.push_back({"mirror.kSmallStreams", b});
        b = 0.0;
        for (const auto &kv : kSmallReHours)
            b += 64.0 + vb(kv.second);
        v.push_back({"mirror.kSmallReHours", b});
    }
    v.push_back({"mirror.kEvents", 0.0}); // (a view of world.events since 2026-10-28)
    v.push_back({"mirror.dirty", vb(kDirtyRoster) + vb(kDirtyPool) + vb(kUserEvents)});
    v.push_back({"satOrbits.roster_launch", (double)satOrbits.capacity() * sizeof(SatOrbit)});
    v.push_back({"satOrbits.pool_tail", 0.0}); // (made on read since 2026-10-29: SatOrbitTable)
    v.push_back({"cpu_maps", vb(earthElevCpu) + vb(earthNightCpu) + vb(oceanMaskCpu) + vb(earthDayCpu) +
                                 vb(earthCloudsCpu) + vb(dustGridCpu)});
    launchMemReport(v);
    nlohmann::json j;
    double sum = 0.0;
    for (const auto &p : v)
    {
        j["mb"][p.first] = std::round(p.second / (1024.0 * 1024.0) * 10.0) / 10.0;
        sum += p.second;
    }
    j["accounted_mb"] = std::round(sum / (1024.0 * 1024.0));
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    if (K32GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&pmc, sizeof(pmc)))
    {
        j["working_set_mb"] = std::round((double)pmc.WorkingSetSize / (1024.0 * 1024.0));
        j["peak_working_set_mb"] = std::round((double)pmc.PeakWorkingSetSize / (1024.0 * 1024.0));
        j["private_mb"] = std::round((double)pmc.PrivateUsage / (1024.0 * 1024.0));
    }
#endif
    j["frontier_days"] = (kFrontier - kFuryArriveT) / 86400.0;
    j["publish_dropped"] = kWorker ? kWorker->droppedTotal : 0;
    j["hist_slots"] = kPoolHist.size();
    j["hist_pruned_until_days"] = kHistPrunedUntil == INT32_MIN ? -1e9 : kHistPrunedUntil / 86400.0;
    j["world_frontier_days"] = kWorker ? (kWorker->w.frontier - kFuryArriveT) / 86400.0 : 0.0;
    j["events"] = kEvents.size();
    if (kWorker)
    {
        j["events_spilled"] = kWorker->w.events.spillCount();
        j["event_detail_segments"] = kWorker->w.events.detailSegments();
        j["event_detail_dropped_until_days"] = (kWorker->w.events.droppedUntil() - kFuryArriveT) / 86400.0;
    }
    j["pool"] = kPool.size();
    j["snapshots"] = {{"enabled", kesslerSnapshots},
                      {"eligible", kesslerSnapEligible()},
                      {"restores", kSnapRestores},
                      {"last_load_ms", kLastSnapLoadMs},
                      {"last_install_ms", kLastSnapInstallMs},
                      {"written", kWorker ? kWorker->snapsWritten.load() : 0},
                      {"last_build_ms", kWorker ? kWorker->lastSnapMsA.load() : 0.0},
                      {"last_write_mb", kWorker ? kWorker->lastSnapMBA.load() : 0.0},
                      {"archive_streams", kWorker ? kWorker->archCount : 0},
                      {"on_disk", nlohmann::json::array()}};
    if (kHash != 0)
        for (const SnapHead &h : listSnaps(kesslerSnapDir(), kHash))
        {
            std::error_code ec;
            j["snapshots"]["on_disk"].push_back({{"day", (h.frontier - kFuryArriveT) / 86400.0},
                                                {"mb", (double)std::filesystem::file_size(h.path, ec) / (1024.0 * 1024.0)}});
        }
    j["sizeof"] = {{"PoolRec", sizeof(kessler::PoolRec)}, {"Event", sizeof(kessler::Event)}, {"SatOrbit", sizeof(SatOrbit)},
                   {"SmallStream", sizeof(kessler::SmallStream)}, {"KGen", sizeof(KGen)}};
    return j;
}


SAT_SELDOM nlohmann::json SatelliteSim::kesslerStateJsonImpl(bool full) const
{
    nlohmann::json j;
    j["enabled"] = kesslerEnabled;
    j["epoch_j2000"] = kFuryArriveT;
    j["flare_j2000"] = kFuryFlareT;
    const double t = (double)simDayJ2000 * 86400.0 + simSecInDay;
    j["days_since_cme"] = (t - kFuryArriveT) / 86400.0;
    j["frontier_days"] = (kFrontier - kFuryArriveT) / 86400.0;
    j["done"] = kWorkerDone;
    j["events"] = kEvents.size();
    j["user_events"] = kUserEvents.size();
    {
        // (2026-11-18, h01) The staleness check: this world's hash (the cache key), the prebakes shipped next to the exe,
        // whether one is this world's (prebake_matches; null before the first world is built) and how far it reaches,
        // and where the replayed history came from ("prebake", "user" cache, "" = none: computed live).
        char hb[24];
        snprintf(hb, sizeof(hb), "%016llx", (unsigned long long)kHash);
        j["world_hash"] = kHash ? std::string(hb) : std::string();
        j["prebake_shipped"] = kPrebakeShipped;
        j["prebake_matches"] = kPrebakeChecked ? nlohmann::json(kPrebakeMatches) : nlohmann::json();
        j["prebake_days"] = kPrebakeMatches ? (kPrebakeFrontier - kFuryArriveT) / 86400.0 : 0.0;
        j["cache_source"] = kCacheSource;
        j["cache_days"] = kCacheFrontier > kFuryArriveT ? (kCacheFrontier - kFuryArriveT) / 86400.0 : 0.0;
        j["replay_days"] = kReplayUntil > kFuryArriveT ? (kReplayUntil - kFuryArriveT) / 86400.0 : 0.0; // replayed, not computed
    }
    {
        // (2026-10-30) the pair collisions drawn up close this frame (kesslerFillCollisions): the projectile's stand-in
        // before the impact, the flash after it
        nlohmann::json cl = nlohmann::json::array();
        for (const KCollVis &c : kCollVis)
        {
            glm::dvec3 P, V;
            const bool si = kesslerCollStandIn(c, t, P, V);
            const SatOrbitState a = satOrbitStateAt(orbitElemsOf(satOrbits[c.tgt]), t);
            nlohmann::json o;
            o["in_s"] = c.te - t;
            o["target"] = c.tgt;
            o["projectile"] = c.prj;
            o["vrel_mps"] = c.vrel;
            o["vrel_rtn"] = {c.vrelL.x, c.vrelL.y, c.vrelL.z};
            o["mass_kg"] = c.massKg;
            o["target_kg"] = c.mT;
            {
                // (2026-11-04) this collision's pieces the GPU is sent as born now (shown), and those held unborn
                int shown = 0, held = 0;
                for (size_t q = 0; q < kPool.size(); ++q)
                    if (kPool[q].event == c.ev && kPoolGen[q] != UINT32_MAX)
                    {
                        const bool hid = q < kPoolHidden.size() && kPoolHidden[q];
                        const int32_t nowS = (int32_t)std::floor(t - kFuryArriveT);
                        if (hid)
                            ++held;
                        else if (kPool[q].bornSec <= nowS)
                            ++shown;
                    }
                o["pieces_shown"] = shown;
                o["pieces_held_unborn"] = held;
            }
            o["projectile_kg"] = c.mP;
            o["ev"] = c.ev;
            o["grid"] = c.grid;
            o["standin"] = si;
            o["real_projectile"] = c.real; // (two clusters crossing: it is there itself)
            o["chain"] = c.chain;
            o["miss_m"] = c.missM;
            if (!c.grid && c.prj < activeSatCount)
            {
                // Who flies with the projectile, and with the target, at the impact.
                auto flock = [&](uint32_t s) {
                    KClusterInfo ci;
                    nlohmann::json q;
                    if (kesslerClusterInfo(s, c.te - 1.0, ci))
                        q = {{"mates", ci.mates}, {"left", ci.left}, {"away_km", ci.awayM / 1000.0}, {"state", ci.state}, {"working", ci.working}};
                    return q;
                };
                o["projectile_cluster"] = flock(c.prj);
                if (c.tgt < activeSatCount)
                    o["target_cluster"] = flock(c.tgt);
                o["projectile_trim_km"] = kesslerTrimAt(c.prj, c.te) * glm::two_pi<double>() * satOrbits[c.prj].R_sat / 1000.0;
                o["target_trim_km"] = c.tgt < activeSatCount ? kesslerTrimAt(c.tgt, c.te) * glm::two_pi<double>() * satOrbits[c.tgt].R_sat / 1000.0 : 0.0;
            }
            o["standin_to_target_m"] = si ? glm::length(P - a.posEci) : -1.0;
            if (si && ctx_)
            {
                // where it is on screen (px, top-left origin): `select at` there picks it (kind 10 transient)
                const glm::dvec3 ex(eci2enuX), ey(eci2enuY), ez(eci2enuZ), rel = P - glm::dvec3(obsECI);
                const glm::vec3 dirE = glm::normalize(glm::vec3(glm::dot(rel, ex), glm::dot(rel, ey), glm::dot(rel, ez)));
                float sx = 0.0f, sy = 0.0f;
                if (projectSkyDirToScreen(dirE, (float)ctx_->swapExtent.width, (float)ctx_->swapExtent.height, sx, sy))
                    o["standin_screen_px"] = {sx, sy};
            }
            if (ctx_)
            {
                // (2026-11-14) the target now (the impact's place once it is hit) on screen
                const glm::dvec3 ex(eci2enuX), ey(eci2enuY), ez(eci2enuZ), rel = a.posEci - glm::dvec3(obsECI);
                const glm::vec3 dirE = glm::normalize(glm::vec3(glm::dot(rel, ex), glm::dot(rel, ey), glm::dot(rel, ez)));
                float sx = 0.0f, sy = 0.0f;
                if (projectSkyDirToScreen(dirE, (float)ctx_->swapExtent.width, (float)ctx_->swapExtent.height, sx, sy))
                    o["target_screen_px"] = {sx, sy};
            }
            o["target_range_m"] = glm::length(a.posEci - glm::dvec3(obsECI));
            cl.push_back(o);
        }
        j["collisions_near"] = cl;
        if (full)
        {
            // (2026-11-14, issue_20261114_113233) every event of the log within 3000 km of the eye from 120 s ago to 60 s
            // ahead (what happened here, drawn up close or not), and the collisions within 3000 km in the last sim hour
            // by class (pair / grid hit; the eye's place now)
            nlohmann::json en = nlohmann::json::array();
            int pairH = 0, gridH = 0, gridCatH = 0, gridDrawnH = 0, gridMagH[5] = {};
            static constexpr double kGridMagBins[5] = {-4.0, -2.0, 0.0, 1.0, 3.0};
            const glm::dvec3 eye(obsECI);
            const size_t i0 = kEvents.lowerBound(t - 3600.0 - 6.0 * 3600.0,
                                                 [](const kessler::Event &e, double x) { return e.t < x; });
            for (size_t k = i0; k < kEvents.size(); ++k)
            {
                const kessler::Event e = kEvents[k];
                if (e.t > t + 6.0 * 3600.0)
                    break;
                const glm::dvec3 ep(e.pos[0], e.pos[1], e.pos[2]);
                const double d = glm::length(ep - eye);
                if (glm::length(ep) < 1.0 || d > 3.0e6)
                    continue;
                if (e.kind == kessler::EV_COLLISION && e.t <= t && e.t > t - 3600.0)
                {
                    if (e.b == kessler::kSmallRef)
                    {
                        ++gridH;
                        gridCatH += e.catastrophic ? 1 : 0;
                        KCollVis g;
                        if (kesslerCollPair(k, e, g))
                        {
                            const double m = kesslerCollGridMag(g, eye);
                            gridDrawnH += m <= kCollGridMaxMag ? 1 : 0;
                            for (int b = 0; b < 5; ++b)
                                gridMagH[b] += m <= kGridMagBins[b] ? 1 : 0;
                        }
                    }
                    else
                        ++pairH;
                }
                if (e.t < t - 120.0 || e.t > t + 60.0 || en.size() >= 32)
                    continue;
                bool drawn = false;
                for (const KCollVis &c : kCollVis)
                    drawn = drawn || c.ev == k;
                en.push_back({{"ev", k},
                              {"in_s", e.t - t},
                              {"kind", (int)e.kind},
                              {"origin", (int)e.origin},
                              {"catastrophic", (int)e.catastrophic},
                              {"a", e.a},
                              {"b", e.b == kessler::kSmallRef ? std::string("small")
                                                                : (e.b == kessler::kNoRef ? std::string("none")
                                                                                          : std::to_string(e.b))},
                              {"dist_km", d / 1000.0},
                              {"vrel_mps", e.vRel},
                              {"m_proj_kg", e.mProj},
                              {"n_rec", e.nRec},
                              {"drawn_up_close", drawn}});
                KCollVis g;
                if (kesslerCollPair(k, e, g))
                    en.back()["flash_peak_mag"] = kesslerCollGridMag(g, eye);
            }
            j["events_near"] = en;
            j["collisions_3000km_last_hour"] = {{"pair", pairH}, {"grid", gridH}, {"grid_catastrophic", gridCatH}, {"grid_drawn", gridDrawnH},
                                                {"grid_flash_at_or_under_mag_m4_m2_0_1_3",
                                                 {gridMagH[0], gridMagH[1], gridMagH[2], gridMagH[3], gridMagH[4]}}};
        }
        j["collision_flash"] = kCollFlashDbg;
        j["impact_frame"] = kCollImpactDbg > 0.0; // (2026-11-03) this frame shows a collision's impact frame
        nlohmann::json ifr = nlohmann::json::array();
        for (const KImpactFr &f : kCollImpactFr)
            ifr.push_back({{"in_s", f.te - t}, {"frames_shown", f.frames}, {"age_at_cross_s", f.ageAtCross},
                           {"frame_dt_at_cross_s", f.frameDtAtCross}, {"flash_at_cross", f.flashAtCross}});
        j["impact_frames"] = ifr; // the impacts crossed lately: the crossing frame's sim interval and the impact's age in it
        nlohmann::json hl = nlohmann::json::array();
        for (const KRosterHold &h : kRosterHolds)
            hl.push_back({{"sat", h.sat}, {"in_s", h.te - t}, {"dead", h.dead}, {"end", h.end}, {"held_dead", h.heldDead},
                          {"release_in_s", h.tRel - t}});
        j["roster_holds"] = hl; // roster satellites a collision kills, drawn whole until its time (kesslerRosterHold)
        // (2026-11-03) the collision hits sent to the "impact" layer (impactStep), latest last
        nlohmann::json sn = nlohmann::json::array();
        for (const ImpactSound &s : impactSounds_)
            sn.push_back({{"ev", s.ev},         {"age_s", t - s.te},     {"dist_km", s.distKm},   {"energy_j", s.energyJ},
                          {"mass_kg", s.massKg}, {"ground", s.ground},     {"gain", s.gain},        {"bass", s.bass},
                          {"cutoff_hz", s.cutoffHz}, {"reverb", s.reverb}, {"attack_s", s.attackS}, {"decay_s", s.decayS},
                          {"pan", s.pan},       {"thump_hz", s.thumpHz}, {"crack", s.crack},      {"sent", s.sent}});
        j["collision_sounds"] = sn;
        {
            // What a hit would be sent now for each collision listed (its parameters at the current eye)
            nlohmann::json pv = nlohmann::json::array();
            for (const KCollVis &c : kCollVis)
            {
                ImpactSound s;
                const bool aud = impactParams(c, glm::dvec3(obsECI), s);
                pv.push_back({{"ev", c.ev}, {"audible", aud}, {"dist_km", s.distKm}, {"energy_j", s.energyJ},
                              {"ground", s.ground}, {"gain", s.gain}, {"bass", s.bass}, {"cutoff_hz", s.cutoffHz},
                              {"reverb", s.reverb}, {"attack_s", s.attackS}, {"decay_s", s.decayS}, {"crack", s.crack}});
            }
            j["collision_sound_preview"] = pv;
        }
    }
    {
        // (2026-12-29) What the last player breakup's debris hit (World::blastChain): every hit, landed or still to come.
        nlohmann::json bl = nlohmann::json::array();
        if (full && !kUserEvents.empty())
        {
            const double tu = kUserEvents.back().t;
            glm::dvec3 at0(0.0);
            for (size_t k = kEvents.lowerBound(tu - 6.0 * 3600.0, [](const kessler::Event &e, double x) { return e.t < x; });
                 k < kEvents.size() && bl.size() < 128; ++k)
            {
                const kessler::Event e = kEvents[k];
                if (e.t > tu + 6.0 * 3600.0)
                    break;
                if (e.origin == kessler::ORIGIN_USER && e.t == tu)
                    at0 = glm::dvec3(e.pos[0], e.pos[1], e.pos[2]);
                if (e.pad != kessler::kEvBlast || e.t < tu)
                    continue;
                const glm::dvec3 a0 = e.a < activeSatCount ? satOrbitStateAt(orbitElemsAt(satOrbits[e.a], tu), tu).posEci : at0;
                bl.push_back({{"ev", k}, {"sat", e.a}, {"in_s", e.t - t}, {"after_s", e.t - tu}, {"dist_m", glm::length(a0 - at0)},
                              {"vrel_mps", e.vRel}, {"m_proj_kg", e.mProj}, {"pieces", e.nRec}, {"dust_kg", e.dustKg},
                              {"broke_up", e.kind == kessler::EV_EXPLOSION || e.catastrophic},
                              {"disabled", e.a < activeSatCount && 2ull * e.a < kRosterWords.size() && kRosterWords[2ull * e.a] != kessler::kNever}});
            }
        }
        j["blast_hits"] = bl;
    }
    if (full && !kRosterLaw.empty())
    {
        // (2026-12-30) The clusters now (kesslerClusterInfo's states), and what the engine has done to them so far.
        size_t n[4] = {0, 0, 0, 0}, adrift = 0, dead = 0;
        for (const ConstellationConfig &cc : constellations)
        {
            const uint32_t C = (uint32_t)std::clamp(cc.clusterSize, 1, 255);
            if (C < 2 || cc.orbitStart >= activeSatCount || !satOrbits[cc.orbitStart].formation)
                continue;
            for (uint32_t i0 = cc.orbitStart; i0 + C <= cc.orbitStart + cc.orbitCount && i0 + C <= activeSatCount; i0 += C)
            {
                int working = 0, there = 0;
                for (uint32_t i = i0; i < i0 + C; ++i)
                {
                    const int fate = rosterFateAt(i, t);
                    there += fate < 4;
                    working += fate == 0;
                    if (fate == 1)
                    {
                        ++dead;
                        adrift += std::abs(kesslerSlotOffM(i, t)) > kClusterReachM;
                    }
                }
                if (there > 0)
                    ++n[working == 0 ? 3 : 2 * working <= there ? 2 : working < there ? 1 : 0];
            }
        }
        j["clusters"] = {{"whole", n[0]}, {"damaged", n[1]}, {"dissolving", n[2]}, {"gone", n[3]},
                         {"dead_members", dead}, {"dead_adrift", adrift}};
        if (kWorker)
        {
            const kessler::World::ClusterStats &c = kWorker->w.clusterStats; // (this session's: a replay counts again)
            j["clusters"]["engine"] = {{"cascades", c.cascades}, {"disabled", c.disabled}, {"broken_up", c.shattered},
                                       {"crossings", c.crossings}, {"further_pairs", c.extraPairs}, {"contacts", c.contacts},
                                       {"closed_ranks", c.closed}, {"spread", c.spread}, {"ms", c.ms}};
        }
        j["clusters"]["moved_for_a_crossing"] = kTrimKnots.size();
        KClusterInfo ci;
        if (selectedSatIndex >= 0 && kesslerClusterInfo((uint32_t)selectedSatIndex, t, ci))
            j["clusters"]["selected"] = {{"state", ci.state}, {"size", ci.size}, {"working", ci.working}, {"dead_with_it", ci.deadWith},
                                         {"adrift", ci.adrift}, {"gone", ci.gone}, {"mates", ci.mates}, {"left", ci.left},
                                         {"left_days_ago", ci.left ? (t - ci.leftT) / 86400.0 : 0.0}, {"away_km", ci.awayM / 1000.0},
                                         {"lines", {std::string(selClusterLine[0]), std::string(selClusterLine[1])}}};
    }
    j["world_start_days"] = (kWorldStart - kFuryArriveT) / 86400.0;
    j["last_breakup_ms"] = kLastBreakupMs;
    j["last_breakup_in_place"] = kLastBreakupFast;
    j["restart_building"] = kRestartBusy; // (2026-10-21) a breakup's world building on its own thread (time holds)
    j["restart_queued"] = (int)kRestartQueue.size(); // (2026-10-21c) breakups waiting for that world
    j["time_held"] = !kesslerStatusLine().empty();
    j["records"] = kPool.size();
    j["records_gpu"] = kPoolGpu;
    j["pool_capacity_gpu"] = kPoolCap;
    j["grow_holds"] = kGrowHolds; // frames whose sync waited for the next pool buffers (sim time held)
    j["capacity"] = kPoolCap;
    j["hash"] = cacheName(kHash);
    j["dust_clouds_drawn"] = kDustCount;
    // The scattering dust Gaussians drawn this frame (2026-10-20): how many, their summed light (sky units) and the
    // spread of their sizes and distances, to check a breakup's cloud without a picture.
    if (kDustMapped && kDustCount > 0)
    {
        const GpuDustCloud *dc = reinterpret_cast<const GpuDustCloud *>(static_cast<const char *>(kDustMapped) + 16);
        int nd = 0;
        double ampSum = 0.0, dMin = 1e30, dMax = 0.0, sMin = 1e30, sMax = 0.0;
        for (uint32_t i = 0; i < kDustCount; ++i)
        {
            if (dc[i].col.w != 0.0f)
                continue;
            ++nd;
            ampSum += dc[i].c.w;
            const double d = glm::length(glm::vec3(dc[i].c));
            dMin = std::min(dMin, d);
            dMax = std::max(dMax, d);
            // ia.w = 1 / ((2 pi)^1.5 sR sS sW): the geometric-mean sigma
            const double prod = 1.0 / (std::pow(2.0 * glm::pi<double>(), 1.5) * std::max((double)dc[i].ia.w, 1e-300));
            const double sg = std::cbrt(prod);
            sMin = std::min(sMin, sg);
            sMax = std::max(sMax, sg);
        }
        if (nd > 0)
            j["dust"] = {{"gaussians", nd}, {"light_sum", ampSum}, {"range_km", {dMin / 1000.0, dMax / 1000.0}},
                         {"sigma_km_geomean", {sMin / 1000.0, sMax / 1000.0}}};
        if (nd > 0 && !kDustDbg.empty())
        {
            nlohmann::json cl = nlohmann::json::array();
            for (size_t q = 0; q < kDustDbg.size() && q < 24; ++q)
            {
                const auto &a = kDustDbg[q];
                cl.push_back({{"ev", (uint64_t)a[0]}, {"kind", (int)a[1]}, {"dust_kg", a[2]}, {"n_small", a[3]},
                              {"age_s", a[4]}, {"eff_size_km", a[5]}, {"amp", a[6]}, {"cut", a[7]},
                              {"jet_share", a[8]}, {"axis_ratio_major_mid", a[9]}, {"axis_ratio_major_minor", a[10]},
                              {"major_vs_vrel_deg", a[11]}});
            }
            j["dust"]["clouds"] = cl;
            j["dust"]["clouds_drawn"] = kDustDbg.size();
        }
        // The dispersed bands (2026-10-31, issue_20261030_175418): their clumps, the widest band's arc (360 = a full
        // ring) and width, every drawn band's arc summed, and each band (event, age, arc, width, clumps, light).
        if (kRingPieces > 0)
        {
            j["dust"]["rings"] = {{"pieces", kRingPieces},
                                  {"arc_deg_max", kRingArcDegMax},
                                  {"arc_deg_sum", kRingArcDegSum},
                                  {"width_km_max", kRingWidthKm}};
            nlohmann::json rb = nlohmann::json::array();
            for (size_t q = 0; q < kRingDbg.size() && q < 12; ++q)
            {
                const auto &a = kRingDbg[q];
                rb.push_back({{"ev", (uint64_t)a[0]}, {"age_s", a[1]}, {"arc_deg", a[2]}, {"width_km", a[3]},
                              {"pieces", a[4]}, {"amp", a[5]}});
            }
            j["dust"]["rings"]["bands"] = rb;
        }
    }
    // The dust RINGS (2026-11-03, issue_20261030_175418 round 2; kesslerDustRings): plane bins live, drawn, their
    // clumps and light, the CPU ms this frame, the cache's work, and each drawn ring.
    {
        nlohmann::json sh = {{"bins", kShellBins},
                             {"drawn", kShellDrawn},
                             {"pieces", kShellPieces},
                             {"light", kShellLight},
                             {"cpu_ms", kShellMs},
                             {"cache_bins", kDustRings.tot.size()},
                             {"cache_ramp_hours", kDustRings.ramp.size()},
                             {"cache_hours", kDustRings.hHi - kDustRings.hLo + 1},
                             {"hours_scanned", kDustRings.hoursScanned},
                             {"events_scanned", kDustRings.eventsScanned},
                             {"rebuilds", kDustRings.rebuilds},
                             {"ranks", kDustRings.ranks},
                             {"ring_gain", kesslerDustRingGain},
                             {"cache_bytes", kDustRings.tot.size() * (sizeof(DustRingAcc) + 32)}};
        nlohmann::json rr = nlohmann::json::array();
        for (const auto &a : kShellDbg)
            rr.push_back({{"a_km", a[0]}, {"incl_deg", a[1]}, {"light", a[2]}, {"sigma_radial_km", a[3]},
                          {"sigma_cross_km", a[4]}, {"clumps", a[5]}, {"mean_age_d", a[6]}, {"events", a[7]},
                          {"cut", a[8]}, {"pri", a[9]}});
        sh["rings"] = rr;
        sh["top_normal_eci"] = {gShellTopN.x, gShellTopN.y, gShellTopN.z};
        j["dust"]["shells"] = sh;
    }
    j["reentries_now"] = kReentriesNow;
    j["small_reentries"] = {{"now", kSmallReNow}, {"this_hour", kSmallReHourCount}, {"streams", kSmallStreamCount},
                            {"gain", kesslerSmallReGain}};
    {
        // This hour's fragment masses (median, 90th percentile, kg).
        const int32_t hrNow = (int32_t)std::floor(((double)simDayJ2000 * 86400.0 + simSecInDay - kFuryArriveT) / 3600.0);
        auto it = kSmallReHours.find(hrNow);
        if (it != kSmallReHours.end() && !it->second.empty())
        {
            std::vector<float> m;
            m.reserve(it->second.size());
            for (const KSmallRe &r : it->second)
                m.push_back(r.massKg);
            std::sort(m.begin(), m.end());
            j["small_reentries"]["mass_p50_kg"] = m[m.size() / 2];
            j["small_reentries"]["mass_p90_kg"] = m[m.size() * 9 / 10];
        }
    }
    {
        // Diagnostics: re-entries due in the next 24 h (roster / pieces), and how long the pieces live.
        const int32_t s0 = (int32_t)std::floor((double)simDayJ2000 * 86400.0 + simSecInDay - kFuryArriveT);
        size_t nr = 0, np = 0;
        for (int32_t hr = std::max(s0, 0) / 3600; hr < std::max(s0, 0) / 3600 + 24; ++hr)
        {
            auto it = kReentries.find(hr);
            if (it == kReentries.end())
                continue;
            for (const auto &entry : it->second)
                (entry.first < activeSatCount ? nr : np)++;
        }
        j["reentries_next_24h"] = {{"satellites", nr}, {"pieces", np}};
    }
    if (full)
    {
        size_t lt[5] = {0, 0, 0, 0, 0}; // < 1 d, < 10 d, < 100 d, < 1000 d, longer
        double hpSum = 0.0;
        size_t hpN = 0;
        for (const kessler::PoolRec &r : kPool)
        {
            const double life = r.decaySec == kessler::kNever ? 1e12 : (double)(r.decaySec - r.bornSec);
            lt[life < 86400.0 ? 0 : life < 864000.0 ? 1 : life < 8640000.0 ? 2 : life < 86400000.0 ? 3 : 4]++;
            if (life < 864000.0)
            {
                hpSum += r.a * (1.0 - r.e) - satphot::kEarthRadiusM;
                ++hpN;
            }
        }
        j["piece_lifetimes"] = {{"lt_1d", lt[0]}, {"lt_10d", lt[1]}, {"lt_100d", lt[2]}, {"lt_1000d", lt[3]}, {"longer", lt[4]},
                                {"short_mean_perigee_km", hpN ? hpSum / hpN / 1000.0 : 0.0}};
    }
    j["fireball_heads"] = kFireCount;
    j["fireball_trails"] = kFireTrails;
    if (kFireMapped && kFireCount > 0)
    {
        // The brightest heads now: azimuth / elevation (deg), magnitude, range (km).
        const GpuFireball *fo = reinterpret_cast<const GpuFireball *>(static_cast<const char *>(kFireMapped) + 16);
        std::vector<uint32_t> ord(kFireCount);
        for (uint32_t i = 0; i < kFireCount; ++i)
            ord[i] = i;
        std::sort(ord.begin(), ord.end(), [&](uint32_t a, uint32_t b) { return fo[a].dirFlare.w > fo[b].dirFlare.w; });
        nlohmann::json arr = nlohmann::json::array();
        for (uint32_t q = 0; q < std::min<uint32_t>(kFireCount, 8); ++q)
        {
            const GpuFireball &f = fo[ord[q]];
            arr.push_back({std::round(glm::degrees(std::atan2(f.dirFlare.x, f.dirFlare.y)) * 10.0) / 10.0,
                           std::round(glm::degrees(std::asin(std::clamp(f.dirFlare.z, -1.0f, 1.0f))) * 10.0) / 10.0,
                           std::round((6.0 - 2.5 * std::log10(std::max(f.dirFlare.w, 1e-9f) / 0.008f)) * 10.0) / 10.0,
                           std::round(f.colRange.w / 100.0) / 10.0});
        }
        j["fireballs_az_el_mag_km"] = arr;
    }
    j["dust_gain"] = kesslerDustGain;
    // Counts at the current time: exact (one walk of everything), or the settings tab's from the walk spread over
    // frames.
    KCountsWalk w;
    if (full)
    {
        w.t = t;
        w.sec = (int32_t)std::clamp(std::floor(t - kFuryArriveT), -2147483000.0, 2147483000.0);
        kesslerCountsWalk(w, SIZE_MAX / 8);
    }
    const nlohmann::json c = kesslerCountsJson(full ? w.acc : kCountsLive);
    j["pieces_by_class"] = c["pieces_by_class"];
    j["now"] = c["now"];
    return j;
}

bool SatelliteSim::kesslerCountsWalk(KCountsWalk &w, size_t budget) const
{
    if (kTypeClass.size() != satTypes.size())
    {
        kTypeClass.assign(satTypes.size(), (int8_t)-1);
        for (int kk = 0; kk < 3; ++kk)
            for (int cc = 0; cc < 3; ++cc)
                if (kDebrisKit[kk][cc] >= 0 && (size_t)kDebrisKit[kk][cc] < kTypeClass.size())
                    kTypeClass[(size_t)kDebrisKit[kk][cc]] = (int8_t)cc;
    }
    KCounts &a = w.acc;
    const int32_t sec = w.sec;
    // The tracker's altitude x inclination cell of an orbit (altitude in m, inclination in radians; -1 outside).
    auto trCell = [](double altM, double incl) -> int {
        const int ia = (int)std::floor((altM - 150000.0) / 50000.0);
        if (ia < 0 || ia >= KCounts::kAlt)
            return -1;
        double id = std::abs(glm::degrees(incl));
        if (id > 90.0)
            id = 180.0 - id;
        const int ii = std::clamp((int)(id / 5.0), 0, KCounts::kInc - 1);
        return ia * KCounts::kInc + ii;
    };
    for (const size_t end = std::min(kPool.size(), w.pool + budget); w.pool < end; ++w.pool)
    {
        const kessler::PoolRec &r = kPool[w.pool];
        if (sec >= r.bornSec && sec < r.deathSec)
        {
            ++a.frag;
            a.fragReal += (size_t)std::llround(r.weight);
            if (r.type < kTypeClass.size() && kTypeClass[r.type] >= 0)
                ++a.byClass[kTypeClass[r.type]];
            const int c = trCell(r.a - satphot::kEarthRadiusM, r.incl);
            if (c >= 0)
                a.deb[c] += r.weight;
        }
    }
    const size_t nRoster = kRosterWords.size() / 2;
    for (const size_t end = std::min(nRoster, w.roster + budget); w.roster < end; ++w.roster)
    {
        const size_t i = w.roster;
        // (the deployment era: not launched yet, or retired with its group, is not there)
        if (2 * i + 1 < rosterLife.size() && (sec < rosterLife[2 * i] || sec >= rosterLife[2 * i + 1]))
            continue;
        const int c = i < satOrbits.size() ? trCell(satOrbits[i].altM, satOrbits[i].incl) : -1;
        if (sec >= kRosterWords[2 * i + 1])
        {
            ++a.rosterGone;
            if (i < kRosterDecay.size() && kRosterWords[2 * i + 1] == kRosterDecay[i])
                ++a.reentered;
        }
        else if (sec >= kRosterWords[2 * i])
        {
            ++a.dead;
            if (c >= 0)
                a.deb[c] += 1.0f;
        }
        else
        {
            ++a.working;
            if (c >= 0)
                a.work[c] += 1.0f;
        }
    }
    for (const size_t end = std::min(kEvents.size(), w.ev + 4 * budget); w.ev < end; ++w.ev)
    {
        // (2026-10-29) From the event's compact core: no rebuild unless its time is needed (the log's cores, Kessler.h).
        const kessler::EventLog::Core &ec = kEvents.core(w.ev);
        const bool spilled = (ec.fl & kessler::EventLog::kSpill) != 0;
        const kessler::Event *full = spilled ? &kEvents.src->spill(w.ev) : nullptr;
        double et = spilled ? full->t : kEvents.tUpper(w.ev) + 1e-3; // (a compact one's step end until its time is needed)
        bool etExact = spilled;
        if (et > w.t && !etExact)
        {
            et = kEvents.tOf(w.ev);
            etExact = true;
        }
        if (et > w.t)
            continue;
        const uint8_t eKind = (uint8_t)(ec.kc & 7u), eOrigin = (uint8_t)((ec.kc >> 3) & 3u), eCat = (uint8_t)((ec.kc >> 5) & 1u);
        float eNSmall;
        std::memcpy(&eNSmall, &ec.nSmall, 4);
        a.smallMade += eNSmall;
        if (eOrigin == kessler::ORIGIN_USER)
            ++a.user;
        switch (eKind)
        {
        case kessler::EV_KILL: ++a.kills; break;
        case kessler::EV_BUMP: ++a.bumps; break;
        case kessler::EV_COLLISION: ++a.col; a.cat += eCat; break;
        case kessler::EV_EXPLOSION:
        case kessler::EV_ASAT: ++a.explosions; break;
        default: break;
        }
        if (!spilled)
        {
            // Not spilled: an engine collision, never significant (Kessler.h EventLog). Its day: from its step when the
            // step lies within one day, else from its time.
            const double sLo = kEvents.src->tLower(w.ev);
            double dLo = std::floor((sLo - kFuryArriveT) / 86400.0), dHi = std::floor((kEvents.tUpper(w.ev) + 1e-3 - kFuryArriveT) / 86400.0);
            if (dLo != dHi || dLo < 0.0)
            {
                if (!etExact)
                    et = kEvents.tOf(w.ev);
                dLo = std::floor((et - kFuryArriveT) / 86400.0);
            }
            const size_t d = (size_t)std::max(0.0, dLo);
            if (d < 200000)
            {
                if (a.colDay.size() <= d)
                {
                    a.colDay.resize(d + 1, 0u);
                    a.catDay.resize(d + 1, 0u);
                }
                ++a.colDay[d];
                a.catDay[d] += eCat;
            }
            continue;
        }
        const kessler::Event &e = *full;
        if (e.kind == kessler::EV_COLLISION)
        {
            // Collisions per day since the CME (before it: day 0).
            const size_t d = (size_t)std::max(0.0, std::floor((e.t - kFuryArriveT) / 86400.0));
            if (d < 200000)
            {
                if (a.colDay.size() <= d)
                {
                    a.colDay.resize(d + 1, 0u);
                    a.catDay.resize(d + 1, 0u);
                }
                ++a.colDay[d];
                a.catDay[d] += e.catastrophic;
            }
        }
        // The latest significant breakups (catastrophic collisions, explosions, ASAT strikes, the player's): the 8
        // latest by time (the log is in index order, not quite time order).
        // (a catastrophic collision with a 10-cm fragment is every other event late in the cascade: "significant"
        // is two tracked objects meeting)
        const bool sig = (e.kind == kessler::EV_COLLISION && e.catastrophic && e.b != kessler::kSmallRef) ||
                         e.kind == kessler::EV_EXPLOSION ||
                         e.kind == kessler::EV_ASAT ||
                         (e.origin == kessler::ORIGIN_USER && e.kind != kessler::EV_KILL && e.pad != kessler::kEvBlast);
        // (a neighbour a player breakup's debris hit is not a breakup of its own, unless it broke up)
        if (sig && (e.pos[0] != 0.0f || e.pos[1] != 0.0f || e.pos[2] != 0.0f))
        {
            int k = a.nRecent;
            if (k == 8 && e.t <= a.recentT[7])
                k = -1;
            if (k >= 0)
            {
                if (k == 8)
                    k = 7;
                else
                    ++a.nRecent;
                while (k > 0 && a.recentT[k - 1] < e.t)
                {
                    a.recentT[k] = a.recentT[k - 1];
                    a.recent[k] = a.recent[k - 1];
                    --k;
                }
                a.recentT[k] = e.t;
                a.recent[k] = (uint32_t)w.ev;
            }
        }
    }
    return w.pool >= kPool.size() && w.roster >= nRoster && w.ev >= kEvents.size();
}

nlohmann::json SatelliteSim::kesslerCountsJson(const KCounts &c) const
{
    nlohmann::json j;
    j["pieces_by_class"] = {{"S", c.byClass[0]}, {"M", c.byClass[1]}, {"L", c.byClass[2]}};
    j["now"] = {{"dead_satellites", c.dead},  {"fragments", c.frag},     {"fragments_real", c.fragReal},
                {"roster_gone", c.rosterGone}, {"storm_kills", c.kills}, {"bumps", c.bumps},
                {"collisions", c.col},        {"catastrophic", c.cat},   {"user_events", c.user},
                {"kp", spaceWeather_.kp},     {"small_fragments_made", (double)std::llround(c.smallMade)}};
    return j;
}

// Per frame, only while the settings tab reads the counts (kCountsWantedWall): one slice of the walk. A pass counts
// at the second it started (a second or so stale at 1x).
void SatelliteSim::kesslerCountsTick()
{
    FPROF_SCOPE("kesslerCountsTick");
    const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    if (kCountsWantedWall < 0.0 || now - kCountsWantedWall > 1.0)
        return;
    KCountsWalk &w = kCountsWalkState;
    if (!w.active)
    {
        w = KCountsWalk{};
        w.t = (double)simDayJ2000 * 86400.0 + simSecInDay;
        w.sec = (int32_t)std::clamp(std::floor(w.t - kFuryArriveT), -2147483000.0, 2147483000.0);
        w.active = true;
    }
    if (kesslerCountsWalk(w, 150000))
    {
        kCountsLive = w.acc;
        kCountsLiveValid = true;
        ++kCountsLiveGen;
        w.active = false;
        kStateCacheWall = -1.0; // publish with the next read
    }
}

// ── UI ──────────────────────────────────────────────────────────────────────────────────────────
// The banner while sim time is held at the simulated frontier (top centre, under the HUD's notices).
void SatelliteSim::buildKesslerBanner(UIRenderer &ui)
{
    (void)ui;
    const std::string s = kesslerStatusLine();
    if (s.empty())
        return;
    snprintf(kBannerBuf, sizeof(kBannerBuf), "%s", s.c_str());
    Clay_String str{false, (int32_t)strlen(kBannerBuf), kBannerBuf};
    const float maxW = phone::active() ? (float)ctx_->swapExtent.width / UIRenderer::layoutScale() - 24.0f : 0.0f; // (0: any)
    CLAY(CLAY_ID("KesslerBanner"), {.layout = {.sizing = {CLAY_SIZING_FIT(0, maxW), CLAY_SIZING_FIT(0)},
                                               .padding = {14, 14, 8, 8},
                                               .childAlignment = {.x = CLAY_ALIGN_X_CENTER}},
                                    .backgroundColor = Pal::toastInfo,
                                    .cornerRadius = CLAY_CORNER_RADIUS(6),
                                    .floating = {.offset = {0, 60 + phoneTopInset()},
                                                 .zIndex = 24,
                                                 .attachPoints = {.element = CLAY_ATTACH_POINT_CENTER_TOP,
                                                                  .parent = CLAY_ATTACH_POINT_CENTER_TOP},
                                                 .pointerCaptureMode = CLAY_POINTER_CAPTURE_MODE_PASSTHROUGH,
                                                 .attachTo = CLAY_ATTACH_TO_ROOT}})
    {
        CLAY_TEXT(str, CLAY_TEXT_CONFIG({.textColor = Pal::textBright, .fontSize = fs(13)}));
    }
}

// Settings > Constellations: the scenario, its tunables (a change re-simulates from the storm) and what
// it has done by the current sim time.
void SatelliteSim::buildKesslerSettingsSection(const UIInput &inp, UIRenderer &ui)
{
    uiSection("LdSec", 1, tx(Txt::SecTheSunsFury));
    bool on = kesslerEnabled;
    if (uiToggleRow(inp, ui, "KesslerOn", 0, tx(Txt::LblScenarioAStormOn204105), on,
                    tx(Txt::TipACarringtonClassSolarStormArrives)))
    {
        kesslerEnabled = on;
        spaceWeatherSetScriptedStorm(kesslerEnabled, kFuryArriveT, kFuryPeakKp);
        if (ctx_)
            kesslerRestart(*ctx_, kUserEvents, -1.0);
    }
    static const char *kRate[] = {"x0.1", "x1", "x10", "x100"};
    static const float kRateV[] = {0.1f, 1.0f, 10.0f, 100.0f};
    int rateSel = 1;
    for (int i = 0; i < 4; ++i)
        if (std::abs(kesslerRateMult - kRateV[i]) < 1e-3f * kRateV[i])
            rateSel = i;
    const int r = uiChoiceRow(inp, ui, "KesslerRate", 0, tx(Txt::LblCollisionRate), kRate, 4, rateSel,
                              tx(Txt::TipX1IsPhysicalTheCubeMethod));
    static const char *kAvoid[] = {"0%", "50%", "90%", "99%"};
    static const float kAvoidV[] = {0.0f, 0.5f, 0.9f, 0.99f};
    int avoidSel = 2;
    for (int i = 0; i < 4; ++i)
        if (std::abs(kesslerAvoidance - kAvoidV[i]) < 1e-3f)
            avoidSel = i;
    const int a = uiChoiceRow(inp, ui, "KesslerAvoid", 0, tx(Txt::LblCollisionAvoidance), kAvoid, 4, avoidSel,
                              tx(Txt::TipTheShareOfEncountersBetweenA));
    static const char *kYears[] = {"5 y", "20 y", "50 y"};
    static const float kYearsV[] = {5.0f, 20.0f, 50.0f};
    int ySel = 1;
    for (int i = 0; i < 3; ++i)
        if (std::abs(kesslerHorizonYears - kYearsV[i]) < 0.01f)
            ySel = i;
    const int y = uiChoiceRow(inp, ui, "KesslerYears", 0, tx(Txt::LblSimulateUpTo), kYears, 3, ySel,
                              tx(Txt::TipHowFarAfterTheStormThe));
    if ((r >= 0 && r != rateSel) || (a >= 0 && a != avoidSel) || (y >= 0 && y != ySel))
    {
        if (r >= 0)
            kesslerRateMult = kRateV[r];
        if (a >= 0)
            kesslerAvoidance = kAvoidV[a];
        if (y >= 0)
            kesslerHorizonYears = kYearsV[y];
        if (ctx_)
            kesslerRestart(*ctx_, kUserEvents, -1.0);
    }
    if (kesslerEnabled && uiButton(inp, ui, "KesslerReentry", 0, tx(Txt::BtnWatchTheNextReEntry),
                                   tx(Txt::TipADeadSatelliteOrALarge)))
    {
        std::string why;
        kesslerGoToNextReentry(why, true);
        snprintf(kUiMsg, sizeof(kUiMsg), "%s", why.c_str());
    }
    if (!kesslerEnabled)
        return;
    const nlohmann::json &j = kesslerStateCached();
    const nlohmann::json &n = j["now"];
    const float lw = (float)fs(170);
    const double days = j["days_since_cme"].get<double>();
    uiKV("KesslerKV", 0, tx(Txt::LblSinceTheStorm), days < 0.0 ? uiKitStr(tx(Txt::FmtInDays), -days) : uiKitStr(tx(Txt::FmtDays2), days), lw);
    uiKV("KesslerKV", 1, tx(Txt::LblSimulatedTo), uiKitStr(tx(Txt::FmtDay2), j["frontier_days"].get<double>(), kWorkerDone ? " (done)" : ""), lw);
    uiKV("KesslerKV", 5, tx(Txt::LblCollisions2), uiKitStr(tx(Txt::FmtCatastrophic), n["collisions"].get<int>(), n["catastrophic"].get<int>()), lw);
    if (uiButton(inp, ui, "KesslerTracker", 0, tx(Txt::BtnOpenTheKesslerTracker),
                 tx(Txt::TipTheMissionsWindowsKesslerTabThe)))
    {
        msChrome.open = true;
        msTab = 2;
        msNextWall = msPinWall = -1e300;
    }
    if (!kUserEvents.empty())
    {
        uiKV("KesslerKV", 6, tx(Txt::LblYourBreakups), uiKitStr("%d", (int)kUserEvents.size()), lw);
        if (uiButton(inp, ui, "KesslerClear", 0, tx(Txt::BtnUndoMyBreakups), tx(Txt::TipReSimulateWithoutThem)))
        {
            kUserEvents.clear();
            if (ctx_)
                kesslerRestart(*ctx_, kUserEvents, -1.0);
        }
    }
    if (kUiMsg[0])
        uiKV("KesslerKV", 7, "", kUiMsg, lw, &Pal::textDim);
}

// Settings > Launches: the scenario's GRAPHICS (dust, fireballs, small re-entries; none re-simulates).
void SatelliteSim::buildKesslerGraphicsSection(const UIInput &inp, UIRenderer &ui)
{
    uiSection("LdSec", 3, tx(Txt::SecGraphicsDebrisAndReEntries));
    static const char *kDust[] = {"x1", "x10", "x30", "x100", "x1000"};
    static const float kDustV[] = {1.0f, 10.0f, 30.0f, 100.0f, 1000.0f};
    int dSel = 3;
    for (int i = 0; i < 5; ++i)
        if (std::abs(kesslerDustGain - kDustV[i]) < 1e-3f * kDustV[i])
            dSel = i;
    const int dg = uiChoiceRow(inp, ui, "KesslerDust", 0, tx(Txt::LblDustCloudBrightness), kDust, 5, dSel,
                               tx(Txt::TipEachBreakupsDustAndSmallFragments));
    if (dg >= 0 && dg != dSel)
        kesslerDustGain = kDustV[dg];
    static const char *kFireCol[] = {tx(Txt::LblOff), tx(Txt::OptSubtle), tx(Txt::OptVivid)};
    static const float kFireColV[] = {0.0f, 0.4f, 0.8f};
    int fSel = 2;
    for (int i = 0; i < 3; ++i)
        if (std::abs(kesslerFireColor - kFireColV[i]) < 0.05f)
            fSel = i;
    const int fc = uiChoiceRow(inp, ui, "KesslerFireCol", 0, tx(Txt::LblFireballMaterialColours), kFireCol, 3, fSel,
                               tx(Txt::TipReEntryFragmentsTintedByWhat));
    if (fc >= 0 && fc != fSel)
        kesslerFireColor = kFireColV[fc];
    static const char *kSmallRe[] = {tx(Txt::LblOff), "x1", "x3", "x10", "x30", "x100"};
    static const float kSmallReV[] = {0.0f, 1.0f, 3.0f, 10.0f, 30.0f, 100.0f};
    int sSel = 4;
    for (int i = 0; i < 6; ++i)
        if (std::abs(kesslerSmallReGain - kSmallReV[i]) <= 1e-3f * std::max(kSmallReV[i], 1.0f))
            sSel = i;
    const int sg = uiChoiceRow(inp, ui, "KesslerSmallRe", 0, tx(Txt::LblSmallReEntryBrightness), kSmallRe, 6, sSel,
                               tx(Txt::TipThe10Cm1MFragments));
    if (sg >= 0 && sg != sSel)
        kesslerSmallReGain = kSmallReV[sg];
}

// A player breakup from the info window (the viewed satellite).
void SatelliteSim::kesslerBreakupFromUi(int sat, uint8_t kind)
{
    const ExplodeResult r = explodeSatellite(sat, kind == kessler::EV_ASAT ? BreakupKind::Asat : BreakupKind::Explosion);
    snprintf(kUiMsg, sizeof(kUiMsg), "%s%s", r.ok ? "" : "Not now: ", r.reason.c_str());
}

// ── Pair collisions seen up close (2026-10-30, issue 20261029_213225) ─────────────────────────────────────────
// The world places the projectile on the target at the collision's time with the relative velocity the engine found
// (apply's sampleDt carry), so the debris leaves from one point; but the projectile's own record is elsewhere on its
// orbit then, and the two never met on screen: "they just explode and pretend to collide". Here, for the pair
// collisions about to happen near the eye, the projectile is drawn on that same approach line for the last
// kCollApproachS (its mesh in the reserved chunk, kesslerCollisionJobs; a point while unresolved), and the impact is a
// flash and a brief expanding fireball. The real record is left as it is (thousands of km away, it vanishes at the same
// moment): nothing in the world changes.
double SatelliteSim::kesslerTypeMassKg(uint32_t ti) const
{
    if (ti >= satTypes.size())
        return 300.0;
    const SatelliteType &ty = satTypes[ti];
    return ty.massKg > 0.0f ? (double)ty.massKg : defaultMassKg(ty.modelId, ty.name);
}

// ── Clusters as drawn (2026-12-30, issue_20261229_212049) ───────────────────────────────────────────────────────────────
// How long a cluster takes to its place for a collision, and back: at least 3 and 6 hours, at up to ~100 m/s along its track
// (a long way: a day).
static double trimInS(double trim) { return std::clamp(1.5 * std::abs(trim) * 4.4e7 / 100.0, 10800.0, 86400.0); }
static double trimOutS(double trim) { return std::clamp(2.0 * trimInS(trim), 21600.0, 86400.0); }
constexpr double kTrimLeadS = 120.0, kTrimHoldS = 1000.0; // held: the approach, and while its fragments reach the mates
constexpr double kTrimWindowS = 50.0 * 3600.0;            // collisions this far from the shown time count (> hold + in + out)

double SatelliteSim::kesslerTrimAt(uint32_t sat, double t) const
{
    const auto it = kTrimKnots.find(sat);
    if (it == kTrimKnots.end() || it->second.empty())
        return 0.0;
    const std::vector<KTrimKnot> &k = it->second;
    const size_t j = (size_t)(std::upper_bound(k.begin(), k.end(), t, [](double x, const KTrimKnot &q) { return x < q.te; }) - k.begin());
    const double prev = j > 0 ? (double)k[j - 1].trim : 0.0, next = j < k.size() ? (double)k[j].trim : 0.0;
    if (prev == 0.0 && next == 0.0)
        return 0.0;
    const double a = j > 0 ? k[j - 1].te + kTrimHoldS : -1e300, b = j < k.size() ? k[j].te - kTrimLeadS : 1e300;
    const double out = trimOutS(prev), in = trimInS(next);
    if (j > 0 && j < k.size())
    {
        if (a >= b)
            return t < 0.5 * (a + b) ? prev : next;
        if (out + in >= b - a)
            return prev + (next - prev) * glm::smoothstep(a, b, t);
    }
    double v = 0.0;
    if (j > 0)
        v += prev * (1.0 - glm::smoothstep(a, a + out, t));
    if (j < k.size())
        v += next * glm::smoothstep(b - in, b, t);
    return v;
}

// The crossings of the log around the shown time, and the turns the GPU gets.
void SatelliteSim::kesslerTrimTick(double t)
{
    FPROF_SCOPE("kesslerTrimTick");
    if (kRosterLaw.empty())
        return;
    if (kEvents.src != kTrimSrc || kEventsRev != kTrimRev || kEvents.size() < kTrimScan || t - kTrimWindowS < kTrimFrom)
    {
        // Another log, or a step back before what was read: from the window's start.
        kTrimSrc = kEvents.src;
        kTrimRev = kEventsRev;
        kTrimFrom = t - kTrimWindowS - 6.0 * 3600.0;
        kTrimKnots.clear();
        kTrimSweepT = t;
        size_t lo = 0, hi = kEvents.size();
        while (lo < hi) // (the log is in time order to within a step)
        {
            const size_t mid = lo + (hi - lo) / 2;
            if (kEvents.tUpper(mid) < kTrimFrom - 6.0 * 3600.0)
                lo = mid + 1;
            else
                hi = mid;
        }
        kTrimScan = lo;
    }
    const double tEnd = t + 26.0 * 3600.0;
    if (kEvents.src)
        for (const size_t end = std::min(kEvents.size(), kTrimScan + 300000); kTrimScan < end; ++kTrimScan)
        {
            if (!kEvents.src->spilled(kTrimScan)) // (a crossing is kept whole)
                continue;
            const kessler::Event &e = kEvents.src->spill(kTrimScan);
            if (e.t > tEnd)
                break;
            if (e.pad != kessler::kEvCross || e.origin != kessler::ORIGIN_ENGINE || e.t < kTrimFrom)
                continue;
            for (int side = 0; side < 2; ++side)
            {
                const uint32_t ref = side ? e.b : e.a;
                if (ref >= activeSatCount || ref >= satOrbits.size())
                    continue;
                const float trim = side ? e.sampleDt : 0.0f; // (a's stay where they are)
                auto knot = [&](uint32_t s) {
                    std::vector<KTrimKnot> &v = kTrimKnots[s];
                    const auto at = std::upper_bound(v.begin(), v.end(), e.t, [](double x, const KTrimKnot &q) { return x < q.te; });
                    v.insert(at, {e.t, trim});
                };
                knot(ref);
                const SatOrbit &o = satOrbits[ref];
                if (!o.formation || o.constIdx >= constellations.size() || std::abs(kesslerSlotOffM(ref, e.t)) > kClusterReachM)
                    continue;
                const ConstellationConfig &cc = constellations[o.constIdx];
                const uint32_t C = (uint32_t)std::clamp(cc.clusterSize, 1, 255);
                const uint32_t i0 = ref - (ref - cc.orbitStart) % C, i1 = std::min<uint32_t>(i0 + C, cc.orbitStart + cc.orbitCount);
                for (uint32_t i = i0; i < i1; ++i)
                    if (i != ref && std::abs(kesslerSlotOffM(i, e.t)) <= kClusterReachM)
                        knot(i);
            }
        }
    if (t - kTrimSweepT > 3.0 * 3600.0)
    {
        kTrimSweepT = t;
        kTrimFrom = std::max(kTrimFrom, t - kTrimWindowS - 6.0 * 3600.0);
        for (auto it = kTrimKnots.begin(); it != kTrimKnots.end();)
        {
            std::vector<KTrimKnot> &v = it->second;
            v.erase(v.begin(), std::find_if(v.begin(), v.end(), [&](const KTrimKnot &q) { return q.te >= kTrimFrom; }));
            it = v.empty() ? kTrimKnots.erase(it) : std::next(it);
        }
    }
    // What the shader draws them with, to ~3 m (near the eye the CPU's own places are used).
    auto put = [&](uint32_t s, double v) {
        float &had = kTrimSent[s];
        if (std::abs(v - (double)had) * 4.4e7 < (v == 0.0 ? 1e-3 : 3.0))
            return;
        had = (float)v;
        kDirtyRoster.push_back(s);
    };
    for (auto it = kTrimSent.begin(); it != kTrimSent.end();)
    {
        if (it->second != 0.0f && kTrimKnots.find(it->first) == kTrimKnots.end())
            put(it->first, 0.0);
        it = it->second == 0.0f ? kTrimSent.erase(it) : std::next(it);
    }
    for (const auto &kv : kTrimKnots)
    {
        const double v = kesslerTrimAt(kv.first, t);
        if (v != 0.0 || kTrimSent.find(kv.first) != kTrimSent.end())
            put(kv.first, v);
    }
}

double SatelliteSim::kesslerSlotOffM(uint32_t sat, double t) const
{
    if (sat >= kRosterLaw.size() || 2ull * sat + 1 >= kRosterWords.size() || kRosterWords[2ull * sat] == kessler::kNever)
        return 0.0;
    const SatOrbit &o = satOrbits[sat];
    return glm::two_pi<double>() * (double)o.R_sat *
           kessler::rosterDriftAt(kRosterLaw[sat], o.R_sat, o.meanMot, o.incl, (double)kRosterWords[2ull * sat], t - kesslerEpoch()).turns;
}

bool SatelliteSim::kesslerClusterInfo(uint32_t sat, double t, KClusterInfo &o) const
{
    o = KClusterInfo{};
    if (sat >= activeSatCount || sat >= kRosterLaw.size() || !satOrbits[sat].formation || satOrbits[sat].constIdx >= constellations.size())
        return false;
    const ConstellationConfig &cc = constellations[satOrbits[sat].constIdx];
    const uint32_t C = (uint32_t)std::clamp(cc.clusterSize, 1, 255);
    if (C < 2)
        return false;
    const uint32_t i0 = sat - (sat - cc.orbitStart) % C, i1 = std::min<uint32_t>(i0 + C, cc.orbitStart + cc.orbitCount);
    const double off = kesslerSlotOffM(sat, t);
    for (uint32_t i = i0; i < i1; ++i)
    {
        const int fate = rosterFateAt(i, t);
        if (fate >= 4)
            continue; // (not there yet, or its group is retired)
        ++o.size;
        const double d = fate == 1 ? kesslerSlotOffM(i, t) : 0.0;
        if (fate == 0)
            ++o.working;
        else if (fate >= 2)
            ++o.gone;
        else if (std::abs(d) > kClusterReachM)
            ++o.adrift;
        else
            ++o.deadWith;
        if (i != sat && fate <= 1 && std::abs(d - off) < kClusterReachM)
            ++o.mates;
    }
    o.state = o.working == 0 ? 3 : 2 * o.working <= o.size ? 2 : o.working < o.size ? 1 : 0;
    o.awayM = off;
    if (std::abs(off) > kClusterReachM && rosterFateAt(sat, t) == 1)
    {
        o.left = true;
        double lo = kesslerEpoch() + (double)kRosterWords[2ull * sat], hi = t;
        for (int k = 0; k < 40; ++k)
        {
            const double mid = 0.5 * (lo + hi);
            (std::abs(kesslerSlotOffM(sat, mid)) > kClusterReachM ? hi : lo) = mid;
        }
        o.leftT = hi;
    }
    return true;
}

// The selected satellite's cluster, for its panel (twice a second of the wall clock's frames is plenty: when the shown second
// changes).
void SatelliteSim::kesslerClusterLines(double t)
{
    const double sec = std::floor(t);
    if (sec == kClusterLinesT && selectedSatIndex == kClusterLinesSat)
        return;
    kClusterLinesT = sec;
    kClusterLinesSat = selectedSatIndex;
    selClusterLine[0][0] = selClusterLine[1][0] = '\0';
    KClusterInfo c;
    if (!kesslerEnabled || selectedSatIndex < 0 || !kesslerClusterInfo((uint32_t)selectedSatIndex, t, c) ||
        (t < kesslerEpoch() && c.state == 0))
        return;
    static const Txt kState[4] = {Txt::ValClusterWhole, Txt::ValClusterDamaged, Txt::ValClusterDissolving, Txt::ValClusterGone};
    snprintf(selClusterLine[0], sizeof(selClusterLine[0]), tx(Txt::FmtClusterState), tx(kState[c.state]), c.working, c.size);
    if (c.left)
    {
        const double d = (t - c.leftT) / 86400.0;
        snprintf(selClusterLine[1], sizeof(selClusterLine[1]), d < 1.0 ? tx(Txt::FmtClusterLeftHours) : tx(Txt::FmtClusterLeftDays),
                 d < 1.0 ? d * 24.0 : d);
    }
    else if (c.mates == 0)
        snprintf(selClusterLine[1], sizeof(selClusterLine[1]), "%s", tx(Txt::TxtClusterAlone));
    else if (c.mates == 1)
        snprintf(selClusterLine[1], sizeof(selClusterLine[1]), "%s", tx(Txt::TxtClusterWithOne));
    else
        snprintf(selClusterLine[1], sizeof(selClusterLine[1]), tx(Txt::FmtClusterWith), c.mates);
}

// A pair collision's bodies as the world builds it: the target is the one at the event's place (Kessler.cpp prepInputs
// swaps them so the target is the heavier; the place is the target's), the relative velocity is the one the engine
// found at its sample time, carried in the target's (radial, along, normal) frame (prepInputs' sampleDt carry).
bool SatelliteSim::kesslerCollPair(size_t evIdx, const kessler::Event &e, KCollVis &c) const
{
    if (e.kind != kessler::EV_COLLISION || e.b == kessler::kNoRef || e.a == kessler::kNoRef)
        return false;
    auto satOf = [&](uint32_t ref) -> uint32_t {
        if (ref & kessler::kPoolBit)
        {
            const uint32_t j = ref & ~kessler::kPoolBit;
            return j < kPool.size() ? poolIdx0() + j : UINT32_MAX;
        }
        return ref < activeSatCount ? ref : UINT32_MAX;
    };
    const glm::dvec3 ep(e.pos[0], e.pos[1], e.pos[2]);
    if (glm::length(ep) < 1.0)
        return false;
    auto massOfSat = [&](uint32_t s) {
        if (s >= poolIdx0())
        {
            const uint32_t j = s - poolIdx0();
            return j < kPool.size() ? std::max((double)kPool[j].massKg, 1e-3) : 1.0;
        }
        return kesslerTypeMassKg(satOrbits[s].typeIdx);
    };
    if (e.b == kessler::kSmallRef)
    {
        // (2026-11-14, issue_20261114_113233) A grid hit: one of the small fragments (the density grid, 0.1-1 m) hit the
        // target, a catastrophic one breaking it up as a pair collision does. The projectile has no record (no
        // stand-in, no mesh, no roster hold of its own); the flash, the fireball and the sound are drawn from its mass
        // (the event's mProj) and speed (vRel). The engine keeps no direction: the fireball's drift (mP / (mT + mP)
        // of it) takes one hashed from the event's seed, horizontal (the grid's headings are).
        const uint32_t sa = satOf(e.a);
        if (sa == UINT32_MAX || sa >= satOrbits.size() || !(e.vRel > 0.0f))
            return false;
        c = KCollVis{};
        c.te = e.t;
        c.ev = evIdx;
        c.pos = ep;
        c.tgt = sa;
        c.prj = UINT32_MAX;
        c.prjType = -1;
        c.grid = true;
        c.seed = e.seed;
        c.key = 0x6C0000000000ull ^ ((uint64_t)evIdx * 0x9E3779B97F4A7C15ull);
        const double ang = (double)((e.seed * 2654435761u) >> 8) / 16777216.0 * 2.0 * glm::pi<double>();
        c.vrel = (double)e.vRel;
        c.vrelL = glm::dvec3(0.0, std::cos(ang), std::sin(ang)) * c.vrel;
        {
            const SatOrbitState at = satOrbitStateAt(orbitElemsAt(satOrbits[sa], e.t), e.t);
            const glm::dvec3 R = glm::normalize(at.posEci);
            glm::dvec3 Nn = glm::cross(at.posEci, at.velEci);
            Nn = glm::length(Nn) > 1e-9 ? glm::normalize(Nn) : glm::dvec3(0, 0, 1);
            const glm::dvec3 Al = glm::cross(Nn, R);
            // (2026-12-29) A breakup's fragment reaching a satellite around it (a player's: kEvBlast; the engine's inside a
            // cluster: kEvChain) came from that breakup (sampleDt events back): along the line from where its centre is by now.
            c.chain = e.pad == kessler::kEvChain;
            const size_t back = e.pad == kessler::kEvBlast || c.chain ? (size_t)std::max(e.sampleDt, 0.0f) : 0;
            if (back > 0 && back <= evIdx)
            {
                const kessler::Event e0 = kEvents[evIdx - back];
                kessler::Elems el = kessler::elemsFromState({{e0.pos[0], e0.pos[1], e0.pos[2]}, {e0.vel[0], e0.vel[1], e0.vel[2]}});
                el.M += std::sqrt(kessler::kGM / (el.a * el.a * el.a)) * (e.t - e0.t);
                const glm::dvec3 d = ep - kessler::stateFromElems(el).r;
                if (glm::length(d) > 1.0)
                    c.vrelL = glm::dvec3(glm::dot(d, R), glm::dot(d, Al), glm::dot(d, Nn)) * (c.vrel / glm::length(d));
            }
            c.vrelEci = R * c.vrelL.x + Al * c.vrelL.y + Nn * c.vrelL.z;
        }
        c.mT = massOfSat(sa);
        c.mP = std::max((double)e.mProj, 1e-3);
        if (c.mP > c.mT)
            std::swap(c.mT, c.mP); // a piece of a piece (Kessler.cpp prepInputs)
        c.massKg = std::min(c.mT, c.mP);
        return true;
    }
    const uint32_t sa = satOf(e.a), sb = satOf(e.b);
    if (sa == UINT32_MAX || sb == UINT32_MAX || sa >= satOrbits.size() || sb >= satOrbits.size())
        return false;
    const SatOrbitState A0 = satOrbitStateAt(orbitElemsAt(satOrbits[sa], e.t), e.t);
    const SatOrbitState B0 = satOrbitStateAt(orbitElemsAt(satOrbits[sb], e.t), e.t);
    const bool aIsT = glm::length(A0.posEci - ep) <= glm::length(B0.posEci - ep);
    c = KCollVis{};
    c.te = e.t;
    c.ev = evIdx;
    c.pos = ep;
    c.tgt = aIsT ? sa : sb;
    c.prj = aIsT ? sb : sa;
    c.prjType = (int)satOrbits[c.prj].typeIdx;
    c.seed = e.seed;
    c.key = 0x6C0000000000ull ^ ((uint64_t)evIdx * 0x9E3779B97F4A7C15ull);
    // (two clusters crossing: both are there at the time itself; sampleDt is b's trim, in their elements by kesslerTrimAt)
    c.chain = e.pad == kessler::kEvChain;
    c.real = e.pad == kessler::kEvCross || c.chain;
    c.missM = glm::length(A0.posEci - B0.posEci);
    const double ts = c.real ? e.t : e.t - (double)e.sampleDt;
    const SatOrbitState at = satOrbitStateAt(orbitElemsAt(satOrbits[c.tgt], ts), ts);
    const SatOrbitState pt = satOrbitStateAt(orbitElemsAt(satOrbits[c.prj], ts), ts);
    const glm::dvec3 R = glm::normalize(at.posEci);
    glm::dvec3 Nn = glm::cross(at.posEci, at.velEci);
    Nn = glm::length(Nn) > 1e-9 ? glm::normalize(Nn) : glm::dvec3(0, 0, 1);
    const glm::dvec3 Al = glm::cross(Nn, R);
    const glm::dvec3 vr = pt.velEci - at.velEci;
    c.vrelL = glm::dvec3(glm::dot(vr, R), glm::dot(vr, Al), glm::dot(vr, Nn));
    {
        // (2026-12-11, issue_20261211_185501) In ECI at the impact: vrelL carried by the target's own frame to e.t, as the
        // engine moves the pieces (Kessler.cpp prepInputs) and the stand-in flies in (kesslerCollStandIn). Not vr itself:
        // the engine samples a pair whose projectile is elsewhere (4486 km and ts = te - sampleDt for ev 29594), and vr's
        // ECI direction is 30 deg off the pieces' axis there.
        const SatOrbitState &a1 = aIsT ? A0 : B0;
        const glm::dvec3 R1 = glm::normalize(a1.posEci);
        glm::dvec3 N1 = glm::cross(a1.posEci, a1.velEci);
        N1 = glm::length(N1) > 1e-9 ? glm::normalize(N1) : glm::dvec3(0, 0, 1);
        c.vrelEci = R1 * c.vrelL.x + glm::cross(N1, R1) * c.vrelL.y + N1 * c.vrelL.z;
    }
    c.vrel = glm::length(vr);
    // The world's masses (a pool piece its record's; a roster satellite its type's, defaultMassKg when the type has
    // none: a Starmind is 3000 kg (the filing, 2026-11-30; 2500 before), which the first cut read as 500).
    c.mT = massOfSat(c.tgt);
    c.mP = massOfSat(c.prj);
    c.massKg = std::min(c.mT, c.mP);
    return true;
}

// (2026-11-03, issue_20261030_180204 "satellites turn into debris before the collision") A roster satellite's dead and
// end words are whole seconds (kesslerBuf words 2i / 2i+1, the GPU's gate is the scenario's second): a target hit at
// te = 2702.14 s was drawn dead (its tumble: the arrays swung into the Sun, a white "torn" shape) from 2702.0 s, then
// gone: 0.14 s before the projectile arrived.
// For each collision drawn up close (kCollVis, the last fill's) whose second is the shown one or the next, its two bodies
// keep the words they had (that second read as the next) until the continuous time reaches te (every satellite a breakup's
// fragments reach has an event of its own: kessler::kEvChain). The
// real words are put back at te, or as soon as time leaves the window (a jump), and never over a word the worker has
// rewritten meanwhile.
// (2026-12-15, issue_20261215_200601 "attitudes change when collisions happen") A satellite the impact only kills (its
// dead word that second, not its end word) is drawn dead from the next whole second and held so until it has spun up
// (KRosterHold::tRel): its tumble starts at 0 from that second's pose (orbitElemsOf / sat_orbit.comp deadOp), so neither
// the GPU's whole-second gate nor the release moves it.
void SatelliteSim::kesslerRosterHold(int32_t nowSec, double tNow)
{
    FPROF_SCOPE("kesslerRosterHold");
    for (size_t i = 0; i < kRosterHolds.size();)
    {
        const KRosterHold &h = kRosterHolds[i];
        if (tNow < h.tRel && tNow > h.te - 3.0)
        {
            ++i;
            continue;
        }
        if (2ull * h.sat + 1 < kRosterWords.size() && kRosterWords[2ull * h.sat] == h.heldDead &&
            kRosterWords[2ull * h.sat + 1] == h.heldEnd)
        {
            kRosterWords[2ull * h.sat] = h.dead;
            kRosterWords[2ull * h.sat + 1] = h.end;
            kDirtyRoster.push_back(h.sat);
        }
        kRosterHolds.erase(kRosterHolds.begin() + (ptrdiff_t)i);
    }
    // A step back (scrubbing, a rewind): the impacts ahead again must be held again, so the scans are forgotten.
    if (tNow < kHoldLastT)
        kHoldScans.clear();
    kHoldLastT = tNow;
    for (const KCollVis &c : kCollVis)
    {
        if (c.te <= tNow || c.te > tNow + 2.0)
            continue;
        const int32_t sec = (int32_t)std::floor(c.te - kFuryArriveT);
        if (sec < nowSec || sec > nowSec + 1)
            continue;
        // Scanned already at this second with this log (the worker's roster changes come with its events).
        bool scanned = false;
        for (const KHoldScan &s : kHoldScans)
            if (s.key == c.key && s.sec == nowSec && s.evN == kEvents.size())
                scanned = true;
        if (scanned)
            continue;
        kHoldScans.push_back({c.key, nowSec, kEvents.size()});
        if (kHoldScans.size() > 64)
            kHoldScans.erase(kHoldScans.begin());
        auto hold = [&](uint32_t s) {
            if (s >= activeSatCount || 2ull * s + 1 >= kRosterWords.size())
                return;
            const int32_t d = kRosterWords[2ull * s], e = kRosterWords[2ull * s + 1];
            if (d != sec && e != sec)
                return;
            for (const KRosterHold &h : kRosterHolds)
                if (h.sat == s)
                    return;
            KRosterHold h;
            h.sat = s;
            h.te = c.te;
            h.dead = d;
            h.end = e;
            h.heldDead = d == sec ? sec + 1 : d;
            h.heldEnd = e == sec ? sec + 1 : e;
            h.tRel = c.te;
            if (d == sec && e != sec)
            {
                // Killed, not ended: dead from the next second, held until it has spun up.
                h.tRel = kFuryArriveT + (double)h.heldDead + kDeadSpinUpS;
            }
            kRosterWords[2ull * s] = h.heldDead;
            kRosterWords[2ull * s + 1] = h.heldEnd;
            kDirtyRoster.push_back(s);
            kRosterHolds.push_back(h);
        };
        hold(c.tgt);
        hold(c.prj);
    }
}

// A selected stand-in (SelTransient kind 10): its elements as the stand-in's mesh has them (kesslerCollStandInElems).
bool SatelliteSim::kesslerCollTransientElems(const SelTransient &s, double t0, SatOrbitElems &e) const
{
    for (const KCollVis &c : kCollVis)
        if (c.key == s.key)
        {
            e = kesslerCollStandInElems(c, t0, s.pos, s.vel);
            return true;
        }
    return false;
}

// The relative velocity c carries, in the target's (radial, along, normal) frame at time t (ECI).
static glm::dvec3 collVrelAt(const glm::dvec3 &vrelL, const SatOrbitState &a)
{
    const glm::dvec3 R = glm::normalize(a.posEci);
    glm::dvec3 N = glm::cross(a.posEci, a.velEci);
    N = glm::length(N) > 1e-9 ? glm::normalize(N) : glm::dvec3(0, 0, 1);
    const glm::dvec3 A = glm::cross(N, R);
    return R * vrelL.x + A * vrelL.y + N * vrelL.z;
}

// (2026-11-14) A collision's flash at its peak seen from the eye (magnitude; the light model of kesslerFillCollisions:
// the smaller body's kinetic energy x 1e-3 over 0.2 s, isotropic).
double SatelliteSim::kesslerCollGridMag(const KCollVis &c, const glm::dvec3 &eye) const
{
    const double rng = std::max(glm::length(c.pos - eye), 1.0);
    const double J = 1e-3 * 0.5 * c.massKg * c.vrel * c.vrel / 0.2 / (4.0 * glm::pi<double>()) / 1361.0;
    return -26.74 - 2.5 * std::log10(std::max(J / (rng * rng), 1e-300));
}

bool SatelliteSim::kesslerCollStandIn(const KCollVis &c, double t, glm::dvec3 &pos, glm::dvec3 &vel) const
{
    if (c.grid || c.real || t > c.te || t < c.te - kCollApproachS || c.tgt >= satOrbits.size())
        return false; // a grid hit's projectile is a small fragment: nothing to draw on the approach; a real one flies itself
    const SatOrbitState a = satOrbitStateAt(orbitElemsOf(satOrbits[c.tgt]), t);
    const glm::dvec3 R = glm::normalize(a.posEci);
    glm::dvec3 N = glm::cross(a.posEci, a.velEci);
    N = glm::length(N) > 1e-9 ? glm::normalize(N) : glm::dvec3(0, 0, 1);
    const glm::dvec3 A = glm::cross(N, R);
    const glm::dvec3 vr = R * c.vrelL.x + A * c.vrelL.y + N * c.vrelL.z;
    pos = a.posEci + vr * (t - c.te);
    vel = a.velEci + vr;
    return true;
}

// The stand-in's elements: the projectile's own (its attitude law, a dead one's tumble flag, its build and unfolding
// state), placed on the approach line (fixedState). With the law's attitude alone the stand-in of a dead, tumbling
// Starmind flew in with its arrays square to the Sun's mirror direction: a wall of glare.
SatOrbitElems SatelliteSim::kesslerCollStandInElems(const KCollVis &c, double t, const glm::dvec3 &P,
                                                    const glm::dvec3 &V) const
{
    SatOrbitElems e = c.prj < satOrbits.size() ? orbitElemsOf(satOrbits[c.prj]) : SatOrbitElems{};
    e.kepler = false;
    e.fixedState = true;
    e.fixPos = P;
    e.fixVel = V;
    e.fixAcc = -kessler::kGM * P / std::pow(glm::length(P), 3.0);
    e.fixAxis = glm::dvec3(0.0);
    e.fixT0 = t;
    return e;
}

void SatelliteSim::kesslerFillCollisions(GpuDustCloud *out, uint32_t &n, double toSky, double pixFull)
{
    FPROF_SCOPE("kesslerFillCollisions");
    kCollVis.clear();
    kCollFlashDbg = 0.0;
    kCollImpactDbg = 0.0;
    if (!kesslerEnabled || kEvents.empty() || !kFireMapped || !kesslerCollisionCloseup)
        return;
    const double t = (double)simDayJ2000 * 86400.0 + simSecInDay;
    // (2026-11-03, issue_20261030_180204) The impact frame: the frame whose sim interval (tPrev, t] holds the impact
    // shows the flash at its peak whatever the time scale (at x1000 a frame is ~16 s of sim time: the 3-s flash fell
    // between two frames), and so do the next kImpactFrames - 1 frames. tPrev is the last frame's time when it was
    // earlier and within an hour (a jump or a step back has no interval).
    const double tPrev = (kCollPrevT < t && t - kCollPrevT < 3600.0) ? kCollPrevT : t;
    kCollPrevT = t;
    for (size_t i = 0; i < kCollImpactFr.size();)
        if (t < kCollImpactFr[i].te || t - kCollImpactFr[i].te > 3600.0)
            kCollImpactFr.erase(kCollImpactFr.begin() + (ptrdiff_t)i);
        else
            ++i;
    if (t < kWorldStart)
        return;
    constexpr double kFlashS = 3.0;
    constexpr int kImpactFrames = 2;
    // What a hit inside a cluster throws up is seen for longer than its flash.
    constexpr double kPuffS = 8.0, kNearHitM = 100e3;
    double look = std::max(kPuffS, t - tPrev);
    KBlastSeen told{};
    int nTold = 0;
    auto sameCluster = [&](int s, uint32_t m) {
        if (s < 0 || s >= (int)activeSatCount || m >= activeSatCount || satOrbits[s].constIdx != satOrbits[m].constIdx ||
            !satOrbits[m].formation || satOrbits[m].constIdx >= constellations.size())
            return false;
        const ConstellationConfig &cc = constellations[satOrbits[m].constIdx];
        const uint32_t C = (uint32_t)std::clamp(cc.clusterSize, 1, 255);
        return ((uint32_t)s - cc.orbitStart) / C == (m - cc.orbitStart) / C;
    };
    for (const KImpactFr &f : kCollImpactFr)
        if (f.frames < kImpactFrames)
            look = std::max(look, t - f.te + 1e-3); // its impact frames still to show (paused after a jump)
    // The pair collisions within [t - look, t + kCollApproachS], from a cached list of the next ~half hour's
    // (events are in time order only to within one 6-h step: a scan covers 12 h of the log, so it is not done every
    // frame). Rebuilt when the time leaves the cached window or the log changes.
    constexpr double kWin = 1800.0;
    if (t - look < kCollCacheT0 || t + kCollApproachS > kCollCacheT1 || kCollCacheN != kEvents.size() ||
        kCollCacheSrc != (const void *)kEvents.src)
    {
        kCollCacheT0 = t - look - 60.0;
        kCollCacheT1 = t + kWin;
        kCollCacheN = kEvents.size();
        kCollCacheSrc = (const void *)kEvents.src;
        kCollCacheIdx.clear();
        const size_t i0 = kEvents.lowerBound(kCollCacheT0 - 6.0 * 3600.0,
                                             [](const kessler::Event &e, double x) { return e.t < x; });
        for (size_t k = i0; k < kEvents.size(); ++k)
        {
            const kessler::Event e = kEvents[k];
            if (e.t > kCollCacheT1 + 6.0 * 3600.0)
                break;
            if (e.t < kCollCacheT0 || e.t > kCollCacheT1 || e.kind != kessler::EV_COLLISION ||
                e.b == kessler::kNoRef || e.a == kessler::kNoRef)
                continue;
            // (a player breakup's slow debris on a neighbour: no flash, and a large piece is drawn as its own record there)
            if (e.pad == kessler::kEvBlast && e.vRel < 1000.0f)
                continue;
            kCollCacheIdx.push_back(k);
        }
    }
    const glm::dvec3 eye = glm::dvec3(obsECI);
    const glm::dvec3 ex(eci2enuX), ey(eci2enuY), ez(eci2enuZ);
    auto toEnu = [&](const glm::dvec3 &v) { return glm::dvec3(glm::dot(v, ex), glm::dot(v, ey), glm::dot(v, ez)); };
    GpuFireball *fo = reinterpret_cast<GpuFireball *>(static_cast<char *>(kFireMapped) + 16);
    const double expo = std::max((double)skyExposure(), 1e-6);
    const glm::dvec3 sunD = glm::normalize(glm::dvec3(sunDirECI));
    for (size_t k : kCollCacheIdx)
    {
        const kessler::Event e = kEvents[k];
        if (e.t < t - look || e.t > t + kCollApproachS)
            continue;
        KCollVis c;
        if (!kesslerCollPair(k, e, c) || glm::length(c.pos - eye) > 3.0e6 || c.vrel < 10.0)
            continue;
        // (2026-11-14) grid hits are ~20x the pair collisions (41 against 2 within 3000 km in an hour, day 72), most of
        // them tens-of-gram fragments cratering a piece: only those whose flash would be seen are drawn up close
        const bool nearHit = c.grid && c.chain && glm::length(c.pos - eye) < kNearHitM;
        if (c.chain && c.grid && e.t > tPrev && e.t <= t && t - tPrev <= 120.0 &&
            (nearHit || sameCluster(selectedSatIndex, c.tgt) || (followActive && sameCluster(followSatIndex, c.tgt))))
        {
            ++nTold;
            const uint8_t what = e.catastrophic ? 2 : 1;
            if (what >= told.what)
                told = {e.t, e.t, c.tgt, what};
        }
        if (c.grid && kesslerCollGridMag(c, eye) > (nearHit ? 6.0 : kCollGridMaxMag))
            continue;
        const glm::dvec3 ep = c.pos;
        const glm::dvec3 vr = collVrelAt(c.vrelL, satOrbitStateAt(orbitElemsAt(satOrbits[c.tgt], e.t), e.t));
        kCollVis.push_back(c);

        const double spE = glm::dot(ep, sunD);
        const bool lit = spE > 0.0 || glm::length(ep - spE * sunD) > satphot::kEarthRadiusM;
        // (1) Before the impact: the projectile's point while its mesh is unresolved (the mesh takes over past ~2 px).
        glm::dvec3 P, V;
        // (2026-11-03, issue_20261030_180204 "the impactor is not selectable") The stand-in is listed as a transient
        // (kind 10, a = the projectile's satellite): a click on its point or its mesh (rocketMeshSlotToTransient) selects
        // it, and the selection's slot carries its state (kesslerCollTransientElems) until the impact.
        if (t <= e.t && kesslerCollStandIn(c, t, P, V) && c.prjType >= 0)
        {
            SelTransient st;
            st.key = c.key;
            st.kind = 10;
            st.a = c.prj;
            st.tau = t - e.t;
            st.pos = P;
            st.vel = V;
            st.acc = -kessler::kGM * P / std::pow(glm::length(P), 3.0);
            st.type = c.prjType;
            st.dirEnu = glm::vec3(toEnu((P - eye) / std::max(glm::length(P - eye), 1.0)));
            st.flare = 1e-3f; // pickable (the point's own light is in kFireBuf)
            addSelTransient(st);
        }
        if (t < e.t && lit && kesslerCollStandIn(c, t, P, V) && c.prjType >= 0 && (size_t)c.prjType < satTypes.size() &&
            satTypes[c.prjType].isModel() && kFireCount < kFireballMax)
        {
            const SatelliteType &ty = satTypes[c.prjType];
            const SatOrbitElems el = kesslerCollStandInElems(c, t, P, V);
            SatPhotInputs in;
            in.sunDirEci = sunD;
            in.obsEci = eye;
            in.flareTiltRad = glm::radians((double)flareMitigationTiltDeg);
            const SatPhotResult r = evalSatPhotometry(ty.groups, ty.lobes, el, t, in);
            const double rng = std::max(glm::length(P - eye), 1.0);
            const SatMeshRenderer::TypeMesh *tm = meshRenderer.typeMesh(c.prjType);
            const double px =
                2.0 * (tm ? std::max(1.0, (double)tm->boundsRadius) : 5.0) / rng / std::max(2.0 * pixFull, 1e-9);
            const double keep = 1.0 - glm::smoothstep(1.5, 3.0, px);
            const double fadeIn = glm::smoothstep(e.t - kCollApproachS, e.t - kCollApproachS + 5.0, t);
            if (std::isfinite(r.magnitude) && keep * fadeIn > 0.0)
            {
                const double fl = std::min(0.008 * std::pow(10.0, 0.4 * (6.0 - r.magnitude)), 60.0) * keep * fadeIn;
                if (fl > 2e-4)
                    fo[kFireCount++] = {glm::vec4(glm::vec3(toEnu((P - eye) / rng)), (float)fl),
                                        glm::vec4(1.0f, 1.0f, 1.0f, (float)rng)};
            }
        }
        // (2) The impact: a flash (the contact's vaporised material, seen for a fraction of a second) and a fireball
        // expanding at ~0.15 of the closing speed and fading in ~0.3 s, carried with the pair's centre of mass. Light: the
        // kinetic energy of the smaller body at the closing speed x a luminous efficiency of 1e-3 over ~0.2 s (a
        // Starmind pair at 2.3 km/s: ~-12 mag at 1000 km); shown capped (glare, not a white screen).
        double age = t - e.t;
        if (age < 0.0)
            continue;
        // The impact frame (see tPrev): the interval holds the impact, or it is one of the frames right after it.
        KImpactFr *fr = nullptr;
        for (KImpactFr &kf : kCollImpactFr)
            if (kf.key == c.key)
                fr = &kf;
        if (!fr && e.t > tPrev && e.t <= t)
        {
            kCollImpactFr.push_back({c.key, 0, e.t, t - e.t, t - tPrev});
            fr = &kCollImpactFr.back();
        }
        bool impactFrame = false;
        if (fr && fr->frames < kImpactFrames)
        {
            age = std::min(age, 0.01);
            ++fr->frames;
            impactFrame = true;
            kCollImpactDbg = std::max(kCollImpactDbg, 1.0);
        }
        if (nearHit && age < kPuffS && lit && n < kMaxDustClouds)
        {
            // What the fragment knocks off a mate it does not break up: ~1 g for every 10 J, as dust and flakes of ~0.1 mm
            // (~10 m^2/kg of cross-section, albedo 0.2) leaving at ~20 m/s: a sunlit puff for some seconds.
            const SatOrbitState at = satOrbitStateAt(orbitElemsOf(satOrbits[c.tgt]), t);
            const double kg = std::min(0.5 * c.mP * c.vrel * c.vrel * 1e-4, 20.0);
            const double J = kg * 10.0 * 0.2 / (4.0 * glm::pi<double>()) * (1.0 - glm::smoothstep(0.4 * kPuffS, kPuffS, age));
            const double rng = std::max(glm::length(at.posEci - eye), 1.0);
            const double s = std::max(1.5 + 20.0 * age, 0.6 * 2.0 * pixFull * rng);
            const glm::dvec3 rel = toEnu(at.posEci - eye);
            const double rad = 4.0 * s, dist = glm::length(rel);
            GpuDustCloud &d = out[n++];
            d.cone = dist > 1.05 * rad ? glm::vec4(glm::vec3(rel / dist), (float)std::sqrt(1.0 - (rad / dist) * (rad / dist)))
                                       : glm::vec4(0.0f);
            d.c = glm::vec4(glm::vec3(rel), (float)std::min(J * toSky, 2.0 * glm::pi<double>() * s * s / expo));
            const double is = 1.0 / (s * s);
            d.ia = glm::vec4((float)is, (float)is, (float)is,
                             (float)(1.0 / (std::pow(2.0 * glm::pi<double>(), 1.5) * s * s * s)));
            d.ib = glm::vec4(0.0f);
            d.col = glm::vec4(0.96f, 0.92f, 0.86f, 1.0f);
        }
        if (age > kFlashS)
            continue;
        const SatOrbitState An = satOrbitStateAt(orbitElemsOf(satOrbits[c.tgt]), t);
        // The pair's centre of mass, mass-weighted (the debris cloud's centre: Kessler.cpp planFragments)
        const glm::dvec3 Pf = An.posEci + (c.mP / std::max(c.mT + c.mP, 1e-3)) * vr * age;
        const double rng = std::max(glm::length(Pf - eye), 1.0);
        const double Ek = 0.5 * c.massKg * c.vrel * c.vrel;
        const double Iwsr = 1e-3 * Ek / 0.2 / (4.0 * glm::pi<double>()); // W/sr at the peak
        const double J = Iwsr / 1361.0;                                      // m^2 sr^-1 per unit solar irradiance
        // (2026-12-15, c09 / issue_20261215_200902) Keep prompt plasma fireball tight and crisp so it does not
        // swallow the expanding near-field glittering debris cloud as a giant 1 km fog ball at age 0.1-0.4 s.
        const double curve = 0.85 * std::exp(-age / 0.06) + 0.15 * std::exp(-age / 0.18);
        const double magPk = -26.74 - 2.5 * std::log10(std::max(J / (rng * rng), 1e-300));
        const double fl = std::min(0.008 * std::pow(10.0, 0.4 * (6.0 - magPk)), 400.0) * curve;
        kCollFlashDbg = fl;
        if (impactFrame)
            fr->flashAtCross = std::max(fr->flashAtCross, fl);
        const glm::vec3 hot =
            glm::mix(glm::vec3(1.0f, 0.62f, 0.32f), glm::vec3(1.0f, 0.95f, 0.9f), (float)std::exp(-age / 0.14));
        if (kFireCount < kFireballMax && fl > 2e-4)
            fo[kFireCount++] = {glm::vec4(glm::vec3(toEnu((Pf - eye) / rng)), (float)fl), glm::vec4(hot, (float)rng)};
        if (n < kMaxDustClouds)
        {
            const double sg = 2.0 + 0.045 * c.vrel * age;
            const double sMin = 0.6 * 2.0 * pixFull * rng;
            const double s = std::max(sg, sMin);
            const double sHot = std::max(sMin, std::min(sg, 2.0 + 0.045 * c.vrel * 0.03));
            const double cw =
                std::min(0.4 * J * toSky, 1.2 * 2.0 * glm::pi<double>() * sHot * sHot / expo) * curve;
            const glm::dvec3 rel = toEnu(Pf - eye);
            GpuDustCloud &d = out[n++];
            const double rad = 4.0 * s, dist = glm::length(rel);
            d.cone = dist > 1.05 * rad
                         ? glm::vec4(glm::vec3(rel / dist), (float)std::sqrt(1.0 - (rad / dist) * (rad / dist)))
                         : glm::vec4(0.0f);
            d.c = glm::vec4(glm::vec3(rel), (float)cw);
            const double is = 1.0 / (s * s);
            d.ia = glm::vec4((float)is, (float)is, (float)is,
                             (float)(1.0 / (std::pow(2.0 * glm::pi<double>(), 1.5) * s * s * s)));
            d.ib = glm::vec4(0.0f);
            d.col = glm::vec4(hot, 1.0f); // emissive
        }
    }
    static_cast<uint32_t *>(kFireMapped)[0] = kFireCount;
    if (nTold > 0)
        kesslerHitToast(told, nTold);
}
