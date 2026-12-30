#pragma once
// Kessler syndrome (branch kessler, 2026-10-16; plan: .plans/KESSLER_PLAN.md). The app-independent
// half: orbit elements from state vectors and back, J2 secular rates, the NASA Standard Breakup
// Model, a drag lifetime estimate and the statistical collision engine (cube method). No Vulkan, no
// SatelliteSim — SatelliteSimKessler.cpp turns its results into satellites.
//
// Everything is deterministic: random numbers come from hashes of (seed, index), never from a
// shared stream, so results do not depend on thread count or evaluation order.

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <functional>
#include <atomic>
#include <map>
#include <mutex>
#include <memory>
#include <string>
#include <vector>

#include <glm/glm.hpp>

#include "SatPhotometry.h"

namespace kessler
{
constexpr double kGM = 3.986004418e14;  // m^3/s^2 (satphot::kGM)
constexpr double kReq = 6378137.0;      // equatorial radius for J2 (m)
constexpr double kRMean = 6371000.0;    // the sim's Earth radius (altitudes)
constexpr double kJ2 = 1.08262668e-3;
constexpr double kPi = 3.14159265358979323846;
constexpr double kTwoPi = 2.0 * kPi;

struct State
{
    glm::dvec3 r{0.0}; // m, ECI
    glm::dvec3 v{0.0}; // m/s
};

// Classical elements; angles in radians. M = mean anomaly.
struct Elems
{
    double a = 0.0, e = 0.0, i = 0.0, raan = 0.0, argp = 0.0, M = 0.0;
};

Elems elemsFromState(const State &s);
State stateFromElems(const Elems &el);

// Secular J2 rates of a Keplerian orbit: dM/dt (including the two-body mean motion), dω/dt, dΩ/dt.
struct Secular
{
    double Mdot = 0.0, argpDot = 0.0, raanDot = 0.0;
};
Secular secularJ2(double a, double e, double incl);

double profClock(); // seconds (steady clock)

// Deterministic uniforms / normals from (seed, index, channel).
double hash01(uint64_t seed, uint64_t index, uint32_t channel);
double hashNormal(uint64_t seed, uint64_t index, uint32_t channel);

// ── NASA Standard Breakup Model (Johnson et al. 2001, Krisko 2011) ───────────────────────────────
struct Fragment
{
    double Lc = 0.1;        // characteristic length (m)
    double areaM2 = 0.01;   // mean cross-section
    double massKg = 0.1;
    double weight = 1.0;    // real fragments this record stands for (representative particles)
    glm::dvec3 dv{0.0};     // ejection velocity relative to its parent (m/s)
    int side = 0;           // 0 = from the target / exploding object, 1 = from the projectile
    int kind = -1;          // a structural piece's kind (0 array, 1 radiator, 2 structure); -1 = by the parent's surface
};

struct BreakupResult
{
    bool catastrophic = false;
    double nReal = 0.0;     // fragments >= LcMin the model predicts
    double nLarge = 0.0;    // of them >= LcRecord (the visible pieces)
    double massKg = 0.0;    // the mass the model breaks up (catastrophic: both objects; else the ejecta)
    std::vector<Fragment> fragments; // the LARGE pieces (Lc >= LcRecord): weight 1 unless capped
    std::vector<Fragment> small;     // statistical samples of the small population (their weights sum to it)
};

// Where a breakup's fragments are cut (round 2: only what can be seen becomes a record).
struct BreakupSizes
{
    double LcMin = 0.1;     // smallest fragment counted (m)
    double LcRecord = 1.0;  // from here up a fragment is a record of its own
    double LcMax = 4.0;     // the largest piece (a fraction of the parent's size: its arrays, radiators, bus)
    int maxLarge = 96;      // records per breakup (more: each stands for several)
    double maxLargeMass = 1e30; // the large pieces' total mass never exceeds this (part of the parent's)
    int nSmallSamples = 16; // statistical orbits for the small population
};

// A collision between a target of mass mT and a projectile of mass mP at relative speed vRel (m/s):
// catastrophic above 40 J/g of specific energy.
BreakupResult breakupCollision(double mT, double mP, double vRel, const BreakupSizes &sz, uint64_t seed);
// An explosion (scale factor S = 1) of an object of mass m.
BreakupResult breakupExplosion(double m, const BreakupSizes &sz, uint64_t seed);

// ── Drag ──────────────────────────────────────────────────────────────────────────────────────────
// Atmospheric density (kg/m^3) at altitude h (m) for moderate solar activity (piecewise exponential).
double atmosDensity(double hM);
// Seconds from tStart until the orbit (a, e) decays to ~120 km, for a ballistic coefficient
// cdAm = Cd A / m (m^2/kg). densityFactor(t) multiplies the atmosphere (a geomagnetic storm).
// Returns > maxS when the object outlives maxS.
double decayTime(double tStart, double a, double e, double cdAm, double maxS,
                 const std::function<double(double)> &densityFactor);

// ── Collision engine (cube method, Liou 2006) ─────────────────────────────────────────────────────
// One object as the engine sees it at a sample instant.
struct EngineObject
{
    uint32_t id = 0;        // the caller's index (roster satellite or pool record)
    glm::dvec3 r{0.0}, v{0.0};
    float radiusM = 1.0f;   // collision radius
    float weight = 1.0f;    // representative count
    bool active = false;    // manoeuvring (dodges tracked objects)
};

struct EngineCollision
{
    uint32_t a = 0, b = 0;  // ids
    double vRel = 0.0;
};

struct EngineParams
{
    double cubeM = 20000.0;     // cube size
    double avoidance = 0.9;     // share of active-vs-tracked encounters avoided
    double rateMultiplier = 1.0;
};

// Collisions in one sample of length dt (s): every pair sharing a cube where at least one is passive
// collides with probability (vRel sigma dt / V) x weights x (1 - avoidance if one is active). Pairs of
// active objects are skipped (coordinated constellations). `objs` holds every live object at the sample
// instant. Deterministic in (seed, ids).
std::vector<EngineCollision> engineSample(const std::vector<EngineObject> &objs, double dt, const EngineParams &p,
                                          uint64_t seed);

// ── The world: a deterministic history of breakups ────────────────────────────────────────────────
// Object references: a roster satellite's index, or kPoolBit | a pool record's index.
constexpr uint32_t kPoolBit = 0x80000000u;
constexpr uint32_t kNoRef = 0xFFFFFFFFu;
constexpr uint32_t kSmallRef = 0xFFFFFFFEu; // the projectile was one of the small fragments (the density grid)
constexpr int32_t kNever = 0x7FFFFFFF;

// A roster satellite as the world needs it (a compact copy of SatOrbit: the world runs on a worker).
struct RosterObj
{
    float raan = 0.0f, incl = 0.0f, u0 = 0.0f, R = 0.0f, n = 0.0f;
    float formP = 0.0f, formQ = 0.0f, formK = 0.0f;
    uint16_t type = 0;
    uint8_t constIdx = 0;
    bool sso = false, formation = false;
    uint8_t clusterSize = 1, clusterSlot = 0;
};

struct TypeInfo
{
    double massKg = 260.0;
    double areaM2 = 10.0;   // mean projected area (collision cross-section, drag)
    double radiusM = 1.8;   // sqrt(area / pi)
    double sizeM = 3.0;     // bounding diameter (the largest piece a breakup leaves scales with it)
    double arrayShare = 0.0, radiatorShare = 0.0; // of its surface: which kinds of large pieces it leaves
    int kitKind = -1;       // a debris kit type: the kind it is (0 array, 1 radiator, 2 structure), else -1
    bool passive = false;   // never manoeuvres (debris)
    double stormLossP = 0.0; // > 0: the Sun's Fury takes this share of the type out of control (a reflector's sail,
                             // stormSeedEvents), in place of the altitude / inclination model
};

// A pool record: a dead satellite (forced tumble) or a fragment. Angles at t = 0 (J2000), rates per
// second, all as the GPU's floats; a, e, incl in double for the CPU.
struct PoolRec
{
    float M0 = 0.0f, argp0 = 0.0f, raan0 = 0.0f, tumble0 = 0.0f;
    float n = 0.0f, argpDot = 0.0f, raanDot = 0.0f, tumbleRate = 0.0f;
    double a = 0.0, e = 0.0, incl = 0.0;
    float flux = 1.0f;      // flux scale against its type's model
    float massKg = 1.0f, radiusM = 0.1f, cdAm = 0.01f, weight = 1.0f;
    int32_t bornSec = 0, deathSec = kNever; // seconds since the scenario epoch
    int32_t decaySec = kNever;              // when drag brings it down: a death AT this second is a re-entry
    uint16_t type = 0;
    uint8_t constIdx = 0;
    uint8_t flags = 0;      // 1 = forced tumble (a dead satellite), 2 = fragment
    uint32_t event = 0;     // the event that made it
    uint32_t parent = kNoRef;
};
constexpr uint8_t kRecDead = 1, kRecFragment = 2, kRecFree = 4; // 4: its slot has been released

// A dead roster satellite's tumble: an integer period (s) and a phase from its index, so the GPU can take
// the angle mod one period exactly at any date (sat_orbit.comp deadTumble).
void deadTumble(uint32_t sat, uint32_t &periodS, double &phase0);

// ── What a roster satellite's orbit does over time (2026-12-30, issue_20261229_212049) ───────────────────────────────
// Sixteen bytes a satellite; its state at any time is a pure function of them and its dead second (rosterLawAt), so time
// runs either way. The GPU reads the same words (sat_orbit.comp rosterLaw).
//  - Dead, it has left its slot for good: along track by the small error of its orbit and the push of what hit it (kick,
//    linear in time), and by drag, which lowers it (it runs ahead of its slot and changes shell).
//  - Alive, its operator moves it within its ring at most twice: man0 / man1.
struct RosterLaw
{
    uint32_t man0 = 0xFFFFFFFFu; // the engine steps (from the epoch) its two moves begin at: closing ranks (low half),
                                 // spreading out (high half); 0xFFFF: not made
    uint32_t man1 = 0;           // its place in the ring after each (x 2 pi / 65536)
    float kick = 0.0f;           // turns/s ahead of its slot from the second it died
    uint32_t drag = 0;           // packDrag: the drag law of its fall (0: none)
};
static_assert(sizeof(RosterLaw) == 16, "RosterLaw packing (sat_orbit.comp)");
constexpr double kManStepS = 21600.0;  // man0's unit (WorldSettings::stepS)
constexpr double kManS = 43200.0;      // a move within the ring takes half a day
constexpr double kSpreadF = 2.0;       // a ring spread for safety: twice its radius
// Drag in an exponential atmosphere, from a circular orbit: the height falls by -H ln(1 - x), x = s / T with s the
// drag seconds since its death, and it runs ahead by q T^2 (x + (1 - x) ln(1 - x)) turns = q s^2 / 2 + ... Packed as two
// small floats, exact in a GPU float: q / 2 = m 2^-(46 + e) with m bits 0-10, e bits 11-15; T = m' 2^e' s with m' bits 16-26,
// e' bits 27-31.
uint32_t packDrag(double halfQ, double T);
void unpackDrag(uint32_t w, double &halfQ, double &T);
// The storm's thicker air as extra drag seconds still to come at `sec` seconds after the epoch (E1), and that quantity's
// own integral over the time to come (E2): s = tau + E1(dead) - E1(now), and the run ahead gets q (tau E1(dead) - E2(dead)
// + E2(now)). Closed forms of scriptedStormShape's plateau and decay (its first 3 h as their mean).
void stormDragS(double sec, double &E1, double &E2);
double dragEndX(double hM); // x at the end of a life that begins at this height
struct RosterDrift
{
    double turns = 0.0; // ahead of its slot
    double fall = 0.0;  // m below it
    double node = 0.0;  // rad: its plane's turn against its slot's (the J2 difference of the lower orbit)
};
RosterDrift rosterDriftAt(const RosterLaw &w, double R, double n, double incl, double deadSec, double sec);
// A ring member's place in its formation (formP, formQ) at sec, its operator's moves done as far as they are.
void rosterRingAt(const RosterLaw &w, double sec, double &P, double &Q);
// The storm's density gain as the drag law knows it (World::reset; 0: no storm in this world).
void setStormDragGain(double gain);
// Both on an orbit's elements: `dead` its dead second (kNever: alive).
void applyRosterLaw(SatOrbitElems &e, const RosterLaw &w, int32_t dead, double sec);

enum EventKind : uint8_t
{
    EV_KILL = 0,      // a satellite dies (the storm, damage): it tumbles on its orbit until drag brings it down
    EV_BUMP = 1,      // a dead formation member drifts into its neighbour (gentle: may kill it)
    EV_COLLISION = 2, // hypervelocity collision (NASA SBM)
    EV_EXPLOSION = 3,
    EV_ASAT = 4,      // a kinetic interceptor (a 20-kg projectile at ~10 km/s)
};
enum EventOrigin : uint8_t
{
    ORIGIN_ENGINE = 0,
    ORIGIN_SEED = 1, // the scenario's scripted history (the storm)
    ORIGIN_USER = 2,
};

struct Event
{
    double t = 0.0;
    uint32_t a = kNoRef, b = kNoRef;
    uint8_t kind = EV_KILL, origin = ORIGIN_ENGINE, catastrophic = 0, pad = 0;
    uint32_t seed = 0;
    float vRel = 0.0f, nReal = 0.0f;
    float sampleDt = 0.0f;           // an engine pair collision: its time less the step's sample time, when the engine
                                     // found the pair together (the time is spread through the step; 0 otherwise)
    uint32_t nRec = 0;               // pool records it made (filled by apply)
    float mProj = 0.0f;              // b == kSmallRef: the small fragment's mass (kg; set by the engine)
    float dustKg = 0.0f;             // fine dust it made: the drawn dust cloud (filled by apply)
    float nSmall = 0.0f;             // small fragments (LcMin .. LcRecord) it added to the density grid
    float dvSmall = 0.0f;            // their rms spread (m/s): the dust cloud's expansion
    float pos[3] = {0, 0, 0};        // where (ECI, m) and how fast (m/s) the breakup happened (filled by apply)
    float vel[3] = {0, 0, 0};
};

// The world's applied events. Segments of 65536 behind FIXED tables of segment pointers, so growing never moves an
// element (the main thread's kEvents view reads the same storage, up to the count the worker has published under its
// mutex; elements are never written after push_back; shrinking only with the worker stopped).
//
// (2026-10-29, workstream A: compact) An event is stored as a 20-byte CORE, plus 40 bytes of DETAIL that are dropped
// once the event is old. An engine collision's time, seed and sampleDt are rebuilt from its step index and pair
// (engineEventOf), a grid hit's projectile mass from (step, target) (gridProjectileMass), its speed sits in the core in
// b's place. Everything else (a scripted or player event, a catastrophic pair collision: the tracker's "significant
// breakups", anything that does not rebuild bit for bit) is SPILLED: kept whole. push_back verifies the rebuild with a
// memcmp of the whole Event, so operator[] returns exactly what was pushed while the detail is held.
// The detail (nReal, dustKg, dvSmall, where and how fast; a pair's vRel) is what the dust clouds, the tracker and the
// harness read near the shown time; dropDetails() lets it go for segments older than the player's time by days (the
// mirror's own history window: going back there replays the cascade, which rebuilds it). Without its detail an event
// reads those fields as 0 (hasDetail() says so). ~80 B -> ~20 B an event: 31M events by day 1100, 2.4 GB -> ~0.65 GB.
class EventLog
{
  public:
    static constexpr unsigned kBits = 16;
    static constexpr size_t kSeg = size_t(1) << kBits;
    static constexpr size_t kMaxSegs = 16384; // 1G events
    struct Core
    {
        uint32_t a = 0;
        uint32_t bv = 0;    // b; a grid hit: its vRel's bits
        int32_t k = 0;      // a compact engine event: its step index; spilled: its index in the spill store
        uint32_t nSmall = 0; // bits
        uint16_t nRec = 0;
        uint8_t kc = 0;     // kind | origin << 3 | catastrophic << 5
        uint8_t fl = 0;     // kCompact | kGrid | kSpill
    };
    static constexpr uint8_t kCompact = 1, kGrid = 2, kSpill = 4;
    struct Detail
    {
        float vRel = 0, nReal = 0, dustKg = 0, dvSmall = 0;
        float pos[3] = {0, 0, 0}, vel[3] = {0, 0, 0};
    };
    static_assert(sizeof(Core) == 20, "EventLog::Core packing");

    EventLog();
    ~EventLog();
    EventLog(const EventLog &) = delete;
    EventLog &operator=(const EventLog &) = delete;
    // The world's step grid and the grid hits' mass law (set by World::reset; needed to rebuild events).
    void setParams(double epoch, double stepS, double lcMin, double lcRecord);
    size_t size() const { return n_; }
    bool empty() const { return n_ == 0; }
    Event operator[](size_t i) const;
    const Core &core(size_t i) const { return cores_[i >> kBits][i & (kSeg - 1)]; }
    bool spilled(size_t i) const { return (core(i).fl & kSpill) != 0; }
    const Event &spill(size_t i) const { const uint32_t q = (uint32_t)core(i).k; return spill_[q >> kBits][q & (kSeg - 1)]; }
    // An event's time, exact (a compact one's from its step: cheaper than operator[]), and the latest it can be (its step's
    // end: a test against it needs no rebuild).
    double tOf(size_t i) const;
    double tUpper(size_t i) const;
    double tLower(size_t i) const; // a compact event's step start (spilled: its time)
    bool hasDetail(size_t i) const;
    void push_back(const Event &e);
    // Shrinks (the storage past it is freed). Only with no concurrent reader.
    void resize(size_t n);
    void clear() { resize(0); }
    // Drops the detail of every whole segment before index `before` whose events all lie before tBefore (worker side).
    // The detail arrays are retired, not freed: reclaim() frees them (the main thread, between its reads). Returns the
    // latest time whose detail is gone now (or -1e300).
    double dropDetails(size_t before, double tBefore);
    void reclaim();
    double droppedUntil() const { return droppedUntil_; }
    size_t bytes() const;
    size_t spillCount() const { return nSpill_; }
    bool save(std::vector<uint8_t> &out) const; // (a world snapshot's part; load only with no concurrent reader)
    bool load(std::FILE *f);
    size_t detailSegments() const;
    struct const_iterator
    {
        const EventLog *log;
        size_t i;
        Event operator*() const { return (*log)[i]; }
        const_iterator &operator++()
        {
            ++i;
            return *this;
        }
        bool operator!=(const const_iterator &o) const { return i != o.i; }
    };
    const_iterator begin() const { return {this, 0}; }
    const_iterator end() const { return {this, n_}; }

  private:
    std::unique_ptr<Core *[]> cores_;
    std::unique_ptr<std::atomic<Detail *>[]> details_;
    std::unique_ptr<Event *[]> spill_;
    std::vector<double> segMaxT_;
    size_t n_ = 0, nSpill_ = 0;
    size_t dropSeg_ = 0; // segments before it have no detail
    double droppedUntil_ = -1e300;
    double epoch_ = 0.0, stepS_ = 21600.0, lcMin_ = 0.1, lcRecord_ = 1.0;
    std::mutex retireMx_;
    std::vector<Detail *> retired_;
    Event rebuild(const Core &c, bool withMass) const;
};

// Event::pad on an engine grid hit read from the compact event log: its projectile's speed and mass are drawn at
// replay (World::fillGridHits), as the sampling step drew them.
constexpr uint8_t kEvNeedsGridDraw = 1;
// Event::pad on what a PLAYER breakup's debris did to the satellites around it in the first minutes (World::blastChain):
// a hit (EV_COLLISION: b a large piece's record, or kSmallRef) or a satellite the hit burst (EV_EXPLOSION). A small
// fragment's hit keeps in sampleDt (unused by a grid hit) how many events back the breakup that threw it is: its
// direction is the line from there.
constexpr uint8_t kEvBlast = 2;
// Event::pad on what follows from an engine breakup inside the clusters it happened in (World::stepEvents): a mate its
// fragments disabled or broke up (b == kSmallRef; sampleDt: how many events back the breakup is), or a further pair of two
// crossing clusters (sampleDt: the crossing's trim, as kEvCross). Never stored in a compact log: every replay makes them again.
constexpr uint8_t kEvChain = 3;
// Event::pad on a collision between members of two clusters whose planes cross: it happens where the two orbits cross
// (World::crossing). sampleDt: the trim, turns b's cluster is moved ahead along its track for it.
constexpr uint8_t kEvCross = 4;

class World;
// The check over a step's grid hits' (speed, mass) bits, in order (the compact log stores it; replay compares).
uint32_t gridHitsCheck(const Event *evs, size_t n);

// An engine collision's event as the sampling step makes it from its key (the step [t0, t1), its index, the pair or
// a grid hit's target): seed, time within the step, sampleDt. The compact event log stores only the keys.
Event engineEventOf(double t0, double t1, uint64_t stepK, uint32_t a, uint32_t b);

// ── The compact engine event log (2026-10-28; the event cache and the shipped prebake) ────────────────────────────
// Per 6-h step the grid hits' targets (sorted, delta coded) and the pairs; time, seed and sampleDt are rebuilt with
// engineEventOf, a grid hit's speed and mass at replay (with a per-step check of what the sampling step drew). A
// step that does not rebuild exactly (any other event, another order) is stored whole. The grid hits' gaps are Rice
// coded (~1.4 bytes a hit; deflate gained nothing on them).
bool packEngineEvents(const World &w, const EventLog &events, std::vector<uint8_t> &out, double tBefore = 1e300);
class EngineEventReader
{
public:
    // The decompressed payload; false if malformed.
    bool open(std::vector<uint8_t> &&raw, std::string *why = nullptr);
    bool done() const { return stepsLeft == 0; }
    int64_t peekStep() const { return nextStep; } // the next step's index (valid while !done())
    // The next step's events in the order the step applied them (grid hits marked kEvNeedsGridDraw), and its check
    // (hasCheck false: stored whole, nothing to draw).
    void next(const World &w, std::vector<Event> &out, uint32_t &check, bool &hasCheck);
    size_t eventsLeft() const { return evLeft; }
    size_t bytes() const { return buf.capacity(); } // (harness `kessler mem`)

private:
    std::vector<uint8_t> buf;
    size_t pHead = 0, pGrid = 0, pPair = 0, pRaw = 0;
    uint64_t stepsLeft = 0, evLeft = 0;
    int64_t nextStep = 0;
    uint64_t curGrid = 0, curPair = 0, curRaw = 0;
    uint32_t curCheck = 0;
    int curK = 0;
    bool readHead();
};

// The small fragments as a density field: S statistical orbits per breakup, each spread over its whole orbit
// (orbit-averaged; ECI longitude averaged) into altitude x latitude x heading cells. Counts are fixed point, so
// adding and removing in any order is exact: the engine's draws, and so the history, never depend on order.
struct DebrisGrid
{
    static constexpr int NR = 110, NL = 90, NH = 8, NS = 32; // 20 km x equal-area latitude bands x 45 deg; 32 samples
    static constexpr double kRMin = kRMean + 150000.0, kDR = 20000.0;
    static constexpr double kFix = 4096.0;   // count units per fragment
    std::vector<int64_t> cnt;                // [r][lat][heading]
    std::vector<int64_t> massG;              // [r][lat]: count-weighted mass (grams x kFix)
    void clear();
    void deposit(double a, double e, double incl, double argp, double weight, double massKg, uint64_t seed, int sign);
    // The same deposit into other arrays (a death bucket): adding a bucket to / subtracting it from the grid is exact.
    void depositInto(std::vector<int64_t> &c, std::vector<int64_t> &m, double a, double e, double incl, double argp,
                     double weight, double massKg, uint64_t seed, int sign = 1) const;
    // Collision rate per m^2 of cross-section (1/s per m^2) for an object at r moving at v. `pick` (0..1) chooses
    // the heading bin a hit came from (by its share of the rate); vRelOut / massOut are its speed and the cell's
    // mean fragment mass.
    double rate(const glm::dvec3 &r, const glm::dvec3 &v, double pick, double &vRelOut, double &massOut) const;
    double total() const; // fragments in the grid
};

// The small fragments that drag brings down in one window of time (30 days): their deposits summed, subtracted from
// the grid when the window ends (deaths are thus up to 30 days late). Bounded memory however many fragments there are:
// at most one ~0.7-MB pair of arrays per window ahead (a per-fragment record reached 66M records and ~5 GB by day 150).
struct DeathBucket
{
    std::vector<int64_t> cnt, massG;
};

// Small fragments coming down (round 4): one stream per statistical orbit of the density grid that re-enters inside
// the horizon. Its fragments' re-entries are spread over a window about its decay second (a population of one size in
// one orbit still comes down over days: the atmosphere varies, the orbits spread); the main thread expands a stream
// into individual fireballs, by the hour, as a pure function of time.
// Packed to 24 bytes (tens of millions of them late in a cascade); a breakup's statistical orbits are merged into at
// most kMaxStreamsPerBreakup streams by decay time.
struct SmallStream
{
    int32_t deathSec = 0;   // its decay second (the window's centre), from the epoch
    int32_t bornSec = 0;    // the breakup
    uint16_t halfMin = 60;  // the window's half width (min): 15% of its lifetime (+ the merged spread), 1 h .. 5 days
    uint16_t inclQ = 0, raanQ = 0; // its plane at the breakup (x 2 pi / 65536)
    uint16_t massQ = 0;     // each fragment's mass: 2^(massQ / 2048 - 16) kg
    float count = 0.0f;     // fragments
    float raanDot = 0.0f;   // rad/s
    static constexpr int kMaxStreamsPerBreakup = 4;
    int32_t halfS() const { return (int32_t)halfMin * 60; }
    double incl() const { return inclQ * (6.283185307179586 / 65536.0); }
    double raan() const { return raanQ * (6.283185307179586 / 65536.0); }
    double massKg() const { return std::exp2(massQ / 2048.0 - 16.0); }
    uint32_t seed() const
    {
        uint64_t h = (uint64_t)(uint32_t)deathSec * 0x9E3779B97F4A7C15ull ^ (uint64_t)(uint32_t)bornSec * 0xC2B2AE3D27D4EB4Full ^
                     ((uint64_t)raanQ << 16 | massQ) * 0x165667B19E3779F9ull;
        h ^= h >> 29;
        return (uint32_t)(h ^ (h >> 32));
    }
};
static_assert(sizeof(SmallStream) == 24, "SmallStream packing");

// A breakup prepared (World::prepInputs / prepOutputs): its inputs and the pure outputs made from them.
struct ApplyPrep
{
    bool ok = false, outs = false, fromGrid = false;
    uint32_t epoch = 0; // World::touchEpoch when prepared (applyBatch); 0 = not prepared ahead
    uint8_t kind = 0;
    int maxRec = 0, rec = 0;
    uint32_t tgt = kNoRef, prj = kNoRef;
    double mT = 0.0, mP = 0.0, v = 0.0;
    State st, sp;
    BreakupSizes sz;
    PoolRec parT, parP; // the pool parents' records as read
    // What its fragments do to the mates in the clusters around it (cascadeHits), and the mates read for it.
    struct Mate
    {
        uint32_t ref = kNoRef;
        double t = 0.0;            // when the first fragment lands
        uint32_t n = 0;            // how many do
        float v = 0.0f, m = 0.0f;  // the hardest one's speed and mass
        float dv = 0.0f;           // m/s along track, all of them together
    };
    std::vector<Mate> mates;
    double t = 0.0;                // the event's time (a crossing's: when the two orbits really meet)
    double trim = 0.0;             // a crossing: the projectile's cluster drawn this far ahead (turns; World::crossing)
    BreakupResult br;
    std::vector<PoolRec> recs; // the large pieces' records (event index set at commit)
    struct Small
    {
        uint32_t k = 0;
        double a = 0, e = 0, i = 0, argp = 0, w = 0, m = 0;
        bool bucket = false;
        int32_t bkey = 0;
    };
    std::vector<Small> smalls; // the small population's samples that join the grid
    std::vector<SmallStream> streams;
    float nSmall = 0.0f, dvSmall = 0.0f;
};
bool sameApplyInputs(const ApplyPrep &a, const ApplyPrep &b);

struct WorldSettings
{
    double epoch = 0.0;          // the scenario epoch (J2000 s): born / death seconds count from here
    // Where the world starts (J2000 s, on the step grid from the epoch): the epoch, or earlier when the player broke
    // something up before the CME (2026-10-19). Before the epoch working satellites dodge everything (avoidance 1):
    // only the dead and the debris collide.
    double startT = 0.0;
    double raanAnchorT = 0.0;    // the sim's SSO RAAN anchor (orbitElemsOf)
    double horizonS = 50.0 * 365.25 * 86400.0;
    double stepS = 6.0 * 3600.0;
    double LcMin = 0.1;
    int maxRecordsPerEvent = 96;  // a breakup's large-piece records at an empty pool, tapering as it fills
    double LcRecord = 1.0;        // fragments from here up are records (visible); smaller ones are the grid
    double dustShare = 0.05;      // of the broken-up mass, fine dust (the drawn cloud)
    int kitType[3][3] = {{-1, -1, -1}, {-1, -1, -1}, {-1, -1, -1}}; // debris kit types [kind][S, M, L]
    double kitArea[3][3] = {};    // their mean areas (a large piece's area snaps to its class: flux 1)
    uint32_t poolCapacity = 5000000; // LIVE records (slots recycle; GPU ~116 B each with the visible list: ~580 MB full)
    double activeSample = 0.25;  // share of active satellites in each engine sample (weight 1 / it)
    double stormDensityGain = 7.0; // thermosphere density x (1 + gain x scriptedStormShape)
    uint32_t debrisType = 0;
    uint8_t debrisConst = 0;
    double debrisModelArea = 0.03; // the debris type's mean area (fragment flux scale)
    // A player breakup's debris against the satellites around it (World::blastChain). Not in the world hash: only a
    // history with a player breakup in it reads them (the cached / shipped one never does).
    bool blast = true;           // false: a player breakup leaves the satellites around it alone
    double blastLcMin = 0.01;    // the smallest fragment that damages what it hits (m): the usual 1-cm lethal limit
    double blastReachM = 100e3;  // satellites within this of the breakup
    double blastDurS = 1800.0;   // for this long after it (then the density grid's 6-h samples have it)
    double blastBurstP = 0.25;   // a hit on the body (not an array or a radiator) bursts a tank or a battery
    int blastMaxEvents = 128;    // per player breakup, its chain included
    // Clusters (2026-12-30). The engine's own breakups fly the same fragments at the mates of the clusters they happen in.
    double stormBlindS = 3.0 * 86400.0; // after the arrival nobody dodges or keeps station: tracking and control are lost
    double cascadeReachM = 12e3;        // mates within this of the breakup
    double cascadeDurS = 900.0;         // the fragments' flight
    // The operators (World::clusterOps). ASSUMPTIONS, all three: no operator has published its rules.
    double spreadHitsPerYear = 1.0;           // a cluster is spread once each member can expect this many fragment hits a year
    double operatorReactMinS = 3.0 * 86400.0; // from the reason to the move: each cluster's own time, fixed by its index,
    double operatorReactMaxS = 30.0 * 86400.0; // between these two
    EngineParams engine;
};

class World
{
public:
    WorldSettings s;
    std::vector<RosterObj> roster;
    std::vector<TypeInfo> types;
    std::vector<int32_t> rosterDead;  // second each roster satellite died (kNever): from then on it tumbles,
                                      // never manoeuvres, and drag lowers nothing but its end second
    std::vector<int32_t> rosterEnd;   // end second: destroyed or re-entered (kNever)
    std::vector<int32_t> rosterDecay; // its drag re-entry second once dead (kNever): an end AT it is a re-entry
    std::vector<RosterLaw> law;       // its drift once dead, its operator's moves while alive
    // The deployment era (2026-10-20): each roster satellite is there from its born second to its gone second (its
    // first launch; a retired benchmark shell). Not there, it is in no collision and the storm cannot kill it.
    // Empty: always there. Set by the sim (rosterLife) before reset().
    std::vector<int32_t> rosterBorn, rosterGone;
    bool rosterPresent(uint32_t i, int32_t sec) const
    {
        return i >= rosterBorn.size() || (sec >= rosterBorn[i] && sec < rosterGone[i]);
    }
    std::vector<PoolRec> pool;
    EventLog events;                  // applied, in time order (shared with the main thread's view)
    DebrisGrid grid;                  // the small fragments
    std::map<int32_t, DeathBucket> deathBuckets; // by window index (30 days from the epoch): leave the grid at its end
    static constexpr double kDeathBucketS = 30.0 * 86400.0;
    uint64_t smallAlive = 0;          // statistical orbits in the grid (the benchmark's count)
    std::vector<SmallStream> smallStreams; // new since the last take (the worker publishes and clears them)
    uint64_t smallStreamsMade = 0;
    double frontier = 0.0;            // simulated up to here (J2000 s)
    uint64_t sampleCount = 0;
    double profState = 0.0, profPairs = 0.0, profApply = 0.0, profRefs = 0.0; // seconds spent (the worker logs them)
    double profAllApply = 0.0, profFrag = 0.0, profSmall = 0.0; // every apply (replay too); its fragments, its small samples

    // Garbage collection (round 3): a slot is freed kReleaseDelayS after its record's death (re-entry or destruction;
    // the delay lets a fireball finish) and reused by the next record born after that, so the capacity counts LIVE
    // pieces. Each reuse is a new generation of the slot. Deterministic (a LIFO free list fed in time order), so a
    // replay reassigns every slot identically and the event log's references stay valid.
    static constexpr int32_t kReleaseDelayS = 300;
    std::vector<uint32_t> poolGen;   // generation of each slot's current record
    std::vector<uint32_t> poolFree;  // slots whose record is gone, reusable
    struct Release
    {
        int32_t sec;
        uint32_t slot, gen;
        bool operator>(const Release &o) const { return sec != o.sec ? sec > o.sec : slot > o.slot; }
    };
    std::vector<Release> releaseHeap; // a min-heap of pending releases (stale ones are skipped)
    uint64_t recAdded = 0;            // records ever added
    // Change notifications since the last take, in order (the main thread mirrors the pool): a record placed in a
    // slot (its generation) or a record's death changed.
    struct PoolChange
    {
        uint32_t slot, gen;
        int32_t deathSec;
        uint8_t isRecord;
        PoolRec rec; // isRecord: the record as placed (a later change to it is its own entry)
    };
    std::vector<PoolChange> poolChanges;
    std::vector<uint32_t> rosterChanged;                    // satellites whose dead / end second changed

    void reset();
    // The engine's step grid: steps of stepS from the epoch (before it too). Every step starts on it, whatever the
    // worker's chunks: the history does not depend on when the player's time made it pause.
    double stepStart(double t) const { return s.epoch + std::floor((t - s.epoch) / s.stepS) * s.stepS; }
    int64_t stepIndex(double t0) const { return (int64_t)std::llround((t0 - s.epoch) / s.stepS); }

    // ── Rollback (2026-10-19) ───────────────────────────────────────────────────────────────────────
    // A player breakup at time t must not replay the whole history: the world keeps a journal of every change since
    // its oldest kept checkpoint (one per step start, from shortly before the player's time), so it can be rewound
    // to the last step start at or before t exactly (undoing the journal in reverse) and only the step containing t
    // re-run. Bounded: journaling starts at checkpoints the caller asks for, the caller drops old ones, and past
    // journalCap entries the journal is dropped (a breakup then falls back to a full replay).
    struct Checkpoint
    {
        double t = 0.0;
        size_t journal = 0, events = 0, pool = 0; // journal: an absolute index (journalOff + position)
        uint64_t recAdded = 0, smallAlive = 0, smallStreamsMade = 0, sampleCount = 0;
        size_t pendingNext = 0;
        std::vector<int32_t> planeOverS;
    };
    std::vector<Checkpoint> checkpoints;
    size_t journalCap = 1000000; // ~200 MB of entries
    bool wantCheckpoints = false;   // the stepping loops checkpoint each step start from checkpointFrom on
    double checkpointFrom = 1e300;
    void checkpoint(double t, size_t pendingNext);      // at a step start (simulate): journal from here on
    void dropCheckpointsBefore(double t);               // keep the latest at or before t, and the later ones
    void dropJournal();                                 // no rollback any more (until the next checkpoint)
    void capJournal();                                  // drops the journal past journalCap (every step)
    int checkpointAtOrBefore(double t) const;           // the latest checkpoint at or before t, or -1
    size_t journalSize() const { return journal.size(); }
    // Rewinds to checkpoint k (which is dropped with every later one); returns its pendingNext. The outbox
    // (poolChanges, rosterChanged, smallStreams) is cleared: the caller rebuilds its mirror from the world.
    size_t rollback(int k);
    State stateOf(uint32_t ref, double t) const;
    bool alive(uint32_t ref, double t) const; // exists (a dead satellite still does: it can be hit)
    bool dead(uint32_t ref, double t) const;  // a roster satellite past its death (or any pool record)
    int32_t secOf(double t) const;
    // The step [t0, t1)'s grid hits from the compact event log (kEvNeedsGridDraw): their projectile's speed and mass,
    // drawn as the sampling step drew them, from the world as it stands after the step's scripted events and
    // retirement. Returns the check over every grid hit's (speed, mass) bits (packEngineEvents stores it).
    uint32_t fillGridHits(Event *evs, size_t n, double t0, double t1);
    // The death buckets whose window has ended by t leave the grid (each step, at its sample time).
    void retireParticles(double t);
    // A batch of events (one step's engine events) applied in order, their breakups prepared ahead in parallel.
    void applyBatch(const Event *evs, size_t n);
    // ── Clusters (2026-12-30, issue_20261229_212049) ───────────────────────────────────────────────────────────────────
    // The start of a step (sampled or replayed alike): once a day the operators look at their clusters (clusterOps).
    void stepBegin(double t0);
    // A step's engine events, as keys or whole, in any order: the crossings among them are solved for their time, all are
    // applied in time order, and what follows from them inside the clusters (fragments reaching mates, further pairs of two
    // crossing clusters, a dead member touching the next) is applied between them at its own time. The one way engine events
    // enter the world: sampling, the compact log's replay and a rollback's re-run give the same history.
    void stepEvents(std::vector<Event> &evs, double t0, double t1);
    // Two formation members of different clusters whose planes cross (the pairs the ring sampler makes; the cube test leaves
    // them out).
    bool crossPair(uint32_t a, uint32_t b) const;
    // Where and when a and b, of two such clusters, meet nearest to t (in [t0, t1]): b's cluster is moved along its own track by
    // `trim` turns, the least that does it (the engine draws who collides, not their exact phases). sa, sb: their states there.
    bool crossing(uint32_t a, uint32_t b, double t0, double t1, double &t, double &trim, State &sa, State &sb) const;
    // An engine event reduced to what the compact log keeps of it (a crossing's time is solved again).
    Event keyOf(const Event &e) const;
    static bool derived(const Event &e) { return e.origin == ORIGIN_ENGINE && (e.pad == kEvChain || e.kind == EV_BUMP); }
    // ... from a near solution: both orbits' places at the crossing made one above the other. False: no solution.
    bool refineCrossing(uint32_t a, uint32_t b, double &t, double &trim, State &sa, State &sb) const;
    SatOrbitElems elemsAt(uint32_t ref, double t) const; // a roster satellite's, its law applied
    // The state of `ref` with its cluster moved along its track by trim turns.
    State stateTrim(uint32_t ref, double t, double trim) const;
    // The members of ref's cluster that exist at t within reach of ref's own place, ref itself left out.
    void matesNear(uint32_t ref, double t, double reachM, std::vector<uint32_t> &out) const;
    struct ClusterStats
    {
        uint64_t cascades = 0, disabled = 0, shattered = 0, crossings = 0, crossMiss = 0, extraPairs = 0, contacts = 0;
        uint64_t closed = 0, spread = 0;
        double ms = 0.0;
    } clusterStats;
    // A dead member's contact with a mate of its own ring on its way out (scheduleContacts): to come.
    struct Contact
    {
        double t = 0.0;
        uint32_t a = kNoRef, b = kNoRef;
        bool operator>(const Contact &o) const { return t != o.t ? t > o.t : (a != o.a ? a > o.a : b > o.b); }
    };
    std::vector<Contact> contacts; // a min-heap
    std::vector<int32_t> planeOverS; // clusterOps: since when a plane's members expect spreadHitsPerYear (kNever: they do not)
    bool parallelApply = true; // (an A/B: false applies one by one)
    bool prepAhead = true, deferInBatch = true; // (A/Bs of its two parts)
    uint64_t prepHits = 0, prepMisses = 0;
    double profPrep = 0.0, profFlush = 0.0;
    // Applies one event (fills its record range and pushes it to `events`). Returns false (and does
    // nothing) when an object it names is no longer alive at its time.
    // A player's breakup also takes what its debris hits in the next minutes with it (blastChain: events of their own).
    bool apply(Event ev);
    // What the last player breakup's debris did (blastChain; harness, tests).
    struct BlastStats
    {
        uint32_t inReach = 0, hits = 0, killed = 0, burst = 0; // satellites in reach; hits applied; of them disabled, broken up
        double expected = 0.0, ms = 0.0;                    // the mean number of hits of the first breakup; the time it took
    } blastStats;
    // Runs from the frontier to tEnd: due seed / user events (in `pending`, sorted by time) and engine
    // samples. Stops early when *stop turns true.
    void simulate(double tEnd, std::vector<Event> &pending, size_t &pendingNext, const bool *stop);
    // (2026-10-28) What each structure holds, in bytes (harness `kessler mem`; approximate for maps / deques).
    void memReport(std::vector<std::pair<std::string, double>> &out) const;
    // (2026-10-29) A snapshot: the world's state at its frontier, between steps (no journal, an empty outbox). loadState
    // expects a world built and reset from the same inputs (roster, settings, start): the snapshot's key is the world hash.
    bool saveState(std::vector<uint8_t> &out) const;
    bool loadState(std::FILE *f, std::string &why);

private:
    uint32_t addRecord(const PoolRec &r);
    bool applyOne(Event ev, std::vector<uint32_t> *slots = nullptr);
    struct BlastHit
    {
        double t = 0.0;
        uint32_t ref = kNoRef, prj = kSmallRef; // the satellite; the piece's record, or a small fragment
        uint32_t src = 0, seed = 0;             // the breakup's event index
        float v = 0.0f, m = 0.0f;
        bool operator>(const BlastHit &o) const
        {
            return t != o.t ? t > o.t : (ref != o.ref ? ref > o.ref : seed > o.seed);
        }
    };
    void blastChain(size_t evIdx, const std::vector<uint32_t> &slots);
    std::vector<uint32_t> blastNear(const State &c, double t, uint32_t except) const;
    double blastHits(size_t evIdx, const std::vector<uint32_t> &slots, const std::vector<uint32_t> &nearRefs, double tEnd,
                     std::vector<BlastHit> &out) const;
    void addTornPieces(BreakupResult &br, uint32_t ref, uint32_t seed) const;
    // dv: the push along its track of what hit it (m/s).
    void killRoster(uint32_t ref, double t, uint32_t eventIdx, double dv = 0.0);
    bool prepInputs(const Event &ev, int maxRec, ApplyPrep &p) const;
    void prepOutputs(const Event &ev, ApplyPrep &p) const;
    void planFragments(const BreakupResult &br, uint32_t refA, uint32_t refB, const State &sa, const State &sb, double t,
                       uint32_t seed, ApplyPrep &p) const;
    void commitFragments(ApplyPrep &p, uint32_t eventIdx, std::vector<uint32_t> *slots);
    void planSmall(const BreakupResult &br, const State &st, double t, uint32_t seed, ApplyPrep &p) const;
    void commitSmall(const ApplyPrep &p, uint32_t seed, Event &ev);
    void depositSmall(int32_t key, const ApplyPrep::Small &sm, uint64_t pseed);
    void flushDeposits();
    struct Deposit
    {
        double a, e, i, argp, w, m;
        uint64_t seed;
        int32_t key; // INT32_MIN: the grid; else a death bucket
    };
    std::vector<Deposit> depQueue;
    bool deferDeposits = false;
    ApplyPrep *preAhead = nullptr;
    float lifeCell(int i, int j) const;
    void ensureLifeTable() const;
    mutable bool lifeTabFull = false;
    BreakupSizes sizesFor(uint32_t refA, uint32_t refB, int maxLarge) const;
    int kindOf(uint32_t ref, double h) const;
    int struckPart(uint32_t ref, uint32_t seed) const;
    void addStructuralPieces(BreakupResult &br, uint32_t ref, int side, uint32_t seed) const;
    // Clusters.
    struct Plane // one orbital plane of clusters
    {
        uint32_t i0 = 0, i1 = 0;
        double raan = 0.0, incl = 0.0, R = 0.0, n = 0.0;
        bool sso = false;
        std::vector<std::pair<float, uint32_t>> byPhase; // its clusters (u0, first member) by phase
    };
    std::vector<Plane> planes;           // built by reset() from the roster
    double crossBound[3] = {0, 0, 0};    // the greatest 1 / cos(half the crossing angle): inclined pair, mixed, SSO pair
    std::vector<uint16_t> planeOf;       // of each roster satellite (0xFFFF: no cluster)
    void buildPlanes();
    struct Chain // what stepEvents still has to do in this step
    {
        double t = 0.0;
        uint32_t a = kNoRef, b = kSmallRef;
        uint32_t src = 0, seed = 0;
        float v = 0.0f, m = 0.0f, dv = 0.0f;
        double trim = 0.0;
        bool operator>(const Chain &o) const { return t != o.t ? t > o.t : (a != o.a ? a > o.a : b > o.b); }
    };
    std::vector<Chain> chain;            // a min-heap, empty between steps
    double chainEnd = 0.0;               // nothing lands later: the step's end
    void drainChain(double upTo);
    void cascadeHits(const Event &ev, ApplyPrep &p) const;
    struct Direct
    {
        uint32_t a, b;
        double t;
    };
    void directPairs(uint32_t a, uint32_t b, double t, double trim, std::vector<Direct> &out) const;
    bool nodeGeom(uint32_t a, uint32_t b, double t, struct NodeGeom &g) const;
    void touchContact(const Contact &c);
    void pushChain(const Chain &c);
    void scheduleContacts(uint32_t ref, double t);
    void clusterOps(double t0);
    std::vector<Event> sampleCrossings(double t0, double t1, uint64_t stepK, double avoidance);
    double curTrim = 0.0;                // the trim of the mate drainChain is breaking up
    bool inStep = false;                 // applyBatch drains the chain between its events
    PoolRec recordFromState(const State &st, double t, uint32_t parentRef, const glm::dvec3 &dv) const;
    double deathTime(const PoolRec &r, double t) const;
    // Seconds until (a, e) with ballistic coefficient cdAm decays, from time t. Once the scripted storm is over
    // (its density factor is exactly 0 from 12 days on) it depends on the orbit and cdAm alone: a lazily filled
    // table (perigee-weighted height x log cdAm, log-interpolated), since a breakup makes up to ~110 of these.
    double lifetime(double t, double a, double e, double cdAm) const;
    mutable std::vector<float> lifeTab; // log(seconds); NaN = not yet computed

    // The journal (rollback): what each change overwrote.
    enum JOp : uint8_t
    {
        J_POOL,      // pool[a] was rec
        J_GEN,       // poolGen[a] was b
        J_RDEAD,     // rosterDead[a] was b
        J_REND,      // rosterEnd[a] was b
        J_RDECAY,    // rosterDecay[a] was b
        J_FREE_PUSH, // a pushed on poolFree
        J_FREE_POP,  // a popped from poolFree
        J_HEAP_PUSH, // (b = sec, a = slot, c = gen) pushed on the release heap
        J_HEAP_POP,  // ... popped from it
        J_GRID,      // a deposit into the grid (d[], seed b): undone by its negative
        J_BUCKET,    // a deposit into death bucket a
        J_RETIRE,    // death bucket a left the grid (bucket)
        J_LAW,       // law[a] was (b = man0 | man1 << 32, c = drag, d[0] = kick)
        J_CON_PUSH,  // (d[0] = t, a, c = b) pushed on the contacts
        J_CON_POP,   // ... popped from them
    };
    struct JEntry
    {
        JOp op = J_POOL;
        uint32_t a = 0, c = 0;
        int64_t b = 0;
        PoolRec rec;
        double d[6] = {0, 0, 0, 0, 0, 0};
        std::shared_ptr<DeathBucket> bucket;
    };
    std::deque<JEntry> journal;
    size_t journalOff = 0;   // entries dropped from the front
    bool journalOn = false;
    // (2026-10-28) What a batch's commits change (applyBatch: a prepared event whose objects nobody touched since its
    // preparation takes its outputs without re-reading its inputs). Every write of a pool record or a roster
    // satellite's dead / end / decay second goes through jPool / jSimple, so they mark it.
    std::vector<uint32_t> poolTouch, rosterTouch;
    uint32_t touchEpoch = 1;
    void touchPool(uint32_t slot)
    {
        if (slot >= poolTouch.size())
            poolTouch.resize(std::max<size_t>(slot + 1, poolTouch.size() * 2), 0);
        poolTouch[slot] = touchEpoch;
    }
    void touchRoster(uint32_t i)
    {
        if (i >= rosterTouch.size())
            rosterTouch.resize(std::max<size_t>(i + 1, roster.size()), 0);
        rosterTouch[i] = touchEpoch;
    }
    bool touchedSince(uint32_t ref, uint32_t epoch) const
    {
        if (ref == kNoRef || ref == kSmallRef)
            return false;
        if (ref & kPoolBit)
        {
            const uint32_t j = ref & ~kPoolBit;
            return j < poolTouch.size() && poolTouch[j] >= epoch;
        }
        return ref < rosterTouch.size() && rosterTouch[ref] >= epoch;
    }
    void jPool(uint32_t slot)
    {
        touchPool(slot);
        if (journalOn)
        {
            JEntry e;
            e.op = J_POOL;
            e.a = slot;
            e.rec = pool[slot];
            journal.push_back(std::move(e));
        }
    }
    void jSimple(JOp op, uint32_t a, int64_t b = 0, uint32_t c = 0)
    {
        if (op == J_RDEAD || op == J_REND || op == J_RDECAY)
            touchRoster(a);
        if (journalOn)
        {
            JEntry e;
            e.op = op;
            e.a = a;
            e.b = b;
            e.c = c;
            journal.push_back(std::move(e));
        }
    }
    void jLaw(uint32_t i)
    {
        touchRoster(i);
        if (journalOn)
        {
            JEntry e;
            e.op = J_LAW;
            e.a = i;
            e.b = (int64_t)((uint64_t)law[i].man0 | ((uint64_t)law[i].man1 << 32));
            e.c = law[i].drag;
            e.d[0] = (double)law[i].kick;
            journal.push_back(std::move(e));
        }
    }
    void jContact(JOp op, const Contact &q)
    {
        if (journalOn)
        {
            JEntry e;
            e.op = op;
            e.a = q.a;
            e.c = q.b;
            e.d[0] = q.t;
            journal.push_back(std::move(e));
        }
    }
    void jDeposit(JOp op, uint32_t key, double a, double ecc, double incl, double argp, double weight, double massKg,
                  uint64_t seed)
    {
        if (journalOn)
        {
            JEntry e;
            e.op = op;
            e.a = key;
            e.b = (int64_t)seed;
            e.d[0] = a, e.d[1] = ecc, e.d[2] = incl, e.d[3] = argp, e.d[4] = weight, e.d[5] = massKg;
            journal.push_back(std::move(e));
        }
    }
    friend void endObject(World &w, uint32_t ref, double t, bool keepWeighted);
};
void endObject(World &w, uint32_t ref, double t, bool keepWeighted);

// The orbit elements the CPU mirror (satOrbitStateAt) takes for a roster object / a pool record.
SatOrbitElems rosterOrbitElems(const RosterObj &o, double raanAnchorT);
SatOrbitElems poolOrbitElems(const PoolRec &r, uint32_t poolIndex);
// A pool record's tumble axis (sat_orbit.comp poolTumbleAxis: a uniform direction from its index).
glm::dvec3 poolTumbleAxis(uint32_t poolIndex);

// Lowers the calling thread's priority (the engine runs beside the frame loop). No-op off Windows.
void lowerThreadPriority();
// The engine's parallel parts on every core but one (a replay or a computation the player is waiting for), else half.
void setEngineThreadsWide(bool wide);

// The storm's scripted history: which satellites the Carrington-class storm kills (by altitude and
// inclination), when, and the dead formation members bumping their neighbours. Deterministic.
std::vector<Event> stormSeedEvents(const World &w, double arriveT, uint64_t seed);
// The order a world applies its pending events in (from index `from` on): by engine step, then the scripted events,
// the engine's, the player's, then by time. simulate() applies a step's events in that order.
void sortPending(std::vector<Event> &pending, size_t from, const World &w);
} // namespace kessler
