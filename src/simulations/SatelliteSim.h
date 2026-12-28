#pragma once
#define GLFW_INCLUDE_VULKAN
#define GLFW_INCLUDE_NONE // see VulkanContext.h — must be repeated at every raw glfw3.h include site
#include "Cinematic.h"
#include <array>
#include <cstddef>   // offsetof (GpuCloudParams offset asserts)
#include <GLFW/glfw3.h>

#define GLM_FORCE_DEPTH_ZERO_TO_ONE
#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include "../Simulation.h"
#include "../Phone.h"
#include "../UIRenderer.h" // WindowChrome — used by member state below (needs complete type)
#include "UIPlotWidget.h"  // PlotViewState — used by Trace & Kessler Tracker
#include "../PhoneInput.h" // phone mode: fingers, the attitude sensor (web/MOBILE.md)
#include "../UiText.h"   // tx(Txt::...): the UI text table (src/text/ui_text_en.inc)
#include "SatModel.h"      // attitude groups, satellite models, baked lobes (lighting overhaul)
#include "SatPhotometry.h" // earthshine table axes (satTypeBuf layout)
#include "SatTrace.h"      // magnitude trace + CSV export (benchmarking M9)
#include "Refraction.h"   // refraction, mirages, turbulence (2026-10-26)
#include "SpaceWeather.h"  // aurora activity over sim time + the oval (2026-10-03)
#include "Kessler.h"       // Kessler syndrome: breakups, the debris pool, the cascade (2026-10-16)
#include "Weather.h"       // weather events: storm objects (2026-10-22, .plans/WEATHER_EVENTS_PLAN.md)
// Haboobs retired (2026-11-06, Weather v2: the user, they never looked right and their spawning caused issues): no dust
// walls, no haboob events. SatelliteSimHaboob.cpp's fills return nothing; the march binds its dust-free pipeline.
inline constexpr bool kHaboobsRetired = true;     // Weather v2: the one wind (2026-11-06)
#include "Wildfire.h"   // (and Biome.h)         // the land-cover map for the weather hazards (2026-10-23)
#include "StormClimatology.h"
#include "SegVec.h"        // kEvents: a segmented vector (no reallocation hitches, 2026-10-21)
#include "SatBench.h"      // shared sample schema + bulk export (benchmarking M10)
#include "SatMeshRenderer.h"
#include "../VideoRecorder.h" // video export (SatelliteSimVideo.cpp, 2026-10-25)
#include "SatEnvProbes.h" // Phase 4: satellite meshes (model viewer; scene pass in 4c)
#include "SkyEvents.h"    // the Sky events window (2026-10-27)
#include "LunarBases.h"   // the lunar bases' solar-array glints (2026-10-27)
#include "Meteors.h"      // meteor showers and the sporadic background (2026-10-27)
#include "Comets.h"       // comets: orbits, brightness, tails (2026-10-27)
#include "Nlc.h"          // noctilucent clouds from launch exhaust (2026-11-16)
#include "LightningBolt.h" // a lightning flash's channel as geometry (2026-11-21)
#include <filesystem>
#include <memory>

// Forward declaration only — savePerfSnapshot/buildPerfSnapshotJson are the sole users and both
// live in SatelliteSimUI.cpp, which includes the real header. Pulling all of nlohmann/json.hpp in
// here would put it in every TU that touches this simulation for two method signatures.
#include <nlohmann/json_fwd.hpp>

// Automation harness (docs/HARNESS.md). Only pointers/refs cross this header, so the full Harness.h
// (and nlohmann/json.hpp with it) stays out of every file that includes SatelliteSim.h.
class Ambience; // SatelliteSimAmbience.cpp / Ambience.h
namespace music
{
class Library; // MusicAnalysis.h: the soundtrack's key, for the ambience's tonality
}

namespace harness
{
class Runner;
struct Active;
struct Command;
enum class Status;
} // namespace harness
struct SatLobeMapScene; // SatLobeMap.h: the lobe explorer's map scene

// The knockout table and settings tab names live in SatelliteSimUI.cpp; the harness reads them by
// name through these (docs/HARNESS.md: `knockout`, `ui open settings tab=...`).
int debugToggleTableSize();
bool debugToggleAt(int i, uint32_t &bit, const char *&label, const char *&jsonKey);
int settingsTabIndexByName(const std::string &name); // -1 if none (case-insensitive)
const char *settingsTabName(int i);
bool settingsTabIsAdvanced(int i);   // behind Display > "Show advanced settings"

#include <string>
#include <vector>
#include <deque>
#include <map>
#include <unordered_map>
#include <unordered_set>
#include <cstdint>
#include <cstddef> // offsetof — GpuSatListHeader's layout asserts
#include <cmath>
#include <algorithm>
#include <functional>
#include <thread>
#include <future>
#include <atomic>
#include <mutex>
#include <condition_variable>
#ifndef SAT_TERRAIN_STREAM
#define SAT_TERRAIN_STREAM 0   // 1 where ground tiles can be fetched: the browser build (web/CMakeLists.txt), Windows (CMakeLists.txt, src/TileFetch.cpp)
#endif
#include <chrono>

// The UI kit's Clay types (clay.h itself is included by the .cpp files that build UI).
struct UIMetricItem;
struct UITableColumn;
struct UITableCell;
struct UITableRowOpts;
struct UIDataRow;
struct Clay_ElementDeclaration;
struct Clay_FloatingElementConfig;
struct Clay_CornerRadius;

// ── Maximum satellites per frame ──────────────────────────────────────────────
static constexpr uint32_t MAX_SATELLITES = 10'000'000;

// ── Satellite attitude model ───────────────────────────────────────────────────
enum class AttitudeMode
{
    NadirPointing,     // flat face toward Earth (Starlink bus/antenna) — brief intense flares
    SunTracking,       // panel normal tracks sun for power — opposition flares
    Tumbling,          // uncontrolled random tumble — chaotic flashes (debris)
    Perpendicular,     // 90° to primary surface in the nadir plane — along orbital track
                       // (secondary only: normal = cross(surfN0, satNadir))
    AntiNadir,         // facing away from Earth center — deep-space-pointing radiator panels
                       // (secondary only: normal = -satNadir)
                       // Brightest to observers at the satellite's horizon; nearly invisible
                       // to observers directly beneath (at satellite's zenith), because the
                       // radiator face points away from them toward cold space.
    FlatMirror45,      // flat mirror oriented to reflect sunlight straight toward Earth center.
                       // Normal = normalize(sunDir + satNadir) — bisects incoming sun and
                       // outgoing nadir directions.  The reflected beam hits the ground below
                       // the satellite; angle between mirror and nadir ≈ 45° when sun is
                       // on the orbital horizon.  Models space-mirror illumination proposals
                       // (e.g. Reflect Orbital 55m mirrors).
    TargetedReflector, // as FlatMirror45 but aimed at a specific ground point on the terminator
                       // rather than straight down.  Target parametrized by SatOrbit::targetTerminatorAngle
                       // (radians along the terminator great-circle).  Each satellite's mirror
                       // normal is: normalize(sunDir + toTarget), so that reflected sunlight
                       // hits the chosen surface spot.  Multiple satellites sharing the same
                       // angle converge their beams onto one ground location — focused illumination.
    KnifeEdge,         // roll around the along-track (velocity) axis to put the sun edge-on
                       // to the flat panel, minimising its reflective cross-section.
                       // Picks whichever of the two edge-on orientations requires less roll
                       // from nadir, then clamps to ±kKnifeMaxRollDeg (solar panel gimbal limit).
                       // Models the SpaceX roll-angle adjustment adopted in 2020 (Mallama 2023):
                       // ~90% brightness reduction at standard distance when unclamped.
    SunPerp,           // normal = normalize(cross(sunDirECI, satNadir))
                       // Panel is edge-on to the sun AND edge-on to nadir; normal points
                       // perpendicular to the sun-nadir plane.  Used for thermal radiator panels
                       // on nadir-locked buses (e.g. AI1 datacenter): the bus yaws so solar
                       // panels face the sun, which constrains the hard-mounted radiators to
                       // this orientation.  irr = |dot(sun, normal)| = 0 always — the radiator
                       // intentionally never receives direct sunlight (correct thermal design).
                       // Visual contribution is through the overall diffuse scatter parameter.
    SunTrackingTilted, // flare mitigation: as SunTracking, but the sun-facing normal is pitched
                       // away from nadir toward zenith by the global flareMitigationTiltDeg
                       // setting, so the specular lobe (and the Earthshine reflect term in
                       // sat_flare.comp) point up and away from the ground instead of straight
                       // down at twilight. Pure rotation of sunDirECI within the plane it spans
                       // with zenith (-satNadir), so dot(result, sunDirECI) == cos(tiltDeg)
                       // exactly — that cosine IS the operator's real power loss vs. optimal
                       // sun-facing (Lambert's cosine law), used to compute the "power output"
                       // readout in the satellite selection panel. tiltDeg=0 is bit-identical to
                       // plain SunTracking. Used by the SpaceX AI Sats (datacenter) primary
                       // surface — see loadHardcoded()/constellations.json.
};

// ── Display unit system (right HUD panel altitude readout, settings Display tab) ──
enum class UnitSystem
{
    Metric,   // km
    Imperial, // mi
};

// NEW-7 (RELEASE_v1_1_PLAN.md) — Settings > Display "Frame limiter". Off/Cap30/Cap60/Cap120 all
// use VkPresentModeKHR MAILBOX/IMMEDIATE (uncapped submission) and rely on App::mainLoop's
// sleep-based pacing (see Simulation::targetFpsCap) for the numeric caps; VSync uses FIFO and
// needs no manual pacing at all. See VulkanContext::presentModePreference for the present-mode
// side of this.
enum class FpsCapMode
{
    Off, // uncapped, present mode IMMEDIATE (tearing allowed) — max perf regardless of comfort
    Cap30,
    Cap60,
    Cap120,
    VSync, // default — FIFO, paced by the display's own refresh rate
};

// UC1 (RELEASE_v1_1_PLAN.md) — Settings > Display graphics preset. Applying a named preset
// (anything but Custom) overwrites debugDisableMask, renderScale, and the "advanced" Clouds/
// Ocean/Terrain/Aurora sliders wholesale — see SatelliteSim::applyGraphicsPreset for the table.
// Custom is not user-selectable directly; it is set automatically the instant any of those
// advanced sliders is edited by hand (see buildCloudSliderRows), and simply means "trust
// whatever is currently loaded/set — don't overwrite it with a preset table."
enum class GraphicsPreset
{
    Planetarium, // Low without the clouds (2026-12-23; until then a flat Earth, SKY_LITE), nor plumes, nor smoke. The
                 // first-run seed for integrated GPUs (seedGraphicsPresetFromDevice).
    Low,         // Medium's effects (volumetric clouds, aurora, beams, fog, terrain detail) at 50% render scale
    Medium,      // mainstream discrete GPU — volumetric clouds/terrain at reduced budgets, 67% render scale
    High,        // today's tuned defaults
    Ultra,       // uncapped for showcase/screenshots
    Custom,      // user has hand-edited an advanced slider since the last named preset was applied
    Potato,      // below Planetarium — very weak GPUs / MoltenVK translation. Atmosphere scattering,
                 // the scene-depth pass, and the beam/sky-glow loops are ALL knocked out; 0.5 render
                 // scale. Appended after Custom on purpose: the persisted int index (saveSettings
                 // writes (int)graphicsPreset) of every pre-existing preset stays unchanged.
};

// ── Orbit distribution type ────────────────────────────────────────────────────
enum class OrbitDistribution
{
    Walker,      // regular Walker constellation: numPlanes planes × perPlane satellites
    RandomShell, // randomly distributed: random RAAN, random incl in [0, incl], jittered alt
    Disk,        // ring or concentric disk in a fixed orbital plane (incl + raan)
                 // Set alignTerminator=true to auto-derive the plane from sunDirECI
    Shells,      // a filed table of shell groups (ShellGroup), e.g. Starmind's FCC Table 1:
                 // each group = shells over an altitude range x planes x satellites per plane
    List,        // individual named members, each with its own elements and type (ConstMember):
                 // the real GEO belt (data/geo_satellites.json), 2026-10-20
};

// One member of a "List" constellation (2026-10-20, issue 20261020_190331 "GEO Satellites"): a real,
// named satellite with its own elements and type. A geostationary member is given by its sub-satellite
// longitude (geo): buildOrbits() puts it at the geostationary radius with a mean motion equal to the
// Earth's rotation rate and its phase solved so it sits over that longitude at every time (see there).
struct ConstMember
{
    std::string name;
    std::string operatorName; // "operator" in the file
    std::string cls;          // "class": the type key (large, medium, small, weather, spinner, ...)
    std::string purpose;      // comsat, weather, relay, navigation, ...
    uint32_t typeIdx = 0;
    bool geo = false;         // lonDeg is the sub-satellite longitude; altM / raan / u0 are derived
    float lonDeg = 0.0f;      // degrees east (geo)
    float altM = 0.0f;        // non-geo: altitude (m)
    float incl = 0.0f;        // radians
    float raan = 0.0f;        // radians (non-geo; geo: a hashed node, the inclination is tiny)
    float u0 = 0.0f;          // radians at J2000 (non-geo)
};

// One row of a "Shells" constellation: `shells` shells evenly spread over [altMin, altMax], each
// with `planes` planes of `perPlane` satellites. Non-SSO groups are Walker shells (RAAN evenly
// spread, each shell's planes staggered by 1/shells of a plane gap), the inclination running
// linearly from inclMin to inclMax across the shells. SSO groups take each shell's J2
// sun-synchronous inclination and put their planes about the dusk terminator node (LTAN 18:00):
// two planes = the 18:00 + 06:00 "X-ring".
struct ShellGroup
{
    float altMinM = 0.0f, altMaxM = 0.0f;
    float inclMin = 0.0f, inclMax = 0.0f; // radians; ignored when sso
    int shells = 1, planes = 1, perPlane = 1;
    bool sso = false;
};

// Data-driven attitude types (AttTarget, AttLaw, JointMode, AttitudeGroup, GpuAttGroup) live in
// SatModel.h — they are shared with satellite models (lighting overhaul Phase 2/3).

// ── One reflective surface of a satellite ─────────────────────────────────────
// A SatelliteType is composed of a primary surface plus an optional secondary
// surface (e.g. radiator panels perpendicular to solar panels) and an optional
// isotropic diffuse floor (structural body scatter).
// Orientation comes from EITHER the legacy `attitude` mode (group < 0) OR an explicit mount:
// `group` indexes SatelliteType::groups and `normal` is the body-frame surface normal.
// resolveAttitude() converts the legacy form into the explicit one.
struct SurfaceSpec
{
    AttitudeMode attitude; // legacy orientation mode — used only while group < 0
    float specExp;         // specular exponent (0 = Lambertian diffuse)
    float weight;          // contribution weight relative to primary (0 = disabled)
    int group = -1;        // index into SatelliteType::groups; -1 = not yet resolved (legacy)
    glm::vec3 normal{0.0f, 0.0f, 1.0f}; // body-frame normal within that group
};

// ── Per-type satellite parameters (CPU-side, drives GpuSatType) ───────────────
struct SatelliteType
{
    std::string name;
    glm::vec3 baseColor;   // visual tint
    float crossSectionM2;  // total reflective area (m²); brightness ∝ sqrt(area/10)
    SurfaceSpec primary;   // always active (solar panels, antenna face, etc.)
    SurfaceSpec secondary; // optional second surface — set weight=0 to disable
    float diffuse;         // isotropic Lambertian floor: always visible fraction [0,1]
                           // models structural body scatter; applied after litFactor
    float mirrorFrac;      // fraction of primary surface that is near-perfect mirror [0,1]
                           // adds ultra-narrow specular spike (MIRROR_BOOST×) on top of Phong lobe
                           // 0.0 = no mirror peak; 0.05 = Starlink; 0.15 = ISS solar panels
    std::vector<AttitudeGroup> groups = {}; // rigid groups; filled from JSON and/or resolveAttitude()
    // Phase 3 geometry model ("model": "<id>" in constellations.json). When set, `groups` comes
    // from the model, `lobes` holds its baked reflectance, and the legacy surface/cross-section
    // fields above are unused (baseColor stays the sprite tint).
    std::string modelId = {};
    std::vector<GpuSatLobe> lobes = {};
    int lobeBudget = 0; // the budget `lobes` was baked with (roster-size dependent; traces record it)
    // Phase 3b occlusion between parts: CPU form (the parity readout's evaluator) and GPU form
    // (packSatOcclusionGpu — `lobes` above already carry their sample ranges into it).
    SatOcclusion occlusion = {};
    GpuSatOcclusionPack occlusionGpu = {};
    // The loaded model itself (components, materials) — the mesh renderer draws it (Phase 4).
    std::shared_ptr<const SatModel> model = {};
    float meshRadiusM = 0.0f; // bounding radius of its triangles about their AABB centre (Phase 4d)
    float meshFill = 0.0f;    // mean projected area (surface / 4) over the bounding disc's (2026-10-07)
    float massKg = 0.0f;      // "mass_kg" (Kessler: collisions, drag); 0 = a default by model (kesslerTypeMass)
    // Kessler (round 2): what a breakup of this type leaves. Shares of its surface that are solar array /
    // radiator (the rest is structure), its mean projected area (surface / 4) and its bounding diameter.
    float debrisArrayShare = 0.0f, debrisRadiatorShare = 0.0f;
    float meanAreaM2 = 0.0f, sizeM = 0.0f;
    bool isModel() const { return !lobes.empty(); }
    bool isStarmindModel() const { return modelId.rfind("spacex_ai_sat", 0) == 0; }
};

// ── Constellation descriptor ───────────────────────────────────────────────────
// One entry per shell. Multiple shells can share the same SatelliteType.
// orbitStart/Count are filled by initConstellation() — do not set manually.
// buildOrbits()' random numbers: the MSVC CRT rand() LCG (RAND_MAX 0x7FFF), one stream per
// constellation. Bit-identical to the rand() calls it replaced on Windows.
struct SatRng
{
    uint32_t s;
    static constexpr float kMax = 32767.0f;
    int next()
    {
        s = s * 214013u + 2531011u;
        return (int)((s >> 16) & 0x7FFFu);
    }
};

// One orbital plane of a constellation as buildOrbits() placed it (the orbit lines draw a ring per plane).
struct OrbitRing
{
    float raan = 0.0f; // rad; a sun-synchronous ring: at the roster's anchor (it advances at kSSOPrecRate)
    float incl = 0.0f; // rad
    float altM = 0.0f;
    bool sso = false;
};

struct ConstellationConfig
{
    std::string name;
    float altM;       // orbital altitude above surface (meters)
    float incl;       // Walker: fixed inclination; RandomShell: max inclination (radians)
    int numPlanes;    // Walker: number of planes; other: total satellite count
    int perPlane;     // Walker: satellites per plane; other: ignored (use numPlanes as total)
    uint32_t typeIdx; // index into satTypes[]
    bool enabled;     // visibility toggle (hot-swappable)
    OrbitDistribution distribution = OrbitDistribution::Walker;
    float altJitterM = 0.0f;      // RandomShell: ±altitude jitter; Disk: ±per-satellite alt scatter
    float raan = 0.0f;            // Disk: orbital plane RAAN (radians); ignored if alignTerminator
    bool alignTerminator = false; // Disk: derive incl+raan from sunDirECI at init time
    int numRings = 1;             // Disk: number of concentric rings (1 = single ring)
    float ringSpacingM = 0.0f;    // Disk: altitude step between consecutive rings (meters)
    std::vector<ShellGroup> groups; // Shells: the filed groups (numPlanes = their total, perPlane = 1)
    // Formation clusters (Walker, Disk, Shells): each plane's/ring's satellites fly in clusters of
    // clusterSize, the clusters evenly spaced. 1 = no clusters. Line: clusterSpacingM apart along
    // track. Ring: a passive Clohessy-Wiltshire relative orbit about the cluster centre (see
    // SatOrbit::formP), members evenly spaced in its phase; clusterRadiusM = its along-track
    // semi-axis (rho), clusterCrossK = cross-track / radial amplitude (sqrt 3 = a circle of radius
    // rho tilted 60 deg out of the orbit plane, 2 = circular in projection on the local horizontal,
    // 0 = the in-plane 2:1 ellipse).
    int clusterSize = 1;
    float clusterSpacingM = 1000.0f;
    bool clusterRing = false;
    float clusterRadiusM = 200.0f;
    float clusterCrossK = 1.7320508f;
    // Shells only: per-cluster scatter (uniform +-, deterministic per cluster) so a managed
    // constellation does not draw perfect lattices: altitude (m), along-track phase (fraction of the
    // gap between neighbouring clusters), node and inclination (rad). 0 = none.
    float clusterAltJitterM = 0.0f;
    float clusterPhaseJitter = 0.0f;
    // Shells only: Walker phasing F (< 0 = off: every plane starts at a random phase). Each plane of a shell
    // is advanced by F / planes of the gap between clusters over the plane before it; the shell's first
    // plane keeps its random start (shells at different altitudes slip past each other anyway).
    float walkerPhasing = -1.0f;
    float clusterRaanJitterRad = 0.0f;
    float clusterInclJitterRad = 0.0f;
    // Shells, sun-synchronous groups: each plane's node is offset from its terminator node (LTAN
    // 18:00 / 06:00) by up to +-raanSpread (the filed RAAN tolerance; 15 deg = 1 h of LTAN). Even: a
    // golden-ratio sequence over the entry's SSO planes (no clumps); random: uniform. 0 = tight nodes.
    float raanSpreadRad = 0.0f;
    bool raanSpreadRandom = false;
    // Brightness-mitigated variant ("type_mitigated" in constellations.json, 2026-11-30): the type the entry flies
    // while photometry.brightness_mitigation is on (applyConstMitigation); typeIdxBase = its "type". -1 = none.
    int typeIdxBase = -1;
    int typeIdxMitigated = -1;
    // List (2026-10-20): the members, one satellite each, in roster order (orbitStart + k = member k).
    std::vector<ConstMember> members;
    // Settings > Constellations groups the roster by this ("category" in constellations.json; empty =
    // inferred from the name and distribution, constCategoryOf()).
    std::string category;
    bool highlight = false;       // highlight mode: every above-horizon sat at least the census dot
    // Populated by initConstellation():
    uint32_t orbitStart = 0; // first index into satOrbits[]
    uint32_t orbitCount = 0; // number of orbits belonging to this constellation
    // Start state of this constellation's random stream in buildOrbits() (SatRng, an emulation of
    // MSVC's rand()). Recorded on the first build — the stream runs through the roster in order from
    // seed 1, exactly as the CRT rand() it replaced — so a rebuild after adding or removing another
    // constellation gives this one the same satellites. A constellation added later starts from a hash
    // of its name.
    uint32_t rngSeed = 0;
    bool rngSeeded = false;
    // Load-order index (set on the first build): the per-cluster jitter hash's key, so a rebuild after
    // removing an earlier entry leaves this one's clusters where they were.
    uint32_t defIndex = 0;
    // Roster sets (2026-11-30): "" = the main roster (constellations.json); else the id of the set file
    // (constellation_sets/<id>.json) the entry came from. Only the active set's entries are in `constellations`;
    // the others wait in constellationDefs and cost nothing per frame (rosterSet()).
    std::string set;
    bool everySet = false; // the "Collision debris" pseudo-constellation: in the roster whatever the set
    // Disk + alignTerminator: the plane's local time of the ascending node, hours ("ltan_h"; 18 = the dusk node,
    // 6 = the dawn node). Its node is the dusk anchor + (ltanH - 18) x 15 deg.
    float ltanH = 18.0f;
    // Orbit lines (2026-11-30, SatelliteSimOrbitLines.cpp): the entry's planes (filled by buildOrbits), whether
    // their rings are drawn ("orbit_lines" in the file, the ORB pill, settings.json) and the colour
    // ("orbit_color"; x < 0 = one from the palette by load order).
    std::vector<OrbitRing> rings;
    bool orbitLines = false;
    glm::vec3 orbitColor{-1.0f, 0.0f, 0.0f};
};

// Orbit lines: one instance per ring (orbit_line.vert's two attributes) and the draw's push constants.
struct GpuOrbitRing
{
    glm::vec4 ring;  // node (rad), inclination (rad), radius (m), 1 = sun-synchronous
    glm::vec4 color; // rgb, opacity
};
static_assert(sizeof(GpuOrbitRing) == 32, "GpuOrbitRing layout mismatch");
struct OrbitLinePC
{
    glm::mat4 camFromEci; // rotation ECI -> camera
    glm::vec4 obsEci;     // xyz the observer (ECI, m), w the sun-synchronous node advance since the anchor (rad)
    glm::vec4 proj;       // tan(fovY / 2), aspect, target width, height (px)
    glm::vec4 misc;       // segments per ring, opacity, fade start (m), fade end (m; 0 = none)
    glm::vec4 wide;       // x = half the line's width (px) where it is drawn as a ribbon (orbitLineRibbon_), else 0
};
static_assert(sizeof(OrbitLinePC) == 128, "OrbitLinePC layout mismatch");

// A roster set a player can switch to (Settings > Constellations, harness `roster set`): the main roster ("" id)
// and one per file in <exe dir>/constellation_sets.
struct RosterSetInfo
{
    std::string id;    // "" = the main roster
    std::string label; // the button's text
    std::string note;  // its tooltip
    uint64_t satellites = 0;
};

// ── GPU data structures ───────────────────────────────────────────────────────
// GpuSatInput (80 bytes/satellite, sat_orbit.comp → sat_flare.comp) was deleted in the lighting
// overhaul's Phase 1 (.plans/SAT_LIGHTING_PLAN.md): sat_orbit.comp now evaluates the reflectance
// model itself and writes a pre-photometry record straight into satVisibleBuf, which
// sat_flare.comp then finishes IN PLACE. That removed a 160-byte write+read round trip per
// satellite per frame, plus the buffer itself (it was allocated at MAX_SATELLITES — 800 MB).


// Per-SatelliteType reflectance + attitude parameters, indexed by GpuSatOrbit::typeIdx. These used
// to be copied into every satellite's GpuSatOrbit record even though they only vary per type — at
// millions of satellites that duplication was most of the orbit record's bandwidth. std430,
// 336 bytes. Must match SatType in sat_orbit.comp exactly. lobeCount > 0 selects the Phase 3
// geometry-model reflectance (lobes [firstLobe, firstLobe+lobeCount) of satLobeBuf); 0 keeps the
// legacy two-surface path.
struct GpuSatType
{
    float baseColorR;
    float baseColorG;
    float baseColorB;
    float crossSection; // sqrt(crossSectionM2 / 10)

    float specExp0;
    float specExp1;
    float w1;      // secondary surface weight
    float diffuse; // isotropic Lambertian floor

    float mirrorFrac;
    uint32_t groupCount; // 1..kMaxAttitudeGroups
    uint32_t firstLobe;  // model types: first entry in satLobeBuf
    uint32_t lobeCount;  // model types: lobe count; 0 = legacy two-surface model

    glm::vec3 surfNormalT0; // primary surface normal, triad coordinates of its group
    uint32_t surfGroup0;
    glm::vec3 surfNormalT1; // secondary surface normal, triad coordinates of its group
    uint32_t surfGroup1;

    GpuAttGroup groups[kMaxAttitudeGroups];

    // Phase 3b occlusion between parts (model types only; occluderCount 0 = never occluded).
    glm::vec4 originT[kMaxAttitudeGroups]; // each group's rest hinge point, root triad coords
    uint32_t firstOccluder;                // first entry in satOccluderBuf
    uint32_t occluderCount;
    float meshRadius; // Phase 4d: bounding radius of the model's mesh (m); 0 = no model
    float meshFill;   // mean projected area / bounding disc area (sat_flare.comp's resolved size; 0 = legacy)
};
static_assert(sizeof(GpuSatType) == 416, "GpuSatType layout mismatch");
static_assert(offsetof(GpuSatType, surfNormalT0) == 48, "GpuSatType std430 offset");
static_assert(offsetof(GpuSatType, groups) == 80, "GpuSatType std430 offset");
static_assert(offsetof(GpuSatType, originT) == 336, "GpuSatType std430 offset");
static_assert(offsetof(GpuSatType, firstOccluder) == 400, "GpuSatType std430 offset");

// Leading block of satTypeBuf (SatTypeBuf in sat_orbit.comp), followed by the GpuSatType array.
// Holds the two photometry sliders the reflectance model needs. Both used to be read by
// sat_flare.comp from SatFlarePC; they moved with the model, and SatOrbitPC is already at the
// 128-byte push-constant floor. Rewritten every frame in recordCompute() (host-coherent, single
// frame in flight — same pattern as lightDomeBuf).
struct GpuSatTypeHeader
{
    float brightnessScale; // global flux multiplier
    float mirrorBoost;     // mirror peak multiplier
    // Phase 3b: occlusion is skipped for a satellite whose UNOCCLUDED raw flux (effectFlare units,
    // brightnessScale applied) is below this — occlusion only dims, so it cannot become visible.
    float occlusionFluxFloor;
    uint32_t occlusionOn;  // 0 = knockout bit kDebugBitSatOcclusion set
    // Phase 4: deltaT's low half — (simTime − epochT0) − (float)(simTime − epochT0) — so
    // sat_orbit.comp's orbitPhase() gets the orbit phase to ~1 m (SatOrbitPC is full).
    float deltaTLo;
    // Phase 4d: radians per screen pixel (vertical) — sat_orbit.comp turns each model satellite's
    // bounding radius into its on-screen size (GpuSatVisible::meshPx). 0 = meshes off (knockout /
    // Potato), so no satellite becomes a mesh candidate and no sprite fades.
    float meshPixelAngle;
    float pixelAngle;     // radians per screen pixel, always (the formation merge's cluster size)
    float formationMerge; // 0..1: an unresolved formation drawn as one point (photometry.formation_merge)
    // Kessler (2026-10-16): satellites from poolBase on are the pool's Keplerian records (kesslerBuf).
    uint32_t poolBase;    // = activeSatCount
    uint32_t poolCount;   // records on the GPU
    int32_t scenNowSec;   // whole seconds since the scenario epoch (negative before it)
    uint32_t poolWord0;   // kesslerBuf word of the first record
    // Per-constellation Show / Highlight bits (2026-10-20): bit (c & 31) of word (c >> 5) for constellation c,
    // up to kMaxConstellationBits. They replaced SatOrbitPC's two 32-bit masks, which silently dropped every
    // constellation past the 32nd (its satellites read bit 0..31 of some other entry: constIdx & 31).
    uint32_t constEnabled[8];
    uint32_t constHighlight[8];
    // Stations built module by module (2026-10-21): today in days since J2000 (1e9 = every part: the deployment era
    // off). A lobe whose build-date code (GpuSatLobe::distribution bits 8-31) is later carries nothing.
    float buildDays = 1e9f;
    // Tier 1 part-occlusion pre-cull (matches sat_flare.comp): conservative day/twilight/moon multiplier,
    // atmospheric extinction coeff, and the selected satellite (always queued for exact GPU parity).
    float occSkyFactor = 1.0f;
    float occExtinctCoeff = 0.0f;
    uint32_t occSelectedSatIdx = 0xFFFFFFFFu;
    // Which satellites are in sight (sat_orbit.comp occInView; ENU): the view's right and up over the tangent of its half
    // angles, its forward. occViewR.w: the flux from which one counts out of sight too (sky glow, ocean glints); occViewU.w > 0:
    // water can mirror the view; occViewF.w 0: no test.
    glm::vec4 occViewR{0.0f}, occViewU{0.0f}, occViewF{0.0f};
};
static_assert(sizeof(GpuSatTypeHeader) == 176, "GpuSatTypeHeader layout mismatch");

// Tier 1 part-occlusion work queues (sat_orbit.comp -> sat_occlusion_heavy/light.comp).
static constexpr uint32_t kMaxHeavyOccJobs = 4096u;
static constexpr uint32_t kMaxOccJobs = 262144u;
static constexpr uint32_t kSatOccHeavyBit = 0x80000000u;
static constexpr uint32_t kSatOccStarmindBit = 0x40000000u;

struct GpuSatOccJob
{
    glm::vec4 q0, q1, q2, q3; // posed SO(3) group frames F0..F3 as unit quaternions
    glm::vec3 satToObs;
    float litFactor;
    glm::vec3 satNadir;
    float rOverD;
    uint32_t visSlot;
    uint32_t typeIdx;
    float unoccTotal;
    float fluxScale;
    float unfoldP;
    float estAppMag;
    uint32_t flags;
    uint32_t pad0;
};
static_assert(sizeof(GpuSatOccJob) == 128, "GpuSatOccJob layout mismatch");

struct GpuSatOccListHeader
{
    uint32_t heavyCount, heavyDispatchX, heavyDispatchY, heavyDispatchZ;
    uint32_t lightCount, lightDispatchX, lightDispatchY, lightDispatchZ;
    uint32_t jobCount, overflowCount, pad0, pad1;
    uint32_t heavyIdx[kMaxHeavyOccJobs];
    uint32_t lightIdx[kMaxOccJobs];
};
static_assert(offsetof(GpuSatOccListHeader, heavyDispatchX) == 4, "heavyDispatchX offset");
static_assert(offsetof(GpuSatOccListHeader, lightDispatchX) == 20, "lightDispatchX offset");
static_assert(offsetof(GpuSatOccListHeader, heavyIdx) == 48, "heavyIdx offset");

struct SatOccPC
{
    glm::vec4 sunDirECI;
    uint32_t pad[28];
};
static_assert(sizeof(SatOccPC) == 128, "SatOccPC must be 128 bytes");
// The constellation index a satellite record carries is 8 bits wide (GpuSatOrbit::constIdx's low byte; Kessler
// pool / launch records' typeConst word), so 256 constellations is the ceiling.
static constexpr uint32_t kMaxConstellationBits = 256;

// A Kessler pool record as sat_orbit.comp reads it (16 words in kesslerBuf; see the shader's KesslerBuf).
struct GpuKepOrbit
{
    float M, argp, raan; // at the orbit epoch (sat_rebake.comp rewrites them)
    float n, a, e, cosI, sinI;
    float argpDot, raanDot, tumbleRate, tumblePhase;
    float flux;
    int32_t bornSec, deathSec;
    uint32_t typeConst; // type | constellation << 16 | flags << 24
};
static_assert(sizeof(GpuKepOrbit) == 64, "GpuKepOrbit must match sat_orbit.comp");

// The shared point-source model (shaders/include/point_style.glsl): apparent magnitude → point
// spread, for satellites, stars and planets alike. std140, rewritten every frame from the
// "Point ..." photometry sliders; bound as descSet binding 11 and starDescLayout binding 5.
struct GpuPointStyle
{
    float refMag;     // magnitude whose peak reaches 1 at the base PSF
    float gamma;      // display response: drawn flux ∝ flux^gamma
    float limitMag;   // faintest magnitude drawn
    float sigmaPx;    // base PSF sigma, pixels
    float sigmaMaxPx; // widest PSF sigma, pixels
    float satGainMag;  // satellites: exposure gain - adaptation (mag); sat_flare.comp writes DISPLAYED effectFlare
    float satPhysK;    // a model's mean pixel value pre-tonemap = satPhysK x raw flux / its area (px)
    float satResolved; // 0..1: a resolved satellite's sprite takes its model's surface brightness
    // The stars' naked-eye sky gate for satellites (sat_flare.comp, 2026-11-30): updateStars()'s Ilim / Ilim_pristine grid
    // (kSkyGateGu + 1 rows of elevation u x kSkyGateGa + 1 columns of bearing), packed 4 a vec4 (std140 float arrays
    // stride 16). skyGate: x = on, y = the pristine limit as a magnitude, z = mu0, w = the elevation span.
    glm::vec4 skyGate;
    glm::vec4 skyGateGrid[207]; // ceil(25 x 33 / 4)
    glm::vec4 px; // x = SatelliteSim::pxScale(), the pixels that cover one of a desktop monitor's
};
static_assert(sizeof(GpuPointStyle) == 48 + 208 * 16, "GpuPointStyle layout mismatch");
inline constexpr int kSkyGateGu = 24, kSkyGateGa = 32;
static_assert((kSkyGateGu + 1) * (kSkyGateGa + 1) <= 207 * 4, "skyGateGrid too small");

// satTypeBuf's second block: the earthshine table (earthLut in sat_orbit.comp), written once by
// createSatBuffers() from satphot::earthshineLut(). The GpuSatType array follows it.
struct GpuEarthshineLut
{
    glm::vec2 v[satphot::kEarthLutLambda * satphot::kEarthLutCos]; // (ln irradiance, tilt rad)
    // The SH plane-irradiance fit (satphot::earthshineShLut, ratios to the irradiance): earthShA/B/C.
    glm::vec4 shA[satphot::kEarthLutLambda * satphot::kEarthLutCos]; // sh0..3
    glm::vec4 shB[satphot::kEarthLutLambda * satphot::kEarthLutCos]; // sh4..7
    glm::vec4 shC[satphot::kEarthLutLambda * satphot::kEarthLutCos]; // sh8..10
};
static constexpr size_t kSatTypeArrayOffset = sizeof(GpuSatTypeHeader) + sizeof(GpuEarthshineLut);
static_assert(kSatTypeArrayOffset % 16 == 0, "GpuSatType array must stay 16-byte aligned (std430)");

// Two-stage record in a COMPACT list (Phase 1b): sat_orbit.comp appends a PRE-photometry record
// only for satellites that survive its horizon/enable cull, sat_flare.comp finishes each one in
// place. Slot order is arbitrary (atomic append) — satVisibleIdxBuf maps slot → satellite index.
// Between the two dispatches the fields mean:
//   flareIntensity = raw flux, rangeM = range (m); angularSize -1 = highlighted constellation
//   (census mode: sat_flare.comp raises it to at least highlightFlare), else 0
// After sat_flare.comp every entry has the final meaning below (flareIntensity 0 = culled by
// visThresh; still in the list, discarded by the vertex shaders). Also the star and planet record.
// Phase 4: the tint is packed to RGBA8 (packUnorm4x8) so the record carries the range, which the
// point draws write as their depth in the unified encoding (shaders/include/depth.glsl).
struct GpuSatVisible
{
    glm::vec3 skyDir;     // unit vector in ENU (x=East, y=North, z=Up)
    float flareIntensity; // [0, 1+]
    uint32_t color;       // tint, packUnorm4x8 — packVisibleColor()
    float angularSize;    // point sprite size hint (pixels)
    float rangeM;         // distance, m; 0 = at infinity (stars, planets)
    float meshPx;         // pre-photometry only (sat_orbit → sat_flare): the model's on-screen
                          // diameter in pixels, 0 = no model (Phase 4d mesh candidates)
};
static_assert(sizeof(GpuSatVisible) == 32, "GpuSatVisible layout mismatch");

// GLSL packUnorm4x8(vec4(c, 1)): the tint as the point shaders unpack it.
inline uint32_t packVisibleColor(const glm::vec3 &c)
{
    auto q = [](float v) { return (uint32_t)std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f); };
    return q(c.r) | (q(c.g) << 8) | (q(c.b) << 16) | (255u << 24);
}

// satListBuf (Phase 1b): the compact visible list's header. Reset every frame with
// vkCmdUpdateBuffer(kSatListHeaderReset); sat_orbit.comp appends and maintains the indirect args
// via atomicMax; sat_flare.comp fills `selected` and the selected* raw fields. The whole header is
// copied back to the host every frame (pickedVisibleBuf) for selection tracking, the real visible
// count and the GPU-parity readout. Must match SatListBuf in sat_orbit.comp and sat_flare.comp.
struct GpuSatListHeader
{
    uint32_t count;                   // offset 0  — append counter == compact list length
    uint32_t dispatchX, dispatchY, dispatchZ;     // offset 4  — VkDispatchIndirectCommand (sat_flare)
    uint32_t drawVertexCount, drawInstanceCount;  // offset 16 — VkDrawIndirectCommand (point draws)
    uint32_t drawFirstVertex, drawFirstInstance;
    GpuSatVisible selected;           // offset 32 — the selected satellite's final record, or zeros
    // offset 64 — the selected satellite's PRE-photometry values as sat_orbit.comp produced them
    // (benchmarking M2, GPU parity): raw flux before sky/extinction/pollution (flare units incl.
    // brightnessScale) and range. selectedFound = 1 when the selection was
    // in this frame's compact list at all (0 = culled below the horizon / constellation disabled).
    float selectedRawFlux;
    float selectedRangeM;
    uint32_t selectedFound;
    uint32_t selectedPad;
    // offset 80 — Phase 4d: satellites big enough on screen to draw as meshes (sat_flare.comp
    // appends every satellite past the CPU's nomination size; the CPU picks the largest next frame and
    // draws them in double precision). meshCandCount is the atomic counter, so it can exceed the
    // list: the CPU then raises the nomination size until the list holds them all again.
    uint32_t meshCandCount;
    uint32_t nearCandCount; // offset 84 — sat_orbit.comp's atomic counter of the satellites within nearRadiusM (below)
    uint32_t meshCandPad[2];
    struct MeshCandidate
    {
        uint32_t sat;      // satellite index
        float meshPx;      // its mesh diameter on screen (GPU float; the CPU recomputes in double)
        float effectFlare; // its sprite's final DISPLAYED flux before the fade (bloom seed matching)
        uint32_t sizeKept; // packHalf2x16(its sprite's size (px) before the fade, log2 of the share of the unresolved
                           // point's displayed flux it kept: sat_flare.comp's resolved-object factor)
    } meshCand[1024];
    // Close-range positions (2026-11-21, issue_20261121_160405 "satellites jitter around when you are up close").
    // sat_orbit.comp places a satellite in float: ~1-3 m of rounding at 7e6 m that changes every frame, i.e. degrees
    // of jitter for a point 11 m from the camera and a pixel at 2 km. It lists every satellite within nearRadiusM of
    // the eye (nearCand, atomic append); next frame the CPU evaluates the nearest kMaxNearExact of them (and always
    // the followed satellite) in double, relative to the eye the meshes are drawn from, and hands the vectors back
    // (nearSat / nearRel, written with vkCmdUpdateBuffer before the dispatch); the shader takes a listed satellite's
    // vector in place of its own subtraction. One frame of lag in WHICH satellites, none in WHERE.
    uint32_t nearCand[256];    // offset 96 + 16 * 1024
    uint32_t nearExactCount;   // entries of nearSat / nearRel in use
    float nearRadiusM;         // the listing radius (the CPU shrinks it while more than the list holds are inside)
    uint32_t nearPad[2];
    uint32_t nearSat[128];     // satellite index
    glm::vec4 nearRel[128];    // xyz: satellite - eye, ECI, metres
    uint32_t listEnd[2], capped, cappedAt; // a phone's (phone_list_tail.comp): where this list and the last one end, by turns; ends past the list's room, the last such
    uint32_t litCount, litBase, litRoom, litOn; // a phone's (SatelliteSim::phoneLit): the records with light in them, once more
                       // behind the list's room: how many, from where, for how many there is room, do glare_cluster and the draws go over them alone
};
static constexpr int kMaxNearCand = 256;  // = sat_orbit.comp NEAR_CAND_MAX
static constexpr int kMaxNearExact = 128; // = sat_orbit.comp NEAR_EXACT_MAX
// The GPU's candidate list, and how many of them the CPU draws as meshes. Until 2026-09-25 both were
// 64 and the list was filled in atomic-append (random) order: in the AI ring ~250 satellites are
// mesh-sized at once, so WHICH 64 got a mesh changed every frame and neighbours flickered between
// mesh and sprite. Now the list is complete (the nomination size adapts to keep it so), the CPU
// draws the largest kMaxMeshInstances, and the mesh fade-in size rises past the rest.
static constexpr int kMaxMeshCandidates = 1024;
static constexpr int kMaxMeshInstances = 256;

// Phase 4d: the satellites the CPU draws as meshes THIS frame and how much of each one's sprite
// remains (host-coherent, descSet binding 12, written in recordMeshScene before sat_flare runs), so
// the sprite fade and the mesh fade come from the same frame's geometry — no gap frame at the
// hand-off. sat_flare.comp only searches it for satellites already big enough to be meshes.
struct GpuMeshKeepList
{
    uint32_t count;
    float nominatePx; // sat_flare.comp lists satellites whose mesh spans more than this (px)
    uint32_t pad[2];
    // x = satellite, y = sprite keep, z = glare keep (float bits): the sprite's GLARE outlasts its point
    // and bloom (kGlarePointPx), so a mesh that is still point-like glares once, at its glint; w = that glint's
    // direction (review 28: octahedral, packSnorm2x16, observer ENU; 0 = the satellite's centre).
    glm::uvec4 entries[kMaxMeshInstances + 1];
};
static_assert(offsetof(GpuSatListHeader, nearCand) == 96 + 16 * kMaxMeshCandidates, "GpuSatListHeader layout mismatch");
static_assert(offsetof(GpuSatListHeader, nearExactCount) == 96 + 16 * kMaxMeshCandidates + 4 * kMaxNearCand, "near list offset");
static_assert(offsetof(GpuSatListHeader, nearRel) == offsetof(GpuSatListHeader, nearExactCount) + 16 + 4 * kMaxNearExact &&
              offsetof(GpuSatListHeader, nearRel) % 16 == 0, "near vectors offset (std430 vec4 alignment)");
static_assert(offsetof(GpuSatListHeader, listEnd) == offsetof(GpuSatListHeader, nearRel) + 16 * kMaxNearExact &&
              offsetof(GpuSatListHeader, listEnd) == 32 + 4 * 5012, "list ends offset (phone_list_tail.comp)");
static_assert(offsetof(GpuSatListHeader, nearCandCount) == 84, "near counter offset (inside the per-frame reset)");
static_assert(offsetof(GpuSatListHeader, meshCandCount) == 80, "mesh candidate offset");
static_assert(offsetof(GpuSatListHeader, dispatchX) == 4, "dispatch args offset");
static_assert(offsetof(GpuSatListHeader, drawVertexCount) == 16, "draw args offset");
static_assert(offsetof(GpuSatListHeader, selected) == 32, "selected offset (std430 vec3 alignment)");
static_assert(offsetof(GpuSatListHeader, selectedRawFlux) == 64, "selected raw offset");

// Mercury..Uranus — the naked-eye-relevant classical planets plus Uranus (mag ~5.7-5.9, right at
// the edge of the star catalog's own mag-6.5 floor). Neptune excluded: never naked-eye (~mag 7.8).
enum PlanetId
{
    kMercury = 0,
    kVenus,
    kMars,
    kJupiter,
    kSaturn,
    kUranus,
    kPlanetCount
};
extern const char *const kPlanetNames[kPlanetCount];

// Per-planet ephemeris state, recomputed every frame in updatePositions() from the Keplerian
// elements in SatelliteSim.cpp (kPlanetElements/keplerEclipticPos) — see "Subsystem: Planets" in
// CLAUDE.md. Distinct from GpuSatVisible: this is the astronomy (direction/distance/phase), not
// the render-ready record (brightness/color/size), which updatePlanets() derives from it each
// frame into planetBuf.
struct PlanetState
{
    glm::vec3 eciDir{0, 1, 0};  // unit vector from Earth toward the planet, ECI
    float distanceAU = 0.0f;    // Earth-planet distance (AU)
    float sunDistAU = 0.0f;     // Sun-planet distance (AU)
    float phaseAngleDeg = 0.0f; // Sun-Planet-Earth angle (illumination phase)
    glm::dvec3 geoEci{0.0};     // Earth -> planet, AU (J2000 equatorial = the sim's ECI)
    glm::dvec3 helioEci{0.0};   // Sun -> planet, AU
};

// Jupiter's Galilean moons (2026-10-27): entries kPlanetCount.. of planetBuf (drawn as points by the star pipeline,
// selectable like a planet). Positions from Meeus ch. 44 (low accuracy), SatelliteSimPlanets.cpp.
static constexpr int kGalileanCount = 4;
static constexpr int kPlanetBodyCount = kPlanetCount + kGalileanCount;
const char *planetBodyName(int body);   // a planet's or a Galilean moon's name
glm::vec3 planetPointColor(int planet); // its true mean colour (linear, max 1): the point and the disc's mean (SatelliteSimPlanets.cpp)
float planetApparentMagnitude(PlanetId id, double rAU, double deltaAU, double alphaDeg, double sinRingB = 0.0);

// Resolved planet discs (2026-10-27): mirror of shaders/include/planet_disc.glsl (std140, vec4s only).
struct GpuPlanetDisc
{
    glm::vec4 c, bx, by, pole, x0, sun, tint, lin, pt, ring, misc, pad;
};
static_assert(sizeof(GpuPlanetDisc) == 192, "GpuPlanetDisc layout");
struct GpuPlanetDiscUBO
{
    glm::uvec4 head;
    glm::vec4 tone;
    glm::vec4 moons[4];
    GpuPlanetDisc disc[kPlanetCount];
};
static_assert(sizeof(GpuPlanetDiscUBO) == 96 + 192 * kPlanetCount, "GpuPlanetDiscUBO layout");

// The turbulence warp's UBO (2026-10-28; 2026-11-03 the eddy-band field): mirror of shaders/turb_warp.frag's TurbWarp
// block (std140, 16-byte members).
struct GpuTurbWarpUBO
{
    glm::vec4 camR, camU, camF, up, screen, params, aniso, band, outer;   // camera axes and up in ECEF
    glm::ivec4 anc[6];   // per octave: the lattice anchor (mod 4096) in xyz, the absolute octave level (the seed) in w
    glm::vec4 frac[6];   // xyz the anchor's fraction, w 1 / the octave's angular cell (cells / rad)
    glm::vec4 oct[6];    // x log2 of the octave's cell (rad), y its on-screen fade, z its cell (px)
    glm::vec4 tab[64];
};
static_assert(sizeof(GpuTurbWarpUBO) == 16 * (9 + 6 + 6 + 6 + 64), "GpuTurbWarpUBO layout");

// What the disc renderer and the selection panel know about each body this frame (SatelliteSimPlanets.cpp).
struct PlanetView
{
    float angRadiusArcsec = 0.0f; // equatorial angular radius
    float discPx = 0.0f;          // equatorial radius on screen, px
    float share = 0.0f;           // 0 point .. 1 resolved disc
    float ringTiltDeg = 0.0f;     // Saturn: the rings' opening toward the Earth
    float cmLonDeg = 0.0f;        // central-meridian longitude (Jupiter: System II, west; others east)
    float extinction = 1.0f;      // updatePlanets: the line of sight's transmission (V)
    float extMag = 0.0f;
    float supp = 0.0f;            // updatePlanets: drawn intensity / (raw x extinction): day, Moon, light pollution
    float sinRingB = 0.0f;        // Saturn: the rings' tilt toward the Earth (the magnitude's ring term)
    float handScale = 1.0f;       // the disc's light x this at the hand-off (1 = physical)
    bool above = false;           // updatePlanets: above the (apparent) horizon
};
struct GalileanState
{
    float x = 0.0f, y = 0.0f, z = 0.0f; // the disc's local frame (equatorial radii): x the view's right, y its up, z toward the Earth
    float xWest = 0.0f, yNorth = 0.0f;  // the same offset on the sky: celestial west / north
    float mag = 99.0f;
    bool transit = false, occulted = false, eclipsed = false, shadowOnJupiter = false;
};

// Compute push constants (must match sat_flare.comp push_constant block exactly).
// GLSL std430 layout, vec3 aligned to 16 bytes:
//   enuX/Y/Z (vec4): offsets 0,16,32
//   sunDirECI (vec3): offset 48  (48 is 16-aligned ✓)
//   satCount  (uint): offset 60
//   obsECI    (vec3): offset 64  (64 is 16-aligned ✓)
//   pad       (float): offset 76
//   total: 80 bytes
struct SatFlarePC
{
    glm::vec4 enuX;      // East  basis in ECI (w unused)
    glm::vec4 enuY;      // North basis in ECI (w unused)
    glm::vec4 enuZ;      // Up    basis in ECI (w unused)
    glm::vec3 sunDirECI; // unit vector toward sun in ECI
    uint32_t satCount;
    glm::vec3 obsECI; // observer ECI position (meters) for shadow test
    // pad3/pad4 were brightnessScale and mirrorBoost, and selectedSatIdx was elevCutoff: the
    // horizon cull and the reflectance model (their only readers) moved into sat_orbit.comp in the
    // lighting overhaul's Phase 1; brightnessScale/mirrorBoost now ride in GpuSatTypeHeader.
    uint32_t selectedSatIdx; // satellite to mirror into GpuSatListHeader::selected; UINT32_MAX = none
    float meshSatIdx;        // Phase 4c: satellite drawn as a mesh this frame (-1 = none; exact as float
                             // below 2^24) — its sprite is scaled by meshSpriteKeep (the hand-off)
    // Photometry tuning — runtime-adjustable via the settings window.
    float daySuppression;  // sky background suppression ratio (mirrors DAY_SUPPRESSION)
    float meshSpriteKeep;  // Phase 4c: 1 - mesh fade for meshSatIdx's sprite
    float visThresh;       // visibility cull threshold (mirrors VIS_THRESH)
    float highlightFlare;  // fixed flare for constellation census (mirrors HIGHLIGHT_FLARE)
    float extinctionCoeff; // atmospheric extinction, magnitudes per airmass (reuses the slot that
                           // was lightPollution — see SatelliteSim::updateLightPollutionDome for
                           // why that moved to the lightDomeBuf SSBO instead of push-constant space)
    float moonSuppression; // sky background suppression ratio from moonlight (mirrors daySuppression's
                           // role, much smaller in practice — moon is ~14 magnitudes dimmer than the sun)
    float moonLight;       // the Moon's light relative to full (moonDirENU.w, the phase law), as updateStars() dims by
    glm::vec3 moonDirECI;  // unit vector from Earth toward Moon in ECI
    float sunRefIntensity; // was pad1 — S3 (RELEASE_v1_1_PLAN.md): soft ceiling reference so no
                           // satellite's effectFlare can render brighter than the sun; mirrors
                           // FlareSourcePC's own sunRefIntensity (SatelliteSim::sunFlareRefIntensity)
}; // total: 128 bytes
static_assert(sizeof(SatFlarePC) == 128, "SatFlarePC layout mismatch");

// Sky-background draw push constants (sat_sky.vert + sat_sky.frag / _lite / _minimal, via
// skyBgPipeLayout). Exactly 128 bytes — the Vulkan-guaranteed maxPushConstantsSize floor, which
// the oldest AMD integrated parts sit right at. Everything that used to trail past offset 128 here
// (debugDisableMask, screenSizePx, skyGlareVisibility, the four beam knobs, mwSuppressEased) was
// per-frame-uniform, so it moved into the CloudParams frame UBO (cloud_params.glsl / GpuCloudParams
// — sat_sky.frag already binds it) rather than a push constant. See the "Push-constant relief"
// block at the end of GpuCloudParams. The two per-draw flags that lived here (noTwinkle,
// manualTerrainTest) were only ever read by the point shaders, which now carry PointDrawPC below.
// GLSL std430 layout:
//   skyView    (mat4):  offset 0
//   fovYRad    (float): offset 64
//   aspect     (float): offset 68
//   gmst       (float): offset 72  — Greenwich Mean Sidereal Time (radians)
//   waveTime   (float): offset 76  — sim seconds; scales with time warp, pauses when paused
//   sunDirENU  (vec4):  offset 80   xyz=direction, w=sin(elevation)
//   moonDirENU (vec4):  offset 96   xyz=moon dir in ENU, w=illuminated fraction
//   obsECEFDir (vec4):  offset 112  xyz=observer ECEF unit vector, w=obsHeightOffset (m)
//   total: 128 bytes
struct SatDrawPC
{
    glm::mat4 skyView;         // ENU → camera space
    float fovYRad;             // vertical field of view (radians)
    float aspect;              // viewport width / height
    float gmst;                // Greenwich Mean Sidereal Time (radians)
    float waveTime;            // sim seconds for wave animation
    glm::vec4 sunDirENU;       // sun direction in ENU (xyz unit vec, w = sin(elevation))
    glm::vec4 moonDirENU;      // moon direction in ENU (xyz unit vec, w = illuminated fraction)
    glm::vec4 obsECEFDir;      // xyz = observer ECEF unit vector (lets sat_sky.frag convert ENU hit →
                               // ECEF → geographic lat/lon for texture UV); w = obsHeightOffset (m,
                               // user altitude offset above terrain — maxed with the GPU's own
                               // ground-height lookup as obsEffH). Despite the field's original "w
                               // unused" comment (stale — corrected here), it IS read.
}; // total: 128 bytes
static_assert(sizeof(SatDrawPC) == 128, "SatDrawPC layout mismatch");

// Point-sprite draw push constants — satellites (sat_point.vert/.frag via drawPipeLayout) AND
// stars/planets (star_point.vert/.frag via starPipeLayout). A separate, smaller struct from
// SatDrawPC so both point pipeline layouts declare a push-constant range that fits the 128-byte
// floor while still carrying the two per-draw flags (noTwinkle, manualTerrainTest) that genuinely
// cannot go in the frame UBO — noTwinkle differs between the star draw and the planet draw within
// one frame, and the comets' tail pass reads manualTerrainTest from the same struct. Each point shader declares
// only the prefix it reads (a push_constant block only has to be a contiguous PREFIX of the pushed
// bytes). GLSL std430 layout:
//   skyView    (mat4):  offset 0    — both verts
//   fovYRad    (float): offset 64   — both verts
//   aspect     (float): offset 68   — both verts
//   waveTime   (float): offset 72   — star_point.vert (twinkle phase)
//   noTwinkle  (float): offset 76   — star_point.vert; 1 on the planet draw only
//   moonDirENU (vec4):  offset 80   — star_point.vert (moon-disc star cull)
//   obsECEFDir (vec4):  offset 96   — star_point.vert (w = obsHeightOffset for atmFrac)
//   screenSizePx (vec2): offset 112 — sat_point.frag / star_point.frag (cloud/depth UV; always
//                                     ctx.swapExtent — point draws never render at renderScale<1)
//   debugDisableMask (uint): offset 120 — sat_point.frag (knockout bit 4096 only)
//   manualTerrainTest (float): offset 124 — both frags; 1 when the frame's depth attachment holds no
//                                     terrain (renderScale < 1 without the sky TAA path: buildPointDrawPC)
//   total: 128 bytes
struct PointDrawPC
{
    glm::mat4 skyView;
    float fovYRad;
    float aspect;
    float waveTime;
    float noTwinkle;
    glm::vec4 moonDirENU;
    glm::vec4 obsECEFDir;
    glm::vec2 screenSizePx;
    uint32_t debugDisableMask;
    float manualTerrainTest;
}; // total: 128 bytes
static_assert(sizeof(PointDrawPC) == 128, "PointDrawPC layout mismatch");

// ── Push constants for the rain particles (rain_particles.vert / .frag, include/rain_particles.glsl) ──
struct RainDrawPC
{
    glm::mat4 skyView;
    float fovYRad, dropLambda, screenW, screenH;   // dropLambda: the drops' Marshall-Palmer slope at the eye (1/mm)
    glm::vec4 eyeVel;      // xyz the eye's velocity (ENU, m/s), w the shutter (s)
    glm::vec4 params;      // x drops in level 0, y levels, z visibility gain, w the sky's exposure
    glm::vec4 obsECEFDir;  // xyz the observer's direction, w mode bits (1 diamond dust, 2 manual depth test)
};
static_assert(sizeof(RainDrawPC) == 128, "RainDrawPC layout mismatch");

// ── Near-field orbital micro-effects (SatelliteSimOrbitalFx.cpp, orbital_fx.vert/.frag, 2026-12-15 / 2026-12-16) ──
static constexpr uint32_t kMaxOrbitalVents        = 16;
static constexpr uint32_t kMaxOrbitalColls        = 16;
static constexpr uint32_t kOrbitalShardsPerColl   = 2048;
static constexpr uint32_t kMaxOrbitalPlumes       = 16;
static constexpr uint32_t kPlumeParticlesPerStage = 800; // 512 shear/skirt + 160 pad diverter flame + 128 pad sparks

struct OrbitalFxPC
{
    glm::mat4 skyView;
    float fovYRad, aspect, screenW, screenH;
    glm::vec4 sunDirExp;   // xyz = sunDirENU, w = skyExposure()
    glm::vec4 params;      // x = mode (0=vent, 1=shards, 2=plumeCone, 3=plumeParticles+ripples), y = count, z = manualDepth, w = animTimeSec
    glm::vec4 aux;         // x = plumeMieOn, y = dayness, z = 0, w = 0
};
static_assert(sizeof(OrbitalFxPC) == 128, "OrbitalFxPC layout mismatch");

struct GpuOrbitalVent
{
    glm::vec4 posR0;       // xyz = aft port (camera-relative ENU, m), w = r0 (m)
    glm::vec4 dirLen;      // xyz = unit aft axis (ENU), w = lenM (m)
    glm::vec4 opt;         // x = tanHalf, y = fluxScale (dSigma/dz), z = fadeStartM, w = rUm
    glm::vec4 colLit;      // rgb = sunlit/extinguished radiance factor, a = lit (0..1)
};
struct GpuOrbitalColl
{
    glm::vec4 posAge;      // xyz = CoM (camera-relative ENU, m), w = age (s)
    glm::vec4 uDirSv;      // xyz = unit vrel axis (ENU), w = svCore (m/s)
    glm::vec4 st0;         // x = weight0, y = mean0, z = sd0, w = tanC0
    glm::vec4 st1;         // x = weight1, y = mean1, z = sd1, w = tanC1
    glm::vec4 cwAxis;      // xyz = orbital radial up R (ENU), w = nM (rad/s)
    glm::vec4 alongLit;    // xyz = orbital along-track S0 (ENU), w = lit (0..1)
    glm::vec4 ampSeed;     // x = visual gain, y = parentRadiusM, z = fadeOut, w = uintBitsToFloat(seed32)
    glm::vec4 flashCol;    // rgb = prompt impact hot flash colour, w = hotFlashBoost
};
struct GpuOrbitalPlume
{
    glm::vec4 posR0;       // xyz = engine exit plane center (camera-relative ENU, m), w = cluster radius r0 (m)
    glm::vec4 dirLen;      // xyz = unit exhaust flow axis (-nose, ENU), w = analytical cone length lenM (m)
    glm::vec4 atm;         // x = pAtm = exp(-altM/7200), y = altM (m), z = tanHalf (pressure-driven), w = soot (0=methalox, 1=kerolox)
    glm::vec4 coreCol;     // rgb = inner incandescent core / Mach diamond tint, a = intensity scale
    glm::vec4 outerCol;    // rgb = outer mixing shear / vacuum mantle tint, a = engineCount
    glm::vec4 padPosH;     // xyz = pad ground contact point (camera-relative ENU, m), w = hAbovePadM (<0 if aloft)
    glm::vec4 padUpDiv;    // xyz = unit local up at pad (ENU), w = groundEffectStrength (0..1)
    glm::vec4 padDir;      // xyz = primary flame-trench axis (ENU, perp to padUp), w = uintBitsToFloat(seed32)
};
static_assert(sizeof(GpuOrbitalPlume) == 128, "GpuOrbitalPlume layout mismatch");
struct GpuOrbitalFxBuf
{
    GpuOrbitalVent  vents[kMaxOrbitalVents];
    GpuOrbitalColl  colls[kMaxOrbitalColls];
    GpuOrbitalPlume plumes[kMaxOrbitalPlumes];
};

// ── Lightning channels (SatelliteSimLightning.cpp, lightning.vert/.frag, 2026-10-05) ──
struct BoltDrawPC
{
    glm::mat4 skyView;
    float fovYRad, aspect, screenW, screenH;
    glm::vec4 params;    // x the sky's exposure, y "Lightning bolts" gain, z "Lightning glow" gain, w mode (0 channels, 1 glow)
    glm::vec4 params2;   // x highlight roll-off, yzw spare
    glm::vec4 spare;
};
static_assert(sizeof(BoltDrawPC) == 128, "BoltDrawPC layout mismatch");
struct GpuBoltSeg   // 32 B: a channel piece in its flash's local frame (t1, t2, up; metres from the origin)
{
    glm::vec3 p0;
    float w;            // brightness weight (order and position along its branch)
    glm::vec3 p1;
    uint32_t packed;    // bits 0-6 flash slot, 7-8 order, 9-20 arc / the tree's longest arc, 21-30 f along its branch
};
static_assert(sizeof(GpuBoltSeg) == 32, "GpuBoltSeg layout");
struct GpuBoltFlash   // 160 B, == BoltFlash in lightning_draw.glsl
{
    glm::vec4 o;      // xyz the origin (this frame's ENU about the eye, m), w intensity now
    glm::vec4 u;      // xyz up at the flash (ENU), w age (s)
    glm::vec4 t1;     // xyz the local frame's first tangent, w kind (0 in cloud, 1 to ground, 2 sprite, 3 spider under the base)
    glm::vec4 t2;     // xyz the second tangent, w the tree's longest arc (m)
    glm::vec4 m;      // x revealed arc (m), y the branches' share now, z 1 during the stepped leader, w spare
    glm::vec4 e[4];   // the cloud-glow emitters: xyz (ENU about the eye), w weight
    glm::vec4 b;      // x the cloud's base (m, local z from the origin), yzw the ground light's source
};
static_assert(sizeof(GpuBoltFlash) == 160, "GpuBoltFlash layout");

// ── Push constants for cloud_march.comp (half-res cloud compute pass, C15-perf) ──────────────
// Matches the layout(push_constant) block in cloud_march.comp exactly. A separate struct from
// SatDrawPC (own pipeline layout, own push-constant range) — carries only the fields the moved
// cloudMarch/cirrusMarch bodies actually use, plus obsEffH (CPU-computed; the compute shader has
// no elevation-texture lookup of its own, see recordCompute()).
//
// Exactly 128 bytes — the 128-byte maxPushConstantsSize floor (see SatDrawPC). The five tail
// fields that used to sit past offset 128 (debugDisableMask, beamMaxRangeM, showBeamDebugRays,
// beamSkyGlowGain, cloudShadowRangeM) are all per-frame-uniform and moved into the CloudParams
// UBO this shader already binds — see the "Push-constant relief" block at the end of
// GpuCloudParams. cloud_march.comp reads them as cloud.dbgDisableMask / cloud.beamMaxRangeM /
// cloud.showBeamDebugRays / cloud.beamSkyGlowGain / cloud.cloudShadowRangeM.
struct CloudMarchPC
{
    glm::mat4 skyView;
    float fovYRad;
    float aspect;
    float waveTime;
    float obsEffH;
    glm::vec4 sunDirENU;
    glm::vec4 moonDirENU;
    glm::vec4 obsECEFDir;
}; // total: 128 bytes.
static_assert(sizeof(CloudMarchPC) == 128, "CloudMarchPC layout mismatch");

// Tier 2 bounced-ray Cloud v2 mirror reflection pass (shaders/cloud_refl.comp).
struct CloudReflPC
{
    glm::vec4 satRelObs;    // xyz: satEcef - obsEcef in main camera ENU (m); w: CPU obsEyeH (m)
    glm::vec4 sunDirENU;    // xyz: sun dir in main camera ENU; w: unused
    glm::vec4 moonDirENU;   // xyz: moon dir in main camera ENU; w: moonIllum
    glm::vec4 obsECEFDir;   // xyz: main camera unit ECEF dir; w: main view pixAng (rad/px)
    int32_t rectX, rectY, rectW, rectH;
    uint32_t slotId;        // instance slot + 1 matching reflGbuf.w
    float farBlend;         // satellite-altitude far cloud layer share (0..1)
    float waveTime;         // simSecInDay
    float pad0;
    glm::vec4 pad1;
    glm::vec4 pad2;
}; // total: 128 bytes.
static_assert(sizeof(CloudReflPC) == 128, "CloudReflPC layout mismatch");

// ── Clouds v2 UBO (shaders/include/clouds_v2.glsl, CloudV2Params, std140) ─────────────────────
// .plans/CLOUDS_V2_PLAN.md. Every member is a vec4/mat4, so std140 and C++ agree by construction;
// the offsetof asserts below catch a reordering on this side. Keep the two in the same order.
struct GpuCloudV2Type
{
    glm::vec4 alt;   // x base (m), y top at full presence (m), z top fraction at zero presence, w base variation (m)
    glm::vec4 shape; // x extinction at density 1 (1/m), y erosion, z billow, w anvil
    glm::vec4 look;  // x multiple-scattering brightness, y ambient, z convective, w precipitation loading
};
static constexpr int kCloudV2Types = 5;
struct GpuCloudV2Params
{
    glm::mat4 prevSkyView;
    glm::vec4 prevObs;       // xyz previous observer ECEF unit vector, w previous tan(fovY/2)
    glm::vec4 obsDelta;      // xyz eye(now) - eye(prev), ECEF m; w previous aspect
    glm::vec4 anchorShape;   // xyz frac(anchor / period), w 1 / period
    glm::vec4 anchorDetail;
    glm::vec4 anchorCluster;
    glm::vec4 anchorCell;
    glm::vec4 frame;         // x frame index, y history valid, zw this frame's pixel in each 2x2
    glm::vec4 march;         // x base step, y growth per m, z max step, w max distance
    glm::vec4 light;         // x light length, y light steps, z MS extinction ratio, w MS contribution ratio
    glm::vec4 look;          // x coverage, y density, z detail, w ambient
    glm::vec4 look2;         // x ground bounce, y sun gain, z powder, w new-sample weight
    glm::vec4 phase;         // x/y forward g/weight, z/w backward g/weight
    glm::vec4 shell;         // x lowest base, y highest top, z debug view, w detail LOD start (m)
    glm::vec4 extra;         // x edge sharpness, y weather-lookup warp (rad)
    GpuCloudV2Type types[kCloudV2Types];
    glm::vec4 cover;         // x map value = clear, y map value = overcast, zw cos/sin of the map's drift
    glm::vec4 form;          // x wobble, y lean (m/m), z interior erosion kept, w column-edge softness
    glm::vec4 misc;          // x march budget (iterations), y moon key-light gain, z full rate (0/1), w mid-layer amount
    glm::vec4 storm;         // x storm feature scale, y storm erosion kept, z anvil amount, w deck base roughness
    glm::vec4 anchorStorm;   // the shape volume at period x storm scale (deep convection's lobes)
    glm::vec4 anchorStormDetail; // the detail volume at period x storm scale
    glm::vec4 motion;        // x the noise volumes' relative slide since last frame (m)
    glm::vec4 high;          // x amount, y 1/along-wind period, z along-wind offset (periods), w 1/across period
    glm::vec4 high2;         // x high-layer density
    glm::vec4 rain;          // x rain amount, y optics strength, z rain streaks at the eye
    glm::vec4 beam;          // x beam shaft gain (0 = the old drawn line), y beam haze, z beam light on
                             // cloud, w 1 / (1361 x beamGain): a beam's intensity -> reflecting area (m^2)
    glm::vec4 anchorMid;     // the shape volume at the mid layer's own period
    glm::vec4 atmo;          // x cloud sunlight Rayleigh gain, y twilight sky light, z mid-layer density, w beam lines
    glm::vec4 anchorFlow;    // the mesoscale volume at the flow period (the large swirls that bend the noise)
    glm::vec4 flow;          // x flow warp (m of displacement per unit of the normalised field), y layer spread
    glm::vec4 anchorCol;     // the Cb towers' lobe noise: xyz the storm shape anchor without wind, w their flow's phase
    glm::vec4 column;        // x Cb column amount, y lattice cell (m), z base radius (m), w storm cumulus top (m)
    glm::vec4 column2;       // x waist, y head flare (x base radius), z head drift (m), w lobe strength
    glm::vec4 anvil2;        // x anvil thickness (m), y anvil hang (m), z tower sparsity, w overshoot above the lid (m)
    glm::vec4 column3;       // x weather mip for the storm cumulus reach, y light LOD footprint (m), z cumulus
                             // top variation, w Cb fill
    glm::vec4 lightning;     // x flashes / min / tower, y cloud glow gain, z bolt gain, w sim time (s, wrapped)
    glm::vec4 lightVol;      // x first level baked this frame, y half-extent (m), z top (m), w godrays
    glm::vec4 misc2;         // x red-sprite chance per ground stroke, y "Cloud-to-ground share" (the lightning pass; 2026-11-22), z fast motion (0/1), w adaptive parallax (px)
    glm::vec4 fog;           // x fog amount, y fog depth (m), z fog extinction (1/m), w dust amount
    glm::vec4 fog2;          // x dust scale height (m), y dust extinction (1/m), zw free
    glm::vec4 sunE;          // xyz the Sun, Earth-fixed
    // Rain / snow at the eye (review 3): a world-fixed drop lattice. rainE/N/U xyz = the axes of a local
    // frame fixed to a 0.25-degree reference point (ECEF), w = the eye's position in it (m, wrapped to
    // 1024, from double); precip x = the air temperature at the eye (deg C), y sim time mod 600 s, zw free.
    glm::vec4 rainE, rainN, rainU;
    glm::vec4 precip;
    // Review 17: the cloud MORPHOLOGY texture (tools/make_cloud_morph.py, march binding 20): anchorMorph as the
    // other anchors (xyz frac(anchor / period), w 1 / period); morph x its share of the far field (orbit), y its
    // weight in the near field's clustering.
    glm::vec4 anchorMorph;
    glm::vec4 morph;
    glm::vec4 farLight;    // review 18: the far cloud layer's key-light (x) and sky-light (y) gains
    glm::vec4 farTune;     // review 24: the far cloud layer's x slant coverage, y coverage bias, z density, w edge softness
    glm::vec4 farTune2;    // review 24: x the far layer's low-Sun light; yzw the mid layer's morphology anchor (frac(anchor x 1.7))
    // 2026-10-04: the low shape volume's rotated frame (clouds_v2.glsl: columns) and its anchors.
    glm::vec4 shapeRotA[3];
    glm::vec4 anchorShapeA, anchorStormA;
    // 2026-10-05: the rain particles' motion, integrated over sim time on the CPU (SatelliteSimRain.cpp).
    glm::vec4 rainMotion;  // x fall phase (integral of the reference fall speed / 64, m, mod 1024), y reference speed now,
                           // zw the rain's wind drift (rain frame E/N, m, mod 1024)
    glm::vec4 rainWind;    // xy the wind now (m/s, rain frame), zw the snow's wind drift (m, mod 1024)
    glm::vec4 lightning2;  // 2026-10-05: x "Storm lightning (flashes/min/cell)", yzw spare
    // 2026-10-06: the Reflect beams' light at the eye, for the rain / snow particles (rain_particles.vert; CPU, from the
    // cloud-light list in SatelliteSim.cpp). beamEye x the beams' irradiance there (Suns) x "Beam light on cloud",
    // y 1 - dayness; beamEyeDir xyz the irradiance-weighted direction to the satellites (ENU at the eye).
    glm::vec4 beamEye, beamEyeDir;
    // 2026-10-06: the snow's own fall (SatelliteSimRain.cpp): x its phase (as rainMotion.x), y its reference speed now.
    // Flakes took "Rain fall speed" (x5): at 4-7 m/s they streaked like rain. zw spare.
    glm::vec4 snowMotion;
    glm::vec4 tune, mid2, mid3, samp;   // 2026-10-11 (clouds_v2.glsl)
    glm::vec4 cu, cu2;                  // 2026-10-13: the cumulus shape (clouds_v2.glsl)
    glm::vec4 layA, layE, layN;         // the clipmap plane's anchor axes (clouds_v2.glsl)
    glm::vec4 cdcA, cdcB, cdcP0, cdcP1; // 2026-10-21: the cloud density clipmap (EXPERIMENT, clouds_v2.glsl / cv2_cdc.glsl)
    glm::vec4 mie;                      // 2026-10-22: the Mie phase table's share and row (clouds_v2.glsl)
    glm::vec4 frox;                     // 2026-10-22: the god rays' froxel volume (clouds_v2.glsl)
    glm::vec4 cdcC;                     // 2026-10-22: S2, the light march from the clipmap (clouds_v2.glsl)
    glm::vec4 grid;                     // 2026-10-22: S9, the cloud grid and full-res mode (clouds_v2.glsl)
    glm::vec4 anvil3;                   // 2026-10-22: anvil puffiness, the head top's lift (clouds_v2.glsl)
    glm::vec4 stvL0, stvL1, stvL2, stvL3, stvH, stvV;   // 2026-10-22: S3, the Sun transmittance volume (clouds_v2.glsl)
    glm::vec4 tsh0, tsh1, tsh2, tsh3;   // 2026-10-22: the terrain Sun-horizon map (clouds_v2.glsl)
    glm::vec4 perf;                     // 2026-10-24: x "Near cirrus stride" (1 = off), y its footprint (m), zw spare
    glm::vec4 skyAp;                    // 2026-10-25: the aerial-perspective volume: x ran this frame, y d0 (m), z band (sin)
    glm::vec4 ms;                       // 2026-10-26: multiple scattering: x model (0 octaves, 1 delta-Eddington), y g, z gain, w the reach away from the light (m)
    glm::vec4 amb;                      // 2026-10-26: the sky's light on the clouds: x model, y gain, z ground albedo, w the sky pass's multiple scattering
    glm::vec4 tone;                     // 2026-10-26: the sky pass's tonemap: x AgX on, y saturation, z contrast, w AgX range (light3)
    glm::vec4 gnd;                      // 2026-10-26: x the ground's light under cloud (the cv2Vt map) on
    glm::vec4 micro;                    // 2026-11-04: the droplet phase: x droplet size (0 off), y sea-level temp (C), z 1 / Mie rows, w diffuse gain
    glm::vec4 stormU;                   // 2026-11-04: storms through the cumulus field: x on, y metres per margin unit, z the surface ramp (m), w lobe gain
    glm::vec4 cu3;                      // 2026-11-04: cumulus turrets: x strength, y vertical stretch, z lean (x "Lean"), w skew
    glm::vec4 cu4;                      // 2026-11-04: x cumulus body (adiabatic), y cumulus edge (sharpening x), z showers as cells, w showers from cores
    glm::vec4 cu5;                      // 2026-11-04: cumulus bubbles: x weight (0 off), y margin units per bubble distance unit; 2026-11-05 (shape2): z bubble hierarchy, w = floor(1000 x bubbles follow cloud size) + bubble base flatness (< 1) (packed: a new member after shade killed the boot at rain_particles.vert's pipeline, 2026-11-05)
    glm::vec4 shade;                    // 2026-11-04: cloud contrast: x sky light keeps its colour, y the diffuse field's side escape
    // -- cirrus-hurr (2026-11-05, night wave agent D): fibrous cirrus + hurricane CDO tops --
    glm::vec4 ciHu;                     // x "Cirrus fibres" (filament contrast), y "Cirrus hooks" (heads + hooked fall streaks),
                                        // z the strength of the land mirrored in water (0 = not run, water_land.comp), w the height no land about stands over (m)
    glm::vec4 ciHu2;                    // x "Hurricane top density" (x the anvil plate's ice under a CDO), y "Cumulus core", z "Cumulus bubble warp" (m), w "Cumulus head width"
    glm::vec4 storm3a;                  // 2026-11-05 (storm3): x anvil fibres, y their along-wind count / 2pi, z 1 / across spacing (1/m), w storm bubbles
    glm::vec4 storm3b;                  // 2026-11-05 (storm3): x the plate's share of the Cb erosion, y lid lobes, z underside lobes, w spare
    // -- vertical (2026-11-05, night wave agent E): varied cloud bases, mid-level wisps, orographic clouds --
    glm::vec4 vert;                     // x "Cloud base condensation level", y "Cloud base cell spread" (m), z "Cloud base regional spread", w spare (was "Fractus", removed 2026-11-18)
    glm::vec4 vert2;                    // x "Mid-level wisps", yzw the wisps' anchor (z squeezed)
    glm::vec4 oro0;                     // x "Orographic clouds", y "Ridge wind" (m/s, 0 = 20), z wind from (deg, -1 = by latitude), w spare
    glm::vec4 oro1;                     // x lens moisture, yzw spare
    // 2026-11-06: the low shape volume's PREVIOUS frame while a frame change cross-fades (clouds_v2.glsl cv2Field):
    // [0..2] xyz its rotation's columns, [0].w the share of reads still in it (0 = no fade); [3] its anchorShape, [4] its anchorStorm
    glm::vec4 shapeB[5];
    // (2026-11-07) the cumulus CELL volume's anchor in the shape frame and in the fading one (clouds_v2.glsl cv2CellUV)
    glm::vec4 cellA;
    glm::vec4 cellB;
    // (2026-11-08, weather salvage) The cirrus fibres' flow map (clouds_v2.glsl cv2HighSigma, wind_field.glsl): wind0 the
    // wind's state (x clock mod 30 d, y the Sun's declination, z waves, w eddies); wind1 x sim time mod the window (s), y the
    // window (s; 0 = off), z the window count mod 1024 + the blend, w the fibres' own eastward slide over the Earth (m/s at
    // the equator: "Cirrus wind" minus the map's drift), which the flow map's wind is relative to.
    glm::vec4 wind0;
    glm::vec4 wind1;
    // (2026-11-08, pucks) Shallow cumulus heaps (clouds_v2.glsl cv2LowA): x "Shallow cumulus heaps" share (0 = the old
    // flat-walled profile), y "Shallow cumulus depth" (T x (1 + y) at full share), zw unused
    glm::vec4 pucks;
    // (2026-11-08, hurricane) A hurricane's CDO and eyewall (clouds_v2.glsl cv2CdoShare, cv2LowA "THE EYEWALL"): x "Hurricane
    // sheet swirl" (the sheet's spiral outline, frays and ripple), y "Hurricane eyewall" (the storm mass's ring round the eye),
    // zw unused
    glm::vec4 hurricane;
    // (2026-11-10, optics, issue_20261110_180734) The ice crystals' traced halo table (cv2_optics.glsl cv2IceOptics,
    // tools/make_ice_optics.py): x 1 = the table ("Ice optics: traced table"; 0 = the analytic lobes, also when the asset is
    // missing), y "Ice optics: Parry share" (Parry-oriented columns among a region's well-aligned crystals: Parry arcs),
    // z "Ice optics: column share" (singly oriented columns among its halo crystals: tangent arcs, the circumscribed halo,
    // supra / infralateral arcs), w unused
    glm::vec4 optics;
    glm::vec4 grain;         // (2026-11-10, grain) x "cdc_base_band" (the clipmap bake's base band, cloud_v2_cdc.comp), y the city light
                             // from below's scale (2026-11-23, cloud_v2_march.comp), zw unused
    // flowmaps (2026-11-10): the cyclone flow map's parameters and the resolve's reprojected cyclone (clouds_v2.glsl).
    glm::vec4 flowP, flowA, flowB, flowC;
    // (2026-11-10, storms) issues 20261110_185127 / 183113 (clouds_v2.glsl cv2StormGeom, cv2LowA, cv2Field): stormsA x the moat
    // strength ("Storm clear moat"), y its width (m), z its feathering 0..1, w the share of storms with one; stormsB x the
    // cumulus top inside a storm object as a share of the Cb top, y its fullness, z its overhang, w its puffiness
    glm::vec4 stormsA;
    glm::vec4 stormsB;
    // (2026-11-11, hurrperf) issue_20261111_164105 (cloud_v2_march.comp): x "cloud_deep_light_t" (a lit sample this deep in
    // its cloud, transmittance below x, borrows the light path of the lit sample before it; 0 = off), y "cloud_opacity_stop_t"
    // (the ray stops at this transmittance and its last sample takes the rest; 0 = the old 1% cut), zw unused
    glm::vec4 hurrperf;
    // (2026-11-11, hurrlook) issues 20261111_165853 / 170803 (clouds_v2.glsl cv2LowA, cv2CdoShare): x "Hurricane eye cloud" (the
    // low cloud left on the eye's floor: 1 = the stadium as before, 0 = a clear eye), yzw unused
    glm::vec4 hurrlook;
    // (2026-11-12, storms) issue_20261112_220642 (clouds_v2.glsl cv2FieldLow): x "Storm billow lobes" (the cumulus-scale
    // lobes' weight on deep convection's storm-scale lobes; "Storm cumulus fine lobes" on other clouds), yzw unused
    glm::vec4 storms2;
    // (2026-11-14, cloudflip) issue_20261114_112011 (clouds_v2.glsl cv2ZeroCoverLift): x "zero_cover_fade" (the coverage over
    // which the low field's threshold falls from 1 + y to its own: no cloud at zero coverage, continuously), y the threshold's lift,
    // z the margin's (x the same fade: cv2LowA's m0, past the lobes' reach); w unused
    glm::vec4 cloudflip;
    // (2026-11-23, nightvol) The transmittance volume's light (cloud_lightning.glsl cv2Stv): xyz its direction (Earth-fixed,
    // unit; the Sun by day, else the brighter of the Moon and the 2041 supernova), w 1 = the volume is on for the NIGHT key
    // (stvH.z stays the Sun's flag: every Sun consumer keeps reading only that).
    glm::vec4 stvKey;
};
static_assert(offsetof(GpuCloudV2Params, prevObs) == 64, "GpuCloudV2Params layout");
static_assert(offsetof(GpuCloudV2Params, frame) == 160, "GpuCloudV2Params layout");
static_assert(offsetof(GpuCloudV2Params, shell) == 256, "GpuCloudV2Params layout");
static_assert(offsetof(GpuCloudV2Params, types) == 288, "GpuCloudV2Params layout");
static_assert(offsetof(GpuCloudV2Params, cover) == 288 + 48 * kCloudV2Types, "GpuCloudV2Params layout");
static_assert(offsetof(GpuCloudV2Params, anchorMid) == 288 + 48 * kCloudV2Types + 176, "GpuCloudV2Params layout");
static_assert(offsetof(GpuCloudV2Params, rainE) == 288 + 48 * kCloudV2Types + 416, "GpuCloudV2Params layout");
static_assert(offsetof(GpuCloudV2Params, anchorMorph) == 288 + 48 * kCloudV2Types + 480, "GpuCloudV2Params layout");
static_assert(offsetof(GpuCloudV2Params, farLight) == 288 + 48 * kCloudV2Types + 512, "GpuCloudV2Params layout");
static_assert(offsetof(GpuCloudV2Params, farTune) == 288 + 48 * kCloudV2Types + 528, "GpuCloudV2Params layout");
static_assert(offsetof(GpuCloudV2Params, shapeRotA) == 288 + 48 * kCloudV2Types + 560, "GpuCloudV2Params layout");
static_assert(offsetof(GpuCloudV2Params, rainMotion) == 288 + 48 * kCloudV2Types + 640, "GpuCloudV2Params layout");
static_assert(offsetof(GpuCloudV2Params, beamEye) == 288 + 48 * kCloudV2Types + 688, "GpuCloudV2Params layout");
static_assert(offsetof(GpuCloudV2Params, tune) == 288 + 48 * kCloudV2Types + 736, "GpuCloudV2Params layout");
static_assert(offsetof(GpuCloudV2Params, cu) == 288 + 48 * kCloudV2Types + 800, "GpuCloudV2Params layout");
static_assert(offsetof(GpuCloudV2Params, layA) == 288 + 48 * kCloudV2Types + 832, "GpuCloudV2Params layout");
static_assert(offsetof(GpuCloudV2Params, cdcA) == 288 + 48 * kCloudV2Types + 880, "GpuCloudV2Params layout");
static_assert(offsetof(GpuCloudV2Params, mie) == 288 + 48 * kCloudV2Types + 944, "GpuCloudV2Params layout");
static_assert(offsetof(GpuCloudV2Params, frox) == 288 + 48 * kCloudV2Types + 960, "GpuCloudV2Params layout");
static_assert(offsetof(GpuCloudV2Params, cdcC) == 288 + 48 * kCloudV2Types + 976, "GpuCloudV2Params layout");
static_assert(offsetof(GpuCloudV2Params, grid) == 288 + 48 * kCloudV2Types + 992, "GpuCloudV2Params layout");
static_assert(offsetof(GpuCloudV2Params, anvil3) == 288 + 48 * kCloudV2Types + 1008, "GpuCloudV2Params layout");
static_assert(offsetof(GpuCloudV2Params, stvL0) == 288 + 48 * kCloudV2Types + 1024, "GpuCloudV2Params layout");
static_assert(offsetof(GpuCloudV2Params, tsh0) == 288 + 48 * kCloudV2Types + 1120, "GpuCloudV2Params layout");
static_assert(offsetof(GpuCloudV2Params, perf) == 288 + 48 * kCloudV2Types + 1184, "GpuCloudV2Params layout");
static_assert(offsetof(GpuCloudV2Params, skyAp) == 288 + 48 * kCloudV2Types + 1200, "GpuCloudV2Params layout");
static_assert(offsetof(GpuCloudV2Params, ms) == 288 + 48 * kCloudV2Types + 1216, "GpuCloudV2Params layout");
static_assert(offsetof(GpuCloudV2Params, amb) == 288 + 48 * kCloudV2Types + 1232, "GpuCloudV2Params layout");
static_assert(offsetof(GpuCloudV2Params, tone) == 288 + 48 * kCloudV2Types + 1248, "GpuCloudV2Params layout");
// sat_sky.frag's SKY_LITE variant declares only `tone`, by this offset (its CloudsV2Lite block).
static_assert(offsetof(GpuCloudV2Params, tone) == 1776, "sat_sky.frag SKY_LITE: CloudsV2Lite's layout(offset = 1776) of tone");
// sat_sky.frag's SKY_REFL variant declares `amb` (w = sky multiple scattering) and `beam` (z = beam light on cloud/ground) by offset.
static_assert(offsetof(GpuCloudV2Params, amb) == 1760, "sat_sky.frag SKY_REFL: CloudsV2Refl's layout(offset = 1760) of amb");
static_assert(offsetof(GpuCloudV2Params, beam) == 688, "sat_sky.frag SKY_REFL: CloudsV2Refl's layout(offset = 688) of beam");
static_assert(offsetof(GpuCloudV2Params, gnd) == 288 + 48 * kCloudV2Types + 1264, "GpuCloudV2Params layout");
static_assert(offsetof(GpuCloudV2Params, micro) == 288 + 48 * kCloudV2Types + 1280, "GpuCloudV2Params layout");
static_assert(sizeof(GpuCloudV2Params) == 288 + 48 * kCloudV2Types + 1888, "GpuCloudV2Params layout");   // +16: stvKey; +16: cloudflip; +16: storms2; +16: hurrlook; +16: hurrperf; +32: storms (stormsA, stormsB); +64: flowmaps (flowP, flowA, flowB, flowC); +16: grain; +16: optics; +16: hurricane; +16: pucks; +32: wind0, wind1; +32: cellA, cellB; +32: cirrus-hurr (ciHu, ciHu2); +32: storm3 (storm3a, storm3b); +64: vertical (vert, vert2, oro0, oro1); +80: shapeB
static_assert(offsetof(GpuCloudV2Params, cu3) == 288 + 48 * kCloudV2Types + 1312, "GpuCloudV2Params layout");

// ── Reflect-Orbital beam->cloud light sources (host-visible) ─────────────────────────────────
// 2026-08-09, fourth design for this feature. First was a per-target CPU aggregation anchored at
// the idealized targetENU (retired same day once beam_self_march.comp made per-beam values real).
// Second was a true per-beam screen-space glow folded into cloud_march.comp's per-pixel debug-ray
// loop (distance from the CAMERA's own view ray to the beam's line) — cheap, but WRONG: that
// distance's iso-contours are not soft blobs, they're hyperbola-like curves, which read in-app as
// large white rings intersecting the beams. Third was a true per-beam list fed forward into the
// per-sample volumetric march (the correct architecture, kept since) — but at a small cap (16) the
// cloud effect was barely visible, and getting "appreciable" coverage needed raising the cap to
// 512, which tanked frame rate (the per-sample loop's cost is linear in the cap).
//
// This fourth version keeps the third's per-sample architecture and its two geometric fixes
// (`posENU` is the beam's REAL ground intersection — `satENU + reflectDirENU` traced to `R_EARTH`,
// computed on the CPU below via the same rotation-invariant local-frame `raySphere` trick the GPU
// side uses, no ECEF conversion needed; `dirToSource` is the beam's REAL direction, ground toward
// satellite), but adds clustering: a beam LOCKED onto its target (`aimErrorRad` below a threshold
// — the same convergence signal `cloud_march.comp`'s own `aimFade` already uses) is folded into a
// shared per-target cluster via intensity-weighted running average (same technique already used
// for the blockAltM/blockOpacity flicker fix); a beam still SLEWING keeps its own individual slot,
// since its geometry is genuinely unique right now. Per explicit user direction: converged beams
// at a busy site are redundant with each other and should combine; transiting beams shouldn't.
// This recovers full coverage — the effective distinct-light count is bounded near the active-
// target count (times however many DISTINCT approach directions are simultaneously converged on
// one target — see the direction-similarity gate on the cluster match, added same day: merging by
// ground position alone let satellites arriving from very different parts of the sky get blended
// into one nonsensical averaged direction) — not total active-satellite count. In-app testing
// after the clustering fix showed this cap is no longer the cost driver it was as a flat
// (non-clustered) list, so it was raised back to 512 for headroom.
//
// 2026-08-12 — this struct is UNCHANGED, but it is no longer built from scratch each frame. It is
// now the per-frame EMIT of the persistent TrackedBeamLight pools below: same clustering intent,
// same two reserved budgets, same ordering (clusters then individuals), but each entry has a stable
// cross-frame identity and its values are temporally eased rather than snapped. The parts of the
// history above that describe the intra-frame epsilon match and the running-average direction gate
// are retained as background — that mechanism is gone. See TrackedBeamLight for what replaced it
// and why.
//
// Struct must match BeamCloudLight/BeamCloudLightBuf in cloud_march.comp exactly — including
// kMaxCloudBeamLights itself, hand-duplicated there (not shared via a header); a mismatch
// silently over/under-reads the buffer with no compile or validation error.
static constexpr int kMaxCloudBeamLights = 512;
// 2026-08-09 (in-app finding: "I do not see cloud lighting on singular beams anymore" after
// clustering became stable): a converged cluster's intensity is the SUM of every beam folded into
// it, so a busy target with dozens of locked satellites is legitimately dozens of times brighter
// than any one transiting beam's own single intensity — that part is physically correct, not a
// bug. But the CPU build below used one shared top-K-by-intensity eviction pool for both
// categories: once total distinct entries (clusters + individuals) reached kMaxCloudBeamLights,
// eviction always removes the globally weakest entry, and a lone transiting beam is essentially
// always weaker than an established multi-satellite cluster — so under any capacity pressure,
// individual beams are evicted first, potentially entirely, while clusters are never at risk.
// Split the budget into two reserved, independently-evicted pools so transiting beams keep a
// guaranteed floor of visibility regardless of how many targets are simultaneously busy: clusters
// are bounded near the real target count (kNumReflectorTargets capacity is 201, so 256 leaves
// headroom), individuals get the rest.
static constexpr int kMaxClusterCloudLights = 256;
static constexpr int kMaxIndividualCloudLights = kMaxCloudBeamLights - kMaxClusterCloudLights;
struct GpuBeamCloudLight
{
    glm::vec3 posENU;      // meters, observer-relative — REAL ground intersection of this beam
    float intensity;       // groundIrradiance * beamGain for this ONE satellite
    glm::vec3 dirToSource; // unit direction from posENU toward the satellite (real beam direction)
    float footprintRadM;
    float blockAltM;    // altitude (m) where THIS beam's own path first drops below 50% transmittance
    float blockOpacity; // 0 = clear column, 1 = fully opaque
    float pad0, pad1;   // std430 array-of-vec4-pairs alignment
};
static_assert(sizeof(GpuBeamCloudLight) == 48, "GpuBeamCloudLight layout mismatch");

// The beam light volume (2026-11-24, shaders/include/beam_vol.glsl, cloud_v2_beamvol.comp): up to kBvSites busy sites,
// each a box fixed in the site's frame, and every converged on-site beam of those sites. Must match BeamVolSite /
// BeamVolBeam in beam_cloud_lights.glsl.
static constexpr int kBvSites = 4, kBvMaxBeams = 512;
static constexpr int kBvNX = 128, kBvNY = 128, kBvNZ = 64, kBvRays = 20;   // == beam_vol.glsl
static constexpr int kBvShX = 320, kBvShY = 180, kBvShZ = 64;              // the shafts' volume (== beam_vol.glsl)
// The eye's display scale of a site's beam light (== beam_vol_warp.glsl bvSiteScale, keep in step): the display mapping
// D(E) = E + 0.3269 * E * (E + 2.5e-6)^-0.75 of the site's unshadowed irradiance E (Suns) over E x 280 (the default of
// "Beam light on cloud": every consumer multiplies by that slider; linear below 1 full Moon so dying beams fade to 0).
// 2026-12-16, issue_20261215_194909 / issue_20261216_181409.
inline float bvSiteScaleCpu(float eSite)
{
    return (1.0f + 0.3269f * std::pow(std::max(eSite, 0.0f) + 2.5e-6f, -0.75f)) * (1.0f / 280.0f);
}
struct GpuBeamVolSite
{
    glm::vec4 o;    // xyz: box origin (the site's ground point), observer-relative ENU; w: 1 = valid
    glm::vec4 ax;   // xyz: box x (site east) in observer ENU; w: first beam index
    glm::vec4 ay;   // xyz: box y (site north); w: beam count
    glm::vec4 az;   // xyz: box z (site up); w: the beams' summed mean irradiance (Suns)
    glm::vec4 md;   // xyz: irradiance-weighted direction toward the satellites (observer ENU); w: unused
};
struct GpuBeamVolBeam
{
    glm::vec4 g;    // xyz: ground point in the site's box frame (m); w: mean irradiance over the disk (Suns)
    glm::vec4 d;    // xyz: ground -> satellite, box frame; w: footprint radius (m)
};
struct GpuBeamCloudLights
{
    uint32_t count;
    uint32_t pad0, pad1, pad2;
    GpuBeamCloudLight entries[kMaxCloudBeamLights];
    uint32_t bvSiteCount, bvBeamCount, bvFrame, bvPad0;
    GpuBeamVolSite bvSites[kBvSites];
    GpuBeamVolBeam bvBeams[kBvMaxBeams];
};
static_assert(sizeof(GpuBeamCloudLights) == 16 + kMaxCloudBeamLights * 48 + 16 + kBvSites * 80 + kBvMaxBeams * 32,
              "GpuBeamCloudLights layout mismatch");

// ── TrackedBeamLight: persistent, cross-frame cloud-light identity (2026-08-12) ────────────────
// CPU-only — this is the state the GPU-facing GpuBeamCloudLights above is DERIVED from each frame,
// not a mirror of it.
//
// Why this exists. Until now the light list was rebuilt from scratch every frame, and a cluster's
// identity was EMERGENT: it was seeded by whichever beam the scan happened to reach first at a
// target, and admitted members by comparing them against a running partial average that changed as
// members were added. That partition is discontinuous in its own inputs — when the seed satellite
// drops out (a lock-window reassignment, or setting below minBeamElevSin) the survivors repartition
// from scratch, so cluster count, every direction and every summed intensity can all change in one
// frame. Since posENU/dirToSource/blockAltM/blockOpacity are all intensity-weighted means, and the
// cloud phase function is very sharply forward-peaked (hgG~0.99), that reads as lights popping in
// and out and re-aiming instantly. See BEAM_CLOUD_PLAN.md for the four in-app test rounds that
// established this, and for the 2026-08-11 attempt that tried to fix it purely by adding a fade
// on top — reverted, because easing a slot whose MEANING changes underneath it does not help, and
// recovering identity by proximity-searching a pool cost O(rawClusters x 256) per frame (20 FPS).
//
// The fix is to DECLARE identity instead of deriving it, which is possible now that sat_orbit.comp
// carries its `bestIdx` through as GpuReflectBeam::targetIdx:
//   * a CLUSTER is keyed by (targetIdx, direction bucket). The bucket is a FIXED quantization of
//     the beam's approach direction in the TARGET SITE's own local frame (reflectorSiteEnu*[]) —
//     so it depends only on that beam's own geometry, never on scan order, on a seed, or on what
//     else is in the cluster, and never on where the observer is. Nothing repartitions when a
//     member leaves.
//   * an INDIVIDUAL (transiting) beam is keyed by its originating satellite's dispatch index,
//     which sat_orbit.comp already guarantees is stable (GpuReflectBeam::debugPad).
// Both are exact integer keys, so cross-frame matching is an O(1) hash lookup rather than a
// proximity search, and a beam crossing the converged/transiting boundary simply moves between two
// eased entries — a crossfade, not a pop, with no hysteresis needed.
//
// Geometry is stored in EARTH-FIXED ECEF, in double precision, and re-projected into the current
// frame's observer ENU only at emit time. This is the single most important detail: a ground site
// is stationary in ECEF, so an entry that goes unmatched for the whole release window cannot drift,
// regardless of how far or fast the observer moves. The 2026-08-11 attempt burned three rounds
// rediscovering this — it stored observer-relative ENU and tried to correct it incrementally with
// rebase(), which is rotation-only and built for exactly ONE frame of GPU-readback staleness. Do
// not reintroduce observer-relative storage here. (doubles, not floats, because ECEF magnitudes are
// ~6.4e6 m and these values are differenced against the observer's own position at emit time.)
//
// Accepted: the eased list is history-dependent, so it is not bit-reversible under time reversal,
// unlike the orbital pipeline. Same class and precedent as skyGlareEased/mwSuppressEased — a
// visual smoothing of a derived quantity, not simulation state.
struct TrackedBeamLight
{
    // 0 = free slot. Real keys always set a high bit so that (targetIdx=0, bucket=0) and
    // (satIdx=0) can't collide with "free".
    uint32_t key = 0;
    // Eased state — what actually gets emitted.
    glm::dvec3 posECEF{0.0}; // Earth-fixed ground position of this light
    glm::dvec3 dirECEF{0.0}; // Earth-fixed unit direction, ground -> satellite
    float easedIntensity = 0.0f;
    float easedFootprintRadM = 0.0f;
    float easedBlockAltM = 0.0f;
    float easedBlockOpacity = 0.0f;
    // Per-frame accumulators (this frame's target values), zeroed at the top of every build. A slot
    // with tgtIntensity == 0 after the scan had no contributing beam this frame and is fading out
    // while HOLDING its geometry — which is exactly why the geometry has to be drift-free.
    float tgtIntensity = 0.0f;
    float tgtFootprintRadM = 0.0f;
    glm::dvec3 tgtPosSum{0.0}; // intensity-weighted
    glm::dvec3 tgtDirSum{0.0}; // intensity-weighted
    float tgtAltSum = 0.0f;
    float tgtOpacitySum = 0.0f;
};
// Power-of-two open-addressed index (key -> slot), rebuilt from the live slots at the top of every
// build. Rebuilding is O(live) <= 256 and sidesteps tombstones entirely, which is the only fiddly
// part of open addressing with deletion. Sized well above the pool so probe chains stay short.
static constexpr int kTrackedLightHashSize = 1024;
// A slot is retired once its eased intensity falls below this AND nothing is feeding it. Keeps
// fully-faded entries from occupying pool slots (and GPU light-list entries) indefinitely.
static constexpr float kTrackedLightEpsilon = 1e-4f;

// (CloudShadowPC lived here — push constants for cloud_shadow.comp's 128x128 grid, including the
//  shadowResidualM texel-snapping term that stopped shadows swimming as the observer moved. The
//  whole pass is gone; the per-pixel replacement in cloud_march.comp needs no snapping because
//  its value is a function of the world point being shaded, not of the camera's position.)

// ── Push constants for beam_self_march.comp (2026-08-09) ─────────────────────────────────────
// Replaces beam_cloud_block.comp's per-TARGET vertical march (BeamCloudBlockPC, now retired) with
// a per-BEAM slant march — needs the observer frame (obsECEFDir/obsEffH) to reconstruct each
// beam's true ECEF endpoints from its observer-relative ENU offsets, which the per-target version
// never needed (it worked in absolute ECEF target coordinates directly). See that shader's own
// header for the full design and BEAM_CLOUD_PLAN.md for the session history.
struct BeamSelfMarchPC
{
    glm::vec4 obsECEFDir; // xyz = observer ECEF unit direction (w unused)
    float obsEffH;
    float waveTime;
    float cloudPhase;
    float pad0;
}; // total: 32 bytes
static_assert(sizeof(BeamSelfMarchPC) == 32, "BeamSelfMarchPC layout mismatch");

// ── Push constants for scene_depth.comp (pipeline unification) ───────────────────────────────
// Camera-only: this pass marches terrain, so it needs the view ray and the observer, nothing
// about sun/moon/clouds. `aspect` is ALWAYS the true swapchain aspect (never a render-scaled
// one) — that is what makes the resulting depth buffer well-defined for consumers rendering at a
// different resolution than this pass.
struct SceneDepthPC
{
    glm::mat4 skyView;         // offset 0  — ENU → camera space
    float fovYRad;             // offset 64
    float aspect;              // offset 68
    uint32_t debugDisableMask; // offset 72 — bit 1 skips the terrain march; bit 1024 skips the
                               //             whole pass (fills kNoSurfaceT = nothing occludes
                               //             anything, reproducing pre-unification behaviour, so
                               //             the entire architecture A/Bs from one checkbox)
    float quarterPass;         // offset 76 — 1 = the quarter-res pre-pass (was pad0)
    glm::vec4 obsECEFDir;      // offset 80 — xyz = observer ECEF unit vector, w = height offset
    glm::vec4 sunDirENU;       // offset 96 — xyz = the Sun in ENU, w = 1: the terrain's sun shadow in .g (2026-10-25)
}; // total: 112 bytes
static_assert(sizeof(SceneDepthPC) == 112, "SceneDepthPC layout mismatch");

// Per-frame sky glow data, written by sat_flare.comp each frame.
//
//   bins[64] — Spatial histogram (45°×11.25° cells, 8 az × 8 el).
//              atomicMax(floatBitsToUint(effectFlare)) per bin.
//              Used for the wide-Gaussian aggregate sky glow pass in sat_sky.frag. Unrelated to,
//              and unaffected by, the flare/corona architecture overhaul below — a separate
//              phenomenon that happens to share this buffer for historical reasons.
//
// std430: bins[64]×uint(256).
//
// (flareCount/flareEntries[kMaxFlares] lived here — a capped atomic-append list of "bright"
// satellites that sat_sky.frag looped over PER SCREEN PIXEL to draw lens-flare coronas. Deleted in
// the flare architecture overhaul (see TERRAIN_PLAN.md): raising the cap enough to stop flicker
// with "100s" of simultaneously-bright Reflect-Orbital satellites made the per-pixel cost scale
// with it — confirmed by measurement to tank framerate to 24fps. Replaced by actually RENDERING
// every visible satellite (plus the sun) as a point into a small offscreen texture
// (flareSourceImg/flareScratchImg, see those members below), which a couple of cheap compute
// blur/streak passes turn into the corona+godray texture composited once per frame instead of once
// per pixel per bright satellite. See GpuOceanGlintBuf below for the one consumer that still needed
// a small, independent capped list of its own.)
static constexpr int kGlowBins = 64;
struct GpuGlowBuf
{
    uint32_t bins[kGlowBins]; // the SUMMED displayed effectFlare of the bin's flares past GLOW_THRESH (uint, units of 1)
    uint32_t peak;            // floatBitsToUint(the brightest effectFlare): the HUD's peak magnitude
};
static_assert(sizeof(GpuGlowBuf) == kGlowBins * 4 + 4, "GpuGlowBuf layout mismatch");

// ── Ocean satellite-glint list (flare architecture overhaul) ─────────────────────────────────
// A small, INDEPENDENT capped atomic-append list — same pattern the old flareEntries used, just
// decoupled from corona rendering and much smaller, since ocean specular glint is a minor highlight
// effect, not the primary visibility signal. Written by sat_flare.comp alongside GpuSatVisible;
// read by sat_sky.frag's ocean-glint block, which ALSO gained cloud + terrain occlusion tests at
// each entry's own screen position this round (the previous version had none at all).
static constexpr int kMaxOceanGlints = 512;
struct GpuOceanGlintBuf
{
    uint32_t count;
    uint32_t pad0, pad1, pad2;
    glm::vec4 entries[kMaxOceanGlints]; // xyz=ENU dir, w=effectFlare
};
static_assert(sizeof(GpuOceanGlintBuf) == 16 + kMaxOceanGlints * 16, "GpuOceanGlintBuf layout mismatch");

// ── Flare/corona render-to-texture pipeline (flare architecture overhaul) ────────────────────
// Replaces the deleted per-pixel flareEntries loop. Three stages, all inside recordCompute()/
// recordDraw() (no new Simulation interface hook needed):
//   1. flare_source.vert/.frag: every visible satellite (from GpuSatVisible, exactly like
//      sat_point.vert) plus one virtual point for the sun is drawn into a small offscreen target
//      (flareSourceImg), quarter the swap extent, independent of renderScale (same sizing
//      rationale as scene_depth.comp/cloud_march.comp's half-res targets — this one goes one step
//      smaller since it is deliberately going to be blurred, not sampled 1:1). Cloud + terrain
//      occlusion are tested per-point in the fragment shader (reusing sat_point.frag's existing
//      technique, plus a new terrain test this pass needs since it has no shared depth buffer of
//      its own to rely on).
//   2. flare_blur.comp: one pipeline, three dispatches, ping-ponging between flareSourceImg and
//      flareScratchImg — two separable-Gaussian passes (corona softness) then one multi-directional
//      streak pass (the godray mechanism: operates uniformly on the whole buffer, so it naturally
//      produces shafts from ANY bright, unoccluded region — sun or satellites alike — with no
//      "which light source" tracking needed).
//   3. flare_composite.vert/.frag: one additive fullscreen-triangle draw, appended at the end of
//      recordDraw(), sampling the final blurred/streaked texture into the frame.
// The sun keeps its existing disc/atmospheric-corona block and its lensFlare() ghost/streak call
// in sat_sky.frag UNCHANGED — "lens elements" (ghosts, chromatic streaks) stay sun-only, per
// explicit user decision; it ALSO becomes one bright point in this new pipeline, so it gains real
// godray shafts through cloud/terrain gaps on top of its existing hand-authored treatment.
// glare.vert/.frag push constants (drawn with flareSourcePipeLayout, whose range is FlareSourcePC's —
// so this may never grow past 112 bytes; the two fields below took over the old pad0/pad1, 2026-09-26).
struct GlarePC
{
    glm::mat4 skyView;
    float fovYRad, aspect;
    float gain;       // glareGain × the night eye-adaptation
    float sizePx;     // glareSizePx
    glm::vec2 screenSizePx;
    float maxPointSize;
    float threshold;
    float falloff; // glareFalloff
    float spikes;  // glareSpikes
    float nearGain;   // was pad0 — glareNearGain: the size multiplier a glare gets at zero range
    float nearRangeM; // was pad1 — glareNearRangeKm in metres (include/glare.glsl's glareNearScale)
    // Glare clusters (2026-10-20, include/glare.glsl): the screen grid glare_cluster.comp fills. gridW = 0 = none.
    // glare_cluster.comp reads maxPointSize as "the mesh glint list is valid this frame" (it draws nothing).
    float tilePx;
    uint32_t gridW, gridH;
    float cluster; // glareClusterMerge
};
static_assert(sizeof(GlarePC) == 128, "GlarePC layout (include/glare.glsl)");

// Mesh glints found for glare (glare_find.comp -> glare_finalize.comp -> glare_mesh.vert; include/glint_list.glsl).
static constexpr uint32_t kMaxGlints = 512;
struct GpuGlintList
{
    uint32_t count;
    uint32_t vertexCount, instanceCount, firstVertex, firstInstance; // VkDrawIndirectCommand
    uint32_t pad[3];
    glm::vec4 pos[kMaxGlints];   // xy = screen uv, z = effectFlare
    glm::vec4 color[kMaxGlints];
};
static_assert(offsetof(GpuGlintList, vertexCount) == 4 && offsetof(GpuGlintList, pos) == 32 &&
                  sizeof(GpuGlintList) == 32 + 32 * kMaxGlints,
              "GpuGlintList layout (include/glint_list.glsl)");

struct FlareSourcePC
{
    glm::mat4 skyView;        // offset 0
    float fovYRad;            // offset 64
    float aspect;             // offset 68
    uint32_t satCeilingBits;  // offset 72 — floatBitsToUint(the satellites' bloom ceiling) (2026-10-22; was satCount,
                              //              unused since the draw became indirect)
    float sunRefIntensity;    // offset 76 — fixed reference brightness for the sun's virtual point
    glm::vec4 sunDirENU;      // offset 80 — xyz=dir, w=sin(elevation)
    glm::vec2 screenSizePx;   // offset 96 — THIS pass's own (small) target size, for the fragment
                              //             shader's occlusion UV — never assume a constant, see
                              //             the resolution-scaling gotcha this codebase already
                              //             learned once for sat_sky.frag.
    float resScale;           // offset 104 — flareExtent / ctx.swapExtent ratio; scales point size
                              //              down to this smaller target so satellites don't look
                              //              oversized once the composite upsamples back to full res
    float sunDayCompensation; // offset 108 — was pad0. The shared streak/composite gain is scaled
                              // by flareEyeAdaptGain (see recordCompute) to keep satellite glow tame
                              // in daylight — but the sun's OWN godray/corona is meant to read
                              // strongest at low sun angles/daytime, the opposite intent. This is
                              // 1/flareEyeAdaptGain, applied ONLY to the sun's own written brightness
                              // in flare_source.vert, so it nets out to full strength after the later
                              // uniform daytime suppression — satellites are unaffected.
}; // total: 112 bytes
static_assert(sizeof(FlareSourcePC) == 112, "FlareSourcePC layout mismatch");

// Push constants for flare_blur.comp — one pipeline, three dispatches per frame (see the
// architecture comment above): direction picks which image is source vs destination this
// dispatch, mode picks horizontal-gaussian / vertical-gaussian / streak.
struct FlareBlurPC
{
    uint32_t direction; // 0 = read flareSourceImg write flareScratchImg, 1 = reverse
    uint32_t mode;      // 0 = horizontal gaussian, 1 = vertical gaussian, 2 = streak
    float streakGain;   // user-tunable streak/godray strength (Settings > Display)
    float pad0;
}; // total: 16 bytes
static_assert(sizeof(FlareBlurPC) == 16, "FlareBlurPC layout mismatch");

// Push constants for flare_composite.frag — the final additive draw into the main frame.
struct FlareCompositePC
{
    float gain; // user-tunable overall glow gain (Settings > Display)
    float glareScale; // glareAccumImg's pixel over the frame's (pxScale; 1 = the same size)
}; // total: 8 bytes
static_assert(sizeof(FlareCompositePC) == 8, "FlareCompositePC layout mismatch");

// ── GPU orbital parameters (uploaded once per buildOrbits, device-local) ─────
// 16 × 4-byte fields = 64 bytes (was 112 — the per-type reflectance fields moved to GpuSatType,
// looked up via typeIdx). All plain floats/uints — no vec3 — so C++ struct packing matches GLSL
// std430 without any alignment padding. Must match the SatOrbit struct in sat_orbit.comp exactly.
struct GpuSatOrbit
{
    float raan;    // right ascension of ascending node at epoch
    float u0;      // epoch-baked initial phase: fmod(orig_u0 + meanMot*epochT0, 2π)
    float R_sat;   // kEarthRadius + altM (meters)
    float meanMot; // sqrt(GM/R³) (rad/s)

    float cosI;    // cos(inclination)
    float sinI;    // sin(inclination)
    float cosRaan; // cos(raan); valid when !alignTerminator
    float sinRaan; // sin(raan); valid when !alignTerminator

    float tumbleRate;  // rotation rate (rad/s); 0 if not tumbling
    float tumblePhase; // epoch-baked angle: fmod(phase + rate*epochT0, 2π)
    float tumbleAxisX; // formation member (constIdx & kGpuFormationBit): formP (m)
    float tumbleAxisY; // formation member: formQ (m)

    float tumbleAxisZ;     // formation member: formK (cross-track / radial)
    float alignTerminator; // 1.0 = SSO (RAAN precesses); 0.0 = fixed RAAN
    uint32_t typeIdx;      // index into satTypeBuf's GpuSatType array
    uint32_t constIdx;     // constellation index (low 5 bits) for enabled/highlight masks;
                           // kGpuFormationBit = formation ring member (tumble* hold formP/Q/K)
    // Total: 64 bytes
};
static_assert(sizeof(GpuSatOrbit) == 64, "GpuSatOrbit layout mismatch");
static_assert(offsetof(GpuSatOrbit, tumbleAxisX) == 40 && offsetof(GpuSatOrbit, constIdx) == 60,
              "GpuSatOrbit layout mismatch (sat_orbit.comp reads the formation fields by position)");
constexpr uint32_t kGpuFormationBit = 0x80000000u; // GpuSatOrbit::constIdx flag, sat_orbit.comp mirror
constexpr uint32_t kGpuEverywhereBit = 0x40000000u; // the same, a phone's: counts out of view too (sat_view.comp)

// The epoch-free phases sat_rebake.comp re-bakes GpuSatOrbit's u0 / tumblePhase / raan from
// (2026-10-15, branch kessler). Written once with the full upload; 12 B per satellite.
struct GpuSatPhaseBase
{
    float u0;          // SatOrbit::u0 (argument of latitude at J2000 + its own n·t, see orbitElemsOf)
    float tumblePhase; // SatOrbit::tumblePhase (0 for a formation member)
    float raan;        // SatOrbit::raan (SSO: the value at the sim-start anchor)
};
static_assert(sizeof(GpuSatPhaseBase) == 12, "GpuSatPhaseBase must match sat_rebake.comp");

// sat_rebake.comp: the orbit epoch in whole seconds since J2000 (int64 as two words) and the SSO
// precession since the anchor at that epoch.
struct SatRebakePC
{
    uint32_t epochLo;
    int32_t epochHi;
    float raanOff;   // fmod(kSSOPrecRate·(epoch − sim start), 2π)
    uint32_t satCount;
    uint32_t poolCount; // Kessler pool records on the GPU (re-baked after the roster)
    uint32_t poolWord0;
    float start = 0.0f; // the first record of a phone's piece (phonePieces; -DPHONE_PIECES)
    uint32_t pad1 = 0;
};
static_assert(sizeof(SatRebakePC) == 32, "SatRebakePC must match sat_rebake.comp");

// GpuReflectorTarget / the per-frame CPU-compacted night-side buffer it described were removed
// 2026-08-06: sat_orbit.comp now reads the static per-target ECEF buffer directly (the same one
// beam_cloud_block.comp already used) and rotates to live ECI itself via SatOrbitPC::gmstNow — see
// CLAUDE.md's TargetedReflector section for why the CPU-side compaction became dead code.

// ── Reflect-Orbital ground beams (device-local, written by sat_orbit.comp) ───
// History: originally azimuth-sector-keyed (16 sectors, GpuGlowBuf's flareEntries/sectorBright
// idiom) — let unrelated satellites aiming at different real targets collide whenever they
// shared a 22.5° bearing wedge. Re-keyed by TARGET IDENTITY (bestIdx, one slot per site) to fix
// that — but then a well-serviced site (many satellites simultaneously choosing it) could only
// ever show its single brightest satellite via atomicMax, the rest silently dropped. Tried 4
// sub-slots per site next — still arbitrary and still glitchy for a site serviced by "dozens"
// of satellites (user report, 2026-07-21): whichever 4 happened to win kept changing as
// brightness/geometry shifted, so the beam still visibly jumped between represented satellites.
//
// **Current design (2026-07-21): plain capped atomic-append, no site keying and no
// deduplication/arbitration at all.** Every satellite that reaches the TargetedReflector branch
// with a real target (bestIdx >= 0) claims its OWN slot via a single global atomicAdd counter
// and writes its own beam unconditionally — no competition, so nothing to glitch between AS LONG
// AS the cap isn't actually hit.
//
// kMaxActiveBeams (C12 follow-up #11, 2026-07-21: 256->2048): the first cap (256) was too tight
// and reintroduced arbitration by a different door — when genuinely more satellites are eligible
// than the cap, only the first N (by atomicAdd claim order, which correlates with GPU dispatch
// order and therefore with satellite ARRAY INDEX, not anything geometric) get written, and every
// later-indexed satellite is silently dropped EVERY frame. Reflect Orbital is a "Disk" (per
// CLAUDE.md — a single orbital plane, 10 concentric altitude rings, not spread across many
// planes/RAANs like a Walker constellation), so the whole constellation sweeps together along
// essentially one great circle — from a fixed observer, the VISIBLE fraction of that one ring is
// a specific, fairly large arc (not a small scattered sample of the whole sphere), and as
// low-index satellites within that eligible set changed which physical satellites they were
// (the ring sweeping across the sky over time / with observer motion), the rendered subset
// visibly "stacked" toward whichever side of the sky currently held the lower-indexed eligible
// satellites — reported as flares fading in from one side and stacking on the other, reversing
// when time direction reversed, and lagging when moving quickly into a new region. Re-estimated
// the realistic worst case at ~900 simultaneously eligible for a 5,000-satellite version of this
// constellation (a single-plane arc estimate, not the much smaller uniform-sphere estimate
// follow-up #9 used) — kMaxActiveBeams raised to 2048 for comfortable headroom over that, making
// overflow effectively never happen rather than trying to make the overflow's bias smaller.
// GpuReflectBeams is still tiny at this size (~96KB, after the debug reflectDirENU field below
// grew each entry to 48 bytes). A satellite's slot index isn't stable frame
// to frame (a race on the counter) but that no longer matters when nothing is being dropped:
// nothing else depends on WHICH index a given satellite lands in, only that everything currently
// eligible gets rendered, every frame. Zeroed every frame via vkCmdFillBuffer (resets beamCount
// to 0 too), same pattern as glowBuf.
static constexpr int kMaxActiveBeams = 2048;
struct GpuReflectBeam
{
    glm::vec3 satENU;          // meters, observer-relative (East, North, Up)
    float intensity;           // groundIrradiance * beamGain — NOT the view-dependent
                               // mirrorPeak specular term; see sat_orbit.comp writer comment
    glm::vec3 targetENU;       // meters, observer-relative; exact 3D ENU projection of the
                               // chosen ground target — correctly encodes Earth curvature
    float footprintRadM;       // ground footprint radius
    glm::vec3 reflectDirENU;   // unit direction, observer ENU basis — the mirror's ACTUAL current
                               // reflected-sunlight direction (reflect(-sunDirECI, surfN0)), which
                               // may differ from normalize(targetENU-satENU) while the mirror is
                               // still slewing toward bestIdx's target (MIRROR_ROT_RATE-limited).
                               // Debug-only (C12 follow-up #12): drawn as a long "pointing ray" from
                               // the satellite so a busy site's convergence — and any satellites
                               // still mid-slew and not yet converged — can be seen directly.
    float debugPad;            // Repurposed (C12 follow-up #20): carries the originating satellite's
                               // own stable dispatch index (written as float(i) in sat_orbit.comp) —
                               // used by cloud_march.comp's sky glow to downsample by a STABLE subset
                               // of satellites rather than by the atomic-append slot index (which
                               // isn't stable frame-to-frame). Name kept for minimal diff; no longer
                               // debug-only or padding.
    float blockAltM;           // Altitude (m above sea level) at which THIS BEAM's own real 3D path
                               // (ground intersection -> satellite) first drops below 50%
                               // transmittance. Written by beam_self_march.comp (2026-08-09), a
                               // per-beam slant march — was beam_cloud_block.comp's per-TARGET
                               // vertical-column approximation (C12 follow-up #33) before that. See
                               // beam_self_march.comp's own header for the full design and why this
                               // (not the per-target version) is what beam physics actually needs.
                               // Irrelevant when blockOpacity==0.
    float blockOpacity;        // 0 = clear path, 1 = fully opaque — see beam_self_march.comp.
                               // Consumed by cloud_march.comp (fades the volumetric glow and, as of
                               // 2026-08-09, the visible pointing ray below the cloud) and
                               // sat_sky.frag (ground-spot dimming).
    float mirrorRadiusM;       // C12 follow-up #34: repurposed from padding — equivalent-circle radius
                               // of the physical mirror (sqrt(mirrorAreaM2/PI)). Consumed by
                               // cloud_march.comp (sky tube radius) and sat_sky.frag (ground-spot core).
    float aimErrorRad;         // Repurposed from padding (2026-08-06): angle, in radians, between the
                               // mirror's current attitude and the exact ideal half-vector toward
                               // `bestIdx`'s target this frame. 0 outside a window-boundary crossfade
                               // (the mirror aims exactly at its target); non-zero only during the
                               // brief blend between two different targets at a lock-window boundary
                               // (see sat_orbit.comp's TargetedReflector block and CLAUDE.md) — lets a
                               // consumer distinguish "mid-crossfade" from "locked and settled" the
                               // same way it always could, just driven by the new stateless windowed
                               // selection instead of the old rate-limited slew.
    uint32_t targetIdx;        // 2026-08-12: sat_orbit.comp's own `bestIdx` — the resolved ground
                               // target's ORIGINAL index into reflectorTargetsECEF[]/
                               // reflectorTargetsRadiusM[]/reflectorSiteEnu*[]. Always valid
                               // ([0, reflectorTargetCount)) for any entry that exists at all, since
                               // sat_orbit.comp only writes a beam inside `if (bestIdx >= 0)`.
                               // This is a STABLE INTEGER IDENTITY, which is the entire reason it
                               // exists: the cloud-light build below keys clusters on it directly
                               // instead of epsilon-matching targetENU against whichever beam
                               // happened to be scanned first. See TrackedBeamLight's comment.
    uint32_t pad0, pad1, pad2; // MUST be declared explicitly, in both this struct and ReflectBeam
                               // in shaders/include/reflect_beam.glsl. std430 rounds the GLSL struct
                               // up to its 16-byte alignment (vec3 members) whether or not the pads
                               // are written; C++ does NOT, because glm::vec3 is 4-aligned. Before
                               // targetIdx the total happened to be exactly 64 and the two agreed by
                               // luck. Same silent-permutation hazard as GpuCloudParams — no compile
                               // error, every field past the divergence point reads its neighbour.
};
static_assert(sizeof(GpuReflectBeam) == 80, "GpuReflectBeam layout mismatch"); // 64 -> 80, 2026-08-12 (targetIdx + explicit pads)

struct GpuReflectBeams
{
    uint32_t beamCount;                      // atomicAdd counter — total claims this frame, may exceed kMaxActiveBeams
    uint32_t pad0, pad1, pad2;               // std430 array-of-16-byte-aligned-struct alignment padding
    GpuReflectBeam entries[kMaxActiveBeams]; // only entries[0 .. min(beamCount,kMaxActiveBeams)) are valid
};
static_assert(sizeof(GpuReflectBeams) == 16 + kMaxActiveBeams * 80, "GpuReflectBeams layout mismatch");

// Ground-beam compaction (perf follow-up, RELEASE_v1_1_PLAN.md): CPU-built every frame from
// ReflectBeamsBuf's readback (the same loop that already computes lastActiveBeamCount/
// beamProximityGlow), filtered to entries within beamMaxRangeM of the observer — the exact cull
// sat_sky.frag's ground-spot loop used to redo per-pixel, against the FULL raw (up to
// kMaxActiveBeams=2048) buffer, for every ground-hit pixel on screen. Consumed by sat_sky.frag
// instead of ReflectBeamsBuf directly, so that loop's trip count is bounded by how many beams are
// actually within range of the CAMERA, not by how many are active anywhere across the whole
// visible constellation (measured: disabling the "Reflect-Orbital beams" debug knockout bit nearly
// doubled frame rate — this is the dominant cost that knockout was hiding). Entries are raw,
// unaggregated ReflectBeam records (per-satellite, not summed by target) because the ground-spot
// term needs each satellite's own satENU for its elevation fade.
//
// 2026-08-10: entries are no longer raw GpuReflectBeam records — they are a PRE-SOLVED
// GpuGroundBeam, which is what makes the shader loop cheap. The Anchorage sweep measured that loop
// at 1.59 ms of sky_background_draw at Medium, and the reason was that essentially its whole body
// was view-INDEPENDENT and being recomputed for every ground-hit pixel at full resolution: a
// length(targetENU) plus a smoothstep for the range fade, an obsPos+satENU and a raySphere (two
// sqrts) for the real ray/ground intersection, the elevation fade, and the shadow attenuation. Only
// the horizontal distance from the shaded point to the landing spot, and the two Gaussians built
// from it, genuinely vary per pixel. All the rest is now folded on the CPU — once per beam, at most
// kMaxGroundBeams times per frame, in the readback loop that was already visiting these entries —
// into `weight` and a few reciprocals, so the shader's per-beam work drops to a 2D difference, a
// dot, a squared-distance reject and two exps, with the reject FIRST rather than last.
//
// Struct must match GroundBeam/GroundBeamsBuf in sat_sky.frag exactly (hand-mirrored, same
// convention and same hazard as GpuCloudParams — all plain floats so std430 needs no padding
// beyond what is written here).
static constexpr int kMaxGroundBeams = 256;
struct GpuGroundBeam
{
    float groundHitX, groundHitY; // observer-relative ENU horizontal position of the beam's REAL
                                  // ray/ground intersection (not the chosen target's site)
    float invFootprintSq;         // 1 / footprintR^2   — halo Gaussian
    float invCoreSq;              // 1 / coreR^2        — hotspot Gaussian
    float cutoffSq;               // (footprintR * 4)^2 — the shader's first and cheapest reject
    float weight;                 // intensity * rangeFade * elevFade * shadowAtten, i.e. every
                                  // view-independent multiplier the old shader loop applied
    float intensity;              // raw pre-fade intensity — CPU-side top-K ranking ONLY, never read
                                  // by the shader. Kept so eviction ranks on exactly the same
                                  // quantity it did before this rework (see the top-K comment at
                                  // the insertion site for why ranking stability matters).
    uint32_t dirOct;              // ground -> satellite unit direction (observer ENU), octahedral,
                                  // packSnorm2x16 — the solar arrays' specular lobe (was a pad)
    // 2026-12-16 (issue_20261215_194909; 32 -> 40 bytes, a multiple of the GLSL struct's 8-byte alignment):
    float dispK;                  // the eye's display scale of this beam's SITE (bvSiteScaleCpu of the site's summed
                                  // irradiance; a boxed site: of its slot's az.w, what the light volume baked): the
                                  // ground spot of a site beyond the boxes is drawn with it, and Live View divides
                                  // the cloud targets' beam light by it
    float eTop;                   // this beam's own irradiance in Suns, normal to it, before the air, the cloud and
                                  // every fade (intensity / (1361 beamGain pi R^2)): Live View's "is this ray in a beam"
};
static_assert(sizeof(GpuGroundBeam) == 40, "GpuGroundBeam layout mismatch");
// Solar PV parks drawn on the terrain (2026-10-02): the reflector targets of kind "solar" nearest the
// observer, appended to the ground-beam buffer (sat_sky.frag is at its sampled-image floor and carries
// many SSBOs already, so no new binding). Everything is in the MAIN observer's ENU frame, solved on the
// CPU in double: `centerQ` is the site centre relative to the observer's SEA-LEVEL point (the frame of
// sat_sky.frag's terrainQ, so the difference is small and float-exact), the axes are the site's own
// tangent axes. Hand-mirrored as SolarSite in sat_sky.frag.
static constexpr int kMaxSolarSites = 8;
struct GpuSolarSite
{
    glm::vec4 centerQ;  // xyz site centre (observer ENU, from the observer's sea-level point), w = outer radius (m)
    glm::vec4 across;   // xyz the row-spacing axis (east for trackers, north for fixed tilt), w = seed
    glm::vec4 along;    // xyz the row axis, w = row pitch (m)
    glm::vec4 normal;   // xyz panel normal (observer ENU, this frame's tracker angle), w = panel width (m)
    glm::vec4 params;   // x = block fill (area / disk), y = 1 tracker / 0 fixed, z = projected panel width (m), w = segment length (m)
};
static_assert(sizeof(GpuSolarSite) == 80, "GpuSolarSite layout mismatch");
// The refraction table (2026-10-26, SatelliteSimRefraction.cpp; Refraction.h): appended to GpuGroundBeams (no new
// sky binding: sat_sky.frag sits at its storage-buffer budget). Mirrored by RefrTable in sat_sky.frag.
struct GpuRefrEntry
{
    glm::vec4 a; // xyz = refraction per channel (rad; >= 1 = the ray ends on the surface), w = rms angle-of-arrival jitter (rad)
    glm::vec4 b; // x = Rayleigh column, y = Mie column, z = ozone (path in the layer / 20 km), w = haze column (all m)
};
struct GpuRefraction
{
    glm::vec4 map;    // e(u) = x + y sinh(z (u - w)), u = i / (N - 1): the apparent elevation of entry i
    glm::vec4 info;   // x = N (0 = no table), y = refraction above the table / Saemundsson, z = 1 refraction on, w = Sun disc gain
    glm::vec4 sun;    // x = the Sun centre's refraction (rad), y = its visible share (0..), z = shimmer gain, w = aoa there (rad)
    glm::vec4 sunCol; // the columns at the Sun's centre (as GpuRefrEntry::b)
    // Sunspot groups on the disc now (2026-10-27, SatelliteSimRefraction.cpp fillSunspots; sat_sky.frag sunspotFactor).
    glm::vec4 spotInfo;  // x = groups, y = the solar cycle's activity 0..1, z = the Moon centre's refraction (rad)
    glm::vec4 spots[2 * 16];   // group g: [2g] = (latitude, longitude from the central meridian (rad, + west), half-length (sphere radii), seed),
                               // [2g + 1] = (Joy's-law tilt (rad), envelope 0..1, complexity (delta) 0..1, size 0..1)
    GpuRefrEntry e[refr::kTableN];
    // The solar corona's structure now (2026-10-28, SatelliteSimCorona.cpp fillCorona; sat_sky.frag solarCoronaDyn): a
    // pure function of sim time from the solar cycle, the Sun's rotation and the space weather's CMEs.
    glm::vec4 corInfo;    // x = activity 0 (minimum) .. 1 (maximum), y = the fine structure's phase (mod 4), z = streamers,
                          // w = 1 the inertial lock's occulter (a coronagraph: drawn without an eclipse)
    glm::vec4 corInfo2;   // x = CMEs, y / z = the neutral line's apparent latitude on the east / west limb (rad),
                          // w = the coronagraph's radial display lift (exponent of r)
    glm::vec4 corStr[2 * 12];   // streamer k: [2k] = (position angle of its base (rad, west +), side +1 west / -1 east,
                                // position angle its stalk bends toward (its sheet), amplitude), [2k + 1] = (base half-width (rad), stalk half-width
                                // (rad), cusp radius (solar radii), bend toward the neutral line 0..1)
    glm::vec4 corCme[2 * 6];    // CME c: [2c] = (axis position angle from north, west + (rad), half-width (rad), front
                                // radius on the sky (solar radii), amplitude), [2c + 1] = (1 halo, seed, core share, push 0..1: how hard
                                // it sweeps the corona aside, its fades without the brightness)
};
static_assert(sizeof(GpuRefraction) == 80 + 2 * 16 * 16 + refr::kTableN * 32 + 32 + 24 * 16 + 12 * 16,
              "GpuRefraction layout mismatch");
// The beams' light on the ground gathered by site for a phone's sky (sat_sky_phone.frag LightPool; fillPhonePools): that shader
// cannot walk the list of beams in every pixel. From the observer's sea-level point, like the solar sites.
static constexpr int kMaxPhoneSites = 12, kPhoneShaftsWhole = 12, kPhoneShaftsRest = 8, kPhoneShaftsRest2 = 4;
static constexpr int kMaxPhoneShafts = kPhoneShaftsWhole + kPhoneShaftsRest + kPhoneShaftsRest2, kMaxPhonePools = kMaxPhoneSites + kMaxPhoneShafts;   // (the shafts' beams light the ground singly: the prototype "Light beams")
struct GpuPhoneShaft // phone_shafts.glsl
{
    glm::vec4 g; // xyz the ground it lands on (ENU from the eye), w = its radius (m), below 0: several beams together
    glm::vec4 s; // xyz toward the mirror, w = its light (the eye's display Suns, before the air)
};
struct GpuPhonePool
{
    glm::vec4 c;      // xyz the landing point, w = its reach squared (m2)
    glm::vec4 m0, m1; // the form (distance from the axis / radius)^2: xx yy zz, xy xz yz
    glm::vec4 dir;    // xyz toward the mirrors, w = 1 / the sine of their elevation (at least 0.15)
    glm::vec4 light;  // rgb on level ground (the eye's display Suns), w = the brightest beam's glint in the panels
    glm::vec4 gdir;   // xyz toward that beam's mirror, w = 0 one beam .. 1 many
};
struct GpuGroundBeams
{
    uint32_t count;
    uint32_t solarCount;  // GpuSolarSite entries in `solar` (was pad0)
    uint32_t pad1, pad2;
    GpuGroundBeam entries[kMaxGroundBeams];
    GpuSolarSite solar[kMaxSolarSites];
    GpuRefraction refr;
    uint32_t phonePoolCount, phoneShaftCount, phonePad[2];
    GpuPhonePool phonePools[kMaxPhonePools];
    GpuPhoneShaft phoneShafts[kMaxPhoneShafts];
};
static_assert(sizeof(GpuGroundBeams) == 16 + kMaxGroundBeams * 40 + kMaxSolarSites * 80 + sizeof(GpuRefraction) + 16 + kMaxPhonePools * 96 + kMaxPhoneShafts * 32, "GpuGroundBeams layout mismatch");
static_assert(offsetof(GpuGroundBeams, phoneShafts) == 31952, "phone_shafts.glsl ShaftBuf offset");
static_assert(offsetof(GpuGroundBeams, solar) == 10256 && offsetof(GpuGroundBeams, phonePoolCount) == 28480, "sat_sky_phone.frag SitesBuf offsets");
static_assert(offsetof(GpuGroundBeams, solar) == 16 + kMaxGroundBeams * 40, "GpuGroundBeams layout mismatch");
static_assert((16 + kMaxGroundBeams * 40) % 16 == 0, "GpuGroundBeams: the solar sites (vec4s) start on a 16-byte boundary in std430");

// ── Per-layer cloud shell descriptor (std140: 32 bytes, 2 × vec4) ─────────────
// Each layer is an infinitely thin sphere-shell sample of earthCloudsTex.
// Layers 0+ are evaluated in order; disabled layers (enabled=0) are skipped.
struct GpuCloudLayerParams
{
    float shellAltM;    // sphere-shell altitude above R_EARTH (m)
    float driftMult;    // cloudPhase longitude multiplier (1.0 = same speed as surface)
    float alphaMax;     // maximum opacity of this layer [0,1]
    float mipLod;       // fixed texture LOD (0=sharp, 2=soft/wispy)
    float coverageMult; // scales global coverage for this layer
    float densityMult;  // scales global density for this layer
    float enabled;      // 1.0 = active, 0.0 = skip
    float pad;
};
static_assert(sizeof(GpuCloudLayerParams) == 32, "GpuCloudLayerParams layout mismatch");

static constexpr int kNumCloudLayers = 4;

// ── Cloud parameters UBO (binding 9 in sky descriptor set) ───────────────────
// Matches the layout(binding=9) uniform CloudParams block in sat_sky.frag.
// Global tunables + per-layer descriptors.  cloudPhase is CPU-computed each frame.
// std140 layout: 96-byte global section (6×vec4) + 4 × 32-byte layer = 224 bytes.
// city_sprites.comp push constants (80 bytes).
struct CitySpritePC {
    glm::vec4 obsECEFDir;
    float simTime, gain, nightF;
    uint32_t capacity;
    float radiusM, cellM;
    int32_t halfCells;
    float innerM, weight, twinkleRate, pixAng, startFootM;
    glm::vec4 lampMix;   // x = the place's LED share - 0.55 (the ground's offset at the regional mean), y = its cool-white share
                         // z = the lights mirrored in water (0 none, 1 with the direct ones, 2 this level for them alone), w = their innerM
    glm::vec4 view{0.0f, 0.0f, 0.0f, -1.0f}; // the view's axis (ENU) and half angle; w < 0: no cull (city_sprites.comp)
    glm::vec4 wedge{0.0f, 0.0f, -2.0f, 0.0f}; // a phone's (-DCITY_PHONE): the ground in the picture, its direction and half width's cosine
    int32_t at[2] = {0, 0}, pad[2] = {0, 0};  // .. and the cell the dispatch begins at
};
static_assert(sizeof(CitySpritePC) == 128, "CitySpritePC must match city_sprites.comp");

// Launch pads drawn on the ground (2026-10-19; cloud_params.glsl PAD_MAX must match).
static constexpr int kMaxPadsGpu = 12;
static constexpr int kMaxCoastPatchesGpu = 4;   // == COAST_MAX (cloud_params.glsl)
static constexpr int kMaxFiresGpu = 8;          // == FIRE_MAX (cloud_params.glsl): wildfire burn scars
static constexpr int kCoastGridN = 48;          // == COAST_GRID_N (tools/make_pad_coasts.py GRID_N)
struct GpuCloudParams
{
    // Global controls — shared across all layers
    float coverage;           // global coverage gate [0,1]
    float density;            // global density sharpness scale
    float driftRate;          // base longitude drift rate (rad/s sim-time)
    float sunGain;            // global sun brightness multiplier
    float ambientGain;        // night-side ambient (for future use in volumetrics)
    float farBlend;           // review 18: the far cloud layer's share, 0..1 (cloudFarBlend(); was v1's unread hgG)
    float oceanWaveRangeM;    // review 21: "Sea wave range (km)" x 1000 (was v1's unread marchSteps)
    float oceanWaveFootK;     // review 21: "Sea wave sharpness" (was v1's unread lightSteps)
    float cloudPhase;         // CPU: fmod(driftRate * simTime, 2π) — uploaded each frame
    float extinctionCoeff;    // was pad0 (freed session 23 when cloudShadowFactor was removed); now
                              // carries the same atmospheric-extinction coefficient sat_flare.comp
                              // gets via push constant, so sat_sky.frag's Milky Way term can apply
                              // identical Kasten & Young dimming without its own push-constant field
    float cirrusWindAngle;    // C13: cirrus streak wind axis, radians (was pad1)
    float cirrusStretch;      // C13: cirrus noise anisotropic elongation factor (was pad2)
    float airglowGain;        // C15: master airglow brightness multiplier
    float airglowGreenGain;   // C15: green (557.7nm) band gain
    float airglowRedGain;     // C15: red (630.0nm) band gain
    float airglowSodiumGain;  // C15: sodium (589.3nm) band gain — keep dim relative to green
    float groundPatternFootM; // review 8: farm/ground pattern range, a pixel footprint (m) (was v1's unread shadowMaxDistM)
    float skyLodScreenH;      // sat_sky.frag's LOD pixel rows (output height while upscaling; was v1's maxRenderDistM)
    float viewSamplesMin;     // perf (session 24 round 2): N_VIEW floor for short rays (was pad2)
    float lightSamples;       // perf (session 24): N_LIGHT optDepth sub-march count (was pad3)
    float oceanSeaOctaves;    // perf (session 24): seaMap() octave count (height-trace geometry)
    float oceanDetailOctaves; // perf (session 24): seaMapDetail() octave count (wave normal)
    float oceanReflSamples;   // perf (session 24): ocean sky-reflection loop sample count (N_REFL)
    float viewSamplesMax;     // perf (session 24 round 2): N_VIEW ceiling for long/grazing rays (was pad4)
    float sunGainZenith;      // was pad3 — sun-gain multiplier near sun zenith, blended against
                              // `sunGain` (effectively the near-horizon/sunset value) by sun
                              // elevation in both cloudMarchCS/cirrusMarchCS and evalCloudLayer.
    float moonGain;           // shared moonlight brightness master — terrain direct term AND
                              // cloud_march.comp's moonContrib (was a hardcoded 0.015 there) both
                              // read this, so one slider keeps moonlit terrain and moonlit clouds
                              // calibrated to the same brightness instead of drifting apart
    float pad1;               // ACTUALLY repurposed (see SatelliteSim.cpp) — city-detail world-fixed
                              // east offset (m); kept named pad1 since sat_sky.frag/cloud_march.comp
                              // don't need to read it (CPU computes the offset, GPU just samples the
                              // resulting texture), name is stale but layout-critical, don't rename
    float pad2;               // ACTUALLY repurposed — city-detail world-fixed north offset (m); see pad1
    // Milky Way skybox (session 27): CPU-computed ENU->galactic basis rows (fixed orientation,
    // confirmed by eye against the real star field), mirroring the eciX/Y/Z basis-vector
    // convention already used for SatOrbitPC/SatFlarePC. dirGal = dot(enuDir, mwBasisRowN.xyz)
    // for N=0,1,2. .w of row0 carries a fixed gain of 1.0 (spare otherwise).
    glm::vec4 mwBasisRow0;
    glm::vec4 mwBasisRow1;
    glm::vec4 mwBasisRow2;
    // Per-layer descriptors
    GpuCloudLayerParams layers[kNumCloudLayers];
    // Aurora (C16, TERRAIN_PLAN.md Phase E): geomagnetic curtain primitive.
    float stormStrength;    // [0,1] drives oval equatorward expansion, brightness, fold chaos
    float auroraGain;       // master aurora brightness multiplier (sky curtain itself)
    float auroraCloudGain;  // master gain for LOCAL aurora ambient upwelling on CLOUDS only —
                            // split from auroraGroundGain (session 28 follow-up #6) because the
                            // two formulas' magnitudes aren't comparable: clouds have no albedo
                            // term at all (roughly full reflectivity assumed) while terrain/ocean
                            // multiply by the surface's own dark albedo, so one shared slider
                            // couldn't hit "plausible" for both at once.
    float auroraGroundGain; // master gain for the LOCAL, per-point aurora ambient/reflection
                            // lighting on TERRAIN/OCEAN (evaluated in-shader per pixel/sample,
                            // mirroring how moonlight is local) — distinct from auroraGain above
                            // (the sky curtain's own brightness) and auroraCloudGain (clouds).
    // Aurora "erosion" coverage gate (session 28 follow-up #8) — breaks the oval into patchy arcs.
    // See auroraCoverage() in sat_sky.frag/cloud_march.comp for the full design.
    float auroraCoverageFreq;      // per-degree colatitude frequency — patch size across the band
    float auroraCoverageAzFreq;    // azimuthal wobble frequency — keeps the boundary non-circular
    float auroraCoverageDriftRate; // wall-clock rad/s evolution speed
    float auroraShimmerRate;       // curtain fold noise evolution speed (wall-clock rad/s) — was a
                                   // fixed kAuroraShimmerRate constant (session 28 follow-up #9)
    // Struct grew 320->336 here (session 30): appended rather than reusing pad1/pad2 above, which
    // turned out to already be repurposed (city-detail world offset, read by name as cloud.pad1/
    // pad2 in sat_sky.frag) despite their stale "reserved" comments — do not repurpose those.
    float cloudTwilightAmbientGain; // gain on cloud_march.comp's twilightAmbient term — sky-lit
                                    // cloud at dusk/dawn only (twilightWeight is a bell, so this
                                    // contributes nothing in daylight or full night). Same UBO slot
                                    // that used to drive a non-decaying night floor; that term was
                                    // the wrong effect and is gone. Deliberately separate from
                                    // ambientGain, which also drives city-light upwelling.
                                    // Unused in sat_sky.frag — kept for layout parity.
    float cloudBaseVariance;        // was pad4 — noise-driven cloud base height undulation (hNorm
                                    // units, 0 = old perfectly flat base). See cloudMarchCS.
    float cloudErosionEdge;         // was pad5 — cloudDensity() erosion strength at the silhouette
                                    // edge (base near 0).
    float cloudErosionCore;         // was pad6 — cloudDensity() erosion strength at the dense core
                                    // (base near 1); kept lower than cloudErosionEdge.
    // Struct grew 336->352. std140 rounds a uniform block up to a multiple of 16, so a single
    // trailing float would have left the GLSL block at 352 while this struct stayed 340 — a
    // silent mismatch. The three pads keep both at 352; take one when the next field is needed.
    float sunGainElevBand; // sin(sun elevation) at which sunGainZenith fully replaces
                           // sunGain. Was a hardcoded smoothstep(0,1,sinElev): only
                           // half-way to the zenith value at 30 degrees up, so a sunset-
                           // tuned gain stayed dominant through most of the morning.
    float twilightBandHi;  // sin(sun elev) above which twilight cloud ambient is zero.
                           // Raise to bring the term FORWARD into sunset — the original
                           // hardcoded 0.15 left a gap where direct sun had faded but the
                           // sky term had not arrived (clouds briefly went black).
    float twilightBandLo;  // sin(sun elev) below which it is zero — how far into night it
                           // carries.
    // ORDER BELOW MUST MATCH shaders/include/cloud_params.glsl EXACTLY, field for field.
    //
    // This is the one pairing the shared header cannot protect — GLSL and C++ can't share a
    // declaration, so this struct is a hand-maintained mirror. It was gotten wrong immediately
    // after that header landed: these four were appended AFTER coverageMipLod in the GLSL but
    // inserted BEFORE it here. Nothing failed to compile and the static_assert still passed,
    // because the total size was right; every field from coverageMipLod onward simply read its
    // neighbour's value. The visible result was flatSunGainScale reading pad10 (0 -> black
    // clouds) and flatCoverageScale reading 4.0 (-> coverage x4, clouds swallowing the Earth).
    //
    // A size check cannot catch a permutation. When adding a field, add it in the same position
    // in both files, and prefer appending at the end of both.
    float coverageMipLod;      // mip the volumetric march samples earthCloudsTex at. Was a
                               // hardcoded 4.0 (~78 km/texel on the 8K source): the volumetric
                               // shape could only ever follow large blobs, while the flat 2D
                               // layer sampled sharply — which is why the two never matched
                               // and the 3D->2D crossfade had to be pushed out to 800 km.
    float flatCoverageScale;   // see cloud_params.glsl — maps the shared Coverage slider onto
                               // the flat 2D layer, which needs a lower value than the
                               // volumetric for the same apparent cloud amount.
    float flatSunGainScale;    // same idea for Sun gain: the flat layer is a single multiply
                               // while the volumetric accumulates through transmittance, so
                               // the same slider lands ~4x dimmer on the flat path.
    float fogTopAltM;          // C11 (repurposed from pad10) — ground fog shell top altitude
                               // (m above sea level); see fogMarchCS in cloud_march.comp.
    float fogDensity;          // C11 (repurposed from pad11) — fog density scale.
    float cloudDistFadeStartM; // distance-based 3D->2D crossfade: fully volumetric nearer than
                               // this, fully flat-2D beyond cloudDistFadeEndM. Keyed on the
                               // per-ray distance to the cloud shell, so it actually bounds the
                               // march — maxRenderDistM caps march LENGTH from the shell entry
                               // and so does nothing from orbit, where that span is just the
                               // ~9 km shell crossing.
    float cloudDistFadeEndM;
    float fogCoverage; // C11 (repurposed from pad12) — ground fog global coverage gate.
    float fogSunGain;  // C11 (repurposed from pad13) — fog sun-lit brightness gain,
                       // separate from cloud.sunGain per [[feedback_shared_gain_sliders]].
    // Terrain march distance fade (S4, RELEASE_v1_1_PLAN.md session 31) — see cloud_params.glsl
    // for the full design rationale. Fades out sat_sky.frag's terrain-relief march step budget
    // as this ray's own march reach (tExit) grows, skipping it outright beyond End and falling
    // back to the sea-level sphere, which already exists as the "no hit" result.
    float terrainDistFadeStartM;
    float terrainDistFadeEndM;
    float cloudOpacityScale; // repurposed from pad14 — see cloud_params.glsl for the full
                             // rationale: scales the volumetric cloud march's extinction
                             // coefficient directly, since per-sample density `d` is clamped to
                             // [0,1] before extinction is derived, so the `density` slider alone
                             // has a hard ceiling on achievable opacity. Default 1.0.
    float cityLightBlurLod;  // repurposed from pad15 — see cloud_params.glsl. Mip LOD blend
                             // target for earthNightTex/cityNightDetailTex under cloud, at full
                             // local cloud opacity. Default 3.0; 0 disables the blur.
    // Atmospheric scattering strength gains — see cloud_params.glsl for the full rationale.
    // Scale BETA_R_BASE/BETA_M_BASE (common.glsl) uniformly across every shader that shadows them.
    // Default 1.0 each reproduces the original hardcoded constants exactly.
    float atmosRayleighGain;
    float atmosMieGain;
    float cloudWarpStrength; // domain-warp amplitude / spatial frequency — their PRODUCT is the
    float cloudWarpFreq;     // shear. See cloud_params.glsl for the folding threshold.
    // Erosion redesign, 416 -> 432. APPENDED rather than reusing pad1/pad2 above, which are
    // already repurposed as the city-detail world offsets despite their stale names.
    float cloudSurfaceCarve;   // 0 = heightProfile multiplies the eroded field (original),
                               // 1 = it is subtracted, displacing the top/bottom SURFACE by the
                               // erosion noise instead of fading the noise out at it
    float cloudErosionBillow;  // 0 = original inverted-Worley polarity (removes round blobs,
                               // leaves a web), 1 = flipped (removes the web, leaves lumps)
    float cloudErosionBillowH; // normalised column height over which polarity ramps wispy->billowy
    float cloudErosionFreq;    // erosion lookup coordinate scale (was a hardcoded 1.5)
    // Directional-shading contrast, 432 -> 448. See cloud_params.glsl for why all four of these
    // were flattening the only term that carries lit-side/dark-side variation.
    float cloudMultiScatter; // 0 = single scatter (hard shadows), 1 = original 3-octave sum
    float cloudShadowFloorT; // hard floor on sun transmittance (was a fixed 0.05)
    float cloudGrazeShadow;  // sunOptDepth multiplier at zero sun elevation (was a fixed 0.35)
    float cloudConeLenScale; // multiplier on the self-shadow cone's length cap
    // Shape-aware shading + flat-layer decoupling, 448 -> 464. See cloud_params.glsl.
    float cloudVertShadeGain; // strength of the height-only shading ramp ("lasagna" banding)
    float cloudDensityAO;     // occlusion driven by local density — carries real cloud shape
    float cloudAOPower;       // where 1-exp(-d*power) bites; tune against `density`
    float flatDensityScale;   // flat 2D layer opacity, decoupled from volumetric `density`
    // Flat-2D Rayleigh decoupling, 464 -> 480. See cloud_params.glsl for why the flat layer needs
    // its own Rayleigh multiplier to make the 3D->2D crossfade match.
    float flatRayleighGain;        // extra BETA_R multiplier for evalCloudLayer only; 1.0 = no-op
    float flatTwilightAmbientGain; // flat layer's share of the twilight sky ambient, stacked on
                                   // cloudTwilightAmbientGain; 1.0 = volumetric-equal strength
    // Orbital terminator gate — claimed the last two pads, so the block is still 480 but there is
    // no slack left. The NEXT field added here has to grow this struct AND cloud_params.glsl by a
    // full 16 bytes together. See cloud_params.glsl for what these do and why they are altitude-
    // gated.
    float atmosTermStrength; // 0 = previous behaviour exactly; 1 = full suppression past the cut
    float atmosTermWidth;    // rolloff half-width in sin(sun elev); smaller = harder cliff
    // Airglow coverage + polar boost, 480 -> 496. See cloud_params.glsl for the full design.
    float airglowCoverageGain; // 0 = uniform shimmer (old behaviour), 1 = full patchy coverage
    float airglowPolarGain;    // RED band only: extra boost ramping toward the geomagnetic pole
    // ── Push-constant relief (496 -> 544) ────────────────────────────────────────────────────
    // These were push-constant fields on SatDrawPC / CloudMarchPC until both structs had to fit
    // the 128-byte maxPushConstantsSize floor (oldest AMD integrated GPUs). All are per-frame-
    // uniform (one value for the whole frame, not per-draw), which is exactly what a frame UBO is
    // for. Consumers: sat_sky.frag (all of them) and cloud_march.comp (dbgDisableMask,
    // showBeamDebugRays, beamMaxRangeM, beamSkyGlowGain, cloudShadowRangeM). Filled in
    // recordCompute()'s CloudParams block; MUST match cloud_params.glsl field-for-field (run
    // tools/check_cloud_params.py). Appended, not folded into pad21/pad22 — same rule as every
    // prior growth here.
    uint32_t dbgDisableMask;    // = debugDisableMask; profiling knockout bitmask
    uint32_t showBeamDebugRays; // 0/1 — draw each mirror's live pointing ray (cloud_march.comp)
    float skyGlareVisibility;   // eased sun-glare gate for sat_sky.frag's Milky Way
    float beamMaxRangeM;        // Reflect-Orbital beam render-range cutoff (m)
    float beamSkyGlowGain;      // beam->cloud illumination brightness (shared: sky frag + march)
    float beamGlowBleedGain;    // beam-driven sky-illumination wash gain (sat_sky.frag)
    float beamProximityGlow;    // CPU [0,1] observer-near-a-beam-line wash (sat_sky.frag)
    // Sky background surface brightness (mag/arcsec^2, larger = fainter) the light-pollution dome
    // asymptotes to at its bright end — the "inner city" anchor of the dark-sky exposure gate
    // (shaders/include/darksky.glsl). Reuses the slot that carried mwSuppressEased, the single
    // non-directional Milky Way suppression scalar that gate replaced: same offset, same size, so
    // this is a rename rather than a layout change. Mirror of cloud_params.glsl.
    float darkSkyCityMag;
    float cloudShadowRangeM;    // per-pixel terrain cloud-shadow fade distance (cloud_march.comp)
    float skyScreenW;           // sat_sky.frag render-target width  (skyLowResExtent at renderScale<1,
    float skyScreenH;           // else ctx.swapExtent) — for gl_FragCoord->UV; the point shaders
                                // carry their own screenSizePx (always full-res) in PointDrawPC
    // Zodiacal light, 532 -> 560. See cloud_params.glsl for the full design.
    float zodiacalWidthDeg;     // ecliptic-latitude Gaussian sigma near the sun (degrees)
    float zodiacalOuterFadeDeg; // elongation at which the cone has fully faded (degrees)
    // LOAD-BEARING PAD, not filler. On the zodiacal-light branch these two floats sat at 488/492
    // and the vec4 landed on 496 by luck. Behind the push-constant relief block above they sit at
    // 532/536, leaving 540 — not 16-byte aligned. std140 aligns the vec4 up to 544; glm::vec4 is
    // 4-aligned by default (no GLM_FORCE_ALIGNED_GENTYPES) so C++ would pack it at 540 and every
    // subsequent field would read its neighbour's bytes. The static_assert catches the resulting
    // size change (556 vs 560), but a future permutation at equal size would not — run
    // tools/check_cloud_params.py.
    float pad21;
    glm::vec4 eclipticPoleENU;  // xyz = ENU unit vector to ecliptic north pole, w = zodiacalGain
    // ── Dark-sky twilight term (560 -> 576) ──────────────────────────────────────────────────
    // Sun's own contribution to sky background brightness, for the dark-sky exposure gate in
    // darksky.glsl. Before this, the ONLY solar gate on the Milky Way was nightFactorEffSky's
    // clamp(-sunDirENU.w * 5, 0, 1), which saturates at sin(el) = -0.2 — i.e. it stops suppressing
    // anything once the sun is a mere 11.5 deg below the horizon, less than the end of NAUTICAL
    // twilight. So the Milky Way appeared at full strength while the sky was still visibly bright.
    // It was also completely non-directional, which is the bigger error: real twilight is an arch
    // low on the sun's side of the sky while the antisolar sky is already dark, so the Milky Way
    // should emerge from the east first, not everywhere at once.
    //
    // Appended (not slotted into an existing pad) per this header's own guidance. 3 fields + pad23:
    // std140 rounds the block up to a 16-byte multiple while C++ would pack it at 572, so the pad
    // is LOAD-BEARING exactly like pad21 above. Do not reuse it.
    float darkSkyTwilightMag0;   // sky surface brightness with the sun ON the horizon (mag/arcsec^2)
    float darkSkyTwilightEndDeg; // the span of darksky.glsl's 9-knot twilight table (24: a knot every
                                 // 3 deg; the zenith reaches the floor at 18, the end of astronomical
                                 // twilight)
    float darkSkyTwilightAniso;  // magnitudes the ANTISOLAR sky is darker than the solar side
    float oceanMwReflGain;       // gain on the Milky Way's reflection in the ocean surface
                                 // (sat_sky.frag). Claimed the alignment pad this block was
                                 // appended with — a real float either way, so the 16-byte
                                 // rounding it exists for is unchanged.
    // ── Environment probes (576 -> 592) — see cloud_params.glsl ─────────────────────────────
    glm::vec4 envMainObsDir; // xyz = the main observer's ECEF up (obsDir): the ENU frame the Milky
                             // Way / zodiacal bases are in, for sat_sky.frag's SKY_ENV variant
    // ── Procedural terrain detail (592 -> 656) — see cloud_params.glsl / terrain_detail.glsl ──
    glm::vec4 terrainAnchorRel;
    glm::vec4 terrainAnchorCell;
    float terrainDetailStrength;
    float terrainDetailAmpM;
    float terrainDetailGain;
    float terrainDetailErode;
    float terrainShadowStrength;
    float terrainMaterialStrength;
    float terrainDebugView;
    float terrainTextureStrength; // close-up material textures (terrain v2 P3, sat_sky.frag), 0 = off
    glm::vec4 terrainObsTexel; // xy = integer, zw = fraction of the observer's DEM texel coordinate
    glm::vec4 terrainErosion;  // x = strength, y = branching (tdErosion); z = night sky light, w = sky light (terrain v2)
    // ── Satellite ocean-glint reflection (688 -> 704) — see cloud_params.glsl ────────────────
    // The mirror-flare glints sat_flare.comp appends to OceanGlintBuf and sat_sky.frag composites
    // onto the sea surface. 2 fields + 2 pads: std140 rounds the block up to a 16-byte multiple
    // while C++ would pack it at 696, so the two fields after the pair keep it 16-byte padded. They
    // were pads (oceanGlintPad0/1) until the procedural city lights claimed them IN PLACE (2026-09-29):
    // renamed, same position, every offset unchanged — keep them exactly here.
    float oceanGlintGain;    // multiplier on the whole glint contribution (0 = no flare glints at all)
    float oceanGlintMinFlux; // minimum effectFlare (an OceanGlintBuf entry's .w) that draws at all
    float cityLightsStrength; // procedural city street lights (.plans/CITIES_PLAN.md), 0 = the old detail texture
    float cityRoadsStrength;  // the major roads (sky binding 28), x their share of the lights
    // -- Clouds v2 switch (704 -> 720), .plans/CLOUDS_V2_PLAN.md ------------------------------------
    // 1 = v2 draws the low/mid clouds: cloud_march.comp reads cloud_v2_resolve.comp's result instead
    // of running cloudMarchCS, sat_sky.frag skips flat layer 0, beam_self_march.comp and the ground
    // shadow use the v2 field. The pads are std140's rounding, load-bearing like the ones above.
    float sunCloudT;   // review 22 (was cloudsV2): the Sun disc's cloud transmittance from the eye
    float exposureScale;     // 2^(cv2ExposureEV)
    float highlightRolloff;  // cv2HighlightRolloff (sat_sky.frag's tonemap shoulder)
    float whiteBalance;      // cv2WhiteBalance (sat_sky.frag, before the tonemap)
    glm::vec4 cityParams;    // x twinkle rate, y ground glitter share under the sprites, z sprite reach (m), w sprite start (ground m per pixel)
    glm::vec4 oceanState;    // xy world offset wrapped into the wave period (m), z sea state from weather, w whitecaps (736 -> 752)
    glm::vec4 auroraSheets;  // x strength, y spacing (deg), z crisp share, w folds (752 -> 768)
    glm::vec4 taaJitter;     // xy sky TAA jitter (pixels), z orbit grade weight, w the Sun's true angular radius (rad) (768 -> 784)
    glm::vec4 moonCenter;    // xyz the Moon's centre from the Earth's, observer ENU (km); w its angular radius (rad)
    glm::vec4 moonMisc;      // x Sun fraction the observer sees past the Moon, y solar / z lunar eclipse possible, w distance (km) (784 -> 816)
    glm::vec4 cityLod;       // footprint (m/px) where x posts, y the street grid, z major roads, w the street layout end (816 -> 832)
    glm::vec4 cityLod2;      // x streets' share close up, y their share as they fade; z "Sea wave range fade" (review 28); w "Storm sea trails" (832 -> 848)
    glm::vec4 seaTune;       // review 24: x far sea ripple, y sea warp, z sea warp detail, w ripple size (px) (848 -> 864)
    // The auroral oval (864 -> 928, 2026-10-03): AuroraGpu (SpaceWeather.h), see cloud_params.glsl.
    glm::vec4 auroraMidnight; // xyz toward magnetic midnight (ECEF), w Kp
    glm::vec4 auroraOval;     // colatitudes (deg): equatorward midnight / noon, poleward midnight / noon
    glm::vec4 auroraSub;      // substorm: intensity, cos / sin MLT angle, 1 / half-width^2
    glm::vec4 auroraOval2;    // x brightness, y max lit colatitude, z ripple (deg), w substorm poleward push (deg)
    glm::vec4 auroraStorm;    // x storm features, y blue ray chance, z arc systems, w storm red glow (928 -> 944)
    glm::vec4 nightKeyENU;    // the night key light (Moon + supernova; xyz dir ENU, w its light vs the full Moon; w 0 = none:
                              // sat_sky.frag uses the Moon). Was auroraSky, unread since 2026-10-28 (944 -> 960)
    // Launch pads (960 -> 1552, 2026-10-19, SatelliteSim::launchFillPadParams): the nearest kMaxPadsGpu pads in the main
    // observer's ENU frame from its SEA-LEVEL point (terrain_detail.glsl's q). padInfo: x count, y "Launch pad graphics"
    // (0 = off), z night (1 dark .. 0 day), w how many of them (the nearest first) flatten the terrain.
    glm::vec4 padInfo;
    glm::vec4 padQ[kMaxPadsGpu];   // xyz pad centre, w the city exclusion radius (m)
    glm::vec4 padU[kMaxPadsGpu];   // xyz the layout's heading axis (horizontal at the pad), w kind (0 generic, 1 Falcon, 2 Starship)
    glm::vec4 padAux[kMaxPadsGpu]; // x plateau height (m above sea level), y seed, z flattened radius (m), w landing zone 1/0
    // Coasts around launch sites (1552 -> 11040, 2026-10-20, launchFillPadParams; data/launch_coasts.json): the nearest
    // kMaxCoastPatchesGpu patches, each a kCoastGridN^2 byte grid of the shore's signed distance, in the q frame.
    glm::vec4 coastInfo;                             // x patch count
    glm::vec4 coastC[kMaxCoastPatchesGpu];           // xyz centre, w half-width R (m)
    glm::vec4 coastE[kMaxCoastPatchesGpu];           // xyz east axis
    glm::vec4 coastN[kMaxCoastPatchesGpu];           // xyz north axis
    glm::vec4 coastCol[kMaxCoastPatchesGpu];         // rgb land colour, w land floor (m)
    glm::uvec4 coastG[kMaxCoastPatchesGpu * kCoastGridN * kCoastGridN / 16]; // the grids' bytes
    // Tropical cyclones at sea (11040 -> 11104, 2026-10-23, SatelliteSim::weatherFillSeaParams): the two nearest.
    glm::vec4 seaCycA[2];   // xyz Earth-fixed centre, w radius of maximum wind (m; 0 = none)
    glm::vec4 seaCycB[2];   // x vmax (m/s), y the wind field's reach (m)
    // Storm surge (11104 -> 11184, 2026-10-23, weatherFillSeaParams; terrain_detail.glsl tdSurgeAt), per seaCyc* entry.
    glm::vec4 surgeA[2];    // xyz the motion (Earth-fixed unit tangent), w the peak rise at the coast (m; 0 = none)
    glm::vec4 surgeB[2];    // xyz the surge side (right of the motion in the north, left in the south), w cos(reach)
    glm::vec4 surgeInfo;    // x 1 = any surge, y the largest peak (m), z the Sun's sea glitter gain, w the Sun's DRAWN angular radius (rad: sunAngRTrue x "Sun size")
    // Wildfire burn scars (11184 -> 12224, 2026-10-24, SatelliteSimWildfire.cpp weatherFillFireParams): the nearest
    // kMaxFiresGpu fires' burnt ellipses in the q frame (cloud_params.glsl for the fields).
    glm::vec4 fireInfo;                    // x count
    glm::vec4 fireC[kMaxFiresGpu];         // xyz centre (sea-level sphere), w semi-axis along the spread (m)
    glm::vec4 fireU[kMaxFiresGpu];         // xyz spread axis, w half width (m)
    glm::vec4 fireV[kMaxFiresGpu];         // xyz across axis, w seed
    glm::vec4 fireAux[kMaxFiresGpu];       // x freshness, y 1 / edge softness (m)
    glm::uvec4 fireK[kMaxFiresGpu * 4];    // fingers' radial factor at 64 angles, 4 bytes a uint
    // The Moon's body frame (12224 -> 12256, 2026-10-27, updatePositions: the IAU rotation model, so the optical
    // libration is real), in the observer's ENU: moonPole xyz the lunar north pole, w "Moon relief" (x the LOLA
    // heights; 0 = the smooth sphere); moonPrime xyz the body x axis (0 deg longitude on the equator), w "Moon shadows".
    glm::vec4 moonPole;
    glm::vec4 moonPrime;
    // The Milky Way's look (12256 -> 12288, 2026-10-28, sat_sky.frag "Milky Way"): mwLook x the gain under the air
    // ("Milky Way gain (ground)"), y above it ("... (space)"), z the contrast above the air (a power on the band's
    // luminance about 0.01, 1 = the photograph's), w 1 = the baked RGBA16F panorama is bound (A = the denoised glow).
    // mwLook2 x "Milky Way star clouds" (the share of the light in sub-texel points when zoomed in), y "Milky Way night
    // vision" (the ground's blue-grey: rod vision), z "Milky Way zoom detail" (the dust's sub-texel structure), w an
    // input pixel's angle (rad).
    glm::vec4 mwLook;
    glm::vec4 mwLook2;
    // The zoomed star clouds' tunables (12288 -> 12336, 2026-10-28, issue 20261028_191142): mwStar0 x / y the input pixel
    // per panorama texel where the zoomed view starts / is complete, z the share of lattice cells holding a point, w a
    // point's sigma (input px); mwStar1 x / y the glow's smoothstep (the faint sky between the star clouds stays smooth),
    // z the brightness distribution's exponent a (w = (1 - a) u^-a), w the lattice cell (input px); mwStar2 x the nebula
    // exclusion (0-1), y satAdaptMag, z the main observer's eye height (m), w the beams' isotropic sky glow (beamSkyIsoRaw).
    glm::vec4 mwStar0;
    glm::vec4 mwStar1;
    glm::vec4 mwStar2;
    // -- light2 (12336 -> 12352, 2026-11-05): the white balance's reference sunlight (cloud_params.glsl wbRef): x its height
    // (m: 2000, < 0 = the eye's), y the Rayleigh gain it takes (light3: "Cloud sunlight Rayleigh"; 0 = the sky's), z / w the Sun sines of the low-Sun fade (off / full).
    glm::vec4 wbRef;
    // -- moonTint (12352 -> 12368, 2026-11-24, issue_20261124_190627 "Moonlight during blood moons"): xyz the night key's
    // colour at luminance 1 (a lunar eclipse's red, SatelliteSim::nightKeyTint; 1 otherwise), multiplied into every
    // moonlit term's colour; w the Moon's eclipse light (luminance vs uneclipsed, already in moonDirENU.w).
    glm::vec4 moonTint;
    // -- auroraLight (12368 -> 12384, 2026-11-25, issue_20261124_232008): xyz the aurora's light from above at the
    // observer (RGB, a share of the full Moon overhead, as terrainErosion.z's night sky light; 0 on ordinary nights,
    // a few tenths on the Sun's Fury night): added to the night sky light on the clouds, ground and sea. w (2026-11-30): the
    // far share the v2 march thins every cloud but the storms by (cloudFarKeep, clouds_v2_layers.glsl CV2_FAR_KEEP; 0 = off).
    glm::vec4 auroraLight;
    // -- sensorSkyTint (12384 -> 12448, 2026-12-12, photo mode's sky colour). xyz: read only by sat_sky.frag -DSKY_SENSOR.
    // Per starSkyLum term (natural, city, Moon, beams) xyz the term's colour in the current instrument's bands against
    // the Sun's (the render's white), so the hook's u -> electrons (x the Sun's band factor) lands each band's own level;
    // a mono instrument gets its one band's ratio in all three. 1 with no photo state (photoSceneApplyGains).
    // The w components are flags and gains the CLOUD passes read too: [0].w = 2 marks the physical gain set (0 in the
    // eye's frames; cloud_v2_march.comp, include/cv2_far_lit.glsl and cloud_v2_beamvol.comp test > 1.5), + 0.25 for two
    // frames after the gain set changes (cloud_v2_beamvol.comp gathers every block then; SatelliteSim.cpp); [1].w =
    // kSensorCityU x G, the march's city light on the clouds in u (cloud_v2_march.comp, cv2_far_lit.glsl).
    glm::vec4 sensorSkyTint[4];
    // -- cityGlowTint (12448 -> 12464, 2026-12-12, photo/domecolour): xyz the eye's city skyglow colour at luminance 1, the
    // observer's lamp mix scattered by the air (photo::cityGlowRgb(photo::lampMixAt(obs))): the colour a colour sensor's
    // daylight-balanced frame shows for the same place. sat_sky.frag's dome (accumCity, cityGlowFront), and (photo/qa3-colour)
    // the city light on the clouds, fog and dust (cloud_v2_march, cv2_far_lit, cloud_refl, cloud_v2_searefl,
    // cloud_v2_lightning; the ground's lamps take the same lamp model, city_lamps.glsl). w: photo mode's
    // pre-gain G on the Sun's light while its scene render runs (photoSceneLutGain; 0 = none): cloud_v2_sunlut.comp
    // stores the Sun / sky table x it.
    glm::vec4 cityGlowTint;
    // -- nightSkyTint / moonSkyTint / mwStarlightTint (12464 -> 12512, 2026-12-12, photo/eyelook; sky-bodies.md "The eye's
    // night colours"): the eye's night sky in photo mode's colours. nightSkyTint xyz = the natural sky's colour
    // (photo::skyTermRgb(kSkyNatural): zodiacal light + starlight + airglow through the colour lens, daylight balanced,
    // luminance 1), w = "eye_photo_colours" (photometry, 1 = on, 0 = the old hand colours: the A/B); moonSkyTint xyz =
    // the moonlit sky's (kSkyMoon), w unused; mwStarlightTint xyz = the colour lens's balance for a star's band
    // magnitudes (photo::starlightBalance: 1 / the Sun's R, G, B factors; sat_sky.frag's Milky Way colours its
    // starlight's B-V with it), w unused.
    glm::vec4 nightSkyTint;
    glm::vec4 moonSkyTint;
    glm::vec4 mwStarlightTint;
    // -- zenithSkyTint (12512 -> 12528, 2026-12-12, photo/eyelook): xyz the colour photo mode gives the zenith now
    // (starSkySplit's terms, each in its colour lens colour, luminance 1), w = the share of it the eye takes (the
    // eye_photo_colours switch x the observer inside the air: 1 below 40 km, 0 above 100). cloud_march.comp's 630-nm
    // airglow band (the one night-sky part the sky pass cannot recolour: it rides in the clouds' composite).
    glm::vec4 zenithSkyTint;
    // -- cityLampTint (12528 -> 12544, 2026-12-13): xyz the direct unscattered lamp mix colour at luminance 1
    // (photo::cityLampMixRgb(photo::lampMixAt(obs))): lights cloud bases directly from below (and rain/reflections),
    // whereas cityGlowTint holds the Rayleigh-scattered skyglow dome (sky dome, fog/dust, cloud-top skyglow). w unused.
    glm::vec4 cityLampTint;
    // -- eyeCamX / eyeCamY / eyeCamZ (12544 -> 12592, 2026-12-13): the eye camera's ENU basis (right, up, forward)
    // with tan(fovY/2)*aspect in eyeCamX.w, tan(fovY/2) in eyeCamY.w, and live-view marker in eyeCamZ.w.
    glm::vec4 eyeCamX;
    glm::vec4 eyeCamY;
    glm::vec4 eyeCamZ;
};
static_assert(sizeof(GpuCloudParams) == 12592, "GpuCloudParams layout mismatch");
// sat_sky_minimal.frag declares only these four at their offsets (its SPIR-V budget): keep its CloudParamsSun in step.
static_assert(offsetof(GpuCloudParams, skyScreenH) == 528, "sat_sky_minimal.frag CloudParamsSun.skyScreenH offset");
static_assert(offsetof(GpuCloudParams, taaJitter) == 768, "sat_sky_minimal.frag CloudParamsSun.taaJitter offset");
static_assert(offsetof(GpuCloudParams, cityLod) == 816, "sat_sky_minimal.frag CloudParamsSun.cityLod offset");
static_assert(offsetof(GpuCloudParams, skyLodScreenH) == 68 && offsetof(GpuCloudParams, mwBasisRow0) == 112 && offsetof(GpuCloudParams, mwBasisRow2) == 144 &&
                  offsetof(GpuCloudParams, dbgDisableMask) == 488 && offsetof(GpuCloudParams, skyScreenW) == 524 &&
                  offsetof(GpuCloudParams, terrainShadowStrength) == 640 && offsetof(GpuCloudParams, cityLightsStrength) == 696 &&
                  offsetof(GpuCloudParams, exposureScale) == 708 && offsetof(GpuCloudParams, moonMisc) == 800 && offsetof(GpuCloudParams, cityLod2) == 832 &&
                  offsetof(GpuCloudParams, mwLook) == 12256 && offsetof(GpuCloudParams, mwLook2) == 12272,
              "sat_sky_phone.frag CloudParamsPhone offsets");
static_assert(offsetof(GpuCloudParams, surgeInfo) == 11168, "sat_sky_minimal.frag CloudParamsSun.surgeInfo offset");

// ── Push constants for sat_orbit.comp ────────────────────────────────────────
// Offsets verified against the push_constant block in sat_orbit.comp.
// Total: 96 bytes.
struct SatOrbitPC
{
    glm::vec4 enuX;               // East  basis in ECI (w unused) — offset 0
    glm::vec4 enuY;               // North basis in ECI (w unused) — offset 16
    glm::vec4 enuZ;               // Up    basis in ECI (w unused) — offset 32
    glm::vec3 sunDirECI;          // unit vector toward sun — offset 48
    float deltaT;                 // simTime - epochT0 (float precision) — offset 60
    glm::vec3 obsECI;             // observer ECI position (meters) — offset 64
    uint32_t satCount;            // total satellite count — offset 76
    uint32_t padMask0;            // offset 80 (was highlightMask: GpuSatTypeHeader::constHighlight since 2026-10-20)
    float gateClusterRad;         // offset 84: formationGateRad() - the sky angle (rad) a formation must span to read as
                                  // separate points to the eye (sat_orbit.comp gateF). Was padMask1 (enabledMask).
    float simDt;                  // simulated seconds this frame — offset 88
    float elevCutoff;             // sin(Earth-limb angle) — horizon cull threshold (≤ -0.01) — offset 92
    float beamGain;               // Reflect-Orbital ground-beam intensity multiplier — offset 96
    float reflectorLockWindowS;   // offset 100 — 2026-08-06 reversibility rework: fixed-width sim-time
                                  // window (seconds) a TargetedReflector satellite commits to one target
                                  // for. Target IDENTITY is chosen per-window (see sat_orbit.comp), not
                                  // by a persisted per-satellite lock — this is also the extrapolation
                                  // step the shader uses to reach a window's midpoint from `deltaT`/
                                  // `gmstNow` (see those fields below), so it doubles as "windowS".
                                  // Replaces the old rate-limited-slew design's mirrorSlewDegPerSec
                                  // (same push-constant slot, same settings-window slider).
    uint32_t targetCount;         // offset 104 — total loaded reflector targets (reflectorTargetCount).
                                  // sat_orbit.comp scans the full static ECEF set itself now (rotating
                                  // by gmstNow/derived gmstEval on the fly) instead of reading a
                                  // per-frame CPU-compacted night-side buffer — see CLAUDE.md's
                                  // TargetedReflector section. Replaces the old activeTargetCount.
    float minBeamElevSin;         // offset 108 — sin(reflectorMinElevDeg), precomputed on CPU. Candidate
                                  // targets below this local-elevation-at-target angle are rejected
                                  // outright (grazing, not just deprioritized).
    float gmstNow;                // offset 112 — current-frame GMST (rad), for rotating a target's
                                  // static ECEF entry to its LIVE ECI position (the actual aim/beam
                                  // position — see CLAUDE.md). Replaces the old mirrorSnap flag; nothing
                                  // persists across frames anymore, so there is no snap state to force.
    float windowFrac;             // offset 116 — fract(simTimeAbs / reflectorLockWindowS): this
                                  // frame's fractional position within the current lock window, in
                                  // [0,1). sat_orbit.comp uses -windowFrac*reflectorLockWindowS to
                                  // extrapolate deltaT/gmstNow back to the current window's START
                                  // instant (and one window further back for the previous window's),
                                  // exact rather than approximate for the same reason deltaT/gmstNow
                                  // themselves are (see that shader). Replaces the old
                                  // minBeamElevSinRelease — hysteresis is gone; a rate-limited ease
                                  // sized off windowFrac is what smooths a target change instead.
    float mirrorMaxRateDegPerSec; // offset 120 — real angular-rate cap for the closed-form ease
                                  // above: sat_orbit.comp derives an ease duration from the actual
                                  // angle between the previous and current window's targets (at the
                                  // current window's start instant) and this rate, then eases the
                                  // live orientation over that duration — a genuine max attitude
                                  // rate, unlike the old design's fixed-fraction-of-window crossfade
                                  // (2026-08-06 same-day follow-up: satellites were visibly snapping
                                  // to target because that crossfade only covered ONE of several
                                  // transition cases and wasn't derived from real angular distance).
    float flareMitigationTiltRad; // offset 124 — was pad2. Global flare-mitigation tilt angle
                                  // (radians) for AttitudeMode::SunTrackingTilted satellites — see
                                  // that enum value's comment and computeNormal() in sat_orbit.comp.
                                  // Deliberately global rather than per-satellite-type: it's an
                                  // operator policy knob, not orbital geometry, so it belongs beside
                                  // the other live photometry sliders (flareMitigationTiltDeg,
                                  // SatelliteSim.h) rather than growing GpuSatOrbit.
}; // 128 bytes
static_assert(sizeof(SatOrbitPC) == 128, "SatOrbitPC layout mismatch");

// ── Sky camera ────────────────────────────────────────────────────────────────
// Azimuth/elevation look direction in the local ENU frame.
// Right-click to capture mouse; WASD-style look via mouse deltas.
struct SkyCamera
{
    float azDeg = 0.0f;    // azimuth of look direction (0=North, 90=East), degrees
    float elDeg = 30.0f;   // elevation of look direction, degrees
    float fovYDeg = 70.0f; // vertical field of view, degrees
    // Roll about the look direction, degrees (+ = the camera banks right: the scene turns anticlockwise on screen):
    // a mirror the camera rig publishes (SatelliteSim::camRollDeg), like azDeg / elDeg.
    float rollDeg = 0.0f;
    // ENU -> camera rotation, published by the camera rig (2026-11-14, phase 3) from its look and up vectors: the
    // view is no longer built from az / el, so there is no up-vector switch near the zenith or nadir and the camera
    // can roll. Until the first publish, viewMatrix() falls back to the az / el construction.
    glm::mat3 viewEnu{1.0f};
    bool viewSet = false;
    float sens = 0.12f;    // mouse sensitivity (degrees per pixel)
    float sensMul = 1.0f;  // Settings > Controls "Mouse sensitivity" (controls.mouse_sensitivity): x sens, both look modes
    bool captured = false; // the right-drag look (menu mode) holds the cursor
    // Set when the FPS mode ends on a right press (or is entered with the button held): the press must not start a
    // right-drag look, so capture waits for the button to be released first.
    bool blockUntilRelease = false;

    // Phase 4: zoom reaches telescope FOVs so a resolvable satellite (the ISS is ~0.014 deg from the
    // ground) can cover enough pixels to draw as a mesh. Zoom is multiplicative so each scroll notch
    // or second of held zoom changes the FOV by the same RATIO at any magnification.
    static constexpr float kMinFovDeg = 0.5f;
    static constexpr float kMaxFovDeg = 120.0f;
    void zoomBy(float factor) { fovYDeg = glm::clamp(fovYDeg * factor, kMinFovDeg, kMaxFovDeg); }
    // Look sensitivity scaled with the FOV below 60 deg, so a pixel of mouse motion moves the view
    // by about the same number of screen pixels when zoomed in (unchanged at 60 deg and wider).
    float fovLookScale() const { return std::min(1.0f, fovYDeg / 60.0f); }
    float lookSens() const { return sens * sensMul * fovLookScale(); }

    // Returns a view matrix that transforms ENU directions into camera space.
    // Camera convention: +X=right, +Y=up, -Z=forward (standard OpenGL).
    glm::mat4 viewMatrix() const
    {
        if (viewSet)
            return glm::mat4(viewEnu);
        float az = glm::radians(azDeg);
        float el = glm::radians(elDeg);
        // Forward vector in ENU (x=East, y=North, z=Up)
        glm::vec3 fwd{sinf(az) * cosf(el), cosf(az) * cosf(el), sinf(el)};
        // World up = ENU Up. Fall back to North when near zenith/nadir.
        glm::vec3 worldUp = (fabsf(elDeg) > 88.0f)
                                ? glm::vec3{0.0f, 1.0f, 0.0f}  // North when near zenith
                                : glm::vec3{0.0f, 0.0f, 1.0f}; // ENU Up otherwise
        const glm::mat4 view = glm::lookAt(glm::vec3(0.0f), fwd, worldUp);
        if (rollDeg == 0.0f)
            return view;
        // Camera space is +X right, +Y up, -Z forward: banking right turns camera-space vectors anticlockwise about +Z.
        return glm::rotate(glm::mat4(1.0f), glm::radians(rollDeg), glm::vec3(0.0f, 0.0f, 1.0f)) * view;
    }

    // RMB captures the mouse and releasing it lets go. True when the drag turns the view this frame (held before this
    // frame and still held); the turn itself is the camera rig's (SatelliteSim::camYaw / camPitch).
    bool updateCapture(GLFWwindow *win)
    {
        if (!captured)
        {
            if (blockUntilRelease)
            {
                if (glfwGetMouseButton(win, GLFW_MOUSE_BUTTON_RIGHT) == GLFW_RELEASE)
                    blockUntilRelease = false;
                return false;
            }
            if (glfwGetMouseButton(win, GLFW_MOUSE_BUTTON_RIGHT) == GLFW_PRESS)
            {
                captured = true;
                glfwSetInputMode(win, GLFW_CURSOR, GLFW_CURSOR_DISABLED);
            }
            return false;
        }
        if (glfwGetMouseButton(win, GLFW_MOUSE_BUTTON_RIGHT) == GLFW_RELEASE)
        {
            captured = false;
            glfwSetInputMode(win, GLFW_CURSOR, GLFW_CURSOR_NORMAL);
            return false;
        }
        return true;
    }
};

// ── Fixed orbital parameters (one per satellite, computed once at init) ───────
struct SatOrbit
{
    float raan;           // right ascension of ascending node (radians)
    float incl;           // inclination (radians) — per-satellite so RandomShell can vary
    float u0;             // initial mean argument of latitude (radians)
    uint32_t typeIdx;     // index into satTypes[]
    float altM;           // orbital altitude above surface (meters) — per-satellite
    float tumbleRate;     // rotation rate (rad/s); 0 = not tumbling
    float tumblePhase;    // initial rotation angle (radians)
    glm::vec3 tumbleAxis; // fixed body tumble axis (unit vector in ECI)
    bool alignTerminator; // if true, incl/raan are recomputed from sunDirECI each frame
    float targetTerminatorAngle = 0.0f;
    // Formation ring member (cluster_shape "ring"). raan/incl/u0/altM are the CLUSTER CENTRE's
    // circular orbit; the member flies the bounded Clohessy-Wiltshire (Hill) relative orbit about it,
    // in the centre's radial / along-track / cross-track frame, with theta = u + delta:
    //   x (radial)      =     a cos(theta)        =  P cos u - Q sin u
    //   y (along-track) = -2 a sin(theta)        = -2 (P sin u + Q cos u)
    //   z (cross-track) =  k a cos(theta)        =  k x
    // P = a cos delta, Q = a sin delta. Drift-free (x'' - 2n y' - 3n^2 x = 0, y'' + 2n x' = 0,
    // z'' + n^2 z = 0): a member below the centre runs ahead, one above falls behind, and the whole
    // formation turns once per orbit. Mirrored in sat_orbit.comp and satOrbitStateAt().
    bool formation = false;
    float formP = 0.0f, formQ = 0.0f, formK = 0.0f;
    // ── Precomputed frame-invariant constants (set once in buildOrbits) ────────
    float R_sat = 0.0f;    // kEarthRadius + altM
    float meanMot = 0.0f;  // sqrt(kGM / R_sat^3)
    float cosI = 0.0f;     // cos(incl)
    float sinI = 0.0f;     // sin(incl)
    float cosRaan = 0.0f;  // cos(raan) — valid when !alignTerminator
    float sinRaan = 0.0f;  // sin(raan) — valid when !alignTerminator // TargetedReflector: angle (rad) along the terminator great-circle
    uint32_t constIdx = 0; // index into constellations[] — set by buildOrbits()
                           // that selects the ground target this mirror aims at.
                           // Terminator basis: t1=cross(sunDir,ref), t2=cross(sunDir,t1).
                           // Target = kEarthRadius × (cos(angle)×t1 + sin(angle)×t2).
    int32_t poolSlot = -1; // >= 0: a Kessler pool record (kPool[poolSlot]); its orbit lives there
    int32_t launchSlot = -1; // >= 0: a launch record (a train raising, a retiree deorbiting; SatelliteSimLaunches.cpp)
    // The altitude whose period the satellite flies (>= 0; else altM's). A Shells cluster scattered in altitude
    // (cluster_alt_jitter_km) keeps its SHELL's period, as a station-kept slot does: with its own, a 250 m offset
    // drifts 2.4 km along the orbit per revolution, and phases counted from J2000 had turned the shipped even
    // spacing into random gaps by the sim's dates (one 565 km plane in 2036: 0.04 to 488 km, 26 under 5 km).
    float periodAltM = -1.0f;
};

// (2026-10-29, workstream A) satOrbits: the roster and the launch block in a vector; the Kessler pool's entries (one per
// pool slot, after them) are MADE ON READ from the mirror's record (kPool[j], the rule kesslerSetPoolOrbit kept): a
// stored copy was ~100 B a slot, ~480 MB at the pool's 5M slots, a third copy of the pool. A pool entry read through
// operator[] lives in a small per-thread ring (the last 512 reads): read what you need from it, never keep the
// reference. Writes go to the roster / launch block only (a pool entry written is a copy, lost).
class SatOrbitTable
{
  public:
    void bindPool(const std::vector<kessler::PoolRec> *pool, size_t poolBase)
    {
        pool_ = pool;
        poolBase_ = poolBase;
    }
    size_t size() const { return (pool_ && base_.size() == poolBase_) ? poolBase_ + pool_->size() : base_.size(); }
    bool empty() const { return size() == 0; }
    const SatOrbit &operator[](size_t i) const { return i < base_.size() ? base_[i] : poolEntry(i); }
    SatOrbit &operator[](size_t i) { return i < base_.size() ? base_[i] : const_cast<SatOrbit &>(poolEntry(i)); }
    void resize(size_t n) // (the pool's part follows kPool)
    {
        const size_t m = pool_ && n > poolBase_ ? poolBase_ : n;
        base_.reserve(m); // (exactly: a vector doubles, 140 MB more for the launch block's few thousand)
        base_.resize(m);
    }
    void reserve(size_t n) { base_.reserve(pool_ && n > poolBase_ ? poolBase_ : n); }
    size_t capacity() const { return base_.capacity(); }
    void clear()
    {
        base_.clear();
        pool_ = nullptr; // (a new roster: kesslerRestart binds the pool again)
    }
    void push_back(const SatOrbit &o) { base_.push_back(o); }
    SatOrbit &back() { return base_.back(); }
    const SatOrbit &back() const { return base_.back(); }
    SatOrbit *data() { return base_.data(); }
    const SatOrbit *data() const { return base_.data(); }
    std::vector<SatOrbit>::iterator begin() { return base_.begin(); }
    std::vector<SatOrbit>::iterator end() { return base_.end(); }
    std::vector<SatOrbit>::const_iterator begin() const { return base_.begin(); }
    std::vector<SatOrbit>::const_iterator end() const { return base_.end(); }
    // The stored part (the roster and the launch block): for functions that read the roster.
    operator const std::vector<SatOrbit> &() const { return base_; }
    const std::vector<SatOrbit> &stored() const { return base_; }
    static SatOrbit poolOrbit(const kessler::PoolRec &r, uint32_t j)
    {
        SatOrbit o{};
        o.typeIdx = r.type;
        o.constIdx = r.constIdx;
        o.incl = (float)r.incl;
        o.altM = (float)(r.a - satphot::kEarthRadiusM);
        o.R_sat = (float)r.a;
        o.meanMot = r.n;
        o.tumbleRate = r.tumbleRate;
        o.tumblePhase = r.tumble0;
        o.tumbleAxis = glm::vec3(kessler::poolTumbleAxis(j));
        o.poolSlot = (int32_t)j;
        return o;
    }

  private:
    std::vector<SatOrbit> base_;
    const std::vector<kessler::PoolRec> *pool_ = nullptr;
    size_t poolBase_ = 0;
    const SatOrbit &poolEntry(size_t i) const
    {
        thread_local SatOrbit ring[512];
        thread_local unsigned next = 0;
        SatOrbit &o = ring[next++ & 511u];
        const size_t j = i - poolBase_;
        o = (pool_ && i >= poolBase_ && j < pool_->size()) ? poolOrbit((*pool_)[j], (uint32_t)j) : SatOrbit{};
        return o;
    }
};

// ── SatelliteSim ──────────────────────────────────────────────────────────────
namespace launchsim
{
struct LBatch; // SatelliteSimLaunches.cpp
}

class SatelliteSim : public Simulation
{
public:
    const char *name() const override { return "SAT LIGHT SIM"; }

    void init(VulkanContext &ctx) override;
    void onResize(VulkanContext &ctx) override;
    // Startup graphics chooser (2026-10-06, SatelliteSimBootChooser.cpp; CLAUDE.md "Startup graphics
    // chooser"): App asks before init(); options 0 Full graphics, 1 Planetarium, 2 Potato.
    bool prepareBootChooser(VulkanContext &ctx, BootChooserSpec &spec) override;
    void setBootChoice(int option, bool askAgain) override;
    void recordCompute(VkCommandBuffer cmd, VulkanContext &ctx, float dt) override;
    SatDrawPC buildSkyDrawPC(VulkanContext &ctx);     // sky background (recordPrePass + recordDraw Pass 1)
    PointDrawPC buildPointDrawPC(VulkanContext &ctx); // satellite / star / planet point draws
    void recordPrePass(VkCommandBuffer cmd, VulkanContext &ctx, float dt, uint32_t imgIdx) override;
    void recordBackground(VkCommandBuffer cmd, VulkanContext &ctx, float dt, uint32_t imgIdx);
    // renderPassLoad when the background was drawn before the pass (renderScale < 1, or the sky TAA path).
    VkRenderPass activeRenderPass(VulkanContext &ctx) override
    {
        return (renderScaleNow < 0.999f || skyTaaUsedThisFrame) && !skyTaaColourInPass_ ? ctx.renderPassLoad : ctx.renderPass;
    }
    void recordDraw(VkCommandBuffer cmd, VulkanContext &ctx, float dt) override;
    void buildUI(float dt, UIRenderer &ui) override;
    void setAudio(AudioSystem *audio) override;
    void setWindow(GLFWwindow *w) override { win = w; }
    VkClearValue clearColor() const override { return {{{0.0f, 0.0f, 0.015f, 1.0f}}}; }
    // NEW-7: numeric caps (Off/Cap30/Cap60/Cap120 all run MAILBOX/IMMEDIATE present, uncapped
    // submission) need App::mainLoop to pace them manually; VSync (FIFO) paces itself.
    float targetFpsCap() const override
    {
        // An every-frame recording is paced at the video's rate: drawn faster, the sim would run fast-forward in
        // front of the player (a 144 Hz display into a 60-fps video); the player's own cap would only slow it.
        if (videoForcedActive())
            return 1.0f / videoForcedDt_;
        if (phoneIdleCap_ > 0.0f)
            return phoneIdleCap_;
        switch (fpsCapMode)
        {
        case FpsCapMode::Cap30:
            return 30.0f;
        case FpsCapMode::Cap60:
            return 60.0f;
        case FpsCapMode::Cap120:
            return 120.0f;
        default:
            return 0.0f; // Off, VSync
        }
    }
    bool consumeSwapchainRebuildRequest() override
    {
        if (!fpsCapSwapchainRebuildPending)
            return false;
        fpsCapSwapchainRebuildPending = false;
#ifdef __EMSCRIPTEN__
        return false; // (a page has one present mode: the rebuild made every full-size target again, once at each start)
#else
        return true;
#endif
    }
    // UC6: see Simulation.h for the calling convention (peek before ui.record(), record the copy
    // after the render pass ends, finalize at the top of the next frame).
    bool wantsCleanScreenshot() const override { return screenshotRequested && !screenshotIncludeUI; }
    void recordScreenshotCopy(VkCommandBuffer cmd, VulkanContext &ctx, VkImage image) override;
    void finalizeScreenshot() override;
    // Video export (SatelliteSimVideo.cpp): the clean frame is copied before the UI while recording without it.
    bool wantsPreUiCopy() const override;
    void recordPreUiCopy(VkCommandBuffer cmd, VulkanContext &ctx, VkImage image) override;
    void recordPostPreUiDraw(VkCommandBuffer cmd, VulkanContext &ctx) override;
    // UC6: shared by KB_SCREENSHOT (dispatchKeyAction) and the left HUD panel's camera button —
    // builds screenshotPath and sets screenshotRequested, or no-ops if a capture is already in
    // flight (copy pending or still encoding). withUi: the shot keeps the interface (the screenshot's own
    // toast, the issue-report note bar and window are left out: shotHidesOverlays).
    void requestScreenshot(bool withUi = false);
    // A player's screenshot or issue-report shot WITH the UI is being taken this frame: buildUI leaves out the
    // things that only exist because of the shot (its toast, the report note bar, the Issue reports window), so
    // the image shows what the player was looking at. Harness captures (`capture ui=1`) never set it.
    bool shotHidesOverlays() const { return screenshotRequested && screenshotIncludeUI && screenshotHideOverlays_; }
    // HQ photo (review 13): render photoScaleSetting x the window's resolution offscreen (App switches to
    // VulkanContext's photo target while photoScaleRequest() > 0), the clouds at full rate and time
    // paused, let photoSettleFrames frames accumulate (cloud history, sky TAA), then save that frame
    // as screenshots/satlight_hq_<time>.png and restore everything. Point and glare sizes are scaled by
    // the factor so stars and satellites keep their on-screen look; the bloom's radius is not.
    void requestPhoto();
    void updatePhoto(VulkanContext &ctx);
    void endPhoto();
    uint32_t photoScaleRequest() const override { return photoScaleActive; }
    float photoScaleSetting = 1.0f;   // display.photo_scale: the photo's resolution in window sizes (1-4)
    float photoSettleFrames = 48.0f;  // display.photo_frames: frames accumulated before the capture
    uint32_t photoScaleActive = 0;
    int   photoState = 0;             // 0 idle, 1 settling, 2 captured (restoring once read back)
    int   photoFrame = 0;
    std::string photoPathOverride;    // harness `photo`: the capture path instead of screenshots/
    bool  photoSavedPaused = false;
    float photoSavedFullRateKm = 0.0f, photoSavedSparse = 0.0f;
    float photoSavedPointSigma = 0.0f, photoSavedPointMax = 0.0f, photoSavedGlareSize = 0.0f;
    float photoSavedGodrayFroxels = 1.0f;   // the photo traces the god rays per pixel (the froxels' direct path)
    void cleanup(VkDevice device) override;
    void onKey(GLFWwindow *w, int key, int action) override;
    void onCursorPos(GLFWwindow *w, double x, double y) override;
    // Automation harness (docs/HARNESS.md, SatelliteSimHarness.cpp).
    float frameDt(float realDt) override;
    bool wantsQuit() const override { return harnessQuit_ || (quitHeldForVideo_ && !video_.busy() && !photoVideoBusy()); }
    bool holdQuit(bool closeAgain) override;   // SatelliteSimVideo.cpp: a video still being written holds the quit
    void onChar(GLFWwindow *w, unsigned int codepoint) override;
    // The console, a focused text field (Esc cancels the edit) and a playing / exporting cinematic (Esc stops it)
    // keep Esc from quitting the app.
    // (Esc closes the report bar; since 2026-10-21 it also cancels a key rebind that is listening instead of quitting)
    bool capturesKeyboard() const override
    {
        if (consoleOpen_ || textEdit_.id != 0 || cineActive() || reportBarOpen_)
            return true;
        if (photoFrameShown()) // (Esc goes back from photo mode's frame to the sky: SatelliteSimPhotoWindow.cpp)
            return true;
        for (const auto &kb : keybindings)
            if (kb.listening || kb.listeningPad)
                return true;
        return false;
    }

private:
    // ── SSBOs ─────────────────────────────────────────────────────────────────
    // satVisibleBuf, satOrbitBuf and satTypeBuf are sized to the loaded satellite/type counts, not
    // to MAX_SATELLITES — see createSatBuffers(), which runs once initConstellation() knows them.
    VkBuffer satVisibleBuf = VK_NULL_HANDLE; // device-local; sat_orbit.comp → sat_flare.comp (in place) → vertex
    VmaAllocation satVisibleMem = VK_NULL_HANDLE;
    VkBuffer satTypeBuf = VK_NULL_HANDLE; // host-visible/coherent: GpuSatTypeHeader + GpuSatType[]
    VmaAllocation satTypeMem = VK_NULL_HANDLE;
    void *satTypeMapped = nullptr;
    // Phase 1b compact visible list: slot → satellite index, and the list header / indirect args.
    VkBuffer satVisibleIdxBuf = VK_NULL_HANDLE; // device-local, uint per compact slot
    VmaAllocation satVisibleIdxMem = VK_NULL_HANDLE;
    VkBuffer satListBuf = VK_NULL_HANDLE; // device-local GpuSatListHeader (also INDIRECT_BUFFER)
    VmaAllocation satListMem = VK_NULL_HANDLE;
    VkBuffer pointStyleBuf = VK_NULL_HANDLE; // host-coherent UBO: GpuPointStyle, rewritten every frame
    VmaAllocation pointStyleMem = VK_NULL_HANDLE;
    void *pointStyleMapped = nullptr;
    VkBuffer satLobeBuf = VK_NULL_HANDLE; // host-visible/coherent: every model type's GpuSatLobe[] (Phase 3)
    VmaAllocation satLobeMem = VK_NULL_HANDLE;
    void *satLobeMapped = nullptr;
    // Phase 3b: every model type's occluders and lobe sample points, packed like satLobeBuf.
    VkBuffer satOccluderBuf = VK_NULL_HANDLE;
    VmaAllocation satOccluderMem = VK_NULL_HANDLE;
    void *satOccluderMapped = nullptr;
    VkBuffer satLobeSampleBuf = VK_NULL_HANDLE;
    VmaAllocation satLobeSampleMem = VK_NULL_HANDLE;
    void *satLobeSampleMapped = nullptr;
    // Tier 1–3 dedicated part-occlusion queues & baked octahedral bitmask table.
    VkBuffer satOccListBuf = VK_NULL_HANDLE; // device-local GpuSatOccListHeader (also INDIRECT_BUFFER)
    VmaAllocation satOccListMem = VK_NULL_HANDLE;
    VkBuffer satOccJobBuf = VK_NULL_HANDLE; // device-local GpuSatOccJob[kMaxOccJobs]
    VmaAllocation satOccJobMem = VK_NULL_HANDLE;
    VkBuffer satOccMaskBuf = VK_NULL_HANDLE; // Tier 3 baked uint16 octahedral bitmasks (packed uint32[])
    VmaAllocation satOccMaskMem = VK_NULL_HANDLE;
    void *satOccMaskMapped = nullptr;

    // ── Satellite picking / selection tracking ────────────────────────────────
    // pickedVisibleBuf mirrors the 80-byte GpuSatListHeader every frame (host-visible, mapped
    // once like glowBuf): its `selected` record lets buildUI reproject the selected satellite
    // without reading back the full (device-local) satVisibleBuf, and its `count` is the real
    // visible-satellite count. Only a click (pickSatelliteAt) reads the list itself.
    // See pickSatelliteAt/projectSkyDirToScreen.
    VkBuffer pickedVisibleBuf = VK_NULL_HANDLE;
    VmaAllocation pickedVisibleMem = VK_NULL_HANDLE;
    void *pickedVisibleMapped = nullptr;
    int selectedSatIndex = -1;        // index into satOrbits[]/satVisibleBuf; -1 = no selection
    glm::vec3 lastPickedSkyDir{0.0f}; // previous frame's ENU sky direction for the selection
    float lastPickedFlare = 0.0f;     // previous frame's flareIntensity for the selection (>0 = on screen)
    // Cached info text, reformatted only when selectedSatIndex changes (see formatSelectedSatInfo).
    // Separate per-line buffers, not one multi-line string — Clay/UIRenderer text draws a single
    // line per CLAY_TEXT call with no embedded-newline support.
    // buildSelectedSatPanel renders only [0] (name) and [1] (type) for a satellite — its orbit rows
    // [2..6] are shown by the satellite window instead, as the ORBIT section's `viewerOrbitValue`
    // (see updateViewerObserverInfo).
    // A PLANET selection still renders the whole array: it has no model window to move into.
    // 7th slot (session follow-up): optional "Power output" line, filled only for satellites whose
    // primary surface uses AttitudeMode::SunTrackingTilted (see formatSelectedSatInfo); left empty
    // for everything else, including planets — formatSelectedPlanetInfo never touches
    // planetInfoLine[6].
    static constexpr int kSelInfoLines = 7;
    // 160 wide: a rocket's or a train member's label runs past 40 characters (it was cut mid-word).
    static constexpr int kSelInfoLineLen = 160;
    char selInfoLine[kSelInfoLines][kSelInfoLineLen] = {};
    char planetInfoLine[kSelInfoLines][kSelInfoLineLen] = {}; // same shape, filled by formatSelectedPlanetInfo

    // ── Photometry readout + GPU parity (benchmarking M2) ─────────────────────
    // The exact inputs the last sat_orbit.comp dispatch was given (captured where SatOrbitPC is
    // built). Next frame, updateSelectedPhotometry() re-evaluates the selected satellite with the
    // CPU evaluator (SatPhotometry) at THOSE inputs and compares its raw flux with the value
    // sat_flare.comp mirrored into GpuSatListHeader::selectedRawFlux — so the gap measures only
    // GPU-vs-CPU arithmetic (float orbit baking, float math), not a frame of motion.
    struct ParityInputs
    {
        bool valid = false;
        int satIdx = -1;
        uint32_t frameId = 0; // that dispatch's tag (GpuSatListHeader::selectedPad), see parityRing
        double tAbs = 0.0; // sim time of that dispatch, seconds since J2000
        glm::vec3 sunDirECI{0.0f};
        glm::vec3 obsECI{0.0f};
        // The eye in double (the meshes' eye: followObsEcef while following) and that dispatch's ENU basis: what the
        // close-range positions are relative to (GpuSatListHeader::nearRel), and the frame of the GPU's skyDir.
        glm::dvec3 eyeEci{0.0};
        glm::vec3 enuX{1.0f, 0.0f, 0.0f}, enuY{0.0f, 1.0f, 0.0f}, enuZ{0.0f, 0.0f, 1.0f};
        float flareTiltRad = 0.0f;
        float brightnessScale = 1.0f;
        float mirrorBoost = 1000.0f;
        int occlusionMode = 1;
    };
    ParityInputs parityPending;
    // The header read back is not always the last dispatch's (it is a slotted readback: two frames old with two frames
    // in flight), so each dispatch tags its header (selectedPad = parityFrameId) and its inputs are kept here by tag:
    // the CPU side of the parity check is evaluated at the instant of the header it is compared with. Paired by "the
    // previous frame", the range and direction gaps read one frame of the satellite's motion (120 m at 1x, km in warp).
    ParityInputs parityRing[8];
    uint32_t parityFrameId = 0;
    // The angle between the selection's direction as the GPU drew it (GpuSatListHeader::selected.skyDir) and the CPU
    // evaluator's from the same eye at the same instant (harness `state` -> selection.gpu_dir_err_deg): the float
    // rounding of a satellite's place, as seen. Degrees at 11 m before the close-range positions, ~1e-5 with them.
    double selGpuDirErrDeg = 0.0;
    bool selGpuDirErrValid = false;
    // The magnitude readout the selection panel shows ("Mag -1.23  (1000 km -1.10)"). It used to be
    // three lines (magnitude / range+phase / the GPU-vs-CPU parity text) — the range and phase moved
    // to the info window's OBSERVER box, and the parity LINE was dropped from the UI (2026-09-24) with
    // the whole selector-window readout; the parity CHECK and its mismatch log below stay.
    static constexpr int kSelPhotLines = 2; // magnitude; its formation's combined magnitude
    char selPhotLine[kSelPhotLines][48] = {}; // rebuilt every frame
    bool selParityWarn = false;               // parity gap above kParityWarnMag (drives the log's severity)
    bool selParityValid = false;              // the last check's numbers (harness `state` selection.parity)
    double selParityDmag = 0.0, selParityRangeGpuM = 0.0, selParityRangeCpuM = 0.0;
    static constexpr double kParityWarnMag = 0.02;
    int parityLogCooldown = 0;                // frames until the next mismatch may be logged
    void updateSelectedPhotometry();
    // The selected satellite's orbit exactly as uploadSatOrbits() bakes it (floats promoted, SSO
    // RAAN anchored at sim start) — what the parity readout and the trace evaluate.
    SatOrbitElems orbitElemsOf(const SatOrbit &orb) const;
    SatOrbitElems rosterElemsOf(const SatOrbit &orb) const; // the plain roster orbit (no Kessler state)
    // The ground-site mirror aim as sat_orbit.comp sees it (the loaded reflector targets + the lock
    // window / slew / elevation settings), for the CPU evaluator: satGroundSiteIdeal().
    SatGroundSiteAim groundSiteAim() const;

    // ── Magnitude trace (benchmarking M9) ─────────────────────────────────────
    // "Trace pass" in the selected-satellite panel: the CPU evaluator over the selection's current
    // (or next) pass, plotted in its own window and exportable as a self-describing CSV that
    // SatModelTool --replay-trace re-runs row for row (SatTrace.h). Computed once per click, not per
    // frame; only the "now" marker moves.
    static constexpr int kTraceSamples = 400;
    // Ground-site mirrors: plus rows about each turn's close approach to the observer (refineSatTraceTurns), so
    // a sub-second flare between targets is on the curve. Off only for the harness's before/after (`trace refine=0`).
    bool traceRefine = true;
    int traceRefinedRows = 0; // rows the last trace added beyond the kTraceSamples grid
    WindowChrome traceChrome;
    bool hovTraceClose = false, hovTraceExport = false, hovTraceRetrace = false, hovSelTraceBtn = false;
    SatTraceSetup traceSetup;
    std::vector<SatTraceRow> traceRows;
    bool traceValid = false;
    double traceT0 = 0.0, traceT1 = 0.0;
    float traceMagBright = 0.0f, traceMagFaint = 0.0f; // plot y range (top / bottom), magnitudes
    std::vector<float> tracePlotX, tracePlotMag, tracePlotMagAbove, tracePlotPhase;
    std::vector<double> traceRawT_;
    std::vector<float> traceRawMag_, traceRawMagAbove_, traceRawPhase_, traceRawElev_;
    PlotViewState tracePlotState_;
    uint64_t tracePlotSig_ = 0;
    float traceNowX[2] = {}, traceNowY[2] = {0.0f, 1.0f};
    static constexpr int kTraceGridLines = 12; // whole-magnitude grid lines
    float traceGridX[2] = {0.0f, 1.0f};
    float traceGridY[kTraceGridLines][2] = {};
    float traceNowTickX[2] = {}, traceNowTickY[2] = {}; // short tick at the current magnitude
    UIPlotSeries traceSeries[5 + kTraceGridLines];
    UIPlot tracePlot;
    bool tracePassFound = false;
    char traceTitle[96] = {};
    // Axis tick labels, positioned over the plot each frame from its last laid-out size.
    static constexpr int kTraceMagTicks = kTraceGridLines + 2, kTracePhaseTicks = 5, kTraceTimeTicks = 5;
    int traceMagTickCount = 0;
    float traceMagTickFrac[kTraceMagTicks] = {};
    char traceMagTickBuf[kTraceMagTicks][8] = {};
    char traceTimeTickBuf[kTraceTimeTicks][12] = {};
    char traceStatus[200] = {};     // why there is no trace, or that the window is not a pass
    // The pass's numbers (the window's PASS tiles): peak apparent magnitude (NAN = dark the whole pass), when
    // and at what phase, the pass's length and highest elevation.
    double tracePeakMag = NAN, tracePeakT = 0.0, tracePeakPhase = 0.0, traceMaxEl = 0.0;
    int tracePassS = 0;
    char traceTileBuf[8][32] = {};  // the tiles' values, formatted every frame the window is open
    char traceExportStatus[160] = {}; // last export result (kept across live retraces)
    // Live mode: retrace at up to kTraceLiveHz while the window is open, whenever the result would
    // differ — the observer moved, the selection changed, the pass ended, or a photometry input
    // (extinction, flare tilt, occlusion) changed. traceRetraceMs shows what one retrace costs.
    static constexpr double kTraceLiveHz = 10.0;
    bool traceLive = true;
    bool hovTraceLive = false;
    std::chrono::steady_clock::time_point traceLastRetrace{};
    double traceRetraceMs = 0.0;
    bool traceStale() const; // would a retrace now give a different trace?
    void computeSelectedTrace();
    void exportTrace();
    // Why a type's magnitude can't be measured by the CPU evaluator (legacy type, ground-site aim),
    // or nullptr when it can. Shared by the trace and the bulk export.
    const char *photometryUnsupportedReason(const SatelliteType &type) const;

    // ── Bulk export (benchmarking M10) ────────────────────────────────────────
    // Settings → Photometry: every instant, at a fixed cadence, when a satellite of the chosen
    // source satisfies SatBench's sampling constraints for the current observer, written in SatBench's
    // own samples CSV schema (runBulkExport / writeBenchSamplesCsv, SatBench.h) on a worker thread
    // over copies of everything it reads. `SatModelTool --summarize-samples` reads the result.
    int bulkSource = -1;     // -1 = the selected satellite, else a constellation index
    int bulkWindowIdx = 0;   // kBulkWindowDays[]
    int bulkCadenceIdx = 1;  // kBulkCadenceS[]
    static constexpr double kBulkWindowDays[2] = {1.0, 7.0};
    static constexpr double kBulkCadenceS[3] = {10.0, 30.0, 60.0};
    std::thread bulkThread;
    std::atomic<float> bulkProgress{0.0f};
    std::atomic<bool> bulkCancel{false};
    std::atomic<bool> bulkRunning{false};
    std::mutex bulkMutex;
    std::string bulkResult;  // the worker's final message (guarded by bulkMutex)
    char bulkStatus[320] = {};
    char bulkSourceBuf[96] = {}, bulkWindowBuf[32] = {}, bulkCadenceBuf[32] = {}, bulkProgressBuf[64] = {};
    bool hovBulkSource = false, hovBulkWindow = false, hovBulkCadence = false, hovBulkGo = false;
    void startBulkExport();
    void buildBulkExportRows(const UIInput &inp, UIRenderer &ui);
    void buildTraceWindow(const UIInput &inp, UIRenderer &ui);
    // "Trace pass" in the selection UI (icon + label).
    void buildTraceButton(const UIInput &inp, UIRenderer &ui, int idx);
    // The one place the selection panel's and the out-of-view chip's action buttons are drawn: the icon
    // alone, tooltip = the button's name. `id` must be unique among the buttons drawn this frame (the
    // panel and the chip each pass their own); `name` must outlive the frame (Clay stores the pointer
    // for the tooltip) — all callers pass a literal.
    bool buildSelActionButton(const UIInput &inp, UIRenderer &ui, int id, const char *name, int iconIdx,
                              bool on, bool &hov);

    // ── Phase 4: satellite mesh renderer + model viewer (.plans/SAT_RENDERER_PHASE4.md) ──────────
    // "VIEW" on a constellation row (or "Info" on a selected satellite — it was "View model" until the
    // window grew an orbit/brightness readout) opens a window showing that
    // type's geometry model, rendered by SatMeshRenderer into an offscreen image the UI draws
    // (UIImage). The model sits at its constellation's altitude above the observer's ground point,
    // posed by its attitude law, lit by the sun (Studio: fixed 35 deg over its horizon; Live: the sim's
    // real sun, including Earth's shadow), earthshine and moonlight, with the Earth below reflected in
    // its surfaces. Drag to orbit, scroll to zoom.
    SatMeshRenderer meshRenderer;
    bool meshRendererInit = false;
    // TWO windows, one subject (2026-09-24): `infoChrome` is the satellite window — the small 4:3
    // render plus the collapsible sections — and `viewerChrome` is the 3D view POPPED OUT of it by the
    // Maximize chip. Both share every member below and the one offscreen target, sized to whichever
    // view is larger (updateViewerView), so the smaller one shows a crop instead of stretching.
    WindowChrome infoChrome;
    WindowChrome viewerChrome;
    int viewerType = -1;          // satTypes index shown
    int viewerSatIndex = -1;      // >= 0: track this satellite (its real position/attitude), else placed
                                  // at viewerAltM above the observer
    float viewerAltM = 550000.0f; // altitude it is placed at
    char viewerTitle[96] = {};
    // SATELLITE section: type, model id, size across, mesh (triangles, parts).
    static constexpr int kViewerSatRows = 4;
    char viewerSatValue[kViewerSatRows][64] = {};
    float viewerYawDeg = 35.0f, viewerPitchDeg = 18.0f;
    float viewerDist = 0.0f; // m from the model's centre; 0 = frame it on the next render
    // The render target's width / height: the projection's aspect, and what the two views crop.
    float viewerAspect = 1.2f;
    // The info window's render band height (fixed 4:3): set with the crops, used by the builder as its
    // FIXED height so the band and the target can never disagree.
    float viewerBandH = 0.0f;
    // Each view's sub-rect of the target: the popped-out view samples all of it, the small 4:3 band the
    // centred crop (see UIImage's u0..v1).
    float viewerUvMini[4] = {0.0f, 0.0f, 1.0f, 1.0f};
    float viewerUvPop[4] = {0.0f, 0.0f, 1.0f, 1.0f};
    bool viewerSpin = true, viewerStudioLight = false, viewerSunlitPose = true, viewerDetail = true;
    bool viewerShadows = true, viewerReflections = true;
    // Glare on the viewer's glints (SatMeshRenderer::recordViewerGlare, 2026-09-26), and the ground
    // observer's effectFlare per unit of intensity per unit irradiance that scales it (0 = none), set by
    // updateViewerObserverInfo at 10 Hz.
    bool viewerGlare = true;
    double viewerFlarePerI = 0.0;
    bool viewerDragging = false;
    uint32_t viewerImageId = 0;
    UIImage viewerImageMini, viewerImagePop;
    bool hovViewerClose = false, hovInfoClose = false, hovViewerBtn[12] = {}, hovSelInfoBtn = false;
    // Title-bar Select / Go to icons: one hover pair per window, so the two title bars don't fight
    // over it (buildViewTitleIcons picks by `popout`).
    bool hovViewerTitleBtn[2] = {}, hovInfoTitleBtn[2] = {};
    // The view-preset chips over each render: [row][chip], row 0 = the info window's small view.
    static constexpr int kViewChipRows = 2;
    bool hovViewChip[kViewChipRows][8] = {};
    bool viewerMarkers = true; // the observer / ground-site markers
    // The info window's collapsible sections (buildInfoWindow). Satellite / Orbit / Photometry start
    // OPEN — those are what the window is for; the rest start collapsed. Open state is session-only,
    // like the Clouds tab's section state (buildCloudSliderSections), not a preference.
    // 2026-10-19 (the user: "the satellite tab is listed first and is the least relevant"): STATUS, BRIGHTNESS,
    // SKY POSITION, ORBIT open; the technical MODEL (type, model id, size, triangles), VIEW (camera + render) and
    // CHECK collapsed at the bottom. The stat tiles and the ACTIONS (Trace / Go to / Track / Explode) sit
    // above the list and never scroll away.
    // 2026-10-20: MISSION (kInfoMission, drawn second, after STATUS; only for an object with a launch timeline:
    // missionSubjectOfIndex) — the milestones with T+ / UTC, the current one highlighted, per-row skips, Prev / Next.
    enum InfoSect { kInfoStatus = 0, kInfoBright, kInfoSky, kInfoOrbit, kInfoModel, kInfoView, kInfoCheck, kInfoMission };
    static constexpr int kInfoSectionCount = 8;
    bool infoSectionOpen[kInfoSectionCount] = {true, true, true, true, false, false, false, true};
    // STATUS rows, formatted each frame (a transient's label is longer than the kit's 96-char ring)
    static constexpr int kInfoStatusRows = 8; // 8 since 2026-10-20: a GEO member adds operator, mission and slot
    char infoStatusValue[kInfoStatusRows][160] = {};
    const char *infoStatusLabel[kInfoStatusRows] = {};
    int infoStatusCount = 0;
    // THE call site of a player breakup from the info window (the viewed satellite): today the Kessler
    // scenario's kesslerBreakupFromUi; its result goes to the toast. kind = kessler::EV_EXPLOSION (the harness can still pass EV_ASAT).
    void infoExplodeSelected(uint8_t kind);
    bool hovInfoSection[kInfoSectionCount] = {};
    // ORBIT section rows: altitude, inclination, RAAN, period, then the flare-mitigation power readout
    // (only for types whose primary surface uses the tilt, so the count is usually 4).
    static constexpr int kViewerOrbitRows = 5;
    char viewerOrbitValue[kViewerOrbitRows][40] = {};
    int viewerOrbitCount = 0;
    // SKY POSITION section: where the viewed satellite is in the parked ground observer's sky — visibility
    // ("Above horizon" / "Below horizon"), elevation, azimuth, range. Empty = no satellite.
    static constexpr int kViewerObsRows = 4;
    char viewerObsValue[kViewerObsRows][40] = {};
    // BRIGHTNESS section: the CPU evaluator on the viewed satellite — magnitude as seen (after extinction), above
    // the air, the extinction, the 1000 km magnitude, the phase angle. "-" where it does not apply.
    static constexpr int kViewerPhotRows = 6;
    char viewerPhotValue[kViewerPhotRows][40] = {};
    static const char *const kViewerPhotLabels[kViewerPhotRows];
    double viewerObsNextWall = 0.0;
    void updateViewerObserverInfo();
    // Select a satellite as a click on it does (clears a planet selection, refreshes its info).
    void selectSatellite(int idx);
    // Photometric check: sun-only render integrated on the CPU vs evalSatLobesPosed() (see
    // recordModelViewer). Requested by the button, recorded in recordCompute, read the next buildUI.
    bool viewerCheckRequested = false, viewerCheckAwaiting = false;
    uint64_t viewerCheckFrame = 0;
    double viewerCheckModelI = 0.0, viewerCheckTanHalf = 0.0, viewerCheckPhaseDeg = 0.0;
    // CHECK section: the render and the model at 1000 km (sun only) and their difference; a note when the
    // satellite is dark from that side.
    char viewerCheckValue[3][40] = {};
    char viewerCheckNote[96] = {};
    std::vector<bool> hovViewConst;
    // Viewer camera presets: 0 free orbit; 1 "from you" — on the line from the satellite toward the
    // observer, so the view is the satellite as you see it; 2 "toward you" — behind the satellite,
    // looking past it at your marker on the Earth.
    int viewerAim = 0;
    int viewerLastSelected = -1; // the selection when the viewer last took it (it follows CHANGES only)
    uint32_t viewerBgW = 0, viewerBgH = 0; // the HDR background's size (SatEnvProbes::ensureViewerBg)
    uint64_t viewerProbeFrame = 0;
    // A real satellite of constellation `constIdx` to show: the one highest in the observer's sky
    // (or, if none is up, the nearest) — so the constellation row's VIEW shows a satellite where it is.
    int pickViewerSatellite(int constIdx) const;
    // A roster satellite's own name, or nullptr (2026-10-20): a List member's name (the GEO belt), or the
    // constellation's name when it has exactly one satellite (a station). satLabel() uses it.
    const char *rosterMemberName(uint32_t idx) const;
    const ConstMember *rosterMember(uint32_t idx) const; // a List member, or nullptr
    // Settings > Constellations group of an entry: its "category", else inferred from its name / distribution.
    std::string constCategoryOf(const ConstellationConfig &c) const;
    // Open the satellite window (and, with popOut, the 3D view as well — what the constellation row's
    // VIEW does, since that caller asked for the view rather than the readout).
    void openModelViewer(int typeIdx, const char *label, float altM, int satIndex = -1, bool popOut = false,
                         bool openWindow = true); // openWindow false: retarget the viewer only (the lobe explorer)
    // The viewed object's model can change under the same index (2026-10-19): a rocket stages (stack -> upper stage), a
    // ship starts its entry, a transient becomes a fireball. Called by updateViewerView AND recordModelViewer (the
    // selection's slot is rewritten between them), so the switch lands in the frame it happens: same camera direction,
    // distance scaled by the models' sizes, the env probe kept (it belongs to the index). An object with no model (a
    // re-entry fireball) keeps the last model, posed at its position: viewerKeepModel.
    void viewerSyncModel();
    void viewerFillModelRows(int typeIdx);
    bool viewerKeepModel = false;
    // The selection's handovers that are not transient-to-transient (SatelliteSimLaunches.cpp): a train member's record
    // that ends hands the selection (and the 3D view) to its roster slot, a retiree's to its re-entry fireball once the
    // list has it (selWant*), and while Go to rides a transient the selected transient mirrors it (selFollowKeyPrev).
    void launchSlotEndedSelection(uint32_t slot);
    uint8_t selWantKind = 0;
    uint64_t selWantA = 0;
    double selWantUntil = 0.0;
    bool selWantViewer = false;
    uint64_t selFollowKeyPrev = 0;
    // The selection panel's / out-of-view chip's three actions. "Info" opens the satellite window
    // (it was "View model": the window leads with the orbit, brightness and observer readouts, so it
    // reads as an info pane).
    void buildInfoButton(const UIInput &inp, UIRenderer &ui, int idx);
    // The shared per-frame prologue for both windows: sizes the one target, registers the image,
    // handles drag/zoom, reads the photometric check back, refreshes the readouts.
    void updateViewerView(const UIInput &inp, UIRenderer &ui);
    void buildInfoWindow(const UIInput &inp, UIRenderer &ui);       // render band + sections
    void buildViewPopoutWindow(const UIInput &inp, UIRenderer &ui); // the maximized render
    bool buildViewChip(const UIInput &inp, UIRenderer &ui, int row, int k, const char *name, int iconIdx, bool on);
    void buildViewChips(const UIInput &inp, UIRenderer &ui, int row);
    // The viewer's marker dots in its target's pixels (recordModelViewer, from the frame's projection),
    // for their "You" / "Target" labels (buildViewerMarkerLabels, floating over the image: view 0 the
    // info window's band, 1 the pop-out). One frame behind the render, like every viewer readout.
    struct ViewerMarkerLabel
    {
        bool on = false;
        float x = 0.0f, y = 0.0f;
    };
    ViewerMarkerLabel viewerMarkerLabels[2];
    void buildViewerMarkerLabels(int view);
    int viewerGoneFate(double *whenT = nullptr) const; // the viewed roster object destroyed (2) / re-entered (3), else 0
    glm::dvec3 rocketEngineGeom(int typeIdx) const; // (exit plane z, exit radius, length) of a rocket model
    void buildViewerGoneLabel(int view);
    char viewerGoneBuf_[2][64] = {};
    // Select / Go to in a satellite window's title bar. `popout` = the popped-out 3D view (its own
    // hover pair), false = the info window.
    void buildViewTitleIcons(const UIInput &inp, UIRenderer &ui, bool popout);
    // Which window's title icons were hovered last frame — buildResizableWindow skips starting a
    // title-bar drag when the click is on one of them (winId 3 = pop-out, 4 = info window).
    bool viewTitleIconsHovered(int winId) const;
    void recordModelViewer(VkCommandBuffer cmd, float dt);
    // The env renderer's star field (sat_sky.frag SKY_ENV, skyDescSet binding 24): createStarEnvBuffer.
    static constexpr int kStarEnvCount = 8404;     // = the catalogue = sat_sky.frag's STAR_ENV_COUNT
    static constexpr uint32_t kStarEnvGrid = 32;   // cells per cube-face edge (~2.8 deg)
    static constexpr float kStarEnvMaxSigmaPx = 2.0f; // bright stars widen at most this far there
    VkBuffer starEnvBuf = VK_NULL_HANDLE;
    VmaAllocation starEnvMem = VK_NULL_HANDLE;
    void *starEnvMapped = nullptr;
    void createStarEnvBuffer(VulkanContext &ctx);
    void uploadStarEnvHeader();

    // ── Phase 4c: satellite meshes in the main view ──────────────────────────────────────────────
    // The followed satellite (else the selected one) is drawn as a mesh by SatMeshRenderer's scene
    // pass once it is big enough on screen: it fades in from kMeshFadeInPx to kMeshFullPx across its
    // bounding diameter while its sprite fades out (SatFlarePC::meshSatIdx/meshSpriteKeep), and its
    // over-white glints seed the bloom (recordBloom). Positions are CPU double: the satellite from
    // satOrbitStateAt, the observer from obsDir/radius (or followObsEcef), camera-relative floats.
    // (4d generalises this from one satellite to every satellite big enough on screen.)
    static constexpr float kMeshFadeInPx = 1.5f, kMeshFullPx = 3.0f; // (x pxScale())
    // The fade-in size actually used: kMeshFadeInPx, raised while more than kMaxMeshInstances satellites
    // are that big (the AI ring close up), so the ones past the cap stay sprites rather than popping
    // between the two (recordMeshScene). The mesh then spans meshFadePx..2x it.
    float meshFadePx = kMeshFadeInPx;
    // The sprite (the apparent-magnitude flare: point, glare and bloom) fades out over a WIDER range
    // than the mesh fades in, so the magnitude-based flare stays with the satellite while its model
    // resolves; the bloom is split between the two so its total stays the sprite's.
    static constexpr float kSpriteGoneFullPx = 10.0f;
    // Mesh glare (mesh_bloom.frag): below this on-screen size a mesh is still a point and all its light
    // may glare; by 3x it, only sun-like reflections do.
    static constexpr float kGlarePointPx = 12.0f;
    VkBuffer meshKeepBuf = VK_NULL_HANDLE;
    VmaAllocation meshKeepMem = VK_NULL_HANDLE;
    void *meshKeepMapped = nullptr;
    // Drawn this frame, for picking (a meshed satellite has no sprite to click).
    struct MeshDrawn
    {
        int sat;
        glm::vec3 enuDir;
        float radiusPx;
    };
    std::vector<MeshDrawn> meshDrawn;
    int meshSceneSatIdx = -1;     // the FOLLOWED satellite drawn this frame (-1 none) — its sprite fade
    float meshIdleS = 0.0f;       // seconds without a model in view (a phone then gives the full-res targets back)
    bool meshSceneDirty = false;  // true while full-res mesh targets hold non-zero data (cleared on next empty frame)
                                  // goes through SatFlarePC; GPU candidates fade their own
    std::vector<GpuSatListHeader::MeshCandidate> meshCandidates; // last frame's (read with the header)
    // (2026-10-26) the launch-record slots recordMeshScene drew as meshes last frame: launchUpdate rewrites their GPU
    // records every frame, so each one's point (bloom, glare, its fading sprite) stays on its mesh at any warp.
    std::vector<uint32_t> meshLaunchSlots;
    bool meshesDrawnThisFrame = false;
    bool meshesMove_ = false; // a phone's: one of them is in the picture and moves in it (the satellites' every-second-frame rest waits)
    // The selected satellite's direction from the CPU orbit (double), refreshed after
    // updatePositions(): the selection panel places itself with it, so a satellite stays "in view"
    // in Earth's shadow and while its sprite has handed over to a mesh (both have no sprite).
    glm::vec3 selSkyDirCpu{0.0f, 0.0f, 1.0f};
    glm::dvec3 selDirEcefD{0.0}; // the same direction, Earth-fixed, in double (Track's aim)
    bool selAboveEarth = false; // not hidden behind the Earth
    void updateSelectedSkyDir();
    float meshSceneFade = 0.0f;   // its fade
    void recordMeshScene(VkCommandBuffer cmd, VulkanContext &ctx, float dt);
    // Deferred sharp reflections (Tier 1 + Tier 2): populated by recordMeshScene(), executed right after
    // recordCloudsV2() so cloud_refl.comp and SKY_REFL read the current frame's freshly baked Cloud v2 state.
    std::vector<SatDrawPC> pendingReflPcs;
    std::vector<VkRect2D> pendingReflRects;
    std::vector<CloudReflPC> pendingCloudReflPcs;
    void recordDeferredReflections(VkCommandBuffer cmd, VulkanContext &ctx);
    uint32_t meshCandTotal = 0; // last frame's meshCandCount: past kMaxMeshCandidates = the list overflowed
    // Close-range positions (GpuSatListHeader::nearCand / nearSat / nearRel): last frame's listed satellites, the
    // counter (past kMaxNearCand = the list overflowed) and the listing radius, which shrinks while more satellites
    // than the list holds are inside it and relaxes back to kNearRadiusMaxM.
    static constexpr float kNearRadiusMaxM = 20000.0f; // the float floor (~1.3 m) is 0.07 px there at a 50-degree view
    std::vector<uint32_t> nearCandLast;
    uint32_t nearCandTotal = 0;
    float nearRadiusM = kNearRadiusMaxM;
    uint32_t nearExactUsed = 0;      // entries handed to this frame's dispatch (harness `state`)
    double meshScenePrevSimT = -1.0; // recordMeshScene: last frame's sim time (the instances' own motion a frame)

    // ── Environment probes: full-renderer reflections + ambient on meshes (2026-09-24) ───────────
    // SatEnvProbes renders sat_sky.frag (-DSKY_ENV) as six cube faces around a satellite: the mesh
    // shader reflects that and takes its SH irradiance as diffuse light, so a mirror shows the real
    // Earth, clouds, aurora and Milky Way, and an edge-on face is lit by the Earth it sees. Slot 0 is
    // the model viewer's (a face per frame while it is open, Live light). Slot 1 is the scene's ONE shared probe
    // (2026-12-08, 128^2): anchored at the hero (the followed craft, else the first instance) and read by every
    // instance within 1000 km of it. All six faces when it is new or sim time jumps; otherwise one face a frame
    // once the anchor has drifted max(20 km, 2% of its altitude) or the Sun's elevation moved 1 deg
    // (renderScheduledEnvProbes). An instance with no rendered probe falls back to earth_env.glsl + the
    // photometric earthshine. (Until then: seven 256^2 probes, each following its own satellite.)
    SatEnvProbes envProbes;
    bool envReflections = true; // Settings → Display "Full-renderer reflections" (off = the analytic fallback)
    // Settings → Photometry "Sharp mirror reflections" (2026-09-25): the mirror-smooth pixels of up to
    // kMaxSharpReflInstances of the largest instances with such a material reflect the env renderer
    // per pixel (sat_sky.frag SKY_REFL) instead of a probe texel; needs envReflections.
    bool sharpReflections = true;
    static constexpr int kMaxSharpReflInstances = 4;
    // Settings → Photometry "Model shadow maps" (2026-12-08, `photometry.mesh_shadow_maps`): the Sun's shadows on up to
    // SatMeshRenderer::kMaxShadowHeroes models in view (the largest on screen, the followed / selected craft always)
    // come from a shadow map each — soft edges, every part's real shape, trusses, and neighbours shadowing each other
    // (a rocket and its tower) — instead of the analytic rays against each model's own occluder primitives. Off = the
    // analytic rays for every model (the same frame as before the maps existed: the A/B).
    bool meshShadowMaps = true;
    int meshShadowHeroSat[4] = {-1, -1, -1, -1}; // last frame's heroes (satellite indices): they keep their maps
                                                 // against a rival of nearly the same size on screen
    static constexpr float kMeshShadowMinPx = 24.0f; // a hero's least size on screen (its bounding sphere's diameter)
    struct EnvProbeSlot
    {
        bool rendered = false;
        int owner = -1;           // the satellite it follows
        glm::dvec3 posEcef{0.0};  // where it was rendered
        glm::dvec3 wantEcef{0.0}; // where its instances are now
        uint64_t lastUsed = 0;    // envFrame it was last assigned
        bool wanted = false;      // assigned this frame
        double renderedWall = 0.0; // glfwGetTime() of the last render
        double renderedSimT = 0.0; // ... and its sim time (J2000 s): a jump re-renders it whole
        uint32_t faceCursor = 0;   // refresh: the next face to re-render
        bool refreshing = false;   // a face-by-face refresh is under way
        float renderedSunEl = 0.0f; // the Sun's elevation at the observer (rad) when it was last rendered whole
    };
    EnvProbeSlot envSlots[SatEnvProbes::kProbes];
    uint64_t envFrame = 0;
    bool envActive() const;
    bool sharpReflActive() const; // the per-pixel mirror reflections, on top of envActive()
    static bool phoneReflSmall(); // a phone's: from its small sky's table (SATLIGHTSIM_PHONE_REFL=0: the full renderer's)
    // The sky's push constants for the env renderer at posEcef, camera rotation camToEcef (sky camera
    // space → ECEF axes).
    // viewExposure / glareVis: the exposure and sun-glare gate of the view that will SHOW the result (the
    // main view for scene probes, the model viewer for its own) — the env renderer's post-tonemap terms
    // (Milky Way, zodiacal light, stars) follow that view's rules, not the probe position's.
    SatDrawPC envSkyPC(const glm::dvec3 &posEcef, const glm::dmat3 &camToEcef, float fovYRad, float aspect,
                       float viewExposure, float glareVis) const;
    float viewerExposureNow = 1.8f; // the model viewer's exposure this frame (recordModelViewer)
    float viewerGlareEased = 1.0f;  // its sun-glare gate for stars / Milky Way (skyGlareEased's rule)
    void renderEnvProbe(VkCommandBuffer cmd, int slot, const glm::dvec3 &posEcef, uint32_t faceMask = 0x3Fu);
    int viewerProbeSat = -1; // the satellite slot 0 was last rendered for (a new one renders all faces)
    void renderScheduledEnvProbes(VkCommandBuffer cmd);
    void writeMeshSceneDescriptors(VulkanContext &ctx); // sky 22/23, scene_depth 3 (init + resize)
    float skyExposure() const; // sat_sky.frag's exposure for this frame (bloom threshold)
    // sat_sky.frag's white-balance divisor for this frame (its "Auto-exposure tone mapping" block), for the deferred
    // mesh lighting's own tonemap (mesh_deferred_light.comp). Keep in step with the shader.
    glm::vec3 skyWhiteBalanceDiv() const;

    // ── Phase 4e: follow mode ─────────────────────────────────────────────────────────────────────
    // The observer is MOVED to the satellite: it rides at `followOffset` in the satellite's local
    // orbital frame (x along-track, y cross-track, z radial), so the satellite stays put while the
    // Earth and sky turn beneath — and the mesh is drawn because it is close (recordMeshScene). WASD /
    // Q-E move the offset (speed scales with the distance to it), RMB looks around (and turns the aim
    // lock off). Position is double end to end: followObsEcef is authoritative; obsDir / obsHeightOffset
    // are derived from it (sky shaders), and updatePositions() takes followRadiusM as the radius.
    bool followActive = false;
    int followSatIndex = -1;
    bool followAimLock = true;
    glm::dvec3 followOffset{0.0};
    static constexpr double kFollowLeaveM = 100000.0; // flying farther than this from Go to's object ends Go to there (as G)
    glm::dvec3 followObsEcef{0.0};
    double followRadiusM = 0.0;
    glm::vec3 followSavedObsDir{0.0f}, followSavedFacing{0.0f};
    float followSavedHeight = 0.0f, followSavedEl = 0.0f, followSavedFov = 70.0f;
    bool hovSelFollowBtn = false, hovFollowAim = false, hovFollowExit = false, hovFollowStay = false;
    bool hovFollowReturn = false, hovFollowAgain = false;
    char followLabel[128] = {};
    // ── Go to: Return / follow again (2026-10-20, issue 20261019_223437) ──────────────────────────
    // KB_FOLLOW_RETURN, the follow HUD's "Return", harness `follow return`: while following, fly the camera back to
    // the default offset (behind and above, ~4 model radii) in the object's own frame; after leaving Go to ("Stay
    // here", Exit, an object that ended), follow the last object again (followLast*: what was followed, kept for
    // the session). A transient (a rocket, the ship) is continued along its mission to now first.
    int        followLastIdx = -1;        // satellite index (a transient: -1, see followLastTr)
    bool       followLastIsTr = false;    // the transient itself: followLastTr (declared with SelTransient)
    uint64_t   followLastOwner = 0;       // a launch record: its owner then (a slot changes hands)
    uint16_t   followLastM = 0;
    uint32_t   followLastPoolGen = 0;
    char       followLastLabel[128] = {};
    double     followAgainSimT = 0.0;     // the sim time it was left (a jump of more than 10 min drops the chip: its label is stale)
    double     followAgainUntil = 0.0;    // the "Go to <last> again" chip shows until this glfwGetTime() after leaving
    void followRemember();                // store the current follow target as the last one
    bool followReturn(std::string *msg = nullptr);
    // Go to -> Go to and Return (2026-10-20, issue 20261019_223726): a flight between two places NEAR the target,
    // flown in the target's own along/cross/radial frame from the camera's offset A to B: the direction turns, the
    // distance changes geometrically. A switch from one followed object to another starts from where the camera is
    // (the old object's frame at this frame's time), not from the parked ground observer; it was flown along the
    // observer's line of sight, whose start distance clamped at 1 m: the camera passed through the new satellite.
    bool       followFlightRel = false;
    // (2026-10-21) The default offset (-4r, 0, 1.5r) was just set (startFollow: followOffset; followReturn:
    // followFlightRelB): the next updateFollow puts it on the side BEHIND the object's motion over the ground (a
    // rocket slower than 30 m/s: behind its engine end). A transient's carried frame heading can point backward (a
    // booster's boostback keeps the side), where "-4r along" was in front.
    bool       followDefaultSideOffset = false, followDefaultSideRelB = false;
    double     followDefaultSideDot = 0.0;
    glm::dvec3 followFwdRefEcef{0.0}; // (harness) the motion heading behind which the default offset sits (unit, ECEF) // (harness: the frame's along axis . the motion's heading when last applied)
    bool       followFlightRelKeepDir = false; // B = A's direction at the follow distance (a switch), else B is set
    glm::dvec3 followFlightRelA{0.0}, followFlightRelB{0.0};
    // The camera's floor (issue 20261019_223321): never below the ground (the GPU's detailed ground under the eye,
    // eased, and the CPU DEM at the camera) or the sea. followGpuFloorM is the eased GPU reading.
    double     followGpuFloorM = -1e30;
    double     followFloorM(const glm::dvec3 &eyeEcef, float dt);
    glm::dvec3 followTargetEcef(int idx, double t) const; // a followed object's position (ECEF), with followHandD
    // Review 22: "Go to" and "Exit" FLY (fly = true: the UI's buttons): from the eye to the follow point (re-evaluated
    // every frame as the satellite moves) and back to the saved ground spot, the arc slerped and the altitude
    // interpolated in log space with a rise for long arcs (slow near the ground, fast high up), 2-8 s by the log of
    // the distance. Any move key ends it at its destination. The harness, cinematics and the settings save keep the
    // instant jump (fly = false). followFlight: 0 none, 1 to the satellite, 2 home.
    int        followFlight = 0;
    double     followFlightT = 0.0, followFlightDur = 0.0;
    glm::dvec3 followFlightFrom{0.0};
    float      followSavedGround = 0.0f, followFlightEl0 = 0.0f, followFlightFov0 = 50.0f;
    glm::vec3  followFlightFacing0{0.0f};
    glm::vec3  followFlightView0{0.0f};     // review 22b: the view direction (ECEF) a flight to a satellite starts from
    // Phones with the gyroscope on (2026-12-25): Go to moves the eye and leaves the view's direction to the phone, out,
    // beside the object and home again. followGyro: this flight is one of those; followGyroFar: the distance (m) from
    // which a flight out swings round to the place that has the object in the middle of the view.
    bool       followGyro = false;
    double     followGyroFar = 0.0;
    bool       followFlightAlign = false;   // put the arrival on the approach line (next updateFollow)
    double     followDefaultDist = 0.0;
    // Review 23: a flight with a clear line of sight flies straight along it (followFlightLine) toward the arrival point
    // as it was at the start (followFlightTarget0); the free aim keeps its view fixed in the satellite's frame, which is
    // last frame's (followBasis*).
    bool       followFlightLine = false;
    glm::dvec3 followFlightTarget0{0.0};
    glm::dvec3 followFlightTo{0.0};         // where this frame's flight ends (ECEF)
    // Review 24: the line is the OBSERVER'S line of sight to the satellite (the parked ground observer to the satellite,
    // re-aimed every frame), so a flare the observer sees stays in view all the way in and out. Set on a flight's
    // first update (followFlightInit): the starting distance along it and the start's offset from it (faded out).
    bool       followFlightInit = false;
    double     followFlightS0 = 0.0;
    glm::dvec3 followFlightDelta0{0.0};
    // The followed satellite's position at the last updateFollow (ECEF). A flight home starts from the camera's place
    // RELATIVE to it (followFlightFromRel: followFlightFrom holds that offset until the flight's first update adds this
    // frame's satellite): taken absolute, the start lagged the satellite by a frame of orbital motion (~130 m at 1x)
    // and the view swung ~37 deg round a satellite 166 m away on the first frame home (2026-10-04, Reflect Orbital #997).
    glm::dvec3 followLastP{0.0};
    bool       followFlightFromRel = false;
    glm::dvec3 followHomeEcef() const;
    glm::dvec3 followBasisT{0.0}, followBasisN{0.0}, followBasisR{0.0};
    bool       followBasisValid = false;
    double followFlightDuration(double distM) const;
    void startFollow(int satIndex, bool fly = false);
    void stopFollow(bool fly = false);
    // Leave Go to WHERE THE CAMERA IS (2026-10-19, "Stay here": the follow HUD's button, KB_FOLLOW_STAY, harness
    // `follow stay`): the observer becomes a free observer at the camera's place (direction, altitude above sea level,
    // facing, elevation and FOV kept), Earth-fixed from then on. The parked ground observer is dropped: the settings
    // save the new free observer like any other. `why` (optional) is shown as a toast (a followed object that ended).
    void stopFollowHere(const char *why = nullptr);
    // A handover between objects (a rocket's stack to its upper stage, a stage to its re-entry, a raising train
    // member to its roster slot): the jump between them (ECEF), eased out over ~2 s so the camera glides.
    glm::dvec3 followHandD{0.0};
    glm::dvec3 followHandViewA{0.0}, followHandViewB{0.0}; // the free view's turn with the eased handover (updateFollow)
    double followBasisSimT = 0.0; // the sim time followBasis* was made at (updateFollow: the frame's heading turn rate)
    // Harness `follow log on|off`: one row per updateFollow (t, the object's kind/key, offset, the camera and its view
    // in the object's frame, the frame's axes) to find discontinuities through a mission's handovers.
    struct FollowLogRow
    {
        double t, dt;
        int sat, kind, stage;
        uint64_t key;
        glm::dvec3 off, camRel, view, T, Traw, R, P;
        double viewObjDeg, dist, handM;
        int flight;
    };
    bool followLogOn_ = false;
    std::vector<FollowLogRow> followLog_;
    // Following a launch record (a train member raising, a retiree deorbiting): its slot's owner and member when
    // follow began (a slot changes hands when its batch ends).
    uint64_t followLaunchOwner = 0;
    uint16_t followLaunchM = 0;
    // Per frame, before updateFollow: hand over to the object that continues the followed one, or end in place.
    void followCheckTarget();
    bool isFollowing(int satIndex) const; // follow rides this satellite (a selected transient: the same object)
    void updateFollow(float dt);
    glm::dvec3 followFlightPos(const glm::dvec3 &from, const glm::dvec3 &to, double u) const;
    void buildFollowButton(const UIInput &inp, UIRenderer &ui, int idx);
    void buildFollowHud(const UIInput &inp, UIRenderer &ui);

    // ── Selection "Track" (the Track button in the selection panel / chip) ────────────────────────
    // A CAMERA lock on the SELECTED satellite: updateTrack() re-aims from its live ENU direction every
    // frame, so it stays centred as it crosses the sky, while the observer stays where it is (WASD
    // still walks) and the wheel's FOV zoom still works — follow mode is the opposite bargain, it
    // moves the observer to the satellite. buildUI swallows look input while the lock is on, since
    // nothing may fight the aim; the `camera` command, a deselect, a planet selection, follow mode and
    // the info window's Go to all release it. Tracking a satellite that has gone below the horizon
    // keeps working on purpose (the aim just goes behind the Earth) instead of silently dropping.
    bool trackActive = false;
    bool hovSelTrackBtn = false;
    void startTrack();
    void stopTrack();
    void updateTrack();
    // Point the camera at an az/el in the observer's local ENU (camAimAzEl); the harness's `camera az=` / `look` /
    // `track` commands go through it as well. An aim levels the horizon; keepRoll (the per-frame re-aims: Track,
    // inertial) turns the camera onto the new direction the shortest way instead, keeping its roll.
    void aimCameraAzEl(float azDeg, float elDeg, bool keepRoll = false);

    // ── Camera rig (2026-11-14, camera revamp phase 2; SatelliteSimCamera.cpp, docs/subsystems/ui.md "Camera rig") ──
    // The eye's direction and the look direction, Earth-fixed (ECEF), in DOUBLE, are the camera's only state.
    // obsDir, obsFacing, obsLatDeg / obsLonDeg and camera.azDeg / elDeg are MIRRORS written by camPublish() for their
    // ~400 readers; every write goes through the cam* setters, which publish at once. A float obsDir could not move
    // less than ~0.4 m a step: WASD stalled under ~10 m/s and went where the rounding pointed (phase 1 audit).
    // camSync() is the net under that rule: a mirror changed since the last publish is adopted (and logged once).
    // Phase 3 (2026-11-14): camUp, the camera's up (unit, normal to camFwd), makes the orientation complete: the
    // view (camera.viewEnu) is built from camFwd / camUp, so looking straight down has no singularity and the camera
    // can roll. HORIZON AUTO-LEVEL (camLevelActive: camLevelEnabled and the eye below camLevelAltKm): the mouse yaws
    // about the local up, pitch stops at +-89 deg, and any roll eases back to level (camLevelTick). FREE (above it, or
    // switched off): yaw and pitch turn about the camera's own axes (no spin looking down), no pitch limit, and Z / C
    // roll (KB_ROLL_LEFT / RIGHT).
    glm::dvec3 camEyeDir{0.0, 0.0, 1.0}; // unit, the eye's direction from the Earth's centre
    glm::dvec3 camFwd{1.0, 0.0, 0.0};    // unit, the look direction
    glm::dvec3 camUp{0.0, 0.0, 1.0};     // unit, the camera's up (normal to camFwd)
    bool camRigInit = false;             // false until the first camSync() adopts the startup mirrors
    glm::vec3 camPubObsDir{0.0f}, camPubFacing{0.0f};
    float camPubElDeg = 0.0f, camPubAzDeg = 0.0f;
    int camAdoptLogs = 0;                // outside writes adopted (logged; a missed setter conversion)
    bool camLevelEnabled = true;         // camera.auto_level: Settings > Controls "Auto-level the horizon"
    float camLevelAltKm = 1000.0f;       // camera.auto_level_km: auto-level below this eye altitude (slot 625; 100 until
                                         // the user's 2026-11-14 call: the satellite shells up to ~1000 km stay level)
    static constexpr double kCamRollDegS = 45.0;   // Z / C roll rate (boost x2, fine x0.25)
    static constexpr double kCamLevelTauS = 0.3;   // auto-level's ease of a roll back to level
    glm::dvec3 camFacing() const;        // the heading: the look on the horizontal plane (the screen's top near nadir)
    double camElDeg() const;             // the look's elevation above the local horizontal
    double camRollDeg() const;           // the up's angle from level about the look (+ = banked right)
    glm::dvec3 camRightEcef() const { return glm::cross(camFwd, camUp); }
    double camEyeAltM() const;           // the eye's height above sea level (Go to: the camera's)
    bool camLevelActive() const;
    // Q / E's direction, as the weight of the camera's up against the local up (issue_20261115_133412): 0 while the
    // horizon auto-levels (pure altitude), 1 with it switched off or above camLevelAltKm x kCamVertBlend, a smoothstep
    // between, so the move direction turns continuously as the eye crosses the auto-level height.
    double camVertFreeWeight() const;
    static constexpr double kCamVertBlend = 1.25;
    // Q / E's unit direction (ECEF): the local up blended toward camUp by camVertFreeWeight(). Free flight and Go to
    // (updateFollow) both move along it; W / S / A / D along camFwd / camRightEcef() ("Fly where you look").
    glm::dvec3 camVertMoveDir() const;
    // The eye moves: the look and up are carried along (the rotation taking the old local up to the new one), so the
    // heading, elevation and roll stay what they were relative to the ground.
    void camSetEyeDir(const glm::dvec3 &dir);
    // Heading (any vector: projected onto the horizontal plane; a vertical one leaves the heading) and elevation.
    // keepRoll: the up turns with the look the shortest way; otherwise the horizon is level.
    void camSetLook(const glm::dvec3 &facing, double elDeg, double elClampDeg = 90.0, bool keepRoll = true);
    void camSetLookDir(const glm::dvec3 &dir, double elClampDeg = 90.0, bool keepRoll = true); // a look direction (ECEF)
    void camSetRig(const glm::dvec3 &fwd, const glm::dvec3 &up); // look and up together (ECEF): no heading, any roll
    glm::dvec3 obsEyeEcefD() const; // the eye in double, as the satellites' meshes are placed from
    void camAimAzEl(double azDeg, double elDeg, double elClampDeg = 90.0, bool keepRoll = false);
    void camYaw(double rad);     // + = turn left
    void camPitch(double deg);   // + = look up (auto-level: stops at +-89)
    void camRoll(double deg);    // + = bank right
    void camSetRoll(double deg); // roll from level
    void camLevelTick(float dt); // auto-level's ease of a roll back to level
    void camPublish();
    void camSync();
    void buildTrackButton(const UIInput &inp, UIRenderer &ui, int idx);

    // ── Orbit pipeline buffers ────────────────────────────────────────────────
    VkBuffer satOrbitBuf = VK_NULL_HANDLE; // device-local, uploaded once at init
    VmaAllocation satOrbitMem = VK_NULL_HANDLE;
    // The 7-sim-day rebake runs on the GPU (sat_rebake.comp, 2026-10-15): it rewrites satOrbitBuf's
    // u0 / tumblePhase / raan from these per-satellite bases in exact fixed-point turns. The CPU bake +
    // full upload it replaced cost ~27 ms per rebake (13.7 ms a frame at 1 yr/s, 1.38M satellites).
    VkBuffer satPhaseBaseBuf = VK_NULL_HANDLE;
    VmaAllocation satPhaseBaseMem = VK_NULL_HANDLE;

    // ── Kessler syndrome: "The Sun's Fury" (SatelliteSimKessler.cpp, 2026-10-16) ─────────────────
    // A scripted Carrington-class CME arrives on 2041-05-29, a solar rotation after the 2041-04-30 eclipse; it kills a share of the
    // satellites (they tumble), dead formation members bump their neighbours, and a statistical
    // collision engine (cube method, kessler::World on a worker thread) carries the cascade forward:
    // every breakup a NASA-SBM debris cloud of Keplerian pool records. Everything is a pure function of
    // sim time (an event log; born / end seconds), so playback in either direction is exact. Before the
    // CME nothing differs from the plain sky. Plan and design notes: .plans/KESSLER_PLAN.md.
    // settings kessler.enabled (applied at launch). A phone has no Sun's Fury and no breakups (the user's decision, 2026-12-25): off
    // there whatever a setting, a link or the date says; its events, notices, tab, buttons and world all ask this.
    bool kesslerEnabled = !phone::active();
    float kesslerRateMult = 1.0f;     // kessler.rate_multiplier: collision probability x (1 = physical)
    float kesslerAvoidance = 0.9f;    // kessler.avoidance: share of active-vs-debris encounters dodged
    float kesslerHorizonYears = 20.0f; // kessler.horizon_years: how far the cascade is simulated
    bool kesslerCollisionCloseup = true; // kessler.collision_closeup (no UI): pair collisions up close (stand-in, flash)
    bool kesslerDustJets = true; // kessler.dust_jets (no UI): a collision's dust streams along its relative velocity (the A/B)
    // kessler.dust_rings (no UI, the A/B): the dust rings (kesslerDustRings) and the bands' hand-over to them; off = the
    // bands of 2026-10-31 alone (0.5-4 h)
    bool kesslerDustRingsOn = true;
    float kesslerDustRingGain = 1.0f; // kessler.dust_ring_gain (no UI): the rings' brightness x this
    float kesslerDustGain = 30.0f;    // kessler.dust_gain: the drawn dust clouds' brightness (x the physical estimate) (was 1000, 2026-12-22 bake)
    float kesslerFireColor = 0.8f;     // kessler.fireball_colors: fragments tinted by material (0 = temperature only)
    float kesslerSmallReGain = 30.0f;  // kessler.small_reentry_gain: small fragments' fireballs (x physical: meteor-faint)
    struct KesslerWorker;             // the World + its thread (SatelliteSimKessler.cpp)
    struct KesslerWorkerDelete        // (an incomplete type here: deleted where it is defined)
    {
        void operator()(KesslerWorker *w) const;
    };
    std::unique_ptr<KesslerWorker, KesslerWorkerDelete> kWorker;
    // (2026-10-21) A restart's world built on a thread of its own (a player breakup with no rollback point, e.g.
    // before the CME: ~220 ms that froze the click frame). Sim time holds (kWorkerDone false) until it is installed.
    struct RestartOut
    {
        std::unique_ptr<KesslerWorker, KesslerWorkerDelete> wk;
        uint64_t hash = 0;
        double cacheFrontier = 0.0;
        // (2026-11-18) Where the replayed history came from ("prebake", "user", "" = none / kept), the prebakes shipped
        // next to the exe (hashes) and whether one is this world's (to which frontier).
        std::string cacheSource;
        std::vector<std::string> prebakeShipped;
        bool prebakeMatches = false;
        bool prebakeChecked = false;
        double prebakeFrontier = 0.0;
        double replayUntil = 0.0; // the history replayed (the cache or the kept events), not computed live
        // (2026-10-29) Restored from a world snapshot (SatelliteSimKessler.cpp, "Snapshots"): the mirror is rebuilt from
        // the world at install, with these streams (made before the snapshot, windows still to come).
        bool fromSnap = false;
        double snapLoadMs = 0.0;
        // (made on the restart's thread, swapped in at install: ~2.5 s on the main thread otherwise)
        std::vector<kessler::PoolRec> snapPool;
        std::vector<uint32_t> snapGen;
        std::unordered_map<int32_t, std::vector<std::pair<uint32_t, int32_t>>> snapReentries;
        std::map<int32_t, std::vector<kessler::SmallStream>> snapStreams;
        size_t snapStreamCount = 0;
    };
    std::filesystem::path kSnapRestore; // the snapshot the next kesslerRestart starts from (consumed by it)
    bool kesslerSnapshots = true;       // settings: kessler.snapshots (no UI)
    int kSnapRestores = 0;              // (harness `kessler mem`)
    double kLastSnapLoadMs = 0.0, kLastSnapInstallMs = 0.0;
    double kSnapLastMarkT = 0.0;
    std::filesystem::path kesslerSnapDir() const;
    bool kesslerSnapEligible() const;
    std::filesystem::path kesslerBestSnapshot(double lo, double hi) const; // the latest snapshot with lo < F <= hi
    std::thread kRestartThread;
    std::thread kDisposeThread; // the replaced world freed off the main thread
    std::atomic<bool> kRestartReady{false};
    bool kRestartBusy = false;
    std::function<RestartOut()> kRestartLater; // a phone: the world nobody has needed yet (kesslerWorldNeeded)
    bool kesslerWorldNeeded() const;
    void kesslerRestartLaunch(std::function<RestartOut()> job);
    std::vector<kessler::Event> kRestartQueue; // (2026-10-21c) breakups clicked while a rebuild runs: applied when it is in
    RestartOut kRestartOut;
    std::chrono::steady_clock::time_point kRestartT0;
    void kesslerRestartInstall(RestartOut &out);
    bool kesslerRestartPoll(bool wait); // true while one is still building (wait: join it now)
    std::vector<kessler::PoolRec> kPool;  // the main thread's mirror of the world's pool
    std::vector<int32_t> kRosterWords;    // ... of each roster satellite's dead and end seconds (2 per satellite)
    std::vector<int32_t> kRosterDecay;    // ... and its drag re-entry second (an end AT it is a re-entry)
    // Re-entries by the hour of their second (since the epoch): satellite indices (roster, or activeSatCount + record).
    // Entries are checked against the current death when used (a later collision may have ended the object first).
    std::unordered_map<int32_t, std::vector<std::pair<uint32_t, int32_t>>> kReentries; // (satellite, its re-entry second)
    // Garbage collection (round 3): pool slots are reused once their record is gone (kessler::World::addRecord), so a
    // slot holds several records over time (generations). kPool[j] is the generation SHOWN at the current time;
    // kPoolHist keeps every generation of a reused slot from the last kHistKeepS of sim time, oldest first, so playing
    // time backwards over a reuse shows the earlier record again (kGenBounds: each later generation's birth second ->
    // slot, the moments a slot changes hands). Going back past what was pruned replays the world (kReplayPending).
    std::vector<uint32_t> kPoolGen;
    struct KGen
    {
        uint32_t gen;
        kessler::PoolRec rec;
    };
    std::unordered_map<uint32_t, std::vector<KGen>> kPoolHist;
    std::multimap<int32_t, uint32_t> kGenBounds;
    // A generation is drawn only once its own event's time arrives. The GPU's gate is the whole second (bornSec), so a
    // fragment born at te = 142.31 s would be drawn from 142.0 s, its pieces converging on the impact point for up to
    // a second ("they turn into debris and implode before the collision", issue_20261030_180204). kFirstBounds indexes
    // the first record of a slot (no history, so kGenBounds cannot) by its birth second; kPoolUnborn holds the slots
    // whose birth is still ahead and kPoolHidden marks them (the GPU record is sent not-yet-born).
    std::multimap<int32_t, uint32_t> kFirstBounds;
    struct KUnborn
    {
        uint32_t slot, gen;
        double bornT; // J2000 seconds of the generation's event
    };
    std::vector<KUnborn> kPoolUnborn;
    std::vector<uint8_t> kPoolHidden; // per slot: its GPU record is sent hidden until its birth
    static constexpr int32_t kHistKeepS = 7 * 86400;
    int32_t kShownSec = INT32_MIN, kHistPrunedUntil = INT32_MIN, kHistPrunedAt = INT32_MIN;
    double kShownT = -1e300; // (2026-11-04) the continuous time the generations were last picked for (a step back re-gates)
    bool kReplayPending = false;
    void kesslerSetPoolOrbit(uint32_t j);
    double kesslerBornT(const kessler::PoolRec &r, size_t evSeen) const;
    void kesslerSetShown(uint32_t j, uint32_t gen, const kessler::PoolRec &rec);
    void kesslerHideUnborn(uint32_t j, uint32_t gen, double bornT);
    void kesslerShowUnborn(double tNow);
    // (2026-11-03) Roster satellites a collision kills, held whole until its exact time (kesslerRosterHold).
    struct KRosterHold
    {
        uint32_t sat = 0;
        int32_t dead = 0, end = 0;         // the real words
        int32_t heldDead = 0, heldEnd = 0; // the words sent meanwhile
        double te = 0.0;
        // (2026-12-15) held until (J2000 s): te for a body the impact ends; for one it only kills, past its spin-up from
        // the second the debris reaches it (heldDead + kDeadSpinUpS), so its tumble starts there and stays continuous
        double tRel = 0.0;
        double distM = 0.0; // from the impact (m)
    };
    std::vector<KRosterHold> kRosterHolds;
    struct KHoldScan
    {
        uint64_t key = 0;
        int32_t sec = 0;
        size_t evN = 0;
    };
    std::vector<KHoldScan> kHoldScans;
    double kHoldLastT = -1e300; // the last frame's time: a step back forgets the scans (the holds re-arm)
    void kesslerRosterHold(int32_t nowSec, double tNow);
    void kesslerShowGen(uint32_t j, int32_t sec, double tNow, size_t evSeen);
    const kessler::PoolRec *kesslerPoolGenWithDecay(uint32_t j, int32_t decaySec) const;
    void kesslerIndexReentry(uint32_t sat, int32_t sec);
    void kesslerPruneOldIndexes(); // (2026-10-28) streams / re-entry index older than 30 days before now
    // The fireballs (round 3): heads as point sprites appended to the visible list by kessler_fireballs.comp
    // (CPU-built, host-visible kFireBuf), trails as emissive Gaussians in the dust buffer.
    static constexpr uint32_t kFireballMax = 8192;
    struct GpuFireball
    {
        glm::vec4 dirFlare; // ENU direction from the eye; w = effectFlare
        glm::vec4 colRange; // rgb; w = range (m)
    };
    VkBuffer kFireBuf = VK_NULL_HANDLE;
    VmaAllocation kFireMem = VK_NULL_HANDLE;
    void *kFireMapped = nullptr;
    uint32_t kFireCount = 0, kFireTrails = 0, kReentriesNow = 0; // this frame (harness state)
    // Small fragments coming down (round 4): the worker's streams, by the day their window opens, and the individual
    // re-entries they make, expanded per hour (a pure function of the hour) for the hours a fireball can be drawn in.
    struct KSmallRe
    {
        int32_t sec;
        float incl, raan, u, massKg;
        uint32_t seed;
    };
    std::map<int32_t, std::vector<kessler::SmallStream>> kSmallStreams;
    size_t kSmallStreamCount = 0;
    std::map<int32_t, std::vector<KSmallRe>> kSmallReHours;
    uint32_t kSmallReNow = 0, kSmallReHourCount = 0;
    void kesslerAddStreams(const kessler::SmallStream *v, size_t n);
    const std::vector<KSmallRe> &kesslerSmallReHour(int32_t hr);
    VkDescriptorSetLayout kFireDescLayout = VK_NULL_HANDLE;
    VkDescriptorPool kFireDescPool = VK_NULL_HANDLE;
    VkDescriptorSet kFireDescSet = VK_NULL_HANDLE;
    VkPipelineLayout kFirePipeLayout = VK_NULL_HANDLE;
    VkPipeline kFirePipeline = VK_NULL_HANDLE;
    void kesslerCreateFireballPass(VulkanContext &ctx);
    void kesslerRecordFireballs(VkCommandBuffer cmd, VulkanContext &ctx);
    void kesslerDestroyFireballPass(VkDevice device);
    // The next re-entry after the current time whose breakup is in darkness (sun below -8 deg there) and, preferring
    // dead satellites, the heaviest in the next 6 h: returns its satellite index, second and breakup point (ECI m).
    bool kesslerNextReentry(uint32_t &sat, double &tJ2000, glm::dvec3 &breakupEci, glm::dvec3 &velEci) const;
    // Sets the clock 25 s before that re-entry's breakup (1x, running) and the observer ~120 km to the side of its
    // track, looking at the breakup point. False (and why in msg) when none is due in the next 6 h.
    bool kesslerGoToNextReentry(std::string &msg, bool watch = false); // watch: mid-glow, the fireball tracked
    bool selWantTrack = false;        // the selWant* fireball's camera lock (a Watch)
    // ... of the applied events: since 2026-10-28 a VIEW of the world's own EventLog (no copy), up to the count the
    // worker published and the mirror has taken in (kesslerSyncProcess).
    struct KEventView
    {
        const kessler::EventLog *src = nullptr;
        size_t n = 0;
        size_t size() const { return n; }
        bool empty() const { return n == 0; }
        kessler::Event operator[](size_t i) const { return (*src)[i]; } // (rebuilt: kessler::EventLog keeps cores)
        const kessler::EventLog::Core &core(size_t i) const { return src->core(i); }
        double tOf(size_t i) const { return src->tOf(i); }
        double tUpper(size_t i) const { return src->tUpper(i); }
        void clear() { n = 0; }
        template <class K, class Less>
        size_t lowerBound(const K &key, Less less) const
        {
            size_t lo = 0, hi = n;
            while (lo < hi)
            {
                const size_t mid = lo + (hi - lo) / 2;
                if (less((*src)[mid], key))
                    lo = mid + 1;
                else
                    hi = mid;
            }
            return lo;
        }
    };
    KEventView kEvents;
    double kFrontier = 0.0;               // simulated up to here (J2000 s)
    double kCacheFrontier = 0.0;          // the loaded cache's frontier: a cache is only ever rewritten longer
    bool kWorkerDone = false;
    uint64_t kHash = 0;                   // the world's inputs (cache key)
    // (2026-11-18) The staleness check (kesslerRestartInstall): where the history came from, the shipped prebakes' hashes,
    // whether one is this world's and to which frontier; `kessler state` -> world_hash, prebake_*, cache_source.
    std::string kCacheSource;
    std::vector<std::string> kPrebakeShipped;
    bool kPrebakeMatches = false, kPrebakeChecked = false;
    double kPrebakeFrontier = 0.0;
    double kReplayUntil = 0.0; // this world's history is replayed (not computed) up to here (J2000 s)
    int kDebrisConst = -1;                // the "Collision debris" pseudo-constellation (fragments)
    uint32_t kDebrisType = 0;
    int kDebrisKit[3][3] = {{-1, -1, -1}, {-1, -1, -1}, {-1, -1, -1}}; // [kind: array, radiator, structure][S, M, L]
    std::map<std::string, int> rocketTypes; // "rocket_<vehicle>_<stack|booster|upper>" -> its type index
    // GPU: kesslerBuf = roster dead / end seconds + pool records (sat_orbit.comp binding 11, rebake 2),
    // kPoolBaseBuf = the records' J2000 phases (rebake 3). Sized for kPoolCap records; grown on demand.
    VkBuffer kesslerBuf = VK_NULL_HANDLE;
    VmaAllocation kesslerMem = VK_NULL_HANDLE;
    VkBuffer kPoolBaseBuf = VK_NULL_HANDLE;
    VmaAllocation kPoolBaseMem = VK_NULL_HANDLE;
    VkBuffer kStageBuf = VK_NULL_HANDLE; // persistent upload staging (per-frame copies)
    VmaAllocation kStageMem = VK_NULL_HANDLE;
    void *kStageMapped = nullptr;
    // The dust clouds (round 2): up to kMaxDustClouds Gaussian ellipsoids a frame, built on the CPU from the recent
    // breakups (kesslerFillDust) and integrated in closed form by cloud_march.comp (binding 23).
    // 1024 since the launches (2026-10-18): the Kessler dust takes at most kDustMax, the fireball trails run up to
    // kFireTrailMax, the rocket plumes and flames take the rest (SatelliteSimLaunches.cpp).
    static constexpr uint32_t kMaxDustClouds = 2048;   // cloud_march.comp / cloud_refl.comp kDustMax
    static constexpr uint32_t kDustMax = 640; // tube 240 + bands 144 + rings 256 (2026-11-03: was 384)
    static constexpr uint32_t kFireTrailMax = 704;
    struct GpuDustCloud
    {
        glm::vec4 c;   // centre relative to the eye (m, ENU axes); w = cross-section x albedo x gain (m^2)
        glm::vec4 ia;  // inverse covariance xx, yy, zz; w = 1 / ((2 pi)^1.5 sqrt(det))
        glm::vec4 ib;  // inverse covariance xy, xz, yz; w unused
        glm::vec4 col; // tint; w: 0 scattering dust, 1 emissive, 2 a rocket plume
        glm::vec4 cone; // the directions it can touch: xyz unit (ENU), w = cos of the half-angle; 0 = everywhere
    };
    static_assert(sizeof(GpuDustCloud) == 80); // cloud_march.comp DustCloud
    VkBuffer kDustBuf = VK_NULL_HANDLE;
    VmaAllocation kDustMem = VK_NULL_HANDLE;
    void *kDustMapped = nullptr;
    uint32_t kDustCount = 0; // drawn this frame (harness state)
    // ── Plume bricks (2026-11-15, .plans/PLUME_OVERHAUL_PLAN.md phase 2; SatelliteSimPlumeBricks.cpp,
    // shaders/plume_brick.comp). The dense exhaust (the hot-staging cloud) as small volumes: its Gaussians are splatted
    // into a 64^3 grid per brick and marched with the billow lobes, a light march and multiple scattering; cloud_march's
    // dustCloudsCS reads the result (bindings 27 / 28) as one more plume on the ray. DustBuf header word 1 bit 31 = any.
    struct GpuPlumeBrick
    {
        glm::vec4 c;    // xyz centre relative to the eye (ENU, m); w the lobes' period (m)
        glm::vec4 h;    // xyz half extents (m); w its weight (0..1, the hand-off to the Gaussians)
        glm::vec4 sun;  // xyz the lobes' anchor (the staging point, Earth-fixed) from the centre (m); w albedo
        glm::vec4 iso;  // x the iridescence's strength (near the Sun); w the lobes' strength
        glm::vec4 misc; // x first Gaussian, y count, z seed (0..1), w the reference extinction (1/m)
        // (2026-12-16) a lift-off's ground cloud only (iso.z = 2; iso.x = its jet's speed x distance, sun.xyz its wind drift):
        glm::vec4 amb{0.0f};  // rgb the sky's light on it
        glm::vec4 lpos{0.0f}; // xyz the engine light that reaches it, from the eye (ENU, m); w its intensity
        glm::vec4 lcol{0.0f}; // rgb its colour x albedo; w its soft radius (m)
        glm::vec4 flow{0.0f}; // xyz the pad's ground point from the eye (ENU, m); w seconds since lift-off
    };
    static_assert(sizeof(GpuPlumeBrick) == 144); // plume_brick.comp Brick
    static constexpr uint32_t kMaxPlumeBricks = 4, kMaxBrickGaussians = 512, kBrickRes = 64;
    bool plumeBricksOn = true;      // launches.plume_bricks
    float plumeBrickLobes = 1.0f;   // launches.plume_brick_lobes (0 = the smooth splat)
    float plumeIridescence = 1.0f;  // launches.plume_iridescence (0 = none)
    // (2026-11-15) the exhaust ice's Mie optics (tools/make_mie_lut.py --ice -> assets/textures/plume_mie.rgba16f):
    // launches.plume_mie; drawn only when the table loaded (plumeMieReff not empty). cloud_march binding 29, brick 9.
    bool plumeMieOn = true;
    VkImage plumeMieImg = VK_NULL_HANDLE;
    VmaAllocation plumeMieMem = VK_NULL_HANDLE;
    VkImageView plumeMieView = VK_NULL_HANDLE;
    std::vector<float> plumeMieReff;
    bool plumeMieActive() const { return plumeMieOn && !plumeMieReff.empty(); }
    std::vector<GpuPlumeBrick> bricks_;          // this frame's (launchFillVisuals)
    std::vector<GpuDustCloud> brickGauss_;       // their Gaussians, in brick order
    VkBuffer brickBuf = VK_NULL_HANDLE;
    VmaAllocation brickMem = VK_NULL_HANDLE;
    void *brickMapped = nullptr;
    VkImage brickVolImg = VK_NULL_HANDLE, brickLImg = VK_NULL_HANDLE, brickTImg = VK_NULL_HANDLE;
    VmaAllocation brickVolMem = VK_NULL_HANDLE, brickLMem = VK_NULL_HANDLE, brickTMem = VK_NULL_HANDLE;
    VkImageView brickVolView = VK_NULL_HANDLE, brickLView = VK_NULL_HANDLE, brickTView = VK_NULL_HANDLE;
    VkExtent2D brickExt{0, 0};
    VkDescriptorSetLayout brickDescLayout = VK_NULL_HANDLE;
    VkDescriptorPool brickDescPool = VK_NULL_HANDLE;
    VkDescriptorSet brickDescSet = VK_NULL_HANDLE;
    VkPipelineLayout brickPipeLayout = VK_NULL_HANDLE;
    VkPipeline brickSplatPipe = VK_NULL_HANDLE, brickMarchPipe = VK_NULL_HANDLE;
    // (2026-11-15) the shadow atlas: per voxel the Sun's optical depth through the brick (plume_brick.comp mode 2), R16F
    VkImage brickShadowImg = VK_NULL_HANDLE;
    VmaAllocation brickShadowMem = VK_NULL_HANDLE;
    VkImageView brickShadowView = VK_NULL_HANDLE;
    VkPipeline brickShadowPipe = VK_NULL_HANDLE;
    bool brickTargetsCleared = false;
    void createPlumeBricks(VulkanContext &ctx);          // once, after createCloudMarchDescriptors
    void createPlumeBrickTargets(VulkanContext &ctx);    // the half-res outputs (and on resize)
    std::string buildPlumeBrickPipelines(VulkanContext &ctx, const std::string &spv);   // "" = shipped; returns an error
    void destroyPlumeBrickTargets(VkDevice dev);
    void writePlumeBrickDescriptors(VulkanContext &ctx); // its own set + cloud_march's 27 / 28
    void recordPlumeBricks(VkCommandBuffer cmd, VulkanContext &ctx, const CloudMarchPC &cpc);
    void destroyPlumeBricks(VkDevice dev);
    // ── Noctilucent clouds (2026-11-16, .plans/PLUME_OVERHAUL_PLAN.md phase 3; SatelliteSimNLC.cpp, Nlc.h,
    // shaders/nlc_shell.comp). Ice at 83 km wherever the air is colder than the frost point of its water vapour: the
    // background's (natural polar summer clouds) plus every launch's exhaust water of the last 9 days. A global map
    // (nlc::kMapW x kMapH: vapour, mean temperature, frost point) built on a worker when sim time moves a minute; the pass
    // adds the gravity waves and lights the ice on the cloud composite's targets. launches.nlc.
    bool nlcOn = true;
    float nlcFibres = 1.0f;   // launches.nlc_fibres: the bands, billows and fibres (0 = the smooth layer)
    static constexpr VkDeviceSize kNlcHeader = 80;
    VkBuffer nlcBuf = VK_NULL_HANDLE;
    VmaAllocation nlcMem = VK_NULL_HANDLE;
    void *nlcMapped = nullptr;
    VkDescriptorSetLayout nlcDescLayout = VK_NULL_HANDLE;
    VkDescriptorPool nlcDescPool = VK_NULL_HANDLE;
    VkDescriptorSet nlcDescSet = VK_NULL_HANDLE;
    VkPipelineLayout nlcPipeLayout = VK_NULL_HANDLE;
    VkPipeline nlcPipe = VK_NULL_HANDLE;
    std::unordered_map<uint64_t, nlc::Deposit> nlcDeposits;   // by launch batch (launchWaterDeposits; m 0 = no water)
    std::shared_ptr<nlc::Job> nlcJob;                           // the map being built (a worker)
    std::shared_ptr<nlc::Job> nlcField;                         // the map on the GPU (its CPU copy, for the state)
    double nlcStartT = -1e300;                                // sim time of the last build started
    double nlcPendT = -1e300;   // the build waiting for its launches' batches (launchWaterDeposits false); -1e300 none
    bool nlcAnyIce = false;
    void createNlc(VulkanContext &ctx);
    std::string buildNlcPipeline(VulkanContext &ctx, const std::string &spv);   // "" = shipped; returns an error
    void writeNlcDescriptors(VulkanContext &ctx);   // the cloud targets + scene depth (and after a resize)
    void nlcUpdate(VulkanContext &ctx);             // each frame: collect / start a build, the waves' drift
    void recordNlc(VkCommandBuffer cmd, const CloudMarchPC &cpc);
    void destroyNlc(VkDevice dev);
    nlohmann::json nlcStateJson() const;
    // Every launch in [t0, t1] as its exhaust water at 80-115 km, added to `known` by batch key (SatelliteSimLaunches.cpp).
    // False while batches it needs are being built on a worker (more than syncMax were missing): ask again with the
    // same window.
    bool launchWaterDeposits(double t0, double t1, std::unordered_map<uint64_t, nlc::Deposit> &known, size_t syncMax);
    // Dispersed high-altitude rocket exhaust shell (2026-12-01, issue_20261201_195523, SatelliteSimPlumeShell.cpp,
    // shaders/plume_shell.comp): aged stratospheric/mesospheric trails (Band 0, 35-115 km) and dispersed vacuum bells
    // (Band 1, 92-240 km) deposited from the un-decimated parcel polyline into two curved-Earth 2.5D tangent-plane maps.
    struct PlumeShellRibbon
    {
        glm::dvec3 p0{0.0}, p1{0.0}; // Earth-fixed (ECEF) segment endpoints (m)
        double sP = 0.0;             // horizontal Gaussian 1-sigma radius (m)
        double sZ = 0.0;             // base vertical Gaussian 1-sigma thickness (m)
        double Sigma = 0.0;          // optical cross-section (m^2)
        double age = 0.0;            // exhaust age (s)
    };
    bool plumeShellOn = true; // launches.plume_shell: 2.5D dispersed high-altitude plume shell (false = legacy 3D Gaussians)
    static constexpr uint32_t kPlumeShellRes = 192;
    static constexpr uint32_t kPlumeShellBands = 2;
    static constexpr VkDeviceSize kPlumeShellHeader = 128;
    VkBuffer plumeShellBuf = VK_NULL_HANDLE;
    VmaAllocation plumeShellMem = VK_NULL_HANDLE;
    void *plumeShellMapped = nullptr;
    VkDescriptorSetLayout plumeShellDescLayout = VK_NULL_HANDLE;
    VkDescriptorPool plumeShellDescPool = VK_NULL_HANDLE;
    VkDescriptorSet plumeShellDescSet = VK_NULL_HANDLE;
    VkPipelineLayout plumeShellPipeLayout = VK_NULL_HANDLE;
    VkPipeline plumeShellPipe = VK_NULL_HANDLE;
    std::vector<PlumeShellRibbon> plumeShellRibbons;
    bool plumeShellAny = false;
    uint32_t plumeShellBandMask = 0u;
    float plumeShellMaxTau[2] = {}, plumeShellHalfKm[2] = {};
    int plumeShellRibbonsDrawn = 0;
    double plumeShellBuildMs = 0.0;
    void createPlumeShell(VulkanContext &ctx);
    std::string buildPlumeShellPipeline(VulkanContext &ctx, const std::string &spv);
    void writePlumeShellDescriptors(VulkanContext &ctx);
    void plumeShellBegin();
    void plumeShellBuild(const glm::dvec3 &up, double simTimeS, double dayness, double nightBoost, double vacNightBoost);
    void recordPlumeShell(VkCommandBuffer cmd, const CloudMarchPC &cpc);
    void destroyPlumeShell(VkDevice dev);
    // The clouds drawn this frame (harness `kessler state` -> dust.clouds): event index, kind, dust kg, small
    // fragments, age (s), the rank's effective size sqrt(amp / priority) (km), its light (amp, before the sky units), cut fade.
    std::vector<std::array<double, 12>> kDustDbg; // (+ 8..11: the jet share, the axis ratios major/mid, major/minor, major vs vrel deg)
    // (2026-12-11, issue_20261211_185501) each drawn cloud's shape AS UPLOADED (its Gaussians' centres, covariances and
    // light, ECI): the light's centroid, the unit major axis, its sigma (m); parallel to kDustDbg (harness `kessler poscheck`)
    struct KDustAxis
    {
        glm::dvec3 ctr{0.0}, major{0.0};
        double sigma = 0.0;
    };
    std::vector<KDustAxis> kDustAxisDbg;
    // The principal axes of a symmetric 3x3 (Jacobi): eigenvalues in descending order, the unit eigenvectors beside them.
    static void sym3Principal(const glm::dmat3 &A, double lam[3], glm::dvec3 vec[3]);
    // The dispersed dust BANDS drawn this frame (2026-10-31, issue_20261030_175418): their clumps, the widest band's
    // arc (deg of its orbit: 360 = a full ring) and width (km, its radial 2 sigma), and every drawn band's arc summed.
    uint32_t kRingPieces = 0;
    double kRingArcDegMax = 0.0;
    double kRingArcDegSum = 0.0;
    double kRingWidthKm = 0.0;
    // Each drawn band (harness `kessler state` -> dust.rings.bands): event index, age (s), arc (deg of its orbit),
    // width (km, 2 sigma), clumps, the band's light (amp, before the sky units).
    std::vector<std::array<double, 6>> kRingDbg;
    // The dust RINGS (2026-11-03, issue_20261030_175418 round 2): every breakup's dust from ~12 h to 30 days old, merged
    // by orbit plane into full rings around the Earth (kesslerDustRings). Sums per plane bin, light-weighted, the weight
    // referenced to t0 (amp x exp((te - t0) / tau)) so whole hours of events are added / removed as sim time moves.
    struct DustRingAcc
    {
        double W = 0.0, Nx = 0.0, Ny = 0.0, Nz = 0.0, A = 0.0, A2 = 0.0, wR2 = 0.0, wW2 = 0.0, K2 = 0.0, K2d = 0.0,
               K2d2 = 0.0, Wd = 0.0, cnt = 0.0;
        void add(const DustRingAcc &h, double s); // += s x h (s = -1 removes exactly what +1 added)
    };
    struct DustRingCache
    {
        const void *src = nullptr;
        uint32_t rev = UINT32_MAX;
        float gain = -1.0f;
        double t0 = 0.0;                 // the weights' reference time (J2000 s)
        int64_t hLo = 0, hHi = -1;       // the hours (J2000 s / 3600) summed into tot: [hLo, hHi]
        std::unordered_map<uint64_t, DustRingAcc> tot;
        // the hours fading in (centre age 11 -> 14 h), each hour's events merged by bin: drawn x the hour's ramp
        std::unordered_map<int64_t, std::vector<std::pair<uint64_t, DustRingAcc>>> ramp;
        // the ranking (kesslerDustRings: the full one is throttled; the kept top 64 are re-ranked each frame)
        std::vector<uint64_t> topKeys;
        uint32_t binsRanked = 0;
        uint64_t rankedRebuilds = UINT64_MAX, ranks = 0;
        int64_t rankedLo = 0, rankedHi = -1;
        size_t rankedRamp = 0;
        double tRank = 0.0;
        std::chrono::steady_clock::time_point wallRank{};
        uint64_t hoursScanned = 0;       // since the app started (harness)
        uint64_t eventsScanned = 0;
        uint64_t rebuilds = 0;
    } kDustRings;
    uint32_t kEventsRev = 0; // bumped whenever kEvents is cleared or rolled back (the ring cache rebuilds)
    // The events the dust fill ranks every frame (kesslerDustEvents, 2026-12-19, issue_20261219_185732), unpacked once:
    // events [first, first + ev.size()) of kEvents, extended and trimmed as sim time moves. Reading the log rebuilds an
    // event from its compact core each time; a late cascade has ~40,000 in the window.
    struct DustEvent
    {
        kessler::Event e;
        kessler::Elems el;   // its orbit at the breakup (a = 0: none)
        double rm = 0.0;     // |pos| (m)
    };
    struct DustEventCache
    {
        const void *src = nullptr;
        uint32_t rev = UINT32_MAX;
        size_t first = 0;
        std::vector<DustEvent> ev;
        std::vector<double> te;              // their times alone (a scan over them stays in the cache)
        uint64_t rebuilds = 0, unpacked = 0; // since the app started
    } kDustEv;
    void kesslerDustEvents(size_t i0, double tMax);
    // fn(c, k0, k1) over [0, n) in chunks, on the storm catalog's pool; returns the chunk count.
    static constexpr size_t kDustChunk = 1024;
    size_t kesslerDustChunks(size_t n, const std::function<void(size_t, size_t, size_t)> &fn);
    // This frame's rings (harness `kessler state` -> dust.shells): plane bins live, drawn, their clumps, CPU ms, and the
    // drawn ones {a km, incl deg, light, radial / cross-track sigma km, clumps, mean age d, events, cut}.
    uint32_t kShellBins = 0, kShellDrawn = 0, kShellPieces = 0;
    double kShellMs = 0.0, kShellLight = 0.0;
    std::vector<std::array<double, 10>> kShellDbg;
    void kesslerDustRings(GpuDustCloud *out, uint32_t &n, uint32_t nMax, double t, double toSky, float pixelAngle);
    void kesslerFillDust(float pixelAngle);
    // Fills the fireballs for the current time into kFireBuf and appends their trails to the dust list (out, n).
    void kesslerFillFireballs(GpuDustCloud *out, uint32_t &n, double toSky, double pixFull);
    // Pair collisions seen up close (2026-10-30, issue 20261029_213225 "Satellite collisions from up close"). The engine
    // finds a pair together at its 6-h step's sample time and spreads the collision's time through the step, so at
    // that time the projectile is somewhere else on its orbit (the world carries the encounter onto the target: its
    // relative velocity in the target's local frame). Drawn here: a stand-in of the projectile on that approach line
    // for the last kCollApproachS before the impact (a mesh in its own reserved chunk, kCollMeshSlots, and a point while
    // unresolved), a flash and a brief fireball at the impact. Refreshed each frame by kesslerFillCollisions.
    struct KCollVis
    {
        double te = 0.0;          // the impact (s since J2000)
        uint32_t tgt = 0, prj = 0; // satellite indices (roster or pool)
        int prjType = -1;
        glm::dvec3 vrelL{0.0};    // the projectile's velocity relative to the target, in the target's (radial, along,
                                  // normal) frame at the impact
        glm::dvec3 vrelEci{0.0};  // the same, in ECI (2026-12-11: the parents' own state vectors; a grid hit's hashed one)
        double vrel = 0.0, massKg = 0.0;
        double mT = 0.0, mP = 0.0; // the target's and the projectile's masses (kg, the world's: kesslerTypeMassKg)
        glm::dvec3 pos{0.0};       // the impact (ECI, the event's place)
        uint32_t seed = 0;
        uint64_t key = 0;
        size_t ev = 0;             // index in kEvents
        bool grid = false;         // a grid hit: the projectile is a small fragment (no record: prj UINT32_MAX)
    };
    std::vector<KCollVis> kCollVis;
    // (2026-11-03) A pair collision's two bodies as the world builds the breakup (the target is the one at the event's
    // place), their masses and the relative velocity the world carries onto the target (Kessler.cpp prepInputs).
    bool kesslerCollPair(size_t evIdx, const kessler::Event &e, KCollVis &c) const;
    double kesslerTypeMassKg(uint32_t typeIdx) const; // the world's TypeInfo::massKg for a satellite type
    struct SelTransient;
    bool kesslerCollTransientElems(const SelTransient &s, double t0, SatOrbitElems &e) const;
    static constexpr double kCollApproachS = 45.0;
    bool kesslerCollStandIn(const KCollVis &c, double t, glm::dvec3 &pos, glm::dvec3 &vel) const;
    // (2026-11-14) a collision's peak flash magnitude at the eye; a grid hit is drawn up close only brighter than this
    double kesslerCollGridMag(const KCollVis &c, const glm::dvec3 &eye) const;
    static constexpr double kCollGridMaxMag = 1.0;
    SatOrbitElems kesslerCollStandInElems(const KCollVis &c, double t, const glm::dvec3 &P, const glm::dvec3 &V) const;
    void kesslerFillCollisions(GpuDustCloud *out, uint32_t &n, double toSky, double pixFull);
    void kesslerCollisionJobs(double pixAngle, const glm::dvec3 &obsEci, std::vector<int> &jobs);
    uint64_t kCollMeshKey[8] = {};
    double kCollCacheT0 = -1e300, kCollCacheT1 = -1e300, kCollFlashDbg = 0.0;
    // (2026-11-03) The impact frames: the frame whose sim interval holds a collision, and the one after it, show its
    // flash at the peak at any time scale (kesslerFillCollisions). kCollPrevT: the last fill's sim time.
    struct KImpactFr
    {
        uint64_t key = 0;
        int frames = 0; // impact frames shown
        double te = 0.0;
        double ageAtCross = 0.0, frameDtAtCross = 0.0; // the crossing frame's sim age of the impact, its sim interval
        double flashAtCross = 0.0; // the impact frames' point flash (the brightest of them; harness)
    };
    std::vector<KImpactFr> kCollImpactFr;
    double kCollPrevT = -1e300, kCollImpactDbg = 0.0;
    size_t kCollCacheN = 0;
    const void *kCollCacheSrc = nullptr;
    std::vector<size_t> kCollCacheIdx;
    // tagKind / tagA: what the fireball is, for picking (SelTransient: 3 a launch retiree, 4 an upper stage, 5 a Kessler
    // re-entry, 6 a small fragment).
    void fbDrawReentry(const glm::dvec3 &U0, const glm::dvec3 &A, double m0, int N, uint64_t seed, double tau,
                       GpuDustCloud *out, uint32_t &n, double toSky, double pixFull, uint8_t tagKind = 0,
                       uint64_t tagA = 0);

    // ── Transient selection (2026-10-19): rocket stages, Starship's ship coming home and re-entry fireballs are not
    // records; each frame the code that draws their heads lists them here, and one reserved launch slot (the last,
    // transientSatIdx()) carries the selected one's live position (SatOrbitElems::fixedState), so the selection
    // panel, Track and the harness treat it as a satellite. Gone for 2 s of sim time: deselected.
    struct SelTransient
    {
        uint64_t key = 0;   // stable over the object's life
        uint8_t kind = 0;   // 1 rocket stage, 2 ship entry, 3 retiree re-entry, 4 upper-stage re-entry, 5 Kessler
                            // re-entry, 6 small fragment, 7 a payload fairing half (stage = the half, 0 / 1), 8 a
                            // visiting spacecraft (crew / cargo), 9 a cargo ship's destructive re-entry (2026-10-21)
        uint8_t stage = 0;  // rockets: 0 booster, 1 upper; burn in burn
        uint8_t burn = 0;
        uint64_t a = 0;     // the batch key (1, 2, 4), the satellite (3, 5)
        double tau = 0.0;   // seconds since lift-off (1) / entry (2) / the glow's start (3-6)
        glm::dvec3 pos{0.0}, vel{0.0}, acc{0.0}; // ECI, at the frame's time
        glm::dvec3 axis{0.0};                    // rockets: the body axis toward the nose (ECI); 0 = none
        int type = -1;                           // rockets: its model type (rocketTypes), -1 = none
        glm::vec3 dirEnu{0.0f, 0.0f, 1.0f};
        float flare = 0.0f;
        // A full attitude (2026-10-20, a tumbling fairing half): body -> ECI at attT0, turning at attOmega (ECI).
        bool hasAtt = false;
        glm::dquat attQ{1.0, 0.0, 0.0, 0.0};
        glm::dvec3 attOmega{0.0};
        double attT0 = 0.0;
    };
    std::vector<SelTransient> selTransients; // this frame's
    SelTransient selTransientCur;            // the selected one, as last seen
    uint64_t selTransientKey = 0;
    uint64_t launchWantSelKey = 0; // a harness jump's stage, selected once the list has it (selTransientUpdate)
    bool launchWantTrack = false;  // ... and the camera locked on it (a Watch, 2026-10-24)
    double launchWantSelUntil = 0.0; // (a Watch's want lapses past this sim time)
    uint64_t launchFocusKey = 0;   // the launch a jump last framed (launch next / deploy / missions go): `launch
                                   // select kind=rocket` prefers its stages (2026-10-20)
    double selTransientSeenT = 0.0;
    double selTransientsT = 0.0;             // the sim time selTransients was made at
    uint32_t transientSatIdx() const { return activeSatCount + kLaunchCap - 1; }
    // The FOLLOWED transient has a slot of its own (2026-10-19): follow keeps riding it whatever is selected, and it is
    // re-evaluated at the frame's exact time (transientExactState) rather than extrapolated from the last list.
    uint32_t followSlotIdx() const { return activeSatCount + kLaunchCap - 2; }
    bool followIsTransient() const { return followActive && followSatIndex >= 0 && (uint32_t)followSatIndex == followSlotIdx(); }
    SelTransient followTrCur;
    SelTransient followLastTr;   // Go to's last object when it was a transient (followRemember)
    uint64_t followTrKey = 0;    // 0 with followWantKind: a record that ended, waiting for its fireball in the list
    double followTrSeenT = 0.0;
    uint8_t followWantKind = 0;  // the successor awaited (a SelTransient kind with a == followWantA), until followWantUntil
    uint64_t followWantA = 0;
    double followWantUntil = 0.0;
    uint32_t followPoolGen = 0;  // following a Kessler pool piece: its slot's generation (a reused slot is another object)
    // Follow moves to `s` (followed in the follow slot); the camera eases across the jump from `fromEci`.
    void followTakeTransient(const SelTransient &s, const glm::dvec3 &fromEci, double t);
    // Advances `cur` along its rocket's mission (stack -> upper stage at staging; a returning upper stage -> its ship
    // entry) and sets its exact state at t. False when it no longer exists as a rocket (wantKind: what continues it).
    bool transientContinue(SelTransient &cur, double t, uint8_t &wantKind) const;
    void transientWriteSlot(uint32_t slot, const SelTransient &s, double t0); // fixedState elements + the slot's type
    // The object that continues `cur` in this frame's list: a stack's upper stage after staging, an upper stage's
    // ship entry or re-entry fireball. False: none (yet).
    bool transientSuccessor(const SelTransient &cur, SelTransient &out) const;
    bool transientIsStack(const SelTransient &s) const; // a rocket's stage 0 before staging (one vehicle)
    // A rocket stage / ship entry's state at time t from the launch model itself (position, velocity, acceleration;
    // the axis is kept). False for the fireballs, which keep their extrapolation.
    bool transientExactState(SelTransient &s, double t) const;
    glm::dvec3 transientPosAt(const SelTransient &s, double t) const; // the model's position at t, else s.pos
    void followTransientUpdate(); // after the frame's list: track, hand over, or end in place
    // A rocket drawn as a mesh is picked (and followed) through its mesh slot: the transient it holds, taken as the
    // selection. Returns transientSatIdx(), or the index unchanged when it is not a rocket mesh slot.
    int rocketMeshSlotToTransient(int satIndex);
    bool selIsTransient() const { return selectedSatIndex >= 0 && (uint32_t)selectedSatIndex == transientSatIdx(); }
    void addSelTransient(const SelTransient &s);
    bool transientWanted(uint8_t kind, uint64_t a) const; // a re-entry the selection / Go to holds or waits for
    void selTransientUpdate();                // after the frame's visuals: the reserved slot's state, the label
    void selTransientTake(const SelTransient &s); // make it the selection's object (the caller selects the index)
    std::string transientLabel() const;
    std::string transientLabelOf(const SelTransient &s) const;
    // The Info window's time row for a transient (2026-10-21): its label and value, long durations as d/h/m, and a
    // visiting spacecraft's by phase ("Docked since <date> (n days)", "Since undocking", ...).
    void transientTimeRow(const SelTransient &s, std::string &label, std::string &value) const;
    double transientGraceS() const; // how long a listed transient may be missing before it counts as gone
    bool launchFocusListed() const; // the framed launch (launchFocusKey) has a stage in this frame's list
    bool selectTransient(int kind, std::string &msg, int stage = -1, bool nearest = false); // harness: the brightest (or
                                                                                            // nearest) of a kind (0 = any)
    // Rockets near enough to draw as meshes: up to kRocketMeshSlots of the reserved chunk's slots, bound to the
    // drawn rockets' keys (stable while they stay meshed). Returns their satellite indices (recordMeshScene).
    static constexpr int kRocketMeshSlots = 6; // the reserved chunk: 6 rocket meshes, the followed transient, the selection
    uint64_t rocketMeshKey[kRocketMeshSlots] = {};
    std::vector<int> launchMeshJobs(double pixAngle, const glm::dvec3 &obsEci);
    void launchStackJobs(double pixAngle, const glm::dvec3 &obsEci, std::vector<int> &jobs); // payload stacks
    double rocketMeshPx(const SelTransient &s, double pixAngle, const glm::dvec3 &obsEci) const;

    // ── Launches (SatelliteSimLaunches.cpp, 2026-10-18; .plans/LAUNCHES_PLAN.md) ─────────────────────
    // Every plane of a constellation a program in data/launches.json keeps flying is refreshed once per design life:
    // a rocket from a site under the plane deploys a train low, the train climbs to its slots, and the satellites it
    // replaces deorbit and re-enter. All a pure function of sim time. Trains and retirees are Keplerian records in the
    // launch block of kesslerBuf (satellites [activeSatCount, poolIdx0())); rockets are point sprites (kFireBuf),
    // their flames emissive and their plumes scattering Gaussians in the dust list.
    struct LaunchState;
    bool launchesSettled() const; // every launch batch around the clock is built (after a jump: seconds, in the background)
    friend struct LaunchImpl; // SatelliteSimLaunches.cpp's helpers
    struct LaunchStateDelete
    {
        void operator()(LaunchState *s) const;
    };
    std::unique_ptr<LaunchState, LaunchStateDelete> launchState;
    bool launchesEnabled = true;     // launches.enabled
    float launchLifeScale = 1.0f;    // launches.life_scale: x every program's design life (fewer launches above 1)
    float launchPlumeGain = 0.23f;    // launches.plume_gain: the plumes' optical depth x (was 0.3, 2026-11-25 bake)
    float launchRocketGain = 1.0f;   // launches.rocket_gain: the flames' brightness x
    // Exhaust tuning (2026-10-21, issue 20261021_175638: "sliders for exhaust plumes, I wanna test ranges"; Settings >
    // Launches). Defaults since 2026-10-30 are the tuned values in the user's settings.json (1 = the 2026-10-21 look).
    // Drawn per frame (launchFillVisuals' addPlume, cloud_march dustPad2) except the growth, which the parcels are built
    // with (a change rebuilds every plume: B.plumeGrowJob).
    float launchPlumeBright = 0.25f;  // launches.plume_brightness: the light the exhaust scatters x (was 1.06335, 2026-12-22 bake)
    float launchPlumeWidth = 0.86f;  // launches.plume_width: every plume Gaussian's radius x (same mass: thinner wide) (was 0.877828, 2026-12-22 bake)
    float launchPlumeBillows = 0.9909502f;  // launches.plume_billows: the billows' contrast x (cloud_march.comp)
    float launchPlumeGrowth = 0.43f;         // launches.plume_growth: the low trail's / ground clouds' turbulent growth x (was 1.0, 2026-11-25 bake)
    // The second stage's jellyfish (2026-10-30, issue 20261030_134020; Settings > Launches > ROCKETS AND EXHAUST,
    // slots 428-434, keys launches.jelly_*): streak count (0 = one per upper-stage engine), the streaks' brightness x,
    // spread x (their opening angle), sharp length (s of exhaust age before they diffuse), diffusion x (how fast they
    // widen and fade into the glow), the nucleus's brightness x, the hot-staging cloud x. Defaults since 2026-10-30 are
    // the tuned values in the user's settings.json: a long, wide jellyfish (55 s, 0.59 diffusion) under a 1.9 cloud.
    float launchStreakCount = 0.0f, launchStreakBright = 1.0f, launchStreakSpread = 0.95f, launchStreakLengthS = 26.0f; // (was launchStreakLengthS 54.76923, launchStreakSpread 0.909502268, 2026-11-25 bake)
    float launchStreakDiffusion = 0.5882353f, launchNucleusBright = 1.040724f, launchStagingCloud = 1.90045261f;
    float launchPlumeDispersal = 2.9f; // launches.plume_dispersal (2026-10-26): old exhaust's widening with age x (no UI) (was 3.93665171, 2026-11-25 bake)
    // launches.plume_cover_max (2026-11-16, plume overhaul phase 4; no UI): the plume budget's coverage, in screens of
    // dustCloudsCS's per-texel work, above which no Gaussians are added past the old 384 (SatelliteSimLaunches.cpp
    // launchFillVisuals); 0 = the old count budget alone
    float launchPlumeCoverMax = 16.0f;
    bool launchVentRimLod = true;  // launches.vent_rim_lod (2026-11-22): the orbital vent's rims fade out within ~4-9 sigma of the eye
    float launchOrbitVent = 0.036f; // launches.orbit_vent (2026-11-13): the steady orbital vent's density x (0 = off; slider 624; 0.29 = the user's look, 2026-11-14) (was 0.29, 2026-12-22 bake)
    float launchGroundCloudGain = 1.0f; // launches.ground_cloud_gain: lift-off steam / landing dust & spray density x
    // Rocket light on clouds, haze, plumes and the ground (2026-10-20, launches.engine_light_gain): the burning
    // engines (ascent, boostback, entry and landing burns), a ship's entry glow and the pads' floodlights as point
    // lights. Physical intensity from each flame's magnitude, lifted at night by the moonlight's own lift (moonGain /
    // the full Moon's physical irradiance), x this gain. Listed by launchFillVisuals / launchFillPadLights into
    // engineLights_, written after the dust list's entries (kDustBuf tail, header word 1) and drawn by the
    // lightning pass's mode 2 (lightning.frag: clouds and fog, the haze along the ray, the ground) and by
    // cloud_march.comp's plumes (dustCloudsCS). Default 0.905 since 2026-10-30 (the tuned settings.json value).
    float engineLightGain = 0.9049774f;
    static constexpr uint32_t kMaxEngineLights = 32;
    // (2026-10-29) After the engine lights: per smoke Gaussian of the dust list a vec4 (its marginal vertical sigma, m, 0 =
    // the flat closed form is right for it; its tilt across its footprint, 3 sigma_h / R; the weight of the curved form for
    // the eye's place; 0), five to a GpuDustCloud slot. Computed on the CPU in double (view-independent); cloud_march.comp's
    // smokeCurvedInt reads it (dust[kMaxDustClouds + kMaxEngineLights + j / 5]).
    static constexpr uint32_t kDustSideSlots = (kMaxDustClouds + 4) / 5;
    std::vector<GpuDustCloud> engineLights_;  // this frame's (kMaxEngineLights at most, brightest kept)
    float engineAdaptEased = 1.0f;            // the eye's adaptation to the lights at night (engineLightsFlush)
    glm::dvec3 engineAdaptPrevEye{0.0};       // last frame's eye (ECI) and sim time: a cut snaps the adaptation
    double engineAdaptPrevT = -1e30;
    uint32_t engineLightCount = 0;
    void engineLightAdd(const glm::dvec3 &posEci, double intensitySunsM2, glm::vec3 col, double r0,
                        const glm::dvec3 &noseEci, double hullLen, double hullR, bool noGround,
                        double meshK = 1.0, const glm::dvec3 *meshPosEci = nullptr);
    void engineLightsFlush();
    // (2026-10-21) Drops the plume Gaussians that cannot show (SatelliteSimLaunches.cpp): their summed worst case, as
    // if all of them overlapped one pixel, stays under 2e-4 of white on screen and 1% of dimming.
    void dustCullInsignificant(const GpuDustCloud *list, uint32_t n, std::vector<uint8_t> &drop);
    // Knockout bit 33554432 = off (the A/B).
    uint32_t plumesCulled = 0;       // this frame's (launch state: dust_list.culled)
    glm::vec4 plumeCullStop{0.0f};   // the summed bounds where it stopped, and the next one's (light, dimming)
    // The same lights on the MESHES (2026-10-21, sat_mesh.frag: a landing booster, a pad's tower, a droneship's deck
    // lit by the floods and the burn): Earth-fixed positions, intensity (suns x m^2, lifted at night like the engine lights,
    // before the eye's adaptation), colour and the source's soft radius. engineLightAdd adds a light here too
    // (meshK x its intensity, at meshPosEci if given: a flame's light from just behind its nozzles); a pad's or a
    // ship's individual floods are mesh-only (meshLightAdd: their single cloud light stands at the pad's centre).
    // recordMeshScene takes the kMeshLocalLights most important to what the camera sees (last frame's list).
    struct MeshLocalLight
    {
        glm::dvec3 ecef{0.0}; // Earth-fixed (taken at its frame's time: a pad's or a ship's floods stay put)
        double I = 0.0;
        glm::vec3 col{1.0f};
        float rs = 1.0f;
        glm::dvec3 aimEcef{0.0}; // a floodlight's aim (unit, Earth-fixed; 0 = all round)
        float cosCut = -2.0f;     // ... and its beam: full inside acos(cosCut) - 10 deg, none past it
        bool physical = false;    // (2026-10-21) an entry plasma's light on its own hull: neither lifted at night nor adapted
    };
    std::vector<MeshLocalLight> meshLights_, meshLightsPrev_;
    float meshLightAdapt_ = 1.0f; // engineAdaptEased at the flush that made meshLightsPrev_
    int meshLightsScene_ = 0, meshLightsViewer_ = 0; // lights in the last scene / info-window view frame (harness)
    glm::vec4 viewerLightDbg_[8]{};                   // the info window's lights (xyz rel. to the subject, w I)
    uint32_t viewerLightMaskDbg_ = 0;
    int viewerArmPartsDrawn_ = 0; // a station's arm parts in the info window's 3D view (harness)
    void meshLightAdd(const glm::dvec3 &posEci, double intensitySunsM2, glm::vec3 col, double rs,
                      const glm::dvec3 *aimEci = nullptr, double beamHalfDeg = 180.0, bool physical = false);
    static double flameIntensitySunsM2(double mag100km);
    // (2026-10-21, cost) Fills frame.lightInfo / lightPos / lightCol / lightDir with last frame's mesh lights, the
    // positions relative to `originEcef` (the frame's world origin, ECEF axes): the scene pass (the camera) and the
    // info window's 3D view (the viewed object). meshLightMask: which of those lights can reach a bounding sphere
    // (centre in the same frame) with more than a hair of displayed light at `exposure` — GpuMeshInstance::trans[1].w
    // (bits), so sat_mesh.frag loops only over lights that matter to that instance.
    void fillMeshLocalLights(struct GpuMeshFrame &frame, const glm::dvec3 &originEcef) const;
    static uint32_t meshLightMask(const struct GpuMeshFrame &frame, const glm::dvec3 &centre, double radius, double exposure);
    int launchAfterStorm = 0;       // launches.after_storm: 0 stand down for good at the CME, 1 resume after 3 weeks
    // The deployment era (2026-10-20, launches.deployment_era; launches.json "deployment" / "roster_history" / site and
    // vehicle "online" dates): the constellations are BUILT UP by launches from the late 2010s to 2040 instead of
    // standing complete at any date. Each roster satellite's born / gone second (rosterLife, 2 per satellite, seconds
    // since kesslerEpoch(); INT32_MIN+1 / kNever = always) is uploaded after the Kessler roster words (sat_orbit.comp)
    // and read by the Kessler world (no collisions before a satellite exists). Off: everything always there (as before).
    bool launchDeployEra = true;
    // launches.era_benchmark_shells (2026-10-21): the 2020 V1.0 / VisorSat benchmark shells in the era's sky (off: they
    // are photometric references standing for Gen1 satellites the first fills already fly; Constellations > Benchmark).
    bool launchEraBenchmarkShells = false;
    // The share of roster satellites [i0, i1) there at t (the deployment era; 1 with it off): sorted born / gone seconds
    // per range, cached until rosterLife changes. The ambience's closed-form shell counts scale by it.
    double rosterRangePresentFrac(uint32_t i0, uint32_t i1, double t) const;
    // A mesh instance's date (GpuMeshInstance::trans[0].w, instCompAbsent): today's build-date code with the deployment
    // era on, 0 = every part (stations built module by module, 2026-10-21).
    float meshBuildCode(double tJ2000) const { return launchDeployEra ? (float)(tJ2000 / 86400.0 + kSatSinceBias) : 0.0f; }
    mutable std::unordered_map<uint64_t, std::pair<std::vector<int32_t>, std::vector<int32_t>>> rangeLifeCache_;
    mutable uint64_t rangeLifeKey_ = 0;
    std::vector<int32_t> rosterLife;
    uint64_t rosterLifeKey = 0;      // what rosterLife was computed for (0 = not yet)
    uint64_t kLifeHashKey = 0;       // ... and what the running Kessler world was built with
    bool rosterLifeUploaded = false; // the GPU holds the current rosterLife
    void launchPrewarm();            // (2026-10-21) at load: the first walk's batches, built in parallel
    void launchJoinBuildJob();       // (2026-10-21b) waits for the background batch build (before the roster changes)
    void rosterLifeEnsure();         // (re)computes rosterLife when stale (builds the launch planes if needed)
    void rosterLifeUpload(VulkanContext &ctx);
    nlohmann::json deployStatsJson(double fromT, double toT, double stepDays) const; // harness `deploy stats`
    nlohmann::json deployStateJson() const;                                        // harness `deploy state`
    struct DeployRow
    {
        std::string name;      // the cohort (program / constellation)
        double deployed = 0.0, target = 0.0;
        double perDay = 0.0;   // launches a day now (its first fills + refreshes, by arrival)
        double startT = 0.0, completeT = 0.0;
    };
    std::vector<DeployRow> deployRows(double t) const; // the Missions window's BUILD-OUT section
    // Launch-site graphics (2026-10-19, launches.pad_graphics): the pads on the ground (sat_sky.frag padGround, the
    // terrain graded flat under them, no city lights within ~3 km), their towers / mounts / tanks as meshes and their
    // lights at night. Independent of launchesEnabled (the pads are there whether or not anything flies).
    bool launchPadGraphics = true;
    static constexpr int kPadMeshSlots = 16; // two reserved chunks below the rockets' (launchInitBlock)
    // Payload stacks on their upper stage (2026-10-20): satellites not yet released and the dispenser, drawn as meshes
    // in six reserved chunks below the pads' (launchMeshJobs). Not selectable.
    static constexpr int kStackMeshSlots = 48;
    // Booster landing ships (2026-10-20, droneships): one reserved chunk below the stacks' (launchMeshJobs). Scenery,
    // not selectable (the booster on the deck is).
    static constexpr int kShipMeshSlots = 8;
    // A station arm (2026-10-21, Canadarm2: two booms + the wrist): one reserved chunk below the ships'. Not selectable.
    static constexpr int kArmMeshSlots = 8;
    // The colliding projectiles' stand-ins (2026-10-30, kesslerCollisionJobs): one reserved chunk below the arm's.
    static constexpr int kCollMeshSlots = 8;
    nlohmann::json launchShipsJson() const; // harness `launch ships`: the ships on station / heading home
    void launchShipJobs(double pixAngle, const glm::dvec3 &obsEci, std::vector<int> &jobs); // their meshes
    void launchArmJobs(double pixAngle, const glm::dvec3 &obsEci, std::vector<int> &jobs);
    // (2026-10-21) A station's arm in the info window's 3D view: its parts' types and poses (body -> the view's
    // frame, origin) from the station root group's pose there. Returns how many (<= 3).
    int viewerArmParts(int sat, double t, const glm::dmat3 &rootR, const glm::dvec3 &rootT, int *types,
                       glm::dmat3 *Rb, glm::dvec3 *org); // the station arms (Canadarm2)
    double shipSeaState(const glm::dvec3 &ecefUnit) const; // the sea state at a ship (its swell; 1 = default)
    void launchFillShipLights();            // their lights at night (kFireBuf)
    void launchFillShipGlow(GpuDustCloud *out, uint32_t &n, double toSky, double pixFull); // their lit decks
    // The next booster landing on a ship (harness `launch droneship`): the clock leadS before touchdown at 1x, the
    // observer distM from the ship (az clockwise from its bow) heightM above the sea, looking at the deck; wantDay /
    // wantNight: the Sun above 10 / below -8 degrees there; vehicle: an id filter.
    bool launchGoToShipLanding(double leadS, double distM, double azDeg, double heightM, int dayNight,
                               const std::string &vehicle, std::string &msg);
    void launchFillPadParams(GpuCloudParams &cp, const glm::vec3 &at); // the UBO's pad block (nearest kMaxPadsGpu)
    void weatherFillSeaParams(GpuCloudParams &cp, const glm::vec3 &at); // the UBO's cyclones-at-sea block (SatelliteSimWeather.cpp)
    void launchFillPadLights(); // their floodlights / beacons as point sprites (kFireBuf)
    nlohmann::json launchPadsJson() const;
    bool launchGoToPad(const std::string &site, double distM, double azDeg, double heightM, std::string &msg);
    // The next tower catch (0 a ship, 1 a booster; wantDay: the Sun above 10 deg at the pad): the clock leadS before it.
    bool launchGoToLanding(int which, double leadS, double distM, std::string &msg, bool wantDay = false);
    void launchInitBlock(bool keepPlanes = false); // keepPlanes: the roster is unchanged (a Kessler restart)          // the launch block's satOrbits entries (empty) and the launch state (reset)
    void launchUpdate(VulkanContext &ctx, VkCommandBuffer cmd); // per frame: schedule, records, uploads
    void launchFillVisuals(GpuDustCloud *out, uint32_t &n, double toSky, double pixFull); // rockets, plumes, re-entries
    SatOrbitElems launchOrbitElems(uint32_t slot) const;
    uint64_t launchSlotOwner(uint32_t slot, uint32_t &m) const; // a launch slot's owner (batch key * 2 + kind; 0 = free)
    std::string launchLabel(uint32_t slot) const;
    std::string launchStatus(uint32_t slot) const; // "<type> - raising to slot, h/target km" | "- deorbiting" | ""
    nlohmann::json launchStateJson() const;
    nlohmann::json launchListJson(double hours) const;
    nlohmann::json launchWhyJson(double hours) const;
    nlohmann::json launchRangeJson(double hours, bool tracks, const std::string &vehicle) const; // harness `launch range`
    nlohmann::json launchPadStatsJson(double hours) const; // harness `launch padstats`: same-pad pressure (deployment era)
    bool launchGoToNext(std::string &msg, bool twilight);
    // padDistM > 0 (2026-10-20): the observer on the ground that far from the pad, beside the track (side -1 / +1),
    // looking at the pad; lead = seconds before lift-off.
    bool launchGoToNextWhen(std::string &msg, int when, const std::string &vehicle = std::string(),
                            double padDistM = 0.0, double lead = 30.0, double side = 1.0);
    bool launchLook(int stage, std::string &msg);
    struct LaunchSound
    {
        uint32_t id;
        float level, km, pan; // the rocket synth's event (SatelliteSimAmbience.cpp rocketStep): the roar through the air
        int stage = 0, burn = 0;  // readouts (harness `launch state`): the stage, its burn and T+ as heard now
        float tau = 0.0f, altKm = 0.0f;
        float rumble = 0.0f;  // the far rumble's level (the stage as it burns NOW: the film's convention, no delay)
    };
    // Ignition, staging and the booster's relights as sound events (2026-11-21, issue_20261121_164722): one hit each
    // on the `impact` layer's synth, the collisions' own (launchThumps, SatelliteSimLaunches.cpp).
    struct LaunchThump
    {
        int kind = 0;      // 0 ignition, 1 staging, 2 a booster relight (boostback, entry), 3 the landing burn
        bool far = false;  // the distant boom (with the event, like a collision's) / the bang through the air (delayed)
        double tPlusS = 0.0, distKm = 0.0;
        float gain = 0.0f, bass = 0.0f, cutoffHz = 0.0f, reverb = 0.0f, attackS = 0.0f, decayS = 0.0f, pan = 0.0f,
              thumpHz = 0.0f, crack = 0.0f;
        bool sent = false;
    };
    struct LaunchThumpEvt
    {
        double tau = 0.0;
        int kind = 0;
        glm::dvec3 pos{0.0};   // ECEF, where it happens
        bool init = false, aftFar = false, aftNear = false;
    };
    std::unordered_map<uint64_t, std::vector<LaunchThumpEvt>> launchThumpEvts_;
    std::vector<LaunchThump> launchThumpLog_;   // the latest (at most 16; harness `launch state` -> thumps)
    bool launchThumpSoon_ = false;              // one arrives within 3 s (the layers are up before it)
    std::vector<LaunchThump> launchThumps(double nowP, double now, const glm::dvec3 &eyeEcef, const glm::dvec3 &camRightEcef,
                                          bool resync, bool &soon);
    std::vector<LaunchSound> launchSounds(double now, const glm::dvec3 &eye, const glm::dvec3 &camRightEcef) const;
    // The live launches that can be heard at all (lift-off within -30 s .. +1500 s of now, the pad within 3000 km):
    // the list launchSounds and launchThumps walk, refreshed once a second (L.live holds thousands of batches; the
    // lookups alone were 0.15 ms a frame for each of the two).
    const std::vector<uint64_t> &launchSoundCandidates(double now, const glm::dvec3 &eyeEcef) const;
    mutable std::vector<uint64_t> launchSoundCands_;
    mutable double launchSoundCandNow_ = -1e30;
    mutable glm::dvec3 launchSoundCandEye_{0.0};
    mutable size_t launchSoundCandLive_ = 0;
    nlohmann::json launchCheckJson() const;
    nlohmann::json launchJitterJson(int maxBatches); // harness `launch jitter`
    // Mission-operations suite (2026-10-20, harness `launch trace` / `launch formation`; tools/harness/mission_ops.py):
    // the next launch of each (vehicle, program) pair after fromT and its phases measured from the launch model.
    nlohmann::json launchTraceJson(double fromT, double days, const std::string &vehFilter, const std::string &progFilter,
                                   bool trace);
    nlohmann::json launchTraceBatchJson(uint64_t key);
    const void *launchEnsureBatch(uint64_t key); // (an LBatch*: SatelliteSimLaunches.cpp)
    nlohmann::json launchFormationJson(uint64_t key, int samples, bool before = false);
    void launchExactElems(bool on);                 // harness `launch exact on|off`
    void launchLegacyRecords(bool on);              // harness `launch legacy on|off`
    bool launchSelect(int kind, std::string &msg, int member = -1, // member >= 0: only that member of a batch
                      bool easing = false); // only a raising member easing out of its open book, above the horizon or not
    bool launchGoToNextReentry(std::string &msg, bool watch = false); // watch: mid-glow, the fireball tracked
    bool launchGoToVent(std::string &msg);
    bool launchGoToShipEntry(std::string &msg);
    bool launchShipDay_ = false; // (harness `launch ship day=1`) the next ship entry over a SUNLIT ground
    bool launchGoToStageEvent(std::string &msg, int ev, const std::string &filter = "", int minMembers = 0);
    // (2026-10-20) The next crew flight event (launch, sep, phasing, arrive, axis, hold400, hold200, hold20, dock,
    // undock, depart, deorbit, entry, chutes, splash) at a station whose name contains `station` (any if empty): the
    // clock leadS before it at 1x, its spacecraft (its rocket before the separation) selected and, follow, followed.
    bool launchGoToCrew(const std::string &station, const std::string &event, double leadS, bool follow, std::string &msg,
                        const std::string &craft = std::string());
    void buildLaunchSettingsSection(const UIInput &inp, UIRenderer &ui);
    void buildLaunchGraphicsSection(const UIInput &inp, UIRenderer &ui); // pads, exhaust sliders, flames, engine light
    void launchDestroy(VkDevice device);

    // ── Missions window (2026-10-19, SatelliteSimMissions.cpp; queries in SatelliteSimLaunches.cpp) ───────────
    // The schedule and what is flying now, outside the settings window: the next launches (Go to / Watch), the next
    // twilight ("jellyfish") and crewed launches pinned, the Sun's Fury last; ongoing crew transfers, crewed stations,
    // rockets in flight and the constellations' trains / retirees; and the LAUNCHES / THE SUN'S FURY controls.
    struct MissionLaunch
    {
        uint64_t key = 0;        // the batch (launchGoToKey)
        double tL = 0.0;         // lift-off, J2000 s
        double tA = 0.0;         // arrival (trains) / docking (crew)
        double sunElevDeg = 0.0; // the Sun at the pad at lift-off
        bool crew = false, twilight = false;
        bool cargo = false;      // a cargo ship to a station (2026-10-21)
        bool firstFill = false;  // the deployment era: a plane's first fill (its slots were empty)
        int people = 0, payload = 0;
        std::string vehicle, program, site, target, spacecraft; // target: the constellation or the station
    };
    // Lift-offs in [t0, t1] (J2000 s), sorted, at most maxN. filter: 0 all, 1 crewed, 2 twilight (the Sun 5-16 deg
    // below the pad's horizon). Builds (and keeps) the batches it needs.
    void launchUpcoming(double t0, double t1, int filter, size_t maxN, std::vector<MissionLaunch> &out);
    double launchUpcomingBudgetMs = 0.0;   // (2026-10-21) > 0: build at most ~this long, then report incomplete
    bool launchUpcomingIncomplete = false; // the last launchUpcoming ran out of its budget (out left unchanged)
    bool msNextPending = false, msPinPending = false; // the Missions rows' refresh to finish next frame
    // Jumps to leadS before the batch's lift-off at 1x. moveObserver: on the ground ~12 km beside the pad (on land
    // where one side is sea), the camera on the pad; else the time only.
    bool launchGoToKey(uint64_t key, bool moveObserver, double leadS, std::string &msg, double distM = 12000.0);
    // WATCH (2026-10-24, the user: "one button that takes them to a rocket launching"): the launch already under way —
    // afterS after lift-off at 1x, on the ground beside the pad, the rocket selected and tracked once listed.
    bool launchWatchKey(uint64_t key, double afterS, std::string &msg);
    double launchWatchLitT = -1.0; int launchWatchScanN = 0; // (harness: a twilight Watch's sunlit search)
    static constexpr double kWatchLiftoffS = 8.0;    // a launch's Watch: lift-off + this (clear of the tower)
    static constexpr double kWatchTwilightS = 300.0; // marks a twilight launch's Watch (from further back)
    static constexpr double kWatchLeadS = 5.0;       // every launch Watch lands this long before lift-off (T-5 s)
    bool launchWatchCatch(std::string &msg); // the next Starship catch, in its landing burn, the ship tracked
    float cloudCoverAtEcef(const glm::dvec3 &dirEcef) const; // the cloud map's cover there (0..1, CPU copy; a Watch's sky)
    struct MissionOngoing
    {
        int cat = 0;            // 0 crew transfer, 1 crewed station, 2 satellite launch in flight, 3 trains raising, 4 retiring
        std::string title, status;
        uint64_t key = 0;       // the batch (0, 2)
        int prog = -1;          // the program (3, 4)
        int sat = -1;           // the station's satellite (1)
        int count = 0;          // satellites (3, 4)
        double tNext = 0.0;     // what the status counts down to (J2000 s; 0 = none)
        double progress = -1.0; // 0..1 (-1 = none)
        bool drawn = false;     // the rocket is drawn this frame (selectable)
    };
    void launchOngoing(std::vector<MissionOngoing> &out); // crew transfers, rockets, trains and retirees (not stations)
    struct CrewStation
    {
        int constIdx = -1, sat = -1, prog = -1;
    };
    std::vector<CrewStation> launchCrewStations();         // the stations a crew program serves
    bool launchSelectRocketOf(uint64_t key, std::string &msg); // the batch's rocket stage (drawn or not, 2026-10-20)
    // The batch's rocket as a transient at time t from the launch model alone (the upper stage once staged, the ship on
    // its entry), whether the list has it or not. False when it no longer exists as a rocket.
    bool launchRocketTransient(uint64_t key, double t, SelTransient &out) const;
    bool launchSelectNearestOf(int prog, int kind, std::string &msg); // the nearest train member (0) / retiree (1)

    // ── Mission milestones (2026-10-20, SatelliteSimLaunches.cpp): a launch's timeline from its batch's phase times
    // (lift-off, max-Q, staging, fairing, SECO, deployment, deorbit, entry, the ship's descent and catch; the booster's
    // recovery burns read off its track), trains (release, raising, arrival), retirees (deorbit, re-entry), and for a
    // roster satellite the batch that put it there and the one that replaces it. The Info window's MISSION section,
    // the follow HUD's Prev / Next, KB_MILESTONE_NEXT / _PREV, Missions' Ongoing rows, harness `missions milestone`.
    struct MissionMilestone
    {
        double t = 0.0;     // J2000 s
        std::string label;
        uint8_t who = 0;    // kMs* bits: whose milestone
        double lead = 10.0; // a skip lands this long before it (less where milestones crowd)
    };
    // kMsStage (2026-10-20): a crewed upper stage after its spacecraft has left (the payload role is the spacecraft then)
    static constexpr uint8_t kMsPayload = 1, kMsBooster = 2, kMsTrain = 4, kMsRetiree = 8, kMsStage = 16;
    struct MissionSubject
    {
        bool ok = false;
        uint64_t key = 0;     // the batch (a roster satellite: the one that will replace it)
        uint64_t keyPrev = 0; // a roster satellite: the batch that put it there
        uint8_t role = 0;     // kMsPayload (the rocket / upper stage / ship), kMsBooster, kMsTrain, kMsRetiree
        int member = -1;      // a train member / retiree: its index in the batch
        int sat = -1;         // its roster slot
        bool roster = false;  // a roster satellite in operations
        bool followed = false;
        std::string title, what;
        std::vector<MissionMilestone> ms; // the subject's, sorted (skips walk these)
        int cur = -1;                     // the last one passed
        double t0 = 0.0, t1 = 0.0;
        std::vector<std::pair<std::string, std::string>> facts;
    };
    launchsim::LBatch *missionBatch(uint64_t key); // built if not cached (a pure function of its key)
    void missionFinish(MissionSubject &s, double now);
    void missionBatchMilestones(const launchsim::LBatch &B, std::vector<MissionMilestone> &ms) const; // every object's
    bool missionSubjectOfBatch(uint64_t key, MissionSubject &out, uint8_t role = kMsPayload);
    bool missionRosterBatches(int sat, double t, uint64_t &keyPrev, uint64_t &keyNext, int &member);
    bool missionSubjectOfIndex(int satIndex, MissionSubject &out); // a transient slot, a launch record, a roster satellite
    bool missionSubjectOfIndexRaw(int satIndex, MissionSubject &out); // ... without the facts rows
    void missionFacts(MissionSubject &s, int satIndex, double t);
    bool missionSubjectNow(MissionSubject &out);                    // Go to's object, else the selection's
    // To just before milestone `index` (>= 0), else the next (dir +1) / previous (-1) one, at 1x; the selection and Go
    // to stay on the subject's object at the new time (a stage, its booster, a train member's record, its roster slot).
    bool missionJump(const MissionSubject &s, int dir, int index, std::string &msg);
    bool missionJumpNow(int dir, std::string &msg);
    void missionAttachAt(const MissionSubject &s, double t, bool sel, bool fol);
    void missionAttachAfterJump(); // after launchUpdate: a launch record's new slot
    nlohmann::json missionSubjectJson(const MissionSubject &s) const;
    uint64_t msAttachOwner = 0;
    uint16_t msAttachM = 0;
    bool msAttachSel = false, msAttachFollow = false;
    int msAttachTries = 0, msAttachFallback = -1;
    struct MissionPanel                        // a panel's mission: refreshed 4x a second, its launches built off the frame
    {
        MissionSubject s;
        double wall = -1e300;
        int idx = -2;
        bool pending = false;                  // its launches are being built
    };
    MissionPanel infoMission_, followMission_; // the Info window's MISSION section, the follow HUD
    void missionPanelRefresh(MissionPanel &p, int satIndex);
    bool missionLaunchesReady(int satIndex, uint64_t &want);
    bool hovFollowMsPrev = false, hovFollowMsNext = false;
    void buildMissionTimeline(const UIInput &inp, UIRenderer &ui, const MissionSubject &s, float lw, int &jumpIdx,
                              int &jumpDir); // the Info window's MISSION section body (SatelliteSimUI.cpp)
    std::deque<std::string> msTimelineText_;  // its strings this frame (a deque never moves them)

    WindowChrome msChrome;
    bool hovMsClose = false, hovTimeMissions = false;
    int msTab = 0;                       // 0 upcoming, 1 ongoing, 2 the Kessler tracker, 3 reflectors, 4 mitigation lab
    // Mitigation Lab tab state (SatelliteSimMitigationLab.cpp: Starmind + Reflect Orbital speculative levers & live telemetry)
    int mitLabFocus = 0;                 // 0 = SpaceX Starmind, 1 = Reflect Orbital
    int mitLabStarmindShell = 0;         // 0 = SSO X-ring, 1 = 30 deg shells (active profile & preview target)
    int mitLabViewPreset = 0;            // fixed 3D camera angle: 0 = 3/4 Sun, 1 = Side profile, 2 = Nadir
    int mitLabDragSlider = -1;           // active slider drag id inside the Mitigation Lab tab
    int mitLabLastSat = -1;              // last auto-picked satellite index shown in the 3D preview
    int mitLabLastFocus = -1;            // detects focus/shell/mitigation switches to refresh the 3D preview
    int mitLabLastShell = -1;
    bool mitLabLastMit = false;
    UIImage mitLabViewerImg{};           // exact aspect-matched UV crop of viewerImageId (zero stretch)
    static constexpr int kMitLabLineLayers = 6;
    UILines mitLabLines[kMitLabLineLayers]{};
    std::vector<UILineSeg> mitLabSegs[kMitLabLineLayers];
    UITextBlock mitLabDiagText{};
    std::vector<UITextRun> mitLabDiagRuns;
    std::vector<UITextQuad> mitLabDiagQuads;
    UITextBlock mitLabViewText{};
    std::vector<UITextRun> mitLabViewRuns;
    std::vector<UITextQuad> mitLabViewQuads;
    std::vector<std::string> mitLabLabelStrs;
    void buildMitigationLabTab(const UIInput &inp, UIRenderer &ui);
    nlohmann::json mitigationLabJson() const;
    int msBuildOutOpen = -1;             // Ongoing's BUILD-OUT list: -1 = auto (collapsed once every cohort is complete)
    double msNextWall = -1e300, msNextSim = -1e300; // when the next-launches rows were made (wall clock, sim time)
    double msPinWall = -1e300, msPinSim = -1e300;   // ... the pinned twilight / crewed rows
    std::vector<MissionLaunch> msNext;   // the next launches
    std::vector<MissionLaunch> msCrewList; // crewed flights in the next ~400 days (the stations' next flights too)
    MissionLaunch msTwilight;
    bool msHasTwilight = false;
    std::vector<MissionOngoing> msOngoing;
    std::vector<CrewStation> msStations;
    std::string msStatus;
    std::string msStatusShown;           // msStatus as first drawn, and when (wall clock): it fades after 12 s
    double msStatusWall = 0.0;
    std::deque<std::string> msText_;     // this frame's formatted strings (Clay keeps the pointers; a deque never moves them)
    const char *msStr(const char *fmt, ...);
    void missionsRefresh(bool force);
    bool missionsGoToFury(int which, std::string &msg); // 0 the CME's arrival (dusk over Monument Valley), 1 the storm night
    bool missionsGo(const std::string &what, bool watchOnly, std::string &msg); // harness: an index, twilight, crew, fury, fury_night
    bool missionsWatch(const std::string &what, std::string &msg); // the window's Watch: the launch under way, tracked
    // An Ongoing row's object (msOngoing[row]): the rocket of a crew transfer / satellite launch, the nearest raising
    // train member, the nearest retiree. Selected by key / index whether drawn or not; go = also Go to it (2026-10-20).
    bool missionsOngoingAct(int row, bool go, std::string &msg);
    bool missionsMilestone(int row, int dir, int index, std::string &msg); // an Ongoing row's next / previous milestone
    nlohmann::json missionsStateJson();
    void buildMissionsWindow(const UIInput &inp, UIRenderer &ui);

    // ── The Sky events window (2026-10-27, SatelliteSimSkyEvents.cpp; CLAUDE.md "Sky events window") ─────────
    // Celestial events: solar and lunar eclipses, conjunctions (two planets, or a planet and the Moon), lunar
    // occultations of the bright planets. One fixed-height card per kind (the next one) and the next ~10 events of
    // every kind within two years, each with ONE Watch (the event already happening, in frame, 1x). The kinds are a
    // table (kSkyKinds): a new kind is a search + a Watch + a card text. The searches run on a worker (skScanJob),
    // one kind after another, over [base - 4 h, base + 2 y], restarted when sim time leaves [base - 1 h, base + 30 d].
    // The sky-events button on the right HUD panel, key K (KB_SKY_EVENTS), harness `ui open skyevents` / `skyevents`.
    friend struct SkyEventsFriend;           // SatelliteSimSkyEvents.cpp: the kind table and its helpers
    WindowChrome skChrome;
    bool hovSkClose = false, hovTimeSky = false;
    struct SkyScanResult
    {
        double base = 0.0;
        int kind = 0;
        std::vector<sky::Event> events;
        double ms = 0.0;
    };
    std::future<SkyScanResult> skScanJob;
    std::atomic<bool> skScanCancel{false};
    bool skScanJobStale = false;
    double skScanBase = -1e300;              // the search's start; < -1e299 = never searched
    int skScanKind = 0;                      // the next kind to search (kKindCount = done)
    double skScanMs[sky::kKindCount] = {};   // each kind's search time on the worker (state)
    int skScanRestarts = 0;
    std::vector<sky::Event> skFound[sky::kKindCount]; // every event of each kind in the range, by time
    std::vector<sky::Event> skUpcoming;      // the next events of every kind (rebuilt when a kind comes in, or 2 s)
    double skUpcomingWall = -1e300, skUpcomingSim = -1e300;
    int skPendingKind = -1, skPendingRow = -1; // a Watch pressed this frame (acted on after the layout)
    std::string skStatus, skStatusShown;
    double skStatusWall = 0.0;
    std::deque<std::string> skText_;
    const char *skStr(const char *fmt, ...);
    // The Watch's aim kept on the bodies while the player does not move the camera (the sky turns ~0.25 deg a minute):
    int skAimA = -1, skAimB = -1;           // body ids (sky::kBodyMoon / kBodySun / a planet), -1 = none
    double skAimUntil = 0.0;                // sim time it stops
    float skAimAz = 0.0f, skAimEl = 0.0f;   // what it set last frame (a difference = the player looked away)
    void skyEventsUpdate();                  // the worker: take a finished kind, start the next; restart on a jump
    void skyEventsFinish(double maxS);       // the harness: the searches run to their end
    void skyEventsRefreshUpcoming(bool force);
    void skyEventsTick();                    // buildUI, after updateTrack: the kept aim
    bool skyEventWatch(const sky::Event &e, std::string &msg); // dispatches to the kind's Watch
    const sky::Event *skyEventNext(int kind) const; // the kind's card: the next one not over (nullptr = none)
    void buildSkyEventsWindow(const UIInput &inp, UIRenderer &ui);
    nlohmann::json skyEventsJson();
    harness::Status harnessSkyEvents(harness::Active &a);
    // The kinds (one search + one Watch + the card's lines each; the table in SatelliteSimSkyEvents.cpp)
    void skySearchSolar(const sky::SearchCtx &c, std::vector<sky::Event> &out) const;
    void skySearchLunar(const sky::SearchCtx &c, std::vector<sky::Event> &out) const;
    void skySearchConjunctions(const sky::SearchCtx &c, std::vector<sky::Event> &out) const;
    void skySearchOccultations(const sky::SearchCtx &c, std::vector<sky::Event> &out) const;
    bool skyWatchSolar(const sky::Event &e, std::string &msg);
    bool skyWatchLunar(const sky::Event &e, std::string &msg);
    bool skyWatchConjunction(const sky::Event &e, std::string &msg);
    bool skyWatchOccultation(const sky::Event &e, std::string &msg);
    void skySearchMoonGlints(const sky::SearchCtx &c, std::vector<sky::Event> &out) const;
    bool skyWatchMoonGlint(const sky::Event &e, std::string &msg);
    void skySearchSupernova(const sky::SearchCtx &c, std::vector<sky::Event> &out) const;
    bool skyWatchSupernova(const sky::Event &e, std::string &msg);
    void skySearchCme(const sky::SearchCtx &c, std::vector<sky::Event> &out) const;
    bool skyWatchCme(const sky::Event &e, std::string &msg);
    void skySearchCometStorm(const sky::SearchCtx &c, std::vector<sky::Event> &out) const;
    bool skyWatchCometStorm(const sky::Event &e, std::string &msg);
    // The window's tabs and sections (2026-10-30): 0 Events, 1 Space weather. Ongoing events (under way) get Start / End
    // controls; the one-time scripted events (the Sun's Fury, the Great Comet, its meteor storm, the Betelgeuse supernova)
    // are always listed on top with their own colours (skSpecial: built once, not from the 2-year search).
    int skTab = 0;
    bool skCompact = true;                   // one detail line a card (false: both)
    sky::Event skSpecial[4];                 // by time: the comet, its storm, the Sun's Fury, the supernova
    bool skSpecialHas[4] = {};
    int skSpecialKey = -1;                   // the settings it was built for (kessler / supernova / minor comets)
    int skPendingAct = 0, skPendingActRow = -1; // 1 start, 2 end of an ongoing row (acted on after the layout)
    int skPendingSpecial = -1;               // a Watch on a special row
    std::vector<sky::Event> skOngoing;       // under way now (the specials left out)
    void skyEventsRefreshSpecial();
    // One compact event row (icon, head + status, detail lines, buttons); returns the pressed buttons (1 Start, 2 End, 4 Watch).
    struct SkRowSpec
    {
        const char *key = "SkRowBtn";   // the Watch button's id key (scripts click it as Key:idx)
        int section = 0;                // 0 special, 1 ongoing, 2 next of each kind, 3 upcoming, 4 storms: with idx, the row's element ids
        uint32_t idx = 0;
        int icon = 32;
        const Clay_Color *accent = nullptr;
        bool special = false;           // a one-time scripted event: the accent also frames the row
        const char *head = "";
        const Clay_Color *headCol = nullptr;
        const char *status = "";
        const char *d1 = "";
        const char *d2 = "";
        bool keepD2 = false;            // show d2 in the compact layout too
        int btnMask = 4;                // the buttons shown: 1 Start, 2 End, 4 Watch
        bool watchOk = true;
        const char *tip = "";
    };
    int skyEventRow(const UIInput &inp, UIRenderer &ui, const SkRowSpec &r);
    void buildSkySpaceWeatherTab(const UIInput &inp, UIRenderer &ui, float bodyW);
    // Space weather (SatelliteSimSpaceWeather.cpp): the auroral oval of both hemispheres as a CPU raster (the Kessler
    // tracker's pattern), from the same functions the renderer uses (spaceWeatherAt, auroraGpuParams, auroraOvalWeightCpu).
    bool spaceWeatherWatch(double t, std::string &msg); // the best dark place under the oval at t (a CME storm: its main phase)
    static constexpr int kSwPanel = 200, kSwW = 400, kSwH = 200;
    VkImage swImg = VK_NULL_HANDLE;
    VmaAllocation swImgMem = VK_NULL_HANDLE;
    VkImageView swView = VK_NULL_HANDLE;
    VkSampler swSampler = VK_NULL_HANDLE;
    void *swStageMapped = nullptr;
    uint32_t swUiId = 0;
    bool swUploadPending = false, swFailed = false;
    double swRasterT = -1e300, swRasterWall = -1e300;
    float swRasterMs = 0.0f;
    bool spaceWeatherEnsureImage(UIRenderer &ui);
    void spaceWeatherRaster(double t);
    void spaceWeatherRecordUpload(VkCommandBuffer cmd);
    void spaceWeatherDestroy(VkDevice device);

    // ── Lobe explorer (SatelliteSimLobeExplorer.cpp, 2026-12-01, .plans/LOBE_EXPLORER_PLAN.md) ────────────────────
    // The selected model satellite's brightness map (SatLobeMap: body frame, every direction, split by lobe) beside
    // its lobe list. Opened from the Info window's ACTIONS "Lobes" or the harness `lobex`; follows the selection.
    struct LexState;                  // (defined in SatelliteSimLobeExplorer.cpp; shared_ptr so it may stay incomplete)
    std::shared_ptr<LexState> lex_;
    WindowChrome lexChrome;
    bool hovLexClose = false;
    void lobeExplorerOpen(int sat);
    void buildLobeExplorerWindow(const UIInput &inp, UIRenderer &ui);
    void buildLobeExplorerMarks(float W, float H);
    bool lobeExplorerScene(int sat, double t, SatLobeMapScene &out, double *refMag = nullptr);
    void lobeExplorerTrail();
    glm::vec4 lobeExplorerViewerTint();             // frame.tint for the viewer render (recordModelViewer)
    void lobeExplorerAimViewer(const glm::dvec3 &dBody); // the viewer's camera looks from this body direction
    bool lobeExplorerTick();
    bool lobeExplorerReady() const;
    void lobeExplorerColour();
    bool lobeExplorerEnsureImage(UIRenderer &ui);
    void lobeExplorerRecordUpload(VkCommandBuffer cmd);
    void lobeExplorerDestroy(VkDevice device);
    int lobeExplorerHarness(const harness::Command &c, int frame, nlohmann::json &r, std::string &err);
    UIImage swEl;
    std::vector<UITextQuad> swQuads;
    std::vector<UITextRun> swRuns;
    std::deque<std::string> swRunText;
    UITextBlock swMarks;

    // ── Moon-base glints (2026-10-27, SatelliteSimMoonBases.cpp; CLAUDE.md "Moon-base glints") ──────────────────
    // The lunar south-pole bases' sun-tracking solar arrays (data/lunar_bases.json, lunar::Base) mirror the Sun to
    // the Earth near full Moon: a point source on the drawn Moon at the base's place, appended to kFireBuf (point,
    // bloom, glare). The bases are read once at init and never written after (the sky-event search reads them on a
    // worker).
    std::vector<lunar::Base> lunarBases_;
    bool moonBaseGlints = true;           // moon_bases.enabled
    float moonBaseJitter = 1.0f;          // moon_bases.tilt_jitter_scale: x the rows' tilt / azimuth errors
    float moonBaseMagLimit = 3.0f;        // moon_bases.event_mag_limit: a sky event when brighter than this
    struct MoonBaseNow                    // this frame, per base (harness `moonbase`)
    {
        bool built = false, sunUp = false, drawn = false;
        double magTop = 99.0, magSeen = 99.0, extinction = 0.0, flare = 0.0, rowsLit = 0.0;
        double obsElevDeg = 0.0, phaseDeg = 0.0, beamOffDeg = 0.0, sunElevDeg = 0.0, sunVisible = 0.0;
        glm::vec3 enu{0.0f, 0.0f, 1.0f};   // drawn, refracted (ENU)
    };
    std::vector<MoonBaseNow> moonBaseNow_;
    double moonBaseCpuMs = 0.0;            // the fill's time a frame (eased; harness moonbase -> cpu_ms)
    void moonBasesLoad();
    void moonBasesFill();                  // kesslerFillDust's finish: the glints into kFireBuf
    // The base's place on the DRAWN Moon (x "Moon size"), refracted, from the observer (ENU); false if not loaded.
    bool moonBaseDrawnEnu(int i, glm::vec3 &enu) const;
    harness::Status harnessMoonBase(harness::Active &a);
    // A selected base's glint (2026-10-28, issue 20261028_192740; SatelliteSimMoonBases.cpp): picked by a click on its
    // drawn glint, a readout panel like a star's with Track. Gives way to any other selection (buildSelectedSatPanel).
    int selectedMoonBase = -1;
    char moonBaseInfoLine[kSelInfoLines][kSelInfoLineLen] = {};
    std::vector<lunar::Window> moonBaseWin_;      // the selected base's glint windows round now (cached)
    int moonBaseWinFor = -1;
    double moonBaseWinT0 = 0.0, moonBaseWinT1 = 0.0;
    int pickMoonBaseAt(float clickX, float clickY, float screenW, float screenH) const;
    void formatSelectedMoonBaseInfo();
    // The Moon itself (2026-12-15, issue_20261215_203855; SatelliteSimMoonBases.cpp): picked by a click on its drawn disc
    // (after a base's glint, which sits on it), a readout panel like a planet's (phase, lit share, magnitude, size,
    // distance, alt / az) with Track. Gives way to any other selection (buildSelectedSatPanel).
    bool selectedMoon = false;
    char moonInfoLine[kSelInfoLines][kSelInfoLineLen] = {};
    bool moonDrawnEnu(glm::vec3 &enu) const;    // the drawn disc's centre (refracted, ENU); false below the Earth's limb
    float moonDiscPx(float screenH) const;      // the drawn disc's radius on screen (px)
    // A click on the disc (or within a few px of a small one): its distance from the disc's centre and the disc's radius.
    bool pickMoonAt(float clickX, float clickY, float screenW, float screenH, float *distPx, float *discPx) const;
    void selectMoon();                          // the Moon, every other selection cleared
    void formatSelectedMoonInfo();
    // Photo mode's "Point at selected" (SatelliteSimPhotoTargets.cpp): the selected Moon / planet / comet / star as a
    // target go-to. False (msg says why) when nothing of the kind is selected, it is below the horizon, or a run is going.
    bool photoGotoSelected(std::string &msg);
    bool photoSelectionIsBody() const;          // a Moon / planet / comet / star selection (no satellite)
    // The whole click / centre-select chain at a screen point (comet, Moon-base glint, planet, star, satellite), the one
    // used by the mouse, the select key and harness `select pick`. Returns what it selected ("" = nothing new).
    std::string pickAndSelectAt(float x, float y, float screenW, float screenH, bool satellitesOnly = false);

    // ── Meteors (2026-10-27, Meteors.h, SatelliteSimMeteors.cpp; CLAUDE.md "Meteors") ──────────────────────────────
    // The major annual showers + the sporadic background, generated as a pure function of sim time near the observer
    // (meteors::generate), drawn each frame in kesslerFillDust's finish: heads as points in kFireBuf (bloom, glare),
    // their streaks over the eye's persistence as emissive Gaussians in the dust list, fragments, persistent trains.
    bool meteorsEnabled = true;               // meteors.enabled
    float meteorRateGain = 1.0f;              // meteors.rate (x the showers' flux)
    // The two tuned defaults of 2026-10-30 (the user's settings.json): fireballs at a tenth of their 2026-10-27 rate and
    // persistent trains at 7% of their decay time (1 = the 2026-10-27 look: a -10 bolide's train drawn for ~200 s).
    float meteorFireballGain = 0.1f;          // meteors.fireball_rate (x the rate of fireballs / bolides, M <= -4)
    float meteorTrainDuration = 0.07239819f;  // meteors.train_duration (x the persistent trains' decay time)
    // Time-lapse draw past 2x (2026-10-28, issue 20261028_220640): every meteor that burned during the frame's sim-time
    // interval is drawn as its streak over that interval, its light integrated and divided by the exposure
    // min(interval, timelapse_exposure_s) (>= the eye's persistence). meteors.timelapse false = the old cut-off.
    bool meteorTimelapse = true;              // meteors.timelapse
    float meteorTimelapseExposureS = 0.1f;    // meteors.timelapse_exposure_s
    bool meteorTimelapseHeadCap = true;    // meteors.timelapse_head_cap: a time-lapse head is never brighter than the 1x head at the meteor's peak
    double meteorPrevT_ = 0.0;            // last frame's sim time (the interval)
    bool meteorLapse_ = false;            // this frame: time-lapse
    double meteorLapseDt_ = 0.0, meteorLapseE_ = 0.0, meteorDrawsEst_ = 0.0, meteorGenMs_ = 0.0, meteorRankMs_ = 0.0;
    std::vector<meteors::Meteor> meteorForced_; // harness `meteors force`
    // The generated meteors per (shower, band, time bin), kept while the eye stays within 30 km of where they were
    // generated: each frame generates only the bins that have just begun (a bin is 2 s for the faint bands).
    std::unordered_map<uint64_t, std::vector<meteors::Meteor>> meteorBinCache_;
    std::shared_ptr<const meteors::Cells> meteorCells_[meteors::kBands]; // per band, for meteorCacheEye_
    glm::dvec3 meteorCacheEye_{0.0};
    glm::dvec3 meteorPrevEye_{0.0};       // last frame's eye (ECEF): the faint bands wait while it outruns the cache
    double meteorCacheGain_[2] = {-1.0, -1.0};
    uint64_t meteorForcedCount_ = 0;
    struct MeteorNow                      // drawn this frame (harness `meteors`)
    {
        int shower = 0;
        float M = 0.0f, mag = 99.0f, flare = 0.0f, headFlare = 0.0f, head1x = 0.0f, azDeg = 0.0f, elDeg = 0.0f, age = 0.0f, dur = 0.0f, vKms = 0.0f;
        float rangeKm = 0.0f, hKm = 0.0f;
        int fragments = 0, trainSegs = 0, gauss = 0;
        bool forced = false;
    };
    std::vector<MeteorNow> meteorNow_;
    double meteorCpuMs = 0.0;             // the fill's time a frame (eased)
    int meteorDraws_ = 0, meteorGenerated_ = 0, meteorHeads_ = 0, meteorGauss_ = 0, meteorDustAt_ = 0;
    bool meteorWarpOff_ = false;          // this frame: not drawn (time warp)
    int meteorBandMax_ = 5;               // this frame: the faintest band drawn (time-lapse: as the draw budget allows)
    static constexpr double kMeteorCacheRadiusM = 30000.0; // the bin cache serves every eye within this of its eye
    void meteorsFill(GpuDustCloud *out, uint32_t &n, double toSky, double pixFull); // kesslerFillDust's finish
    float meteorSkySuppress(const glm::vec3 &enu) const; // the stars' sky dimming (night, dome, Moon) in that direction
    harness::Status harnessMeteors(harness::Active &a);
    // The Watch: a dark, clear site with the radiant well up, near the shower's peak (within [t0, t1]), at 1x.
    bool meteorWatchShower(int shower, double t0, double t1, double tPeak, std::string &msg);
    void skySearchMeteorShowers(const sky::SearchCtx &c, std::vector<sky::Event> &out) const;
    bool skyWatchMeteorShower(const sky::Event &e, std::string &msg);
    // ── Comets (2026-10-27, SatelliteSimComets.cpp + Comets.h; CLAUDE.md "Comets") ──────────────────────────────
    // The Great Comet of 2041 (a scripted sungrazer passing 560,000 km from the Earth) and minor comets hashed per year,
    // on heliocentric conics (pure functions of sim time). The head is a point in kFireBuf (point, bloom, glare); the
    // tails are 3D particle clouds (comet::buildParticles: dust grains under mu (1 - beta), ion parcels in the solar
    // wind) splatted into a half-res target (comet_splat.vert/.frag, cometsRecordSplat) and composited with the coma
    // (comet_composite.frag) after the sky, at infinity, gated against the sky's surface brightness (darksky.glsl).
    struct CometGeom
    {
        comet::State s;
        double r = 1.0, delta = 1.0, phaseDeg = 90.0, elongDeg = 90.0, mag = 99.0;
        double comaRad = 0.0, ionLenAU = 0.0, tailDeg = 0.0;
        glm::dvec3 toComet{0.0, 0.0, 1.0}; // ecliptic unit vector from the observer
    };
    struct CometNow
    {
        int idx = -1;                       // into comets_
        CometGeom g;
        double pointShare = 1.0, magPoint = 99.0, magSeen = 99.0, extMag = 0.0, flare = 0.0;
        glm::vec3 headEnu{0, 0, 1}, headEnuDrawn{0, 0, 1};
        bool below = false, drawnHead = false;
        int tailSlot = -1;
        float peakLum = 0.0f;
        std::shared_ptr<const comet::ParticleBuild> build; // this frame's particles (tailSlot >= 0)
        glm::vec3 tailAimEnu{0, 0, 1};   // the visible tail's far end (lum > ~23.7 mag/arcsec^2), for the Watch's framing
        float tailSpanDeg = 0.0f;        // ... and its angle from the head
    };
    struct CometTailCache
    {
        std::string name;
        std::shared_ptr<const comet::ParticleBuild> cur;          // the build drawn
        std::future<std::shared_ptr<const comet::ParticleBuild>> job;
        double jobT = 0.0;
        int uploadedSlot = -1;                                    // the GPU region holding cur (-1 none)
        double uploadedT = -1e300;
        bool used = false;
    };
    bool cometsEnabled = true;               // comets.enabled
    bool cometsMinor = true;                 // comets.minor: the hashed minor comets as well as the Great Comet
    bool cometTailsEnabled = true;           // comets.tails
    float cometTailGain = 1.0f;              // comets.tail_gain: x the tails' physical brightness
    float cometTailGainDisplay = 1.0f;       // comets.display_gain: x what the tail pass shows (exposure-like)
    int cometTailDebug = 0;                  // comets.tail_debug: 1 the detail field's emission time, 2 its weight (no UI)
    float cometTailDetail = 1.0f;            // comets.tail_detail: the dust tail's zoom detail (bands, striae; 0 = off)
    float cometFieldFloorPx = 0.5f;          // comets.field_floor_px: the detail field's smallest Gaussian (field-atlas px)
    std::vector<comet::Elements> comets_;    // the catalog near now
    double cometsCatalogT = -1e300;
    std::vector<CometNow> cometNow_;         // this frame
    std::vector<CometTailCache> cometTails_;
    float cometMoonBright = 0.0f, cometAtmFrac = 1.0f;
    float cometEclipseSun = 1.0f; // the Sun's light on the sky in a solar eclipse (1 = none): cometsUpdate
    double cometCpuMs = 0.0;
    uint64_t cometTailBuilds = 0;
    uint32_t cometDrawsLast = 0;
    uint32_t cometGrainN[3] = {0, 0, 0};     // grains in each GPU region (comet tail slot)
    uint64_t cometUploadBytes = 0;
    double cometLastBuildMs = 0.0;
    uint64_t cometSyncBuilds = 0;
    bool cometTailNow = false;                             // cometsWatch: this update's tail on the frame, also on a phone
    double cometTailPrevT = -1e300, cometTailPrevDt = 0.0; // the last frame's sim time and step (a jump vs warp)
    bool cometParticlesSync = false;         // comets.particles_sync: build on the frame (harness videos: exact)
    float cometSplatScale = 0.5f;            // comets.splat_scale: the splat target's size x the swapchain's
    bool cometSplatHalf_ = false;            // a phone's: a quarter of the screen, smaller quads (cometsCreateSplatTarget)
    // the splat pass: a half-res RGBA16F target the particles are added into, composited by comet_composite.frag
    VkImage cometSplatImg = VK_NULL_HANDLE;
    VmaAllocation cometSplatMem = VK_NULL_HANDLE;
    VkImageView cometSplatView = VK_NULL_HANDLE;
    VkSampler cometSplatSampler = VK_NULL_HANDLE;
    VkRenderPass cometSplatRenderPass = VK_NULL_HANDLE;
    VkFramebuffer cometSplatFramebuffer = VK_NULL_HANDLE;
    VkExtent2D cometSplatExtent{0, 0};       // level 0 of the splat atlas (the half-res screen)
    VkExtent2D cometSplatAtlas{0, 0};        // the atlas: level 0 + levels 1-5 (each half the last) to its right
    VkImage cometFieldImg = VK_NULL_HANDLE;  // the dust's (emission time, ln beta) field, light-weighted (RGBA32F)
    VmaAllocation cometFieldMem = VK_NULL_HANDLE;
    VkImage cometFieldGImg = VK_NULL_HANDLE; // its light-weighted screen gradients (the composite's LOD, RGBA16F)
    VmaAllocation cometFieldGMem = VK_NULL_HANDLE;
    VkImageView cometFieldGView = VK_NULL_HANDLE;
    VkImageView cometFieldView = VK_NULL_HANDLE;
    VkExtent2D cometFieldExtent{0, 0}, cometFieldAtlas{0, 0}; // the field atlas: half the splat atlas
    VkRenderPass cometFieldRenderPass = VK_NULL_HANDLE;
    VkFramebuffer cometFieldFramebuffer = VK_NULL_HANDLE;
    VkPipeline cometFieldPipeline = VK_NULL_HANDLE;
    VkPipelineLayout cometSplatPipeLayout = VK_NULL_HANDLE;
    VkPipeline cometSplatPipeline = VK_NULL_HANDLE;
    bool cometSplatDrawn = false;            // this frame's splat pass ran (the composite reads it)
    void cometsCreateSplatTarget(VulkanContext &ctx);
    void cometsDestroySplatTarget(VkDevice device);
    // A phone's: where a tail lies on the sky, as cones of ~5 degrees that hold its particles, and the rectangle of the screen it can light
    // (SatelliteSimPhonePicture.cpp; web/MOBILE.md, "The comets").
    struct PhoneComets
    {
        struct Cell { glm::vec3 at, v; float rad, light; }; // from the build's anchor (AU, ecliptic), AU/day; the particles' own reach (rad), their light
        std::vector<Cell> cells[3];                   // by tail slot
        bool seen[3] = {};                            // this frame's
        VkRect2D rect{};
    } phoneComets_;
    void phoneCometCells(int slot, const comet::ParticleBuild &b, const glm::dvec3 &obsHelio);
    bool phoneCometRect(VulkanContext &ctx, double t, const glm::dvec3 &obsHelio);
    void cometsRecordSplat(VkCommandBuffer cmd, VulkanContext &ctx); // recordCompute's end, outside any pass
    VkBuffer cometBuf = VK_NULL_HANDLE;
    VmaAllocation cometMem = VK_NULL_HANDLE;
    void *cometMapped = nullptr;
    VkDescriptorSetLayout cometDescLayout = VK_NULL_HANDLE;
    VkDescriptorPool cometDescPool = VK_NULL_HANDLE;
    VkDescriptorSet cometDescSet = VK_NULL_HANDLE;
    VkPipelineLayout cometPipeLayout = VK_NULL_HANDLE;
    VkPipeline cometPipeline = VK_NULL_HANDLE;
    VkPipeline cometPhotoPipeline = VK_NULL_HANDLE; // additive physical-u comet composite into RGBA32F Photo Mode targets
    int selectedCometIndex = -1;
    char cometInfoLine[kSelInfoLines][kSelInfoLineLen] = {};
    void cometGeometry(const comet::Elements &el, double t, const glm::dvec3 &obsHelio, CometGeom &g) const;
    glm::dvec3 cometObserverHelio(double t) const;
    glm::vec3 cometEnu(const glm::dvec3 &dirEcl, double t) const;
    glm::vec3 cometHeadEnu(int i) const;
    glm::vec3 cometTailEnu(int i) const;
    int cometIndexByName(const char *name) const;
    void cometsRefreshCatalog(double t, bool force);
    void cometsUpdate();                     // recordCompute, after updatePlanets
    void cometsBuildTails(double t, const glm::dvec3 &obsHelio);
    void cometsFillHeads();                  // kesslerFillDust's finish: the heads into kFireBuf
    void cometsInit(VulkanContext &ctx);
    void cometsWriteDescriptors(VulkanContext &ctx); // also after the cloud / depth targets are recreated
    void cometsRecordDraw(VkCommandBuffer cmd, VulkanContext &ctx, const PointDrawPC &pc);
    void cometsRecordPhotoDraw(VkCommandBuffer cmd, VulkanContext &ctx, VkRenderPass rp, uint32_t w, uint32_t h,
                               const glm::vec3 &camRight, const glm::vec3 &camUp, const glm::vec3 &camFwd,
                               float tanX, float tanY, bool liveReproject, bool useExtinction);
    void cometsDestroy(VkDevice device);
    int pickCometAt(float x, float y, float w, float h);
    void formatSelectedCometInfo();
    bool cometWatchAt(int idx, double t, double sunMaxDeg, bool fromOrbit, std::string &msg);
    bool cometBestWindow(const comet::Elements &el, double t0, double t1, double &tBest, double &w0, double &w1,
                         double &magBest, double &tailBest) const;
    harness::Status harnessComets(harness::Active &a);
    // ── The inertial (sidereal) camera lock (2026-10-28, SatelliteSimInertial.cpp; CLAUDE.md "Inertial camera lock") ──
    bool inertialActive = false;
    bool inertialHold = false;               // the eye held fixed in ECI too (from orbit the Earth turns beneath)
    bool inertialTickApplyNow_ = false;
    bool inertialOcculter = false;           // a coronagraph: the Sun's disc, glare and bloom hidden while locked
    // Eclipse glasses (2026-11-17, the View popup, hud.right_panel.eclipse_glasses): the Sun's disc as through a solar
    // filter (true radius, limb darkening, spots, the Moon's bite), its glare / lens flare / bloom gone, the rest of the
    // frame as without them (a display choice, not physics). Exclusive with inertialOcculter (updateRefraction).
    bool eclipseGlasses = false;
    bool eclipseGlassesPrev_ = false;
    glm::dvec3 inertialEyeEci{0.0};          // m, geocentric ECI
    glm::dvec3 inertialViewEci{0.0, 0.0, 1.0};
    glm::vec3 inertialLastObsDir{0.0f};
    float inertialLastAz = 0.0f, inertialLastEl = 0.0f;
    double inertialLastTheta = 0.0;
    glm::dvec3 inertialCamDirEcef() const;
    void inertialStart(bool hold);
    void inertialStop();
    void inertialTick();                     // recordCompute, after the time advance (and updateFollow)
    harness::Status harnessInertial(harness::Active &a);
    void skySearchComets(const sky::SearchCtx &c, std::vector<sky::Event> &out) const;
    bool skyWatchComet(const sky::Event &e, std::string &msg);

    // shared by the Watches: the moment (1x, unpaused), the place, the aim and the selection
    void skyJumpTo(double t);
    void skyPlaceAt(const glm::dvec3 &siteEcef, double t);
    glm::vec3 skyBodyEnu(int body) const;    // after updatePositions: the body's direction from the observer (ENU)
    void skyAimAt(int a, int b, float fovDeg, double until);

    // ── The Weather window (2026-10-23, SatelliteSimWeatherWindow.cpp) ──────────────────────────────────────
    // Like Missions, for the storm objects (Weather.h): Radar (a local precipitation radar centred on the observer,
    // computed on the GPU from the same field the cloud march draws: shaders/weather_radar.comp), Storms (the storms
    // near the observer and the strongest worldwide: kind, stage, age, time left, distance, lightning; Go to /
    // Watch) and Controls (the storm-object settings). The weather-cloud button on the right HUD panel, key N
    // (KB_WEATHER), harness `ui open weather` / `weather ...`. Nothing runs while it is closed.
    WindowChrome wxChrome;
    bool hovWxClose = false, hovTimeWeather = false;
    int wxTab = 1;                       // 0 radar, 1 storms (drawn first, the default), 2 controls, 3 cyclones
    int wxRangeIdx = 1;                  // the radar's radius: kWxRangesKm[idx]
    static constexpr float kWxRangesKm[3] = {50.0f, 150.0f, 400.0f};
    bool wxShowClouds = true, wxShowLabels = true, wxLoop = false;
    std::string wxStatus, wxStatusShown;
    double wxStatusWall = 0.0;
    std::deque<std::string> wxText_;     // this frame's formatted strings (Clay keeps the pointers)
    const char *wxStr(const char *fmt, ...);
    void buildWeatherWindow(const UIInput &inp, UIRenderer &ui);
    void buildWeatherRadarTab(const UIInput &inp, UIRenderer &ui, float bodyW, float bodyH);
    void buildWeatherStormsTab(const UIInput &inp, UIRenderer &ui);
    void buildWeatherControlsTab(const UIInput &inp, UIRenderer &ui);
    // The storms (rows rebuilt at most twice a second, or after a jump in sim time).
    struct WxStormRow
    {
        uint64_t id = 0;
        int kind = 0;                    // wx::StormKind (an unknown value is named generically)
        double t0 = 0.0, tEnd = 0.0;     // birth, end (J2000 s)
        double tMature = 0.0;            // the moment worth watching: the dominant tower grown, its anvil spread
        glm::dvec3 e{0.0, 0.0, 1.0};     // Earth-fixed centre now
        double distKm = 0.0, bearingDeg = 0.0;
        float strength = 0.0f;           // the strongest tower now
        int towersAlive = 0, towerCount = 0;
        int stage = 0;                   // 0 forming, 1 growing, 2 mature, 3 decaying
        float flashesPerMin = 0.0f;      // estimate: the towers' + the storm regions' flashes, as cloud_v2_lightning.comp makes them
        float flashesTowers = 0.0f, flashesRegion = 0.0f;   // its two parts
        float score = 0.0f;
        // Milestones (2026-10-23): its tornado's touchdown / lift (0 none: SatelliteSim::tornadoOf), and when a line
        // system's convective line passes over the observer where they stand now (0 none within its life).
        double tTorn0 = 0.0, tTorn1 = 0.0;
        double tPass = 0.0;
    };
    std::vector<WxStormRow> wxNear, wxWorld;  // within kWxNearKm, nearest first; the strongest worldwide
    int wxStormsAlive = 0;
    double wxRowsWall = -1e300, wxRowsSim = -1e300;
    void weatherRefreshRows(bool force);
    static void weatherStormState(const wx::Storm &st, double t, float lightningRate, float stormRate, WxStormRow &r);
    // The lightning pass's factors per storm kind (wx::StormKind; cloud_v2_lightning.comp kCv2KindRate, kCv2KindArea: keep in
    // step): x "Lightning rate: Cb towers" for a dominant tower, and the share of the storm REGIONS' candidates kept
    // round a storm of that kind (weather.md "Lightning rates").
    static float lightningKindRate(int kind);
    static float lightningKindArea(int kind);
    bool weatherStormRowCached(uint64_t id, WxStormRow &out);           // this refresh's row, else computed now
    bool wxWorldAllKinds = false;        // the worldwide list: organised storms only (off) or every cell
    uint64_t wxSelStorm = 0;             // the storm picked on the radar / in the list (highlighted)
    int wxPendingAct = 0;                // 1 Go to, 2 Watch: applied after the layout
    uint64_t wxPendingId = 0;
    bool wxRadarRanCapable = false;      // the clouds' pass ran (the radar can be dispatched)
    int wxLoopShownPos = -1;
    bool weatherStormNow(uint64_t id, double t, WxStormRow &out);       // a storm's row at time t (false: not alive)
    bool weatherGoToStorm(uint64_t id, std::string &msg, double distM = 50000.0, float aglM = -1.0f, float elDeg = 8.0f); // stand upwind of its strongest tower
    bool weatherWatchStormNow(uint64_t id, std::string &msg);          // the window's one button: the storm happening, in frame
    bool weatherWatchStorm(uint64_t id, std::string &msg);              // its mature stage at 1x, then Go to
    const char *weatherStormLine(const WxStormRow &r);                  // a phone's page of storms (phonePageWeather): a line, and its Watch
    bool phoneWatchStorm(uint64_t id, std::string &msg);
    bool weatherWatchTornado(uint64_t id, std::string &msg);            // a minute before its touchdown, 6 km on its inflow side
    bool weatherWatchPassage(uint64_t id, std::string &msg);            // 20 min before its line reaches you, looking at it
    void weatherStormMilestones(WxStormRow &r);                         // tTorn0/1, tPass for a row
    double weatherLinePassage(const wx::Storm &st, double from) const;  // when its line passes over the observer (0 none)
    glm::dvec3 weatherMapToEarth(const glm::dvec3 &mapDir, double t) const;
    nlohmann::json weatherWindowJson();                                 // harness `weather state`
    // The radar: GPU pass (set 0 = the cloud march's, set 1 = the output), read back the next frame.
    static constexpr int kWxN = 256;     // cells a side
    VkPipeline wxRadarPipe = VK_NULL_HANDLE;
    VkPipelineLayout wxRadarPipeLayout = VK_NULL_HANDLE;
    VkDescriptorSetLayout wxRadarSetLayout = VK_NULL_HANDLE;
    VkDescriptorPool wxRadarPool = VK_NULL_HANDLE;
    VkDescriptorSet wxRadarSet = VK_NULL_HANDLE;
    VkBuffer wxRadarBuf = VK_NULL_HANDLE;
    VmaAllocation wxRadarMem = VK_NULL_HANDLE;
    void *wxRadarMapped = nullptr;
    VkQueryPool wxRadarQuery = VK_NULL_HANDLE;
    bool wxRadarFailed = false;
    bool wxRadarWanted = false;          // buildUI asks, recordCompute dispatches
    bool wxRadarInFlight = false;
    uint64_t wxRadarFrame = 0;           // the frame index that dispatched it        // dispatched last frame: read back now
    double wxRadarDispWall = -1e300;     // when the last one was dispatched (wall)
    double wxRadarDispSim = -1e300;      // ... at this sim time
    glm::dvec3 wxRadarDispObs{0.0};      // ... centred here
    float wxRadarDispCellM = 0.0f;
    float wxRadarGpuMs = 0.0f, wxRadarCpuMs = 0.0f;
    int wxRadarDispatches = 0;
    void weatherRadarEnsure(VulkanContext &ctx);
    void weatherRadarRecord(VkCommandBuffer cmd);                       // recordCompute, after the clouds' pass
    void weatherRadarDestroy(VkDevice device);
    // The last frame read back (what is shown), and the loop's history (rain only).
    struct WxRadarFrame
    {
        std::vector<float> rain, cover, ground, core;
        double simT = 0.0;
        glm::dvec3 obs{0.0, 0.0, 1.0};
        float cellM = 0.0f;
        bool valid = false;
    };
    WxRadarFrame wxShown;
    std::deque<WxRadarFrame> wxLoopFrames;
    int wxLoopPos = -1;                  // the loop frame shown (-1 = the latest)
    double wxLoopWall = 0.0;
    void weatherRadarReadback();
    void weatherRadarRaster(const WxRadarFrame &f);
    // A radar dispatch for the program itself (2026-10-24): 50-km radius, read back into wxProbeFrame (not shown). The
    // tornado views use it to stand where the renderer's own rain is not (a CPU estimate from towers and shields stood
    // in full rain: the map's rain and the envelope's decks are only on the GPU).
    bool wxRadarProbe = false, wxRadarDispProbe = false;
    int wxRadarProbeRange = 0;
    WxRadarFrame wxProbeFrame;
    struct WxTornFix
    {
        int stage = 0;          // 0 idle, 1 waiting for the weather cube, 2 probe asked, 3 probe dispatched
        int frames = 0;
        glm::dvec3 te{0, 0, 1}, up{0, 0, 1};
        bool close = false;
        float aglM = 60.0f, elDeg = 10.0f;
        double d0 = 4500.0, dStep = 2000.0;   // the candidate rings' first distance and spacing (m)
        double losMax = 0.8;                  // the line of sight's share scored for rain (the subject's own core left out)
        int rangeIdx = 0;                     // the probe's radius: kWxRangesKm[rangeIdx]
        const char *what = "tornado";
        double before = -1.0, after = -1.0, distKm = 0.0;   // (harness: rain at the first and the chosen spot)
    } wxTornFix;
    glm::dvec3 wxStormLastTE{0, 0, 1}, wxStormLastUp{0, 0, 1};   // weatherGoToStorm's target and the side it stood on
    void weatherTornadoFixTick();
    float weatherProbeRainAt(const glm::dvec3 &e) const;
    float weatherShownRainAt(const glm::dvec3 &e) const;   // the same on the radar shown (wxShown): harness `lightning map`
    float weatherFrameRainAt(const WxRadarFrame &f, const glm::dvec3 &e) const;
    // The image (a CPU raster uploaded in recordCompute, as the Kessler tracker's globe).
    VkImage wxImg = VK_NULL_HANDLE;
    VmaAllocation wxImgMem = VK_NULL_HANDLE;
    VkImageView wxImgView = VK_NULL_HANDLE;
    VkSampler wxImgSampler = VK_NULL_HANDLE;
    VkBuffer wxStage = VK_NULL_HANDLE;
    VmaAllocation wxStageMem = VK_NULL_HANDLE;
    void *wxStageMapped = nullptr;
    uint32_t wxUiId = 0;
    bool wxUploadPending = false, wxImageFailed = false;
    bool weatherRadarEnsureImage(UIRenderer &ui);
    void weatherRadarRecordUpload(VkCommandBuffer cmd);
    UIImage wxImgEl;
    std::vector<UITextQuad> wxQuads;
    std::vector<UITextRun> wxRuns;
    std::deque<std::string> wxRunText;
    UITextBlock wxMarks;
    struct WxRadarStats
    {
        float maxRain = 0.0f, maxDbz = 0.0f, rainShare = 0.0f, coreShare = 0.0f;
        int raining = 0, snowing = 0, stormsOnMap = 0, tornadoesOnMap = 0;
        float centreRain = 0.0f, eyeTempC = 0.0f;
    } wxStats;
    int wxHoverStorm = -1;               // the storm marker under the pointer (index into wxMapStorms)
    struct WxMapStorm { float x, y; uint64_t id; int kind; int rank; float strength; };
    std::vector<WxMapStorm> wxMapStorms;
    // The tornadoes marked on the radar (2026-11-08): each funnel's Earth-fixed place and its storm (harness `weather radar`).
    struct WxTornadoMark { glm::dvec3 earth; uint64_t id; };
    std::vector<WxTornadoMark> wxTornadoMarks;
    // ── Named storms (2026-10-23, SatelliteSimWeatherCyclones.cpp): the tropical cyclones (wx::Cyclone) ────────────
    // Copies (the catalog's seasons can be rebuilt under a pointer): the active ones, the selected basin's season (this
    // year and the next, within ~200 days of now), the next genesis in every basin. Rebuilt every 2 s or after a jump.
    std::vector<wx::Cyclone> wxCycActive, wxCycSeason, wxCycNext;
    std::vector<wx::Cyclone> wxCycFeatured;   // the Storms tab's featured hurricane slot's copies (its Go to)
    int wxCycBasin = -1;                 // the season list's basin (-1: the strongest active one's, else North Atlantic)
    uint64_t wxSelCyclone = 0;           // the cyclone shown with its milestones (and drawn highlighted)
    bool wxCycZoom = true;               // the map: the selected cyclone's region (true) or the tropics
    double wxCycWall = -1e300, wxCycSim = -1e300;
    uint64_t wxCycEnvKey = 0;
    void weatherRefreshCyclones(bool force);
    const wx::Cyclone *weatherCycloneById(uint64_t id) const;           // from the copies above
    struct WxMilestone { double t; std::string label; int kind; };       // kind: 0 genesis .. 7 dissipation, 6 landfall
    void weatherCycloneMilestones(const wx::Cyclone &c, std::vector<WxMilestone> &out) const;
    // Go to a cyclone now: 0 near (60 km behind its motion, 1.5 km up, as `storms go cyclone=`), 1 from orbit over the
    // eye, 2 in the eye, 3 its (next, else first) landfall point; Watch: its peak (genesis while upcoming) from orbit;
    // a milestone: the clock there at 1x, the camera on the storm (a landfall from the coast, 2 h before).
    bool weatherGoToCyclone(uint64_t id, int mode, std::string &msg);
    bool weatherWatchCyclone(uint64_t id, std::string &msg);
    bool weatherCycloneMilestone(uint64_t id, int index, std::string &msg);
    void buildWeatherCyclonesTab(const UIInput &inp, UIRenderer &ui, float bodyW);
    nlohmann::json weatherCyclonesJson();
    int wxCycPendingAct = 0, wxCycPendingArg = 0;   // 1 go (arg = mode), 2 watch, 3 milestone (arg = index)
    uint64_t wxCycPendingId = 0;
    // The track map: an equirect land / sea raster (re-made only when its box changes), the tracks as overlay quads.
    static constexpr int kWxMapW = 512, kWxMapH = 256;
    double wxMapBox[4] = {-180.0, -60.0, 180.0, 60.0};   // lon0, lat0, lon1, lat1 shown
    double wxMapRastered[4] = {0, 0, 0, 0};
    VkImage wxMapImg = VK_NULL_HANDLE;
    VmaAllocation wxMapImgMem = VK_NULL_HANDLE;
    VkImageView wxMapView = VK_NULL_HANDLE;
    VkSampler wxMapSampler = VK_NULL_HANDLE;
    VkBuffer wxMapStage = VK_NULL_HANDLE;
    VmaAllocation wxMapStageMem = VK_NULL_HANDLE;
    void *wxMapStageMapped = nullptr;
    uint32_t wxMapUiId = 0;
    bool wxMapUploadPending = false, wxMapFailed = false;
    float wxMapCpuMs = 0.0f;
    bool weatherMapEnsureImage(UIRenderer &ui);
    void weatherMapRaster();
    UIImage wxMapEl;
    std::vector<UITextQuad> wxMapQuads;
    std::vector<UITextRun> wxMapRuns;
    std::deque<std::string> wxMapRunText;
    UITextBlock wxMapMarks;
    struct WxMapCyc { float x, y; uint64_t id; };
    std::vector<WxMapCyc> wxMapCycs;
    int wxMapHover = -1;
    static const VkDeviceSize kStageBytes; // 16 MB; 4 on a phone
    uint32_t kPoolCap = phone::active() ? 64 : 16384; // records the GPU buffers hold (a phone: none ever comes)
    // Satellite indices: [0, activeSatCount) the roster, then kLaunchCap launch records (trains raising, retirees
    // deorbiting: SatelliteSimLaunches.cpp), then the Kessler pool from poolIdx0(). kesslerBuf's words: the roster's
    // dead / end seconds, the launch records from kLaunchWord0, the pool from kPoolWord0 (sat_orbit.comp LAUNCH_CAP).
    static constexpr uint32_t kLaunchCap = 131072;
    uint32_t poolIdx0() const { return activeSatCount + kLaunchCap; }
    uint32_t launchSlotsShared() const;
    uint32_t launchGpuTop_ = kLaunchCap;  // of those, the ones below which every record that is sent stands (launchUpdate)
    // Behind the visible list a phone has the lit ones once more (phoneLit).
    static constexpr uint32_t kLitRoom = 262144;
    uint32_t visibleRecords() const; // satVisibleBuf's: visibleCapacity() and that
    uint32_t visibleCapacity() const { return std::max<uint32_t>(activeSatCount, 1u) + kLaunchCap + kPoolCap + kCitySpriteMax; }
    uint32_t kLaunchWord0 = 0;            // first launch-record word
    uint32_t kesslerBufGen = 0;           // bumped whenever kesslerBuf is (re)created (the launch records are re-sent)
    uint32_t kPoolWord0 = 0;              // first pool word (after the roster's dead / end seconds)
    uint32_t kPoolGpu = 0;                // records uploaded (drawn)
    std::array<int32_t, 2> kPoolSpan_{INT32_MAX, INT32_MIN}; // no record sent so far lives before [0] or from [1] on (scenario s)
    std::vector<uint32_t> kDirtyRoster;   // roster satellites whose two words to upload
    std::vector<uint32_t> kDirtyPool;     // uploaded records whose death changed
    size_t kDirtyPoolHead = 0;            // (2026-10-21c) the next of kDirtyPool to upload (arrival order)
    size_t kDirtyRosterSorted = 0;        // the sorted prefix of kDirtyRoster
    bool kRosterFullUpload = false;
    bool kRestartPending = false;
    bool kInitDone = false;               // kesslerInit has run (settings loaded before it apply directly)         // a kessler.* setting changed after launch: re-simulate next frame
    double kesslerEpoch() const;          // the scenario epoch (the CME's arrival), J2000 s
    void kesslerInit(VulkanContext &ctx); // after the roster's buffers exist: storm, world, cache, worker
    void kesslerShutdown();               // stop the worker, write the cache
    double kesslerSaveCacheNow(const std::string &copyTo, std::string &where); // harness `kessler savecache`
    nlohmann::json kesslerMemJson(); // harness `kessler mem` (2026-10-28): bytes by structure + the process's figures
    void launchMemReport(std::vector<std::pair<std::string, double>> &out) const; // its part for the launches
    // syncUntil > 0: when the world starts within two steps of it (a breakup before the CME starts the world at its own
    // step), that step is computed before this returns (its debris is up the same frame).
    void kesslerRestart(VulkanContext &ctx, const std::vector<kessler::Event> &userEvents, double keepEngineBefore,
                        double syncUntil = -1.0, bool async = false);
    double kWorldStart = 0.0; // where the running world starts (the CME, or a step before it: a pre-CME breakup)
    // A player breakup without replaying the history (2026-10-19): the world rewinds to its last checkpoint at or
    // before the breakup (World::rollback), re-runs the breakup's step here, and the mirror is rewound to match.
    bool kesslerBreakupInPlace(const kessler::Event &ev);
    void kesslerMirrorRewind(double tCheckpoint);
    double kLastBreakupMs = 0.0; // how long the last player breakup took on the main thread (harness state)
    bool kLastBreakupFast = false;
    bool kForceRebuildOnce = false; // harness `kessler breakup ... rebuild=1`: the old full replay (for comparison)
    void kesslerSyncProcess(int32_t nowSec, double tNow, double budgetMs); // works through the queue of the worker's output
    std::chrono::steady_clock::time_point kHistPruneWall{}; // the last history prune (wall time; kesslerSync)
    double kHistPruneFrontier = 0.0; // the mirrored frontier when the last prune pass started (2026-10-28)
    size_t kPruneBucket = SIZE_MAX; // the prune pass's next kPoolHist bucket (SIZE_MAX: none running; 2026-10-21)
    double kSyncBudgetMs = 3.0; // its wall-time budget a frame (2026-10-20, the hitches at a fast warp)
    double kSyncBudgetHeldMs = 12.0; // ... while time is held at the frontier (the player is waiting; 2026-10-28)
    void kesslerSync(VulkanContext &ctx);  // per frame: take the worker's new events / records / deaths
    void kesslerWant(double tJ2000);       // ask the (lazy) worker to simulate at least this far
    double kWantFloor = 0.0;               // the furthest explicit kesslerWant (harness waits); the warp's target may drop
    void kesslerRecordUploads(VkCommandBuffer cmd); // per frame: copy them to the GPU
    void kesslerEnsureCapacity(VulkanContext &ctx, size_t records, bool inFrame = false);
    // (2026-10-21) A pool grown during a frame: the old buffers to copy from (kesslerRecordUploads) and, with the visible
    // list's, to destroy once that frame has finished (kesslerRetireTick, called after the next fence wait).
    struct KGrowCopy
    {
        VkBuffer oldK = VK_NULL_HANDLE, oldB = VK_NULL_HANDLE;
        VkDeviceSize bytesK = 0, bytesB = 0;
    } kGrowCopy;
    struct KRetired
    {
        VkBuffer buf;
        VmaAllocation mem;
        uint64_t frame;
    };
    std::vector<KRetired> kRetired;
    std::thread kRetireThread; // (2026-10-21c) frees the retired buffers off the main thread
    uint64_t kRetireFrame = 0;
    void kesslerRetireTick(VkDevice device, bool all = false);
    // (2026-10-21) The next growth's buffers, allocated on a worker thread once the pool passes 40% of its capacity:
    // allocating ~0.5 GB of device memory in the frame took ~10 ms.
    struct KPrealloc
    {
        uint32_t cap = 0, poolWord0 = 0;
        double ms = 0.0; // how long the allocation took (logged)
        VkBuffer vis = VK_NULL_HANDLE, idx = VK_NULL_HANDLE, k = VK_NULL_HANDLE, b = VK_NULL_HANDLE;
        VmaAllocation visM = VK_NULL_HANDLE, idxM = VK_NULL_HANDLE, kM = VK_NULL_HANDLE, bM = VK_NULL_HANDLE;
    };
    std::future<KPrealloc> kPreFut;
    uint32_t kPreCap = 0; // the capacity the allocation in flight is for
    uint64_t kGrowHolds = 0; // frames whose sync stopped at the GPU pool's capacity waiting for the allocation
    void kesslerPreallocTick(VulkanContext &ctx, bool force = false);
    void kesslerGrowDescriptors(VulkanContext &ctx);
    bool kesslerGrowReady(uint32_t slot);
    void kesslerPreallocDrop(VkDevice device, bool retire);
    void kesslerUploadAllSync(VulkanContext &ctx); // after (re)allocating: roster ends now, records progressively
    bool kesslerUserEvent(uint8_t kind, uint32_t satA, uint32_t satB, std::string *why);
    std::vector<kessler::Event> kUserEvents; // breakups the player (or a script) caused
    uint32_t kesslerRefOfSat(uint32_t sat) const; // satellite index -> world reference (or kNoRef)
    nlohmann::json kesslerStateJson() const; // exact, now (walks everything: the harness's state)
    nlohmann::json kesslerStateJsonImpl(bool full) const;
    // Live counts at one second: dead / gone satellites, live pieces, events by kind.
    struct KCounts
    {
        size_t dead = 0, frag = 0, fragReal = 0, rosterGone = 0, kills = 0, bumps = 0, col = 0, cat = 0, user = 0;
        size_t byClass[3] = {0, 0, 0};
        double smallMade = 0.0;
        // The Kessler tracker's (2026-10-21): re-entered roster satellites, explosions / ASAT strikes, working
        // satellites, the objects by altitude x inclination (50-km shells from 150 km, 5-deg bands folded to
        // 0-90), the collisions per day since the CME and the latest significant breakups (event indices).
        static constexpr int kAlt = 40, kInc = 18;
        size_t reentered = 0, explosions = 0, working = 0;
        float deb[kAlt * kInc] = {};
        float work[kAlt * kInc] = {};
        std::vector<uint32_t> colDay, catDay;
        uint32_t recent[8] = {};
        double recentT[8] = {};
        int nRecent = 0;
    };
    struct KCountsWalk
    {
        KCounts acc;
        int32_t sec = 0;
        double t = 0.0;
        size_t pool = 0, roster = 0, ev = 0;
        bool active = false;
    };
    // Walks up to `budget` pool records, roster entries and events (x4) from the cursors; true when all are done.
    bool kesslerCountsWalk(KCountsWalk &w, size_t budget) const;
    nlohmann::json kesslerCountsJson(const KCounts &c) const;
    // For the settings tab, which reads it every frame: the cheap fields at most 4 times a second, the counts from a
    // walk spread over frames (kesslerCountsTick, ~150k records a frame while the tab reads it). A full walk of 5M
    // pieces, the roster and ~10M events took 50-180 ms on the main thread, four times a second: the late-cascade
    // stutter (issue 20261016_155342).
    const nlohmann::json &kesslerStateCached() const;
    void kesslerCountsTick();
    mutable nlohmann::json kStateCache;
    mutable double kStateCacheWall = -1.0;
    mutable double kCountsWantedWall = -1.0;
    KCountsWalk kCountsWalkState;
    KCounts kCountsLive;
    bool kCountsLiveValid = false;
    uint64_t kCountsLiveGen = 0; // bumped at every published walk (the tracker's tables follow it)
    mutable std::vector<int8_t> kTypeClass; // satellite type -> debris kit class (0 S, 1 M, 2 L) or -1
    std::string kesslerStatusLine() const; // the HUD line while the frontier holds time back
    // A satellite's display name: "<constellation> #<n>"; a dead one "... #<n> (dead)" (its roster number),
    // a fragment "Debris <event>.<k>".
    std::string satLabel(int idx) const;
    // A roster satellite's fate at time t (Kessler's event log, as mirrored): 0 working (or no scenario), 1 dead
    // (tumbling), 2 destroyed (broken up), 3 re-entered; *whenT = the J2000 second it happened (2026-10-20).
    int rosterFateAt(uint32_t idx, double t, double *whenT = nullptr) const;
    static const char *rosterFateName(int fate); // "working" / "dead" / "destroyed" / "re-entered"
    void kesslerDropGoneSelection(); // a selected roster satellite that is gone now (destroyed, re-entered) is dropped
    void buildKesslerBanner(UIRenderer &ui);
    void buildKesslerSettingsSection(const UIInput &inp, UIRenderer &ui);
    void buildKesslerGraphicsSection(const UIInput &inp, UIRenderer &ui); // dust, fireball colours, small re-entries
    void kesslerBreakupFromUi(int sat, uint8_t kind);

    // ── Kessler tracker (2026-10-21, issue 20261021_175638; SatelliteSimKesslerTracker.cpp) ───────────────────────
    // The Missions window's "Kessler" tab (it replaced "Controls", whose settings moved to Settings > Launches &
    // debris): big counts, a small globe seen from the equator with the debris shells drawn round it as a polar plot
    // (radius = altitude, angle = latitude: the limb of an equatorial view IS a meridian), coloured by the chance a
    // year that a 10 m^2 satellite there is hit, markers for the latest breakups (click a row to watch one), and the
    // collisions per day. Everything comes from the counts walk (kesslerCountsWalk, spread over frames while the tab
    // reads kesslerStateCached): nothing walks the event log or the pool per frame. The globe is a CPU raster (256^2,
    // only when something changed: the counts, a drag, the Sun moving ~1 deg) uploaded in recordCompute.
    static constexpr int kTrN = 256;      // the globe image (texels a side)
    static constexpr int kTrRecent = 8;   // breakups listed / marked
    void buildKesslerTrackerTab(const UIInput &inp, UIRenderer &ui, float bodyW);
    bool kesslerTrackerEnsureImage(UIRenderer &ui);
    void kesslerTrackerRenderGlobe();
    void kesslerTrackerRecordUpload(VkCommandBuffer cmd);
    void kesslerTrackerDestroy(VkDevice device);
    void kesslerTrackerTables(); // the density tables from the last complete counts walk (kCountsLive)
    bool kesslerWatchEvent(uint32_t ev, std::string &msg); // just after it (1.5 s), 80 km beside it, a piece tracked
    int64_t kWatchPieceEv = -1;       // a Watch: select + track a record of this breakup once mirrored
    double kWatchPieceUntil = 0.0;
    uint32_t kWatchPieceScan = 0;     // (the pool scanned in pieces, a frame each)
    double kWatchPieceOffKm = -1.0;   // (harness: the piece's distance from the breakup's recorded place)
    void kesslerWatchPieceTick();
    std::string kesslerEventTitle(const kessler::Event &e) const;
    nlohmann::json kesslerTrackerJson(); // harness `missions state` -> tracker
    VkImage trImg = VK_NULL_HANDLE;
    VmaAllocation trMem = VK_NULL_HANDLE;
    VkImageView trView = VK_NULL_HANDLE;
    VkSampler trSampler = VK_NULL_HANDLE;
    VkBuffer trStage = VK_NULL_HANDLE;
    VmaAllocation trStageMem = VK_NULL_HANDLE;
    void *trStageMapped = nullptr;
    uint32_t trUiId = 0;
    bool trUploadPending = false;
    bool trImageFailed = false;
    UIImage trImgEl;
    std::vector<UITextQuad> trQuads;
    std::vector<UITextRun> trRuns;
    std::deque<std::string> trRunText;
    UITextBlock trMarks;
    double trViewLonDeg = 1e9;       // the globe's central meridian (1e9: the observer's on first show)
    double trRenderedLon = 1e9, trRenderedSunLon = 1e9, trRenderWall = -1.0;
    uint64_t trRenderedGen = ~0ull, trTablesGen = ~0ull;
    bool trDrag = false;
    float trDragX = 0.0f;
    float trGlobePx = 0.0f;          // the globe element's size on screen (last frame)
    int trHoverMarker = -1, trSelEvent = -1;
    // Density tables (alt x lat band): objects per km^3, debris (pieces + dead) and working satellites.
    static constexpr int kTrLat = 36;
    std::vector<float> trDebDen, trWorkDen;
    float trWorstChance = 0.0f, trWorstAltKm = 0.0f, trWorstLatDeg = 0.0f;
    struct TrMarker
    {
        float x = 0.0f, y = 0.0f; // in the globe's image (0..1)
        bool front = true;
        uint32_t ev = 0;
        int rank = 0; // 1 = the latest
    };
    std::vector<TrMarker> trMarkers;
    std::vector<float> trPlotX, trPlotY, trPlotY2;
    std::vector<double> trRawDay_;
    std::vector<float> trRawAll_, trRawCat_;
    PlotViewState trPlotState_;
    UIPlotSeries trSeries[2];
    UIPlot trPlot;
    uint32_t trPlotPeak = 0;
    int trPlotPeakDay = 0, trPlotBin = 1;

public:
    // ── Explode (2026-10-19): the one call the UI makes to break a satellite up ─────────────────────────
    // Any roster satellite or debris piece, at ANY sim time: before the CME too (the Kessler scenario then starts at that
    // moment, and is switched on if it was off). Before the CME working satellites dodge everything, so only what the
    // player broke (and its dead neighbours) collides; the configured avoidance applies from the CME on. It is an event
    // in the log at the current sim time: playing back before it undoes it. Computed in place (the debris is up the
    // same frame) and time keeps running. Not for rockets, raising trains or retiring satellites (launch objects).
    // `reason` says why not, or what happened ("Explosion: <name>").
    enum class BreakupKind
    {
        Explosion,
        Asat
    };
    struct ExplodeResult
    {
        bool ok = false;
        std::string reason;
    };
    ExplodeResult explodeSatellite(int satIndex, BreakupKind kind);
    // The deployment era's roster table (born / gone seconds since the Kessler epoch, 2 per satellite; may be empty).
    const std::vector<int32_t> &rosterLifeTable() const { return rosterLife; }
    // Types from index firstSetType() on belong to roster sets (the Kessler world's hash skips the unused ones).
    size_t firstSetType() const { return firstSetType_; }
    const std::string &activeRosterSet() const { return activeSet_; }

private:
    char kBannerBuf[160] = {};
    char kUiMsg[200] = {};
    VkDescriptorSetLayout satRebakeDescLayout = VK_NULL_HANDLE;
    VkDescriptorPool satRebakeDescPool = VK_NULL_HANDLE;
    VkDescriptorSet satRebakeDescSet = VK_NULL_HANDLE;
    VkPipelineLayout satRebakePipeLayout = VK_NULL_HANDLE;
    VkPipeline satRebakePipeline = VK_NULL_HANDLE;
    // mirrorNormalsBuf (persistent mirror lock/slew state) and reflectorTargetsBuf (the per-frame
    // CPU-compacted night-side ECI buffer) were removed 2026-08-06 — see CLAUDE.md's
    // TargetedReflector section. sat_orbit.comp now derives everything it needs (live AND
    // window-eval target positions) directly from reflectorTargetsECEFBuf below plus
    // SatOrbitPC::gmstNow, with no per-frame CPU rotation/compaction step and no persisted GPU
    // state — target selection and mirror orientation are both pure functions of sim time.
    //
    // C12 follow-up #33: reflectorTargetsECEF[]/reflectorTargetsRadiusM[] never change after
    // target generation, so this is uploaded ONCE (right after initConstellation() in init(), see
    // that call site) rather than refreshed per frame. xyz = unit ECEF direction, w = ground
    // radius incl. terrain elevation. Read by sat_orbit.comp (TargetedReflector target search).
    // beam_cloud_block.comp, the buffer's other former reader, was retired 2026-08-09 —
    // beam_self_march.comp doesn't need it (reconstructs ECEF from ReflectBeamsBuf's own ENU
    // offsets instead — see that shader's header).
    VkBuffer reflectorTargetsECEFBuf = VK_NULL_HANDLE; // host-visible+coherent, written once
    VmaAllocation reflectorTargetsECEFMem = VK_NULL_HANDLE;
    void *reflectorTargetsECEFMapped = nullptr;
    // beamCloudBlockBuf (per-TARGET cloud occlusion result, beam_cloud_block.comp's own output)
    // retired 2026-08-09 — beam_self_march.comp now writes blockAltM/blockOpacity directly into
    // each beam's own ReflectBeamsBuf entry (per BEAM, not per target), no intermediate buffer.
    // Reflect-Orbital ground beams (host-visible+coherent; written by sat_orbit.comp, indexed
    // by target identity + atomicMax, zeroed every frame via vkCmdFillBuffer — same pattern as
    // glowBuf, including CPU readback of the previous frame's contents for a diagnostic). Read by
    // cloud_march.comp (debug pointing rays only, as of C12 follow-up #44) and sat_sky.frag
    // (ground-spot direct lighting). See GpuReflectBeams.
    VkBuffer reflectBeamsBuf = VK_NULL_HANDLE;
    VmaAllocation reflectBeamsMem = VK_NULL_HANDLE;
    void *reflectBeamsMapped = nullptr;
    // beamCloudLightBuf — host-visible+coherent, written by the CPU each frame in recordCompute()
    // (a small capped list of individual real-beam light sources, no per-target aggregation — see
    // GpuBeamCloudLights' own comment for the 2026-08-09 design history), read by
    // cloud_march.comp's cloudMarchCS as a real per-sample directional light source.
    VkBuffer beamCloudLightBuf = VK_NULL_HANDLE;
    VmaAllocation beamCloudLightMem = VK_NULL_HANDLE;
    void *beamCloudLightMapped = nullptr;
    // Ground-beam compaction (perf follow-up) — host-visible+coherent, written by the CPU each
    // frame from reflectBeamsBuf's readback (same loop lastActiveBeamCount/beamProximityGlow use).
    VkBuffer groundBeamsBuf = VK_NULL_HANDLE;
    VmaAllocation groundBeamsMem = VK_NULL_HANDLE;
    void *groundBeamsMapped = nullptr;
    // Diagnostic readback (C12): how many of the 16 sectors currently hold an active beam, and
    // the straight-line distance (meters) from the observer to the nearest one's ground target —
    // one-frame-stale, same idiom as peakMagnitude. -1 = no active beams this/last frame.
    int lastActiveBeamCount = 0;
    // How many of those survived the observer-range cull into the compacted ground-spot list
    // (kMaxGroundBeams cap). Logged in perf snapshots alongside lastActiveBeamCount because the two
    // drive different shaders: lastActiveBeamCount bounds cloud_march.comp's per-pixel pointing-ray
    // loop, this one bounds sat_sky.frag's per-ground-pixel spot loop, and at a site like Anchorage
    // (itself a reflector target, few neighbouring targets) they diverge sharply.
    int lastGroundBeamCount = 0;
    float lastNearestBeamDistM = -1.0f;
    // 2026-08-09 debug instrumentation (BEAM_CLOUD_PLAN.md): raw min/max/avg blockOpacity across
    // every active beam this frame, computed straight from reflectBeamsBuf's readback with no
    // per-target aggregation/argmax in the way — see the Beams settings tab. If Max stays ~0.00
    // regardless of visible cloud cover, beam_self_march.comp's own march isn't finding cloud
    // (a shell/geometry/binding bug upstream of every consumer). If Max is meaningfully >0 but
    // rendering still looks unaffected, the bug is downstream in a consumer instead.
    float dbgBeamOpacityMin = 0.0f;
    float dbgBeamOpacityMax = 0.0f;
    float dbgBeamOpacityAvg = 0.0f;
    int dbgBeamOccludedCount = 0; // count of beams this frame with blockOpacity > 0.1
    int dbgBeamSampleCount = 0;   // same as lastActiveBeamCount, kept alongside for clarity
    // Beam-driven sky-glow "pollution dome" (C12 follow-up #31) — parallel to lightDomeBuf's
    // 16-sector scheme, but populated by ACTIVE Reflect-Orbital beams instead of a static
    // night-lights texture, so satellites/stars/Milky Way dim near a bright beam the same way
    // they already dim near real light pollution. Written by sat_orbit.comp (atomicMax per
    // sector, host-visible+coherent so the CPU can also read back the previous frame's contents —
    // same one-frame-stale idiom as reflectBeamsBuf/glowBuf). Read directly on the GPU by
    // sat_flare.comp and sat_sky.frag's Milky Way section; updateStars() reads the CPU-side
    // beamGlowDomeAz[] copy below. Deliberately a SEPARATE buffer from lightDomeBuf, not merged —
    // two independent phenomena that happen to share a consumption pattern.
    static constexpr int kNumBeamGlowSectors = 16;
    VkBuffer beamGlowDomeBuf = VK_NULL_HANDLE;
    VmaAllocation beamGlowDomeMem = VK_NULL_HANDLE;
    void *beamGlowDomeMapped = nullptr;
    float beamGlowDomeAz[kNumBeamGlowSectors]{};  // CPU-side Reinhard-compressed copy of previous frame
    float beamGlowDomeRaw[kNumBeamGlowSectors]{}; // CPU-side raw skyglow copy (linear, for NELM sky gate)

    // ── sat_flare.comp descriptors / pipeline ─────────────────────────────────
    VkDescriptorSetLayout descLayout = VK_NULL_HANDLE;
    VkDescriptorPool descPool = VK_NULL_HANDLE;
    VkDescriptorSet descSet = VK_NULL_HANDLE;

    // ── sat_orbit.comp descriptors / pipeline ─────────────────────────────────
    VkDescriptorSetLayout orbitDescLayout = VK_NULL_HANDLE;
    VkDescriptorPool orbitDescPool = VK_NULL_HANDLE;
    VkDescriptorSet orbitDescSet = VK_NULL_HANDLE;
    VkPipelineLayout orbitPipeLayout = VK_NULL_HANDLE;
    VkPipeline orbitPipeline = VK_NULL_HANDLE;

    // ── sat_occlusion_heavy / sat_occlusion_light descriptors / pipelines ───────
    VkDescriptorSetLayout occDescLayout = VK_NULL_HANDLE;
    VkDescriptorPool occDescPool = VK_NULL_HANDLE;
    VkDescriptorSet occDescSet = VK_NULL_HANDLE;
    VkPipelineLayout occPipeLayout = VK_NULL_HANDLE;
    VkPipeline occHeavyPipeline = VK_NULL_HANDLE;
    VkPipeline occLightPipeline = VK_NULL_HANDLE;

    // ── Pipelines ─────────────────────────────────────────────────────────────
    VkPipelineLayout compPipeLayout = VK_NULL_HANDLE;
    VkPipeline compPipeline = VK_NULL_HANDLE;
    VkPipelineLayout skyBgPipeLayout = VK_NULL_HANDLE; // sky/ground background
    VkPipeline skyBgPipeline = VK_NULL_HANDLE;
    // Phase 2: Stencil-masked fullscreen sat_sky.frag pipelines (SatelliteSimSkyTiles.cpp).
    static constexpr uint32_t kSkyTileBuckets = 4;
    static constexpr uint32_t kSkyTileStride  = 16384;
    VkBuffer              skyTileBuf                = VK_NULL_HANDLE;
    VmaAllocation         skyTileMem                = VK_NULL_HANDLE;
    VkDescriptorSetLayout skyTileClassifyLayout     = VK_NULL_HANDLE;
    VkDescriptorSetLayout skyTileReadLayout         = VK_NULL_HANDLE;
    VkDescriptorPool      skyTilePool               = VK_NULL_HANDLE;
    VkDescriptorSet       skyTileClassifySet        = VK_NULL_HANDLE;
    VkDescriptorSet       skyTileReadSet            = VK_NULL_HANDLE;
    VkPipelineLayout      skyTileClassifyPipeLayout = VK_NULL_HANDLE;
    VkPipeline            skyTileClassifyPipeline   = VK_NULL_HANDLE;
    VkPipelineLayout      skyTileStampPipeLayout    = VK_NULL_HANDLE;
    VkPipeline            skyTaaStampPipe           = VK_NULL_HANDLE;
    VkPipeline            skyTaaTilePipes[kSkyTileBuckets] = {};
    bool                  skyTilesClassified        = false;
    // Minimal stand-in used when debugDisableMask bit 262144 is set (Potato preset): sat_sky.frag
    // is ~490 ms/frame on a 2015 AMD GPU via MoltenVK and no quality knob touches that. Same
    // pipeline layout / descriptor set / render pass as skyBgPipeline — only the fragment module
    // differs (shaders/sat_sky_minimal.frag). Created and resized alongside skyBgPipeline.
    VkPipeline skyBgMinimalPipeline = VK_NULL_HANDLE;
    // Planetarium-tier stand-in used when debugDisableMask bit 524288 is set: sat_sky.frag compiled
    // a second time with -DSKY_LITE (shaders/sat_sky_lite.frag.spv) — heaviest subsystems #ifdef'd
    // out for GPUs where the full shader collapses occupancy but the minimal shader is too austere.
    // Same layout / descriptor set / render pass; created and resized alongside skyBgPipeline.
    VkPipeline skyBgLitePipeline = VK_NULL_HANDLE;
    VkPipelineLayout drawPipeLayout = VK_NULL_HANDLE;
    VkPipeline drawPipeline = VK_NULL_HANDLE;

    // ── Resolution scaling (session 29) ─────────────────────────────────────────
    // Below 100%, sky_bg renders to a low-res offscreen target then gets blitted (linear-
    // filtered upscale) into the swapchain image before the main render pass opens — see
    // recordPrePass/activeRenderPass. At the default 1.0 this whole path is skipped and behavior
    // is byte-identical to before this feature existed. Reuses skyBgPipeLayout (same push
    // constants/descriptor set) — only the pipeline's viewport/render-pass/depth-state differ.
    // Depth is deliberately NOT blitted (depth-format blit support isn't spec-guaranteed, a real
    // portability concern specifically on the lower-end hardware this feature targets) — a known,
    // accepted tradeoff: satellites/stars are not occluded by terrain while scaled below 100%.
    float renderScale = 1.0f;                          // [0.5, 1.0], Settings > Display "Render scale"
    // The half-res compute passes (scene depth + its quarter-res seed, the cloud march, resolve and
    // composite) follow the render scale too (2026-10-04): at 50% they march a quarter of the pixels.
    // Off = the old behaviour (always half the swap extent). Settings > Display, key
    // display.clouds_follow_render_scale. computeHalfExtent() is the ONE sizing rule for all of them.
    bool computeFollowsRenderScale = false;
    // THE ORBIT RENDER SCALE (2026-11-23, wave 20261122 c30; issues 20261122_190752 / _213304, the first ascent): above
    // kOrbitScaleOnKm of eye altitude (off again below kOrbitScaleOffKm: a hover at the line does not flip it) the frame
    // renders at min(renderScale, orbitRenderScale) with the clouds following it, whatever computeFollowsRenderScale
    // says; below, exactly the user's. renderScale stays the user's (what Settings shows and saves); renderScaleNow /
    // computeFollowsNow are what this frame renders at (every runtime read). With the automatic render scale on, it
    // wins: orbitRenderScale is then its ceiling. Off during the HQ photo and on the light tiers. Keys display.orbit_render_scale_on /
    // display.orbit_render_scale (1 = off as well). updateOrbitRenderScale (SatelliteSim.cpp).
    bool orbitRenderScaleOn = true;
    float orbitRenderScale = 0.8f;
    bool orbitScaleLatched = false;          // above the line (with hysteresis), the feature wanted
    static constexpr double kOrbitScaleOnKm = 30.0, kOrbitScaleOffKm = 25.0;
    float renderScaleNow = 1.0f;
    bool computeFollowsNow = false;
    void refreshRenderScaleNow();            // renderScaleNow / computeFollowsNow from the latch + the user's values
    void updateOrbitRenderScale();           // the latch, once a frame (after updateDynamicResolution)
    VkExtent2D computeHalfExtent(const VulkanContext &ctx) const;
    VkExtent2D computeHalfExtentBuilt{0, 0}; // what the targets were last created at
    // S9 (2026-10-22, "Full-resolution clouds", clouds_v2.full_res): the CLOUD grid — the v2 march / resolve images
    // and the final cloud targets A/B the sky pass reads. Half the render extent (= computeHalfExtent), or all of it
    // with full-res clouds on: then cloud_march.comp still composites at half res into cmHalf* and
    // cloud_v2_combine.comp writes the full-res targets (SatelliteSimCloudsV2.cpp, "Full-resolution combine").
    bool cv2FullResActive() const { return cv2FullRes > 0.5f && (debugDisableMask & 32768u) == 0u; }
    VkExtent2D computeCloudExtent(const VulkanContext &ctx) const;
    VkExtent2D computeCloudExtentBuilt{0, 0};
    // RE-PLACEMENT AFTER VRAM PRESSURE (2026-12-12, issue_20261212_204114): on Windows a device-local image created while
    // the process is over its video-memory budget is placed in system memory and stays there after the pressure goes.
    // The frame-size targets above (cloud march / v2 images, scene depth, combine) are rebuilt on every render-scale
    // change -- photo mode's scene render makes two per render, with its 4096^2 float targets allocated -- and rebuilt
    // under pressure they made every pass that reads them 2-12x slower for good (GPU 13 -> 50 ms on a 3070 Ti with 4.5 GB
    // held by other apps). vramScaledPressured_: the last build happened with usage within the margin of the budget;
    // checked every kVramCheckFrames frames, the targets are rebuilt once usage is clear of it (SatelliteSim.cpp,
    // "rc.scaledTargets"). Harness: `vram` (replace=0 switches the rebuild off for an A/B).
    bool vramScaledPressured_ = false;
    bool vramReplace_ = true;
    int  vramCheckFrames_ = 0;
    int  vramScaledRebuilds_ = 0;            // rebuilds made for re-placement (harness readout)
    int  vramPressuredBuilds_ = 0;           // builds that found the budget within the margin
    static constexpr int kVramCheckFrames = 30;
    float vramMarginMb_ = 512.0f;            // pressured: usage + this > budget; re-placed when usage + 1.5 x this < budget
    void recreateComputeScaledTargetsTracked(VulkanContext &ctx);   // the rebuild + the pressure flag
    VkImage cmHalfImg[4] = {};                // cloud_march.comp's half-res outputs in full-res mode: A, B, dB, dA
    VmaAllocation cmHalfMem[4] = {};
    VkImageView cmHalfView[4] = {};
    VkDescriptorSetLayout cv2CombineDescLayout = VK_NULL_HANDLE;
    VkDescriptorPool cv2CombineDescPool = VK_NULL_HANDLE;
    VkDescriptorSet cv2CombineDescSet = VK_NULL_HANDLE, cv2CombineDescSetAlt = VK_NULL_HANDLE;
    VkPipelineLayout cv2CombinePipeLayout = VK_NULL_HANDLE;
    VkPipeline cv2CombinePipeline = VK_NULL_HANDLE;
    void createCloudCombine(VulkanContext &ctx);              // pipeline + set (once)
    void createCloudCombineTargets(VulkanContext &ctx);       // the half images (1x1 while off) + every set that points at them
    void destroyCloudCombineTargets(VkDevice device);
    void destroyCloudCombine(VkDevice device);
    void recordCloudCombine(VkCommandBuffer cmd, VulkanContext &ctx, const CloudMarchPC &cpc);
    void recreateComputeScaledTargets(VulkanContext &ctx);
    // Automatic render scale (2026-10-04, Settings > Display "Automatic render scale"): moves renderScale
    // in 5% steps between dynResMinScale and 1 to keep the GPU frame under the target frame rate's budget
    // (x 0.9). Keys display.dynamic_resolution / dynamic_target_fps / dynamic_min_scale.
    bool dynResEnabled = false;
    float dynResTargetFps = 60.0f;
    float dynResMinScale = 0.5f;
    float dynResGpuMs = 0.0f;       // eased GPU frame (ms)
    double dynResNextChangeS = 0.0; // steady-clock seconds: no change before this
    void updateDynamicResolution();
    // A phone's own (SatelliteSimPhonePicture.cpp): the median of the last frames' GPU time against 80% of the frame,
    // steps of 5% of the screen between dynResMinScale and kPhoneScaleMax, a failed step up tried again ever later.
    static constexpr float kPhoneScaleMax = 0.5f;
    static constexpr int kPhoneResWindow = 24;
    struct PhoneRes
    {
        float ms[kPhoneResWindow] = {};
        int   n = 0;                 // readings since the last step (negative: frames of the old size, not counted)
        float medianMs = 0.0f;
        double t0 = 0.0;             // when the first of them came
        double stepUpAt = -1e9, holdUntil = 0.0, backOffS = 3.0;
        int   steps = 0;
        int   slow = 0;              // readings in a row of twice the budget
        bool  atFloor = false;       // begun at the lowest scale (again after every change to a full tier)
        bool  stagger = false;       // the orbit pass every second frame (updatePhoneResolution's last resort)
        uint32_t rested = 0;         // frames without one
        int   second = -1;           // SATLIGHTSIM_SECOND_FRAME, `gpu short second=`: 0 never, 1 with time to spare too, 2 even where it shows, -1 when over budget
        bool  halves() const { return phone::active() && second != 0; }
        float eyeWent = 0.0f;        // m, since the last orbit pass
        bool  shows = false;         // something would be seen to go in steps (phoneRestShows)
        std::vector<glm::vec4> fire; // the last frame's directions and distances of the fireballs, meteors, rockets' lights
        glm::dvec3 fireEye{0.0};     // ... seen from here (Earth-fixed, m)
        bool  now = false;           // this frame's list is the last one's, seen from where the eye is now (phoneListView)
        uint32_t why = 0;            // what kept this frame from it: bits, SatelliteSim::recordCompute
        uint32_t frames = 0, stopped[12] = {}; // since `gpu short`: frames, and those each bit stopped
        uint32_t lineFrames = 0, lineRested = 0; // since the last line of the log
    } phoneRes_;
    // What keeps the satellites from resting with the clock and the eye still: each input of recordCompute's hash by the line that hashes it.
    struct PhoneRestNote
    {
        struct Input { uint64_t h = 0; int line = 0; uint32_t bytes = 0, changed = 0; };
        std::vector<Input> in;
        size_t at = 0;               // the next one of this frame
        uint32_t frames = 0;         // in a row without a rest
        double said = -1.0e9;        // s, wall clock
    } phoneRestNote_;
    void phoneRestSay(bool still, bool base);
    double phoneSatRoom() const;
    int phoneRestMost(double simDt, float pixel) const;
    double phoneSatWay(double simDt) const;
    double phoneRimWay(double age, const glm::dvec3 &went) const;
    void phoneRestCheck(double t); // `gpu short check=1`
    struct PhoneRestCheck
    {
        int    every = 0;            // looks at each n-th satellite (0: off)
        double listT = 0.0;          // when the list was made (s, J2000), and the directions its places are in
        glm::dmat3 enu{1.0}, view{1.0};
        uint64_t out[3] = {};        // satellites in the picture that the list left out: outside its margin (pictureHas), behind the Earth's edge; those of them the air dims by less than 8 mag
        double outExt = 99.0;        // ... the least it dims one of these behind the edge now, mag
        uint32_t frames = 0;         // rested frames looked at, satellites in their pictures, those over half a pixel, one, three
        uint64_t seen = 0, over[3] = {};
        double most = 0.0, mostRange = 0.0, mostR = 0.0; // the worst (pixels of a picture 1,080 on its short side), its distance (m), its place in the picture (tan)
        int    mostSat = -1;
    } phoneCheck_;
    glm::dvec3 phoneEye() const; // Earth-fixed (m)
    glm::dmat3 phoneEnu() const;
    glm::mat4 phoneListView(bool turned = true) const; // the camera's view for draws over the visible list, whose directions may be the last frame's
    void updatePhoneResolution();
    // The step a phone takes when its frames stay long (web/MOBILE.md "A phone that has become warm"): 0 as always, 1 the aurora is marched
    // every second frame in a moving view too, the satellites rest wherever that does not show, a still view by the sea rests as others do.
    static constexpr int kPhoneCoolMost = 1;
    struct PhoneCool
    {
        int    step = 0, most = 0, changes = 0;  // now; the highest since the last line of the log; how often it changed
        int    fixed = -2;                       // -1 automatic, 0.. this one (SATLIGHTSIM_PHONE_COOL, `gpu cool`); -2 not read yet
        std::vector<float> ms;                   // the frames of this window
        double last = 0.0, t0 = 0.0, movedAt = 0.0;
        double overFrom = 0.0, wellFrom = 0.0;   // since when they are too long, or as short as they can be (0: they are not)
        double upAt = -1e9, holdS = 60.0;        // the last step back up; how long all must be well before the next
        float  medianMs = 0.0f, before = 0.0f;   // (before: the frame before this one)
        glm::dvec3 eye{0.0}, fwd{0.0};
    } phoneCool_;
    void updatePhoneCool();
    void phoneDefaults();            // before the settings load: what a phone starts with where the file says nothing
    // Prototypes: the View page's switches, off by default (settings phone.proto_*, env SATLIGHTSIM_PHONE_PROTO=plumes+clouds+beams+weather).
    // Only ever true while phone::active(). Off costs nothing: no pass, no memory, no shader in the start's warm-up.
    bool phoneProtoPlumes = false, phoneProtoClouds = false, phoneProtoBeams = false, phoneProtoWeather = false; // (the weather only with the clouds)
    int phoneCloudsMotion = 3; // the phone clouds while the view moves (for measuring, in no window): 1 a quarter of the rays a frame, 2 fewer submits; 4 every ray where it stands
    // The ones that do something: only they have a switch (1 plumes, 2 clouds, 4 beams, 8 weather), and with none there is no "Prototypes" on the View page.
    static constexpr uint32_t kPhoneProtoReady = 15u;
    void phoneProtoStart();          // after the settings load: the env, or all off where the last visit lost the graphics
    std::string phoneProtoOn() const; // the ones that are on: "plumes+beams"
    std::string phoneProtoSay_;      // that they were switched off: said once the start is over
    float phoneGpuMs() const;        // this frame's GPU time: the timers', or a browser's submit-to-done time
    // The sunlit ground drawn black (a driver's fault somewhere in the terrain's chain) is given up in two steps: 1 the
    // relief (the day and night maps on a smooth Earth), 2 Potato's own sky. Read from the exposure meter's copy.
    void phoneGroundCheck(const uint16_t *meterRgba16f);
    int  phoneGroundStep_ = 0, phoneGroundBad_ = 0, phoneGroundWait_ = 0, phoneGroundReads_ = 0;
    // The frame rate a phone needs now (0: no limit but the setting's): lower while nothing in the view moves.
    void updatePhoneIdle();
    void phoneReport(const VulkanContext &ctx); // a line in the log every 10 s
    double phoneCoreMs();                       // a fixed piece of arithmetic: longer when the phone has lowered its clock
    struct PhoneReport
    {
        double t0 = 0.0, last = 0.0;
        std::vector<float> gpu, core;
        double coreAt = 0.0;
        int comp[3] = {}; // frames by the composite that ran
        int flames = 0; // ... and how many had flames of their own on it, their rectangles' shares added up
        double flameShare = 0.0;
        volatile float sink = 0.0f;
    } phoneReport_;
    // The sky and the half-size composite without what the clouds bring (-DSKY_NO_CLOUDS): the same picture, 5-22% less
    // time in the sky (compiling takes as long). On a phone while no clouds are drawn; swapped when that changes.
    bool skyNoClouds() const;
    void ensurePhoneSky(VulkanContext &ctx);
    const char *cloudMarchShader() const { return skyNc_ ? (phoneAuroraWay() ? "shaders/cloud_march_nc_tab.comp.spv" : "shaders/cloud_march_nc.comp.spv") : "shaders/cloud_march.comp.spv"; }
    bool skyNc_ = false;
    // ... and drawn by a small shader of its own (sat_sky_phone.frag, over potato_sky.comp's table) in place of sat_sky.frag's.
    // SATLIGHTSIM_PHONE_SKY=0: the big one.
    bool phoneSkyOn() const;
    // The composite draws only what can be seen from here (phoneComposite): nothing, the aurora and the airglow, or all.
    void phoneViewCone(glm::vec3 &axis, float &half) const;
    bool phoneBeamInView(const glm::vec3 &sat, const glm::vec3 &dir) const;
    int phoneComposite();
    int phoneGlow();   // ... without the plumes and the dust: 0 or 1
    nlohmann::json phoneCompositeJson();
    bool phoneAuroraInView();
    struct PhoneAurora
    {
        double t = -1e30, h = 0.0;
        glm::dvec3 up{0.0};
        AuroraGpu g{};
        uint32_t sectors = 0; // of 11.25 degrees, from north by east
    } phoneAurora_;
    bool phoneLightRect(const VulkanContext &ctx, VkRect2D &out) const;
    static bool phoneSphereNdc(const glm::vec3 &c, float r, float tX, float tY, glm::vec4 &ndc);
    // Flames, re-entry streaks and dust: rectangles onto the half-size picture (SatelliteSimPhoneFlames.cpp).
    bool phoneFlamesPlan(const VulkanContext &ctx);
    void createPhoneFlames(VulkanContext &ctx);
    void recordPhoneFlames(VkCommandBuffer cmd, VulkanContext &ctx, bool clear);
    void destroyPhoneFlames(VkDevice device);
    struct PhoneFlames
    {
        struct Group { VkRect2D rect; uint32_t first, count; };
        std::vector<Group> groups;
        std::vector<uint32_t> order; // their Gaussians in kDustMapped's list, group by group
        float share = 0.0f;          // of the picture that the groups cover
        bool plainB = false;         // cloudMarchTargetB says "no cloud" everywhere (they write only A)
        uint64_t plainGen = 0;
        VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
        VkDescriptorPool pool = VK_NULL_HANDLE;
        VkDescriptorSet set = VK_NULL_HANDLE;
        VkPipelineLayout layout = VK_NULL_HANDLE;
        VkRenderPass pass[2] = {}; // over what is there, over nothing
        VkPipeline pipe = VK_NULL_HANDLE;
        VkFramebuffer fb = VK_NULL_HANDLE;
        VkImageView depthOf = VK_NULL_HANDLE;
        uint64_t fbGen = 0;
        VkBuffer buf = VK_NULL_HANDLE;
        VmaAllocation mem = VK_NULL_HANDLE;
        void *mapped = nullptr;
    } phoneFlames_;
    // A phone's volumetric clouds (SatelliteSimPhoneClouds.cpp, web/MOBILE.md "The clouds"), behind phoneProtoClouds: off, nothing of
    // them exists.
    bool phoneCloudsWanted() const;
    bool phoneCloudsJump(double dt) const; // dt (s of sim time since the last frame) is a jump
    bool phoneCloudsOn() const;             // they are in the picture (the maps are there: phoneClouds_.mapLayout / mapSet)
    float phoneCloudsProgress() const;
    bool phoneCloudsSay_ = false;           // ... and the screen says so
    void phoneCloudsTick(VulkanContext &ctx);
    void createPhoneClouds(VulkanContext &ctx);
    void createPhoneCloudsDraw(VulkanContext &ctx);
    static VkPipeline phoneOverlay(VulkanContext &ctx, const char *spv, VkPipelineLayout layout, VkBlendFactor dst); // a picture over the screen, in the main pass
    void destroyPhoneClouds(VkDevice device);
    void phoneCloudTargets(VulkanContext &ctx);
    void phoneCloudImage(VulkanContext &ctx, int slot, uint32_t w, uint32_t h, uint32_t layers, VkFormat fmt);
    void phoneCloudDrop(VkDevice device, int slot);
    void phoneCloudNoiseBind(VulkanContext &ctx, bool on);
    void phoneCloudStamp(VkCommandBuffer cmd, const VulkanContext &ctx, int i);
    void recordPhoneClouds(VkCommandBuffer cmd, VulkanContext &ctx, const CloudMarchPC &cpc);
    void drawPhoneClouds(VkCommandBuffer cmd, const VulkanContext &ctx);
    nlohmann::json phoneCloudsJson();
    struct PhoneClouds
    {
        enum Pass { Noise, Map, Shade, Lut, March, Resolve, Occl, Draw, kPasses };
        enum { Col, Light, Up, LutImg, NewA, NewB, HistA0, HistA1, HistB0, HistB1, Glow, kImages };
        static constexpr int kStamps = 6;
        struct Image
        {
            VkImage img = VK_NULL_HANDLE;
            VmaAllocation mem = VK_NULL_HANDLE;
            VkImageView view = VK_NULL_HANDLE;
            uint64_t bytes = 0;
        } img[kImages];
        VkDescriptorSetLayout mapLayout = VK_NULL_HANDLE, sl[kPasses] = {}; // mapLayout: include/phone_cloud_map.glsl, for every stage
        VkDescriptorPool pool = VK_NULL_HANDLE;
        VkDescriptorSet mapSet = VK_NULL_HANDLE, set[kPasses][2] = {};
        VkPipelineLayout pl[kPasses] = {};
        VkPipeline pipe[kPasses] = {};
        VkSampler sampler = VK_NULL_HANDLE;
        VkBuffer ubo = VK_NULL_HANDLE;
        VmaAllocation uboMem = VK_NULL_HANDLE;
        VkImageView bakeView[2] = {}, depthOf = VK_NULL_HANDLE;
        bool made = false, noiseBound = false, ownNoise[2] = {}, levelsReady = false, drawn = false, noHistory = true;
        int noiseAt = 0, weatherWait = 0, left = 0; // the noises' next piece; pipelines still being compiled
        uint64_t targetsGen = 0;
        uint32_t targets = 0; // counts when the sets are written
        VkExtent2D screen{}, half{};
        uint32_t w = 0, h = 0, frame = 0, cur = 0, bakes = 0, lutAt = ~0u, lutAge = 0;
        struct Level // of the map: its frame in the clouds' (the weather map's, which drifts), its window's middle, for when and which light
        {
            glm::dmat3 axes{1.0};
            glm::dvec2 mid{0.0};
            glm::dvec3 key{0.0};
            double simT = 0.0;
            uint32_t wx = 0; // the weather map's phoneWx_.rev it was made from
            int layer = 0;
            bool ok = false;
        } level[5] = {{}, {.layer = 1}, {.layer = 2}, {.layer = 3}, {.layer = 4}}, next;
        int job = -1, piece = 0, spare = 5, calm = 99; // calm: frames since the view last moved
        int still = 0;       // frames in which nothing moved at all, and what else that hangs on
        float expo = 1.0f, expoWas = 1.0f;
        bool stillWx = false;
        int stillWhy = 0;    // what last ended it (state: 1 exposure, 2 the view, 3 no clouds yet, 4 the clock, 5 the storms, 6 clouds_motion) and by how many texels
        float stillBy = 0.0f;
        glm::dmat3 stillView{0.0}; // the view's axis and its up on the Earth, and the eye there
        bool moving = false, behind = false, blank = false; // behind: a map is missing or long out of date; blank: after a jump, the picture without a cloud is made
        double prevT = 0.0, prevDt = 0.0; // the last frame's moment and what it was after the one before
        bool shown = false;               // they have been in the picture since they were made
        float fade = -1.0f; // a finished map's share while it takes the old one's place (< 0: none)
        float share = 0.0f, shadow = 0.45f;
        glm::dmat3 prevView{1.0};
        glm::dvec3 prevEye{0.0};
        glm::dvec2 prevTan{1.0};
        VkQueryPool query = VK_NULL_HANDLE;
        bool stamped[VulkanContext::kMaxFramesInFlight] = {};
        float msMean[kStamps] = {}, msMost[kStamps] = {};
    } phoneClouds_;
    // Its thunderstorms (SatelliteSimPhoneStorms.cpp, web/MOBILE.md "The storms"), behind phoneProtoWeather, only with the clouds.
    bool phoneStormsWanted() const;
    void phoneStormsTick(VulkanContext &ctx);
    void createPhoneStorms(VulkanContext &ctx);
    void destroyPhoneStorms(VkDevice device);
    bool recordPhoneStormsPlan(VkCommandBuffer cmd, const glm::dmat3 &DE, double eyeH, const glm::dmat3 &view, const glm::dvec2 &tan, double sunUp);
    void drawPhoneStorms(VkCommandBuffer cmd, const VulkanContext &ctx);
    void recordPhoneStorms(VkCommandBuffer cmd, VulkanContext &ctx, uint32_t part);
    nlohmann::json phoneStormsJson() const;
    struct PhoneStorms
    {
        enum { Rays, March, Flash, kPasses }; // the storms' own rays, the clouds' march with them in it, the lightning's draw
        VkImage img[2] = {};
        VmaAllocation mem[2] = {};
        VkImageView view[2] = {};
        VkDescriptorSetLayout sl[kPasses] = {};
        VkDescriptorPool pool = VK_NULL_HANDLE;
        VkDescriptorSet set[4] = {}; // (the last two: the draw's, for either of the joined pictures)
        VkPipelineLayout pl[kPasses] = {};
        VkPipeline pipe[kPasses] = {};
        VkExtent2D screen{};
        VkBuffer ubo = VK_NULL_HANDLE;
        VmaAllocation uboMem = VK_NULL_HANDLE;
        bool made = false, fresh = false;
        uint32_t targets = 0, w = 0, h = 0, submits = 0;
        glm::ivec4 rect{0};           // where they can be, in the march's texels
        glm::ivec3 n{0};              // towers, anvils, flashes
        float share = 0.0f;           // they fade in
        double clock = 0.0, last = 0.0; // the lightning's (s)
    } phoneStorms_;
    // The exhaust of the launches in view: tapered pieces of trail onto small pictures, those over the finished sky (SatelliteSimPhonePlumes.cpp).
    void phonePlumesBegin();                                        // before the launches are listed
    void phonePlumesPlan(const VulkanContext &ctx);                 // their pieces this frame, in the view
    void recordPhonePlumes(VkCommandBuffer cmd, VulkanContext &ctx); // onto the small pictures, in a submit of its own
    void drawPhonePlumes(VkCommandBuffer cmd, VulkanContext &ctx);  // over the stars, in the main pass
    void createPhonePlumes(VulkanContext &ctx);
    void createPhonePlumesNoise(VulkanContext &ctx);
    void destroyPhonePlumes(VkDevice device);
    nlohmann::json phonePlumesJson() const;
    struct PhonePlumes;
    struct PhonePlumesDelete { void operator()(PhonePlumes *p) const; };
    std::unique_ptr<PhonePlumes, PhonePlumesDelete> phonePlumes_;
    // The engine lights at the scene depth's texels in place of the screen's (SatelliteSimPhoneLights.cpp).
    static bool phoneLightsWanted();   // SATLIGHTSIM_PHONE_LIGHTS=0: lightning.frag's pass, as on a desktop
    // The search for the models' glints (glare_find.comp) over the models' part of the screen (SatelliteSimPhoneGlints.cpp).
    void recordPhoneGlints(VkCommandBuffer cmd, VulkanContext &ctx, const float pc[4]);
    void phoneGlintsWay(int way);
    nlohmann::json phoneGlintsJson() const;
    struct PhoneGlints
    {
        int way = -1; // 0 none (a test), 1 the whole screen, as on a desktop, 2 the models' part, 3 both, compared (a test)
        uint32_t groups[2] = {};
        VkBuffer buf = VK_NULL_HANDLE; // 3: what each of the two wrote
        VmaAllocation mem = VK_NULL_HANDLE;
        void *mapped = nullptr;
        bool valid[VulkanContext::kMaxFramesInFlight] = {};
        uint32_t frames = 0, differ = 0, spots = 0, maxSpots = 0;
    } phoneGlints_;
    void createPhoneLights(VulkanContext &ctx);
    void createPhoneLightsDraw(VulkanContext &ctx);
    void writePhoneLightsMeshes(VulkanContext &ctx, const VkDescriptorImageInfo &dist);
    void recordPhoneLights(VkCommandBuffer cmd, VulkanContext &ctx);
    bool drawPhoneLights(VkCommandBuffer cmd);
    void destroyPhoneLights(VkDevice device);
    struct PhoneLights
    {
        VkImage img = VK_NULL_HANDLE;
        VmaAllocation mem = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VkExtent2D size{};
        VkDescriptorSetLayout setLayout[2]{};   // the compute pass's, the draw's
        VkDescriptorPool pool = VK_NULL_HANDLE;
        VkDescriptorSet set[2]{};
        VkPipelineLayout layout[2]{};
        VkPipeline work = VK_NULL_HANDLE, draw = VK_NULL_HANDLE;
        VkRect2D rect{};
        glm::vec4 strongest{0.0f}; // this frame's light for the models' haze (view space, m; w the core)
        glm::vec2 tanHalf{1.0f};
        float share = 0.0f;   // of the screen the lights reach (the "frames:" line of the log)
        bool ready = false;   // this frame's are in the image
    } phoneLights_;
    VkPipeline cloudMarchGlowPipeline = VK_NULL_HANDLE;
    // The aurora's and the airglow's slow noises as a picture (aurora_tab.comp, SatelliteSimPhoneAurora.cpp).
    static int phoneAuroraWay();  // SATLIGHTSIM_PHONE_AURORA: 0 the old march, 1 with that picture, 2 and a quarter of the texels a frame (default)
    void createPhoneAurora(VulkanContext &ctx);
    void destroyPhoneAurora(VkDevice device);
    void recordAuroraTab(VkCommandBuffer cmd, float waveTime);
    glm::vec4 auroraLayerNext(VulkanContext &ctx); // this frame's layer (cloud_march.comp's skyView[3])
    int phoneAuroraRest(VulkanContext &ctx);       // may the march rest this frame: 0 no, 1 yes, its layers turned to this view, 2 yes, the picture as it is
    void recordAuroraFill(VkCommandBuffer cmd, const VulkanContext &ctx, uint32_t w, uint32_t h, bool rest);
    struct PhoneAuroraTab
    {
        VkImage img = VK_NULL_HANDLE;
        VmaAllocation mem = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
        VkDescriptorPool pool = VK_NULL_HANDLE;
        VkDescriptorSet set = VK_NULL_HANDLE;
        VkPipelineLayout layout = VK_NULL_HANDLE;
        VkPipeline pipe = VK_NULL_HANDLE;
        double madeAt[3] = {-1e30, -1e30, -1e30}; // the sky's seconds the aurora's, the airglow's and the shimmer's rows stand for
        glm::vec3 freq{0.0f};
        // The four layers (aurora_fill.comp; the image is cmHalfImg[2]) and the views they were marched from.
        VkPipeline fill = VK_NULL_HANDLE;
        VkImageView layersOf = VK_NULL_HANDLE, targetOf = VK_NULL_HANDLE;
        uint32_t gen = 0, setGen = 0, frame = 0;
        bool plainB = false; // cloudMarchTargetB says "no cloud" everywhere
        struct Eye
        {
            glm::dmat3 cam{1.0}; // the camera's axes in the Earth's frame
            glm::dvec3 at{0.0};  // m
            double simS = 0.0;
            float tanY = 0.0f;
            uint32_t frame = 0;
            bool ok = false;
        } eye[4];
        bool rested = false;     // the last frame's march did
        uint32_t restedN = 0;
    } auroraTab_;
    PhoneAuroraTab::Eye auroraEye() const;
    struct PhoneModels           // recordMeshScene; `gpu models <m> [shadowed=<n>]`
    {
        float startM = phone::active() ? 3000.0f : 0.0f; // from where on a satellite's model is drawn (0: by its size on the screen alone)
        int shadowed = phone::active() ? 2 : 4;          // models with a shadow map of their own
    } phoneModels_;
    // The beams' lines, drawn onto the composite as quads (beam_lines.vert, SatelliteSimPhoneBeams.cpp).
    bool phoneBeamsShown() const;
    void recordPhoneBeams(VkCommandBuffer cmd, VulkanContext &ctx);
    void createPhoneBeams(VulkanContext &ctx);
    void destroyPhoneBeams(VkDevice device);
    void phoneBeamsReady(VulkanContext &ctx);
    void phoneShaftsTick(VkCommandBuffer cmd, VulkanContext &ctx, bool draw); // the prototype "Light beams": made, drawn or given back
    VkPipeline makePhoneBeamPipe(VulkanContext &ctx, const char *vertSpv, const char *fragSpv);
    struct PhoneBeams
    {
        VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
        VkDescriptorPool pool = VK_NULL_HANDLE;
        VkDescriptorSet set = VK_NULL_HANDLE;
        VkPipelineLayout layout = VK_NULL_HANDLE;
        VkRenderPass pass = VK_NULL_HANDLE;
        VkPipeline pipe = VK_NULL_HANDLE;
        VkFramebuffer fb = VK_NULL_HANDLE;
        VkDescriptorSet shaftSet = VK_NULL_HANDLE;
        VkPipeline shaftPipe = VK_NULL_HANDLE;   // only while phoneProtoBeams
        int  shaftWait = 0;                      // frames until it is made: the word on the screen first
        VkImageView depthOf = VK_NULL_HANDLE;   // what the set was made with
        uint64_t fbGen = 0;
    } phoneBeams_;
    uint64_t cloudTargetsGen_ = 0;    // counts the composite's images made anew
    bool phoneBeamSeen_ = false;
    // The satellites near the eye's sky (sat_near.comp), two lists: one in use, one being made over kNearSlices frames.
    static constexpr int kNearSlices = 8;
    static constexpr uint32_t kNearCap = 800000;   // satellites in a list; beside a satellite at 525 km 394,000 (more: the whole roster, as without lists)
    struct PhoneNear
    {
        VkDescriptorSetLayout layout = VK_NULL_HANDLE;
        VkDescriptorPool pool = VK_NULL_HANDLE;
        VkDescriptorSet set = VK_NULL_HANDLE;
        VkPipelineLayout pipeLayout = VK_NULL_HANDLE;
        VkPipeline pipe = VK_NULL_HANDLE;
        VkBuffer args = VK_NULL_HANDLE;
        VmaAllocation argsMem = VK_NULL_HANDLE;
        struct List
        {
            double t[kNearSlices];       // sim seconds and the eye (ECI, m) at each slice
            glm::dvec3 eye[kNearSlices];
            double window = 0, reach = 0; // good for this long and this far from each of them
        } list[2];
        int use = -1, build = -1, slice = 0;
        glm::dvec3 eye{0.0};
        double t = 0;
        int made = 0, atOnce = 0;        // lists made so far, and those that had to be made within a frame
        int rb = -1;                     // NearArgs' first words, back on the host: how long each list is
        const uint32_t *back = nullptr;
        uint32_t made_[2] = {}, serial = 0; // the number each list was finished under (sat_near.comp made0, made1)
        glm::dvec3 madeAt[16] = {};      // where the eye was, by serial
        // What each list was made with, by serial: with its length and the count of those just outside it (sat_near.comp wide0, wide1)
        // that bounds the length of a later list (nearBound), whose own has not come back yet.
        struct Made
        {
            uint32_t serial = 0, roster = 0, gen = 0;
            glm::dvec3 up[kNearSlices];
            double t[kNearSlices], w[kNearSlices];
            double window = 0;
            float ring = 0;
            int32_t dead = 0, deadMost = 0; // over the slices
            uint32_t threads = 0;        // the fewest the orbit pass worked through it with; 0 = not used yet
            bool looked = false;         // its length has come back and been held against that
        } was[16], making;
        uint32_t gen = 0;                // counts what makes the older ones worthless: other satellites, another buffer
        bool brief = false;              // the clock or the eye is too fast for a list that lasts
        struct Length { uint32_t serial = 0, n = 0; } lengths[8]; // that came back, by serial
        double w = 0;                    // the last frame's up.w
    } phoneNear_;
    // Of the near list the satellites that can come into the picture (sat_view.comp), two lists again: one in use, one whose length is on
    // its way back. A list holds while the view has turned, and eye and satellites have moved, less than the room it was made with.
    // Above PhoneShort::listsTo, where there is no near list, they are lists of the whole roster, asked in a few pieces every ten seconds or so.
    // Of a formation that is one point at every width and distance the list is good for only the first member is in it (`gpu short merge=0`: all).
    static constexpr uint32_t kViewCap = 520000;      // = sat_view.comp's CAP: satellites in a list (more: the near list, as without)
    static constexpr uint32_t kViewLeast = 16384;     // a near list shorter than this is not worth it
    struct PhoneView
    {
        VkPipelineLayout pipeLayout = VK_NULL_HANDLE; // (the set: PhoneNear's)
        VkPipeline pipe = VK_NULL_HANDLE;
        struct List
        {
            glm::vec3 side[4];               // the view's sides, inward normals (ECI)
            glm::dvec3 eye{0.0};
            double t = 0, slack = 0, metres = 0;
            PhoneNear::List from;            // the near list it is part of: good no longer than that
            int keep[2] = {-1, -1};          // the selected, the followed satellite
            glm::vec2 water{0.0f};           // phoneViewWater's it was made for
            uint32_t made = 0;               // its number
            bool all = false;                // made from the whole roster, no near list
            float pixel = 0.0f;              // rad a pixel it is good down to; 0: with every member of a formation
        } list[2];
        int use = -1, build = -1;
        int last = -1;                   // the list the visible list was made from, -1 = a wider one
        glm::vec3 side[4] = {};          // the last frame's
        glm::dvec3 eye{0.0};
        double t = 0;
        uint32_t serial = 0;
        int rest = 0;                    // frames without: a list did not fit
        int  on = 1;                     // `gpu short view=`, SATLIGHTSIM_ORBIT_VIEW: 0 neither, 1 the lists and sat_orbit.comp's own test, 2 the test alone
        uint32_t made = 0, frames[2] = {}; // lists made; frames with a list, without
        bool cull = false, culled = false; // sat_orbit.comp leaves out what is outside the picture itself: this frame, the last with the pass
        glm::vec3 cullSide[4] = {};        // that one's sides
        glm::vec2 water{0.0f}, cullWater{0.0f}; // phoneViewWater: this frame, the last with the pass
        float pixel = 0.0f;                // rad a pixel has in this frame where formations are left to their first member, else 0
        bool merge = true, high = true;    // `gpu short merge=`, `high=`: that; lists of the whole roster high up
        bool wet = true;                   // `gpu short water=`: 0 = no lists where water mirrors satellites, as before
    } phoneView_;
    bool phoneViewMay() const;
    static constexpr float kViewWide = 1.35f; // of the picture's half sides (glare.vert draws a glare out to 1.3)
    glm::vec2 phoneViewWater() const;
    float waterSlopeVar(float breeze) const;
    static constexpr float kCullSlack = 0.12f; // rad
    void phoneViewHeader(GpuSatTypeHeader &h);
    void phoneViewSides(const SatOrbitPC &orbit, glm::vec3 (&side)[4]) const;
    double phoneViewSpent(const PhoneView::List &l, const glm::vec3 (&side)[4], const glm::dvec3 &eye, double t) const; // of its room, > 1 = no good
    bool phoneViewHolds(const SatOrbitPC &orbit) const; // may the last visible list still be shown?
    bool phoneViewDispatch(VkCommandBuffer cmd, const SatOrbitPC &orbit, uint32_t src, uint32_t n, uint32_t &base, uint32_t &count);
    // The orbit pass without a counter that threads share (sat_orbit.comp -DSAT_SLOTS, then sat_slots.comp; web/MOBILE.md, "A lost
    // device"). `gpu slots`, SATLIGHTSIM_ORBIT_SLOTS: 0 = the pass as it was, 1 = the records stay at their places, 2 = they
    // are moved together, 3 = moved where fewer than half of the places are filled.
    static constexpr uint32_t kSlotBlock = 256, kSlotLists = 0xFFFFFFFFu; // = sat_slots.glsl
    static constexpr uint32_t kSlotBlocks = 16384;    // of the places: 4 million
    struct PhoneSlots
    {
        VkDescriptorSetLayout layout = VK_NULL_HANDLE;
        VkDescriptorPool pool = VK_NULL_HANDLE;
        VkDescriptorSet set = VK_NULL_HANDLE;
        VkPipelineLayout pipeLayout = VK_NULL_HANDLE;
        VkPipeline pipe = VK_NULL_HANDLE, orbit = VK_NULL_HANDLE;
        VkBuffer blocks = VK_NULL_HANDLE;
        VmaAllocation blocksMem = VK_NULL_HANDLE;
        int mode = 0;
        uint32_t places = 0;             // of the last frame
        uint32_t filled = 0;             // of them, as last read back
        bool moved = false;
        int wide = 8;                    // frames since the sky jumped in which the jobs' last count says nothing
        double t = 0;
        glm::dvec3 eye{0.0};
    } phoneSlots_;
    int rbSatOcc_ = -1;                        // a phone's: satOccListBuf's counts, for the harness
    const uint32_t *satOccBack_ = nullptr;
    static int phoneSlotsWanted();             // SATLIGHTSIM_ORBIT_SLOTS, -1 = not given
    int phoneSlotsMode();                      // 0 to 3, as it can be now
    void createPhoneSlots(VulkanContext &ctx);
    void destroyPhoneSlots(VkDevice device);
    void phoneSlotsFinish(VkCommandBuffer cmd, const SatOrbitPC &orbit, uint32_t places, uint32_t from);
    int phoneCityBlocks_ = 1;          // `gpu lamps`: 1 only the cells under the picture, 2 the same cells out of the whole lattice, 0 all of them
    int phoneCityGroups_ = 0;          // work groups of the lamps' last frame
    void phoneCityWedge(CitySpritePC &c, bool water) const;
    std::vector<std::array<int, 4>> phoneCityBlocks(const CitySpritePC &c, const GpuCloudParams &cp) const;
    uint32_t phoneNearWords() const;
    void createPhoneNear(VulkanContext &ctx);
    void destroyPhoneNear(VkDevice device);
    bool phoneOrbitDispatch(VkCommandBuffer cmd, VulkanContext &ctx, const SatOrbitPC &orbit);
    // The satellites' passes in short direct dispatches, each a submit of its own in the browser: in one long, indirect one the S22's GPU
    // stood still and the device was lost (web/MOBILE.md, "Short dispatches"). `gpu short on|off`, SATLIGHTSIM_ORBIT_SHORT=0: as it was.
    static constexpr uint32_t kOrbitPiece = 512, kFlarePiece = 1024, kNearPiece = 2048; // groups of 64
    struct PhoneShort
    {
        bool on = false;
        uint32_t orbitGroups = 0;           // of the last orbit pass: sat_flare's list is no longer than that
        uint32_t orbitPieces = 0, flarePieces = 0, nearPieces = 0; // of the last frame, for the harness
        bool bound = true;                  // SATLIGHTSIM_ORBIT_BOUND, `gpu short bound=0`: a list whose length is not back takes the whole roster
        uint32_t frames[3] = {};            // with the length known, bounded, the whole roster
        uint32_t records[3] = {};           // launch records, the models' own, Kessler's that the last pass took besides the list
        uint32_t looked = 0, missed = 0;    // lists whose length came back later, those longer than what was worked through (must be 0)
        bool lit = true;                    // `gpu short lit=0`: points, bloom and glare over the whole visible list, as they were
        bool rest = true;                   // the passes behind them too (phoneRest): SATLIGHTSIM_REST_SHORT=0, `gpu short rest=0`: together, as they were
        uint32_t cityPieces = 0, glarePieces = 0, waterPieces = 0; // of the last frame
        uint32_t statsPieces = 0, rebakePieces = 0; // of the last frame with some, of the last rebake
        uint32_t statsRounds = 0, statsDropped = 0; // the Statistics window's rounds: complete, begun anew
        // A fast clock from orbit (web/MOBILE.md, "A fast clock"), each `gpu short <name>=`:
        uint32_t piece = 1024;              // groups of the orbit pass in a submit; sat_flare twice, sat_near four times as many, glare_cluster in proportion
        bool guess = true;                  // submits cut by the lengths that came back last where the length of this frame's list is not known
        bool lists = true;                  // a list of the near satellites also when it lasts one frame only
        bool moving = true;                 // `gpu short moving=0`: the lists, the rests and the refraction's tables as they were before (web/MOBILE.md, "The view in motion")
        double listsTo = 8.0e6;             // m up: lists of the near satellites below that, the whole roster above (`gpu short to=<km>`)
        bool fast = false;                  // the satellites' passes every second frame when a satellite moves over a degree a frame
        uint32_t guessed = 0;               // frames cut that way
        int draws = 1;                      // SATLIGHTSIM_DRAW_RANGES, `gpu short draws=`: the list's draws 0 indirect, 1 in ranges, 2 a submit each
        float holdMs = 0.0f;                // a test's (`gpu short hold=<ms>`): no frame shorter than this
        double heldAt = 0.0;
        // The streamed ground the same way (phoneGround): uploads, bakes, the drawn ground and its depth in submits of their own, and no more
        // than kGroundMost groups of bakes a frame. SATLIGHTSIM_GROUND_SHORT=0, `gpu short ground=0`: one submit, as many as there are;
        // 2: small bakes share a submit, up to kGroundPiece groups in it (a submit costs the S22 0.45 ms).
        int ground = 1;
        uint32_t groundPieces = 0, groundGroups = 0, groundUploads = 0, groundDraws = 0; // of the last frame
        uint32_t groundMost = 0;            // the most groups in one frame since `gpu short`
    } phoneShort_;
    static constexpr uint32_t kGroundPiece = 2048, kGroundMost = 8192; // groups of 8 x 8 texels: an eighth of a level, half of one
    int tcBuild_ = -1, tcBuildRows_ = 0;    // the level a phone is baking whole, over some frames, and how far it is
    // A flight to a satellite or home on a phone (SatelliteSimTerrainClip.cpp, groundInFlight; web/MOBILE.md, "The ground during a
    // flight"): Leaving = what is there is drawn, nothing is baked or uploaded for it; Ahead = all of it for the place of arrival.
    enum class GroundFlight { None, Leaving, Ahead };
    bool groundFlightOn_ = true;            // `gpu flight on|off`
    GroundFlight groundFlight_ = GroundFlight::None;
    double tcFlightT_ = 0.0;                // the flight's time a frame ago
    struct GroundSpot { glm::dvec3 up{0.0, 0.0, 1.0}; float height = 0.0f, terrain = 0.0f, lat = 0.0f, lon = 0.0f; };
    GroundSpot groundSpot_;                 // what the ground is made for: the eye's place, or a flight's end
    GroundFlight groundInFlight(const glm::dvec3 &eye);
    void fillTerrainAnchor(GpuCloudParams &cp, const glm::vec3 &at) const;
    // Uploads a frame. Ahead: a few heights; of the pictures and the streets one on the way home, none to a satellite (nothing of them
    // is seen from there before the first seconds after the landing bring them).
    int groundTiles(int most, bool picture) const
    {
        return groundFlight_ == GroundFlight::None ? most : groundFlight_ == GroundFlight::Leaving ? 0 : !picture ? 2 : followFlight == 2 ? 1 : 0;
    }
    // The bakes ahead read the numbers of the flight's end instead of the eye's: a set of their own (TdClip and CloudParams).
    VkDescriptorSet tcBakeSetAhead = VK_NULL_HANDLE;
    VkBuffer tcAheadBuf[2] = {};
    VmaAllocation tcAheadMem[2] = {};
    void *tcAheadMapped[2] = {};
    uint32_t groundFlightDone_[4] = {};     // state.terrain_clip.flight: frames of flights, pieces and tiles in them, the most copies of launch records in one
    glm::dvec3 phoneEyeWas_{0.0};           // for the recorder (phoneSayWhere)
    double phoneEyeAt_ = 0.0;
    bool phoneGround() const;
    void phoneGroundCut(VkCommandBuffer cmd) const;     // after some uploads
    void phoneApart(VkCommandBuffer cmd, bool on) const; // the ground's dispatches between these: a submit each
    void phoneDrawCut(VkCommandBuffer cmd) const;
    void phoneSayWhere();
    const char *phonePlace(char *b, size_t size) const;
    // The sky's tables, the aurora, the blurs and the sky the same way: SATLIGHTSIM_SKY_SHORT=0, `gpu short sky=0`: together, as they were.
    bool phoneSkyShort_ = true;
    void phoneSkyCut(VkCommandBuffer cmd) const;
    uint32_t nearBound(uint32_t serial) const;
    uint32_t nearExpect() const;
    // What reads or adds to the visible list after sat_flare (city lamps, flares, glare, the points in water), the same way: none of it shares
    // a submit with the rest, and no compute piece is longer than these.
    static constexpr uint32_t kCityPiece = 96; // (groups of 256)
    // Entries of the visible list a piece of water_points / glare_cluster walks (glare_cluster as many as a piece of sat_flare, which does more
    // for each), and the most there are below 40 km (205,946 measured: the equator from 35 km; web/MOBILE.md).
    static constexpr uint32_t kWaterWalk = 25000, kGlareWalk = kFlarePiece * 64, kListMost = 210000;
    struct PhoneList
    {
        uint32_t most = 1;                  // no longer than this now, by the length some frames ago; after a jump the longest it can be
        int jump = 0, atOnce = 0;           // frames that is still so for; the lists made at once before it
        int hasty = 0;                      // frames since the eye went a quarter of its height in one
        bool whole = false;                 // no list of the near ones: the whole roster is asked
        uint32_t view = 0;                  // the list of those in the picture it is made from, by number
        bool culled = false;                // only what can come into the picture is in it
        glm::vec3 side[4] = {};             // the picture's sides then
        uint32_t looks = 0;
        float turned[8] = {};               // rad, in each of the last frames with the pass
        bool turning = false;               // enough for more than an eighth to come in before a length is back
        glm::dvec3 eye{0.0};
        struct Asked { uint64_t frame = 0; uint32_t groups[2] = {}, drawn = 0, guess = 0; glm::vec2 lit{1000.0f}; uint32_t shown = 0; } asked[8]; // of 256, a piece of glare_cluster and of water_points
        uint64_t answered = 0;              // the last of them whose length came back
        uint32_t walked[2] = {};            // the most entries one of them walked, by the length that came back for its own frame
        uint32_t longest = 0;
        // The draws over the list (sat_point, flare_source, glare): direct, of kDrawWalk records at most, as far as it can go. Behind its end
        // phone_list_tail.comp puts out what a longer one left.
        uint32_t drawn = 0;                 // records the draws go over; 0: indirect
        uint32_t was = 0, ranges = 0, tailPieces = 0;
        uint32_t cut = 0, over = 0;         // lists longer than what was drawn (must be 0), by how much at most
        uint32_t capped = 0;                // ends that were no number a list can have (must be 0)
        uint32_t lengths[16] = {};          // the last ones that came back
        glm::vec2 lits[16] = {};            // how high Sun and Moon were for them (deg, where it brightens the sky)
        glm::vec2 lit{0.0f};                // and are now
        bool dusk = false;                  // none of them is of a sky like this one
        // What they say about the next one holds as long as nothing but the clock moves, and that evenly (phoneListTrust):
        int doubt = 0;                      // frames still to go by the longest there can be
        bool leapt = false;                 // the clock did, in this frame
        bool other = false;                 // another roster or other constellations than in the last
        double t = 0.0, step = 0.0;         // the clock at the last pass, and its step then
        glm::mat3 look{1.0f};               // the view (ENU), its width, the eye (ECEF, m), the settings' hash then
        float fov = 0.0f;
        glm::dvec3 place{0.0};
        uint64_t settings = 0, set = 0;     // (set: this frame's)
        uint32_t roster = 0;
        int why = 0;                        // the last reason: 1 the clock leapt, 2 follows or flies, 4 turned, 8 moved, 16 a setting, 32 the list grew faster
        float swung[8] = {}, went[8] = {};  // rad and m in each of the last frames
        uint32_t held = 0, saved = 0;       // frames whose own length was held against what was drawn; those the last lengths alone would have cut
        int steady = 0;                     // frames of a clock too fast for lists that last, all from one place
        uint32_t expect = 0;                // about how long it is now, some room added; 0: nothing to go by
        uint32_t now = 0;                   // the length that came back last (visibleCount is the whole roster between updatePositions and the pass)
        // The lit ones (phoneLit): what the draws go over, 0 = the list itself; the lengths that came back; frames until they say something.
        uint32_t shown = 0, litNow = 0, litOnes[8] = {}, litCut = 0, litLeft = 0;
        int litAll = 6;
        bool litWide = false;            // more than half of the room is in use: the list itself, until they are fewer
        uint32_t turn = 0;
        VkBuffer of = VK_NULL_HANDLE;       // the list's buffer the ends are of
        VkPipeline tail = VK_NULL_HANDLE;
        VkPipelineLayout tailLayout = VK_NULL_HANDLE;
    } phoneList_;
    // The points in water: their draw direct too, as far as the last lengths say (web/MOBILE.md, "The points in water").
    struct PhoneWater
    {
        uint32_t seen[8] = {};              // the last lengths that came back
        uint32_t looks = 0;
        int all = 0;                        // frames the whole buffer is drawn: nothing is known yet, or the place is another
        uint64_t last = 0;                  // the last frame with the pass
        struct Asked { uint64_t frame = 0; uint32_t drawn = 0; int page = 0; } asked[8]; // (page: the frame's number in the flight recorder)
        uint32_t drawn = 0, ranges = 0;     // of the last frame; 0: indirect
        uint32_t cut = 0, over = 0;         // lists longer than what was drawn, by how much at most
        // Of the list that came back last, then the most since the last line of the log and since `gpu short`: points, pixels they cover,
        // points with a number that is none, points drawn at their narrowest or left out.
        struct Size { uint32_t points = 0, pixels = 0, none = 0, held = 0; } now, line, most;
    } phoneWater_;
    static constexpr uint32_t kWaterDraw = 16384;
    bool phoneWaterDirect() const;
    void phoneWaterLook(VulkanContext &ctx);
    static constexpr uint32_t kDrawWalk = 65536, kTailWalk = 131072; // (the tail's: as many as a piece of sat_near, timed on the S22)
    void createPhoneListTail(VulkanContext &ctx);
    void phoneListTail(VkCommandBuffer cmd, VulkanContext &ctx);
    void phoneLit(VkCommandBuffer cmd);
    void phoneListDraw(VkCommandBuffer cmd, bool cuts);
    bool phoneRestShows(double simDt, float pixel, bool stands);
    void phoneListTrust(double t);
    void phoneListLook(VulkanContext &ctx);
    uint32_t phoneListPiece(VulkanContext &ctx, int which, uint32_t walk, uint32_t step, uint32_t most);
    static constexpr uint32_t kStatsPieces = 4, kStatsSweepPieces = 8; // of kOrbitPiece, a frame: the Statistics window's round, one with a sweep's samples
    bool phoneRest() const;
    void phoneCut(VkCommandBuffer cmd) const;
    void phoneCityRecord(VkCommandBuffer cmd, CitySpritePC &c, const std::array<int, 4> &b);
    // (`expect`: the groups past it are most likely behind the list's end, where a thread leaves at once: in pieces of kEmptyPiece)
    void phonePieces(VkCommandBuffer cmd, VkPipelineLayout layout, uint32_t groups, uint32_t piece, void *pc, uint32_t bytes, float &start, uint32_t &count, uint32_t from = 0, uint32_t expect = UINT32_MAX);
    static constexpr uint32_t kEmptyPiece = 8192; // (half a millisecond for 1024 groups that leave at once; if the list went on through all of one, some 50)
    float phoneCityM_ = 0.0f;          // the nearest city's distance (phoneCityLevel) ..
    int   phoneCityCell_ = -1;         // .. from this place
    bool  phoneCityLevel(float radiusM, float light);
    bool phoneCullsOff() const { return (debugDisableMask & 131072u) != 0u; }   // (the knockout that must not change the picture)
    // The aerial-perspective volume is kept for up to 7 frames while the eye, the view and the clock stand still.
    bool phoneSkyApKeeps(const CloudMarchPC &cpc);
    uint64_t phoneApHash_ = 0;
    int phoneApAge_ = 0;
    glm::vec3 phoneApSun_{0.0f};
    float phoneIdleCap_ = 0.0f;
    double phoneActiveAt_ = 0.0;
    glm::dvec3 phoneLastEye_{0.0}, phoneLastFwd_{0.0}, phoneLastUp_{0.0};
    float phoneLastFov_ = 0.0f, phoneLastHeight_ = 0.0f;
    // THE FIELD OF VIEW ON A PHONE belongs to the shorter side of the screen (web/MOBILE.md): camera.fovYDeg stays the
    // vertical angle everything projects with, and turning the phone changes it so that the focal length in pixels stays.
    float viewFov(float shortDeg) const;   // the vertical angle for a shorter side's (itself with phone mode off)
    float shortFov(float verticalDeg) const;
    void updatePhoneFov(const VulkanContext &ctx);
    float phoneAspect_ = 0.0f;       // width / height that camera.fovYDeg is for (0: not seen yet, or fresh from a file)
    VkRenderPass skyLowResRenderPass = VK_NULL_HANDLE; // color-only, CLEAR, finalLayout=TRANSFER_SRC_OPTIMAL
    VkImage skyLowResColorImg = VK_NULL_HANDLE;
    VmaAllocation skyLowResColorMem = VK_NULL_HANDLE;
    VkImageView skyLowResColorView = VK_NULL_HANDLE;
    VkFramebuffer skyLowResFramebuffer = VK_NULL_HANDLE;
    VkPipeline skyLowResPipeline = VK_NULL_HANDLE; // low-res viewport variant of skyBgPipeline
    VkExtent2D skyLowResExtent{};

    // Moon state (updated each frame in updatePositions)
    glm::vec3 moonDirECI{1, 0, 0};    // unit vector toward moon in ECI (equatorial orbit)
    glm::vec4 moonDirENU{0, 1, 0, 0}; // xyz = moon dir in ENU, w = illuminated fraction

    // ── Stars ─────────────────────────────────────────────────────────────────
    struct StarRecord
    {
        glm::vec3 eciDir;   // unit vector toward star in ECI (J2000)
        float rawIntensity; // magnitude-derived brightness (no night factor)
        glm::vec3 color;    // spectral color from B-V index
        float angSize;      // point sprite size in pixels
    };
    std::vector<StarRecord> starRecords;
    std::vector<uint32_t> starPackedColor_;   // packVisibleColor(starRecords[i].color), packed once (updateStars)
    VkBuffer starBuf = VK_NULL_HANDLE;
    VmaAllocation starMem = VK_NULL_HANDLE;
    void *starMapped = nullptr;
    VkDescriptorSetLayout starDescLayout = VK_NULL_HANDLE;
    VkDescriptorPool starDescPool = VK_NULL_HANDLE;
    VkDescriptorSet starDescSet = VK_NULL_HANDLE;
    VkPipelineLayout starPipeLayout = VK_NULL_HANDLE;
    VkPipeline starPipeline = VK_NULL_HANDLE;
    uint32_t starCount = 0;
    // ── The star catalogue's metadata, the faint stars, the selectable stars and the 2041 supernova (2026-10-27,
    // SatelliteSimStars.cpp; CLAUDE.md "Stars"). starRecords / starInfo_ are one list sorted by magnitude (brightest
    // first), from assets/stars/star_catalog.bin (tools/make_star_catalog.py: HYG v4.1 to mag 8.5), else the
    // compiled-in BSC5 set (star_catalog.h, no names). A selected star is selectedStarIndex (its index; the other selections
    // win: buildSelectedSatPanel drops it while a satellite, planet or comet is selected).
    struct StarInfo
    {
        float vmag = 0.0f, bv = 0.0f, distPc = 0.0f; // catalogue V, B-V, distance (0 = unknown)
        uint32_t hip = 0, hr = 0;
        uint32_t name = 0, desig = 0, spect = 0, conName = 0; // offsets into starStrings_ (0 = "")
        char con[4] = {};                                  // IAU abbreviation
        bool variable = false;
    };
    std::vector<StarInfo> starInfo_;
    std::string starStrings_;
    bool starCatalogFromFile = false;
    const char *starStr(uint32_t off) const { return off < starStrings_.size() ? starStrings_.c_str() + off : ""; }
    bool loadStarCatalog();                           // fills starInfo_ / starStrings_ and the RA/Dec it returns via
    std::vector<glm::vec2> starRaDec_;                // ... this (degrees, J2000)
    int starIndexByName(const std::string &name) const; // proper name, designation, "HIP n" / "HR n"; -1 if none
    std::string starDisplayName(int i) const;
    int pickStarAt(float clickX, float clickY, float screenW, float screenH, float *distPx = nullptr) const;
    void formatSelectedStarInfo(int i);
    bool starEnuNow(int i, glm::vec3 &enu, float *flare = nullptr) const; // star i's direction now (ENU) and drawn intensity
    int selectedStarIndex = -1;
    char starInfoLine[kSelInfoLines][kSelInfoLineLen] = {};
    uint32_t starDrawCount = 0;                       // the prefix of starRecords written this frame (sorted by mag)
    uint32_t starVisibleCount = 0;                    // ... of which drawn (intensity > 0), harness `stars`
    uint32_t starLitChunk_[128] = {};                 // ... by chunk of updateStars
    uint32_t starSlice_ = 0, starSliceN_ = 0;         // updateStars on a phone: the turn, and the prefix that is up to date
    float starSliceKey_[16] = {};
    glm::vec3 starSliceBasis_[3] = {};
    float starLimitMagFrame = 0.0f;                   // the faintest catalogue magnitude that could show this frame
    float starNelmZenith = 0.0f;                      // naked-eye limit at the zenith (harness `stars`)
    double starUpdateMs = 0.0;                        // updateStars' wall time (eased)
    double starPrepMs = 0.0;                          // ... of which before the per-star loop (tables, grid)
    uint64_t starElTabBuilds = 0;                     // per-elevation table rebuilds (harness `stars`)
    int starBetelgeuse = -1;                          // its index (HIP 27989), -1 without it
    // The per-elevation table updateStars reads: x the line of sight's extinction (mag), y the refraction (rad,
    // apparent - true; < -1 = below the apparent horizon), z the angle-of-arrival jitter (rad), w the scintillation
    // (-1 = no table), over sin(true elevation) from the limb up, quadratic toward the limb.
    std::unique_ptr<glm::vec4[]> starElTab_;
    double starElTabR_ = -1.0;
    float starElTabK_ = -1.0f;
    uint64_t starElTabRefr_ = ~0ull;
    bool starElTabRefrOn_ = false;
    uint64_t refrSerial_ = 0;                         // bumped when the refraction table is re-derived
    // Faint stars only under dark skies (the naked-eye limit from the sky's brightness in each direction).
    bool starSkyLimit = true;                         // stars.sky_limit
    float starLimitBoost = 1.2f;                      // stars.limit_boost: mag beyond the formula's dark-sky NELM
    float starDarkExtraMag = 1.0f;                    // stars.dark_sky_extra: the point limit this much fainter for stars under a dark sky
    // This frame's naked-eye gate grid (updateStars) for the satellites too (uploadPointStyle -> GpuPointStyle::skyGate*).
    bool skyGateValid_ = false;
    float skyGateLimMag_ = 0.0f, skyGateMu0_ = 0.0f, skyGateElSpan_ = 1.0f;
    float skyGateGrid_[(kSkyGateGu + 1) * (kSkyGateGa + 1)] = {};
    // The stars' sky brightness this frame (updateStars), in linear units of 10^(-0.4 B), B in mag/arcsec^2: the terms
    // the gate grid sums per direction (starSkyLum), kept so the harness reads the same sum (`stars skymag`).
    struct StarSkyTerms
    {
        float Lp = 0.0f, twL0 = 0.0f, Lmoon = 0.0f, beamAtmFrac = 0.0f, beamIsoRaw = 0.0f;
        glm::vec3 sunEnu{0.0f, 0.0f, 1.0f};
    } starSky_;
    float starSkyLum(float bearingRad, float mu) const;
    // starSkyLum split into its terms (photo mode's sky colour, SatelliteSimPhotoSources.cpp; photo::SkyTerm order:
    // natural, city, twilight, Moon, beams), same units. Twilight is what the sum leaves (starSkyLum - the others,
    // >= 0), so the split follows any change to starSkyLum's twilight term; total = starSkyLum itself.
    void starSkySplit(float bearingRad, float mu, float &total, float terms[5]) const;
    // The Reflect-Orbital beams' isotropic sky glow near a lit site, raw dome units: the brightest sector x 0.25 x
    // exp(-d / 12 km), d the nearest beam volume site. The stars' sky and the Milky Way's (sat_sky.frag beamSkyRatio, via
    // cloud.mwStar2.w) both take it.
    float beamSkyIsoRaw() const;
    // The scripted Betelgeuse supernova (Type II-P), 2041-12-25. A pure function of sim time.
    bool supernovaEnabled = true;                     // stars.supernova
    bool betelgeuseVariable = true;                   // stars.betelgeuse_variable
    static constexpr double kSupernovaT0 = 1324825200.0; // 2041-12-25 03:00:00 UTC (s since J2000): shock breakout
    static double supernovaMagAt(double t, float *bv = nullptr); // apparent V (extinction by the ISM in it), 99 before
    static double supernovaEndT();                    // when it fades below the star it was (+0.5)
    float betelgeuseMagAt(double t, float *bv) const;   // the star's V and B-V now (the supernova from kSupernovaT0)
    float snMagSeen = 99.0f;                          // this frame: + the air's extinction (99 = not a supernova now)
    glm::vec3 snEnu{0.0f, 0.0f, 1.0f};
    glm::vec3 snColor{1.0f};
    bool snAbove = false;                             // above the apparent horizon
    float snLightK = 0.0f;                            // its light vs the full Moon's (above the air; 0 = not a supernova / set)
    // The NIGHT KEY LIGHT (2026-10-28, issue 20261028_222111): the Moon and the supernova as ONE directional source for
    // everything the Moon lights (terrain, sea glint and foam, clouds' key light, the moonlit sky): direction = their
    // light-weighted mean (exact when one dominates), w = their summed light vs the full Moon. moonDirENU itself when no
    // supernova is up. The cloud passes take it as their push constants' moonDirENU; sat_sky.frag reads it from
    // CloudParams.nightKeyENU (w 0 = use the Moon). SatelliteSimStars.cpp.
    glm::vec4 nightKeyLightENU() const;
    glm::vec3 nightKeyTint() const; // the night key's colour at luminance 1: the eclipsed Moon's tint, mixed with the supernova's white
    double snFlare = 0.0;
    void supernovaFill();                             // kesslerFillDust's finish: the supernova into kFireBuf
    harness::Status harnessStars(harness::Active &a);

    // ── Planets ──────────────────────────────────────────────────────────────
    // Reuses starPipeline/starPipeLayout/starDescLayout unchanged (same GpuSatVisible-shaped
    // point-sprite pipeline) — only a second small host-mapped buffer + descriptor set, drawn with
    // a second vkCmdDraw call. See "Subsystem: Planets" in CLAUDE.md.
    VkBuffer planetBuf = VK_NULL_HANDLE;
    VmaAllocation planetMem = VK_NULL_HANDLE;
    void *planetMapped = nullptr;
    VkDescriptorPool planetDescPool = VK_NULL_HANDLE; // starDescPool is sized maxSets=1, so this
                                                      // gets its own tiny pool for one more set
    VkDescriptorSet planetDescSet = VK_NULL_HANDLE;   // allocated with starDescLayout (same shape)
    // Resolved planet discs (2026-10-27, planet_disc.vert/.frag, SatelliteSimPlanets.cpp): their own small pipeline and
    // set (sat_sky.frag is at the 16 sampled-image floor): 0 the disc UBO, 1-2 the cloud composite, 3 the scene depth,
    // 4 the planet maps (a 2D array: Mars, Jupiter, Saturn, Saturn's ring profile).
    VkBuffer planetDiscBuf = VK_NULL_HANDLE;
    VmaAllocation planetDiscMem = VK_NULL_HANDLE;
    void *planetDiscMapped = nullptr;
    VkDescriptorSetLayout planetDiscLayout = VK_NULL_HANDLE;
    VkDescriptorPool planetDiscPool = VK_NULL_HANDLE;
    VkDescriptorSet planetDiscSet = VK_NULL_HANDLE;
    VkPipelineLayout planetDiscPipeLayout = VK_NULL_HANDLE;
    VkPipeline planetDiscPipeline = VK_NULL_HANDLE;
    VkImage planetMapImg = VK_NULL_HANDLE;
    VmaAllocation planetMapMem = VK_NULL_HANDLE;
    VkImageView planetMapView = VK_NULL_HANDLE;
    VkSampler planetMapSampler = VK_NULL_HANDLE;
    uint32_t planetMapLayers = 0;
    uint32_t planetDiscCount = 0;   // this frame's resolved discs (0 = the pass draws nothing)

    // The turbulence warp (2026-10-28, SatelliteSimTurbulence.cpp): a copy of the composed frame (sampled), set 0 = the
    // UBO, the copy, the cloud composite A / B, the scene depth.
    VkImage turbFrameImg = VK_NULL_HANDLE;
    VmaAllocation turbFrameMem = VK_NULL_HANDLE;
    VkImageView turbFrameView = VK_NULL_HANDLE;
    VkSampler turbFrameSampler = VK_NULL_HANDLE;
    VkExtent2D turbFrameExtent{0, 0};
    VkBuffer turbBuf = VK_NULL_HANDLE;
    VmaAllocation turbMem = VK_NULL_HANDLE;
    void *turbMapped = nullptr;
    VkDescriptorSetLayout turbLayout = VK_NULL_HANDLE;
    VkDescriptorPool turbPool = VK_NULL_HANDLE;
    VkDescriptorSet turbSet = VK_NULL_HANDLE;
    VkPipelineLayout turbPipeLayout = VK_NULL_HANDLE;
    VkPipeline turbPipeline = VK_NULL_HANDLE;
    bool turbWarpActive_ = false;   // this frame runs the pass (set in recordDraw, read by wantsPreUiCopy)
    float turbMaxPx_ = 0.0f;        // the largest rms displacement in view this frame (px; harness state)
    float turbAltFade_ = 1.0f;      // 1 under the air, 0 from orbit
    float turbOctLoPx_ = 0.0f;      // the finest displayed octave's cell (px; harness state)
    double turbClock_ = 0.0;        // SIM seconds x "Turbulence speed" the field evolves on (frozen while paused)
    double twinkleClock_ = 0.0;     // the same x kTwinkleRate, mod 1000 (PointDrawPC::waveTime)
    double turbPrevSimT_ = 0.0;     // last frame's sim time (s since J2000): the clocks advance by its change
    bool turbPrevSimValid_ = false;
    uint64_t turbFrames_ = 0;       // frames the pass ran (harness state)

    // ── Simulation state ──────────────────────────────────────────────────────
    SkyCamera camera;
    // simTime is split into an integer day counter and a double-precision
    // seconds-within-day value.  This avoids accumulated float precision loss
    // when a large J2000 epoch base is added to a small per-frame delta.
    // simSecInDay is re-based to [0, 86400) each frame so it stays small.
    // Use simTimeDouble() wherever a full-precision double is needed.
    int64_t simDayJ2000 = 0;     // integer days since J2000 (2000-01-01 12:00 TT)
    double simSecInDay = 0.0;    // seconds within current day [0, 86400)
    int64_t simInitDayJ2000 = 0; // values at construction — used for display
    double simInitSecInDay = 0.0;
    // Bug fix: this was 1 ("10x"), so a launch that never touched settings.json's "time" key
    // (or replayed the intro, which doesn't re-run loadSettings) came up at 10x instead of the
    // intended 1x default — the inconsistency the user reported ("time base doesn't seem to be
    // consistently set on bootup"). loadSettings() still overrides this with whatever was
    // persisted; this is only the compiled-in fallback.
    int timeScaleIdx = 0;
    bool timePaused = false;
    float timeDir = 1.0f; // +1 = forward, -1 = reverse
    // Observer position/facing in Earth-fixed ECEF — canonical movement state.
    // obsLatDeg / obsLonDeg are display caches derived each frame; camera.azDeg is also derived.
    // Initial: lat=67°S lon=67°W, facing north.
    //   obsDir    = (cos(-67°)cos(-67°), cos(-67°)sin(-67°), sin(-67°))
    //             ≈ (0.1527, -0.3596, -0.9205)
    //   obsFacing = (-sin(-67°)cos(-67°), -sin(-67°)sin(-67°), cos(-67°))
    //             ≈ (0.3596, -0.8473, 0.3907)
    glm::vec3 obsDir = {0.1527f, -0.3596f, -0.9205f}; // unit position vector
    glm::vec3 obsFacing = {1, 0, 0};                  // unit tangent (forward direction, north)
    float obsLatDeg = -67.0f;                         // display cache — derived from obsDir
    float obsLonDeg = -67.0f;                         // display cache — derived from obsDir
    bool cloudMarchTargetsClear = false;              // cloudMarchTargetA/B hold "no cloud" (Potato skips cloud_march.comp)
    bool satFlareIdleCleared = false;                 // glowBuf/oceanGlintBuf emptied while no satellite is active
    // Phase 6: exact sat_orbit/sat_flare/city_sprites reuse when paused + still (all tiers), and 2-frame
    // half-rate stagger on Low preset at 1x real-time (when observer is still and no meshes/beams active).
    uint64_t satOrbitLastFullHash = 0;
    uint64_t satOrbitLastSlowHash = 0;
    glm::vec3 satOrbitLastObsDir{0.0f}, satOrbitLastFwd_{0.0f};
    glm::dvec3 satOrbitLastEye_{0.0};
    float satOrbitLastObsH = -1e9f;
    uint32_t satOrbitCacheFrames = 0;
    bool satOrbitSkippedLast = false; // as often in a row as may be (one frame, on a phone high up more)
    int satOrbitSkips_ = 0;
    uint64_t satOrbitLastEased_ = 0;     // a phone's: phoneGateStep's when the list was made
    std::vector<float> phoneGateWas_;    // the naked-eye gate as it was at the last step of phoneGateStep
    uint32_t phoneGateSteps_ = 0;
    uint32_t phoneGateStep(float cluster); // one more each time a value of the gate (skyGateGrid_, skyGateLimMag_, SatOrbitPC::gateClusterRad) has moved by 0.3%
    bool sceneDepthHoldsNoSurface = true;             // sceneDepthImg/QImg hold kNoSurfaceT (created so; knockout 1024)
    uint64_t sceneDepthHoldHash = 0;                  // still-camera hash for true-surface raster depth hold
    bool sceneDepthHoldValid = false;
    std::array<float, 16> sceneDepthStillKey{};       // what a phone's image was made for, and when (< 0: make it)
    glm::mat4 sceneDepthStillView{0.0f};
    glm::vec4 sceneDepthStillKeyEye{0.0f};
    bool sceneDepthSharedSun = false;                 // the image's Sun shadows are one in four texels' (the camera was moving)
    glm::vec3 sceneDepthStillSun{0.0f};
    double sceneDepthStillAt = -1.0;
    uint32_t sceneDepthStillPhase = 0;                // the sky TAA's jitter (0-15) the raster under it was drawn with
    // The phone's small sky in a view that stands still: its colours are a function of the eye, the view, the Sun, the exposure and
    // its table, none of which moves, and the upscaler has gathered its samples. The ground's raster, the sky, the airglow and the
    // upscaler then run every eighth frame (sooner when the waves, the Sun, the exposure or the table moved by what shows); the satellites, stars,
    // lights and the interface are drawn over the kept picture every frame.
    bool skyHold_ = false;             // this frame keeps the picture
    bool skyRested_ = false;           // the last one did
    int skySettled_ = 0, skyKept_ = 0; // drawn since the view last changed; kept since the last drawn
    int skyKeepMost_ = 7;              // so many in a row: 1 with an aurora or a beam in the view
    glm::vec3 skyDrawnSun_{0.0f};
    float skyDrawnExposure_ = 0.0f;
    uint32_t skyDrawnBakes_ = 0;
    double skyDrawnSimS_ = 0.0;
    uint32_t skyKeptN_ = 0, skyDrawnN_ = 0; // (harness `state`: sky_kept)
    std::map<std::string, uint32_t> skyDrawnWhy_;
    float obsTerrainH = 0.0f;                         // terrain elevation at observer lat/lon (m)
    float obsHeightOffset = 0.0f;                     // user-controlled height above terrain (m, Q/E/Z)
    // The eye's distance from the Earth's centre, as the shaders place it: max(ground, height offset)
    // + 2 m (observerEffHeight). The satellites' ENU frame (obsECI) and every CPU evaluator use this;
    // until review 7 they used R + ground + offset, a different eye by the ground height, so over
    // mountains the beams and satellites sat ~km off the drawn scene and jumped as the ground changed.
    // The ground is the GPU's detailed ground under the eye (terrainFrameBuf .y, last frame's) when there is one, the 18-km
    // CPU DEM (obsTerrainH) only before the first readback: 2026-10-22 (issue 20261022_174155), at 62.5 N 139.9 E the DEM
    // read 2324 m over real ground at 1872 m, so a climb from 1872 to 2250 m left this eye pinned at 2324 m (the sky TAA saw
    // no motion and ghosted every edge; satellites, beams and lights sat 450 m off the drawn scene).
    float obsGroundM() const
    {
        // (Following: the GPU's ground is under the camera, not the parked observer this may be asked about.)
        return (!followActive && terrainFrameMapped && std::isfinite(terrainFrameMapped[1]) && terrainFrameMapped[1] > -500.0f)
                   ? terrainFrameMapped[1] : obsTerrainH;
    }
    float obsEyeRadiusM(float heightOffset) const { return (float)satphot::kEarthRadiusM + std::max(obsGroundM(), heightOffset) + 2.0f; }
    float obsEyeRadiusM() const { return obsEyeRadiusM(obsHeightOffset); }
    // The observer every readout describes (magnitude, elevation, extinction, the Info window, the 3D view's "you"
    // marker, picks "high in your sky"): Go to MOVES the observer, so while following it is the camera
    // (followObsEcef); only the last ground position is remembered (followSavedObsDir / Height: Exit / Return home,
    // settings.json). 2026-10-28, issue 20261028_223234: the readouts used that parked ground position (a "ghost"
    // ground observer), so a satellite beside the camera read "below your horizon".
    glm::dvec3 readoutObsEcef() const;
    glm::dvec3 readoutObsEci(double tJ2000) const;
    // 2026-08-09 (in-app finding: beam/cloud-glow ground spots visibly "drag" behind the observer
    // while moving): satENU/reflectDirENU/targetENU read back from reflectBeamsBuf each frame are
    // expressed in the East/North/Up basis at whatever obsDir PRODUCED them (beam_self_march.comp's
    // own push-constant fill, one frame ago) — that basis ROTATES as obsLatDeg/obsLonDeg change via
    // WASD movement, so reinterpreting last frame's ENU numbers against this frame's obsPos without
    // re-projecting them is a real rotation error, not just ordinary 1-frame staleness. These cache
    // exactly the obsDir/obsEffH that produced the data currently sitting in reflectBeamsMapped, so
    // recordCompute's readback loop can un-rotate it into the current frame's basis before use.
    // Defaulted to match obsDir/0 so the very first frame's correction is a no-op.
    // Frames in flight (2026-10-25): one per frame slot, the values of the frame whose beams the slot's
    // readback holds (written when a frame is recorded, read at the top of the slot's next frame).
    glm::vec3 lastBeamObsDirS[VulkanContext::kMaxFramesInFlight] = {{0.1527f, -0.3596f, -0.9205f},
                                                                   {0.1527f, -0.3596f, -0.9205f}};
    float lastBeamObsEffHS[VulkanContext::kMaxFramesInFlight] = {};
    double lastBeamObsRadiusS[VulkanContext::kMaxFramesInFlight] = {}; // the obsECI radius (0 = none yet)
    // Persistent cloud-light pools (2026-08-12) — see TrackedBeamLight's own comment for the whole
    // design. Two pools with independently reserved eviction budgets, exactly as the previous
    // per-frame build had, so a busy target's summed intensity can never starve lone transiting
    // beams out of the list. NOTE these are the one piece of cross-frame state in this subsystem;
    // everything else in the readback loop is rebuilt from scratch each frame. rebase() must NOT be
    // applied to them — they are stored in Earth-fixed ECEF precisely so that they need no such
    // correction (the 2026-08-11 revert is the cautionary tale).
    TrackedBeamLight trackedClusters[kMaxClusterCloudLights]{};
    TrackedBeamLight trackedIndividuals[kMaxIndividualCloudLights]{};
    // key -> slot+1 (0 = empty), rebuilt from live slots at the top of every build.
    uint32_t trackedClusterHash[kTrackedLightHashSize]{};
    uint32_t trackedIndividualHash[kTrackedLightHashSize]{};
    // Live-slot counts, for the Beams settings tab's diagnostics readout.
    int lastClusterLightCount = 0;
    int lastIndividualLightCount = 0;
    uint32_t activeSatCount = 0;
    uint32_t visibleCount = 0;   // compact-list length (above-horizon, enabled), one frame stale
    uint32_t gpuSatCount = 0;    // in-frustum sats written to GPU buffer
    float loopMs = 0.0f;         // satellite loop time last frame (milliseconds)
    float peakMagnitude = 99.0f; // brightest steady-state sat magnitude this frame

    // ── GPU frame timing (perf HUD, Display settings tab) ──────────────────────
    // EMA-smoothed breakdown of ctx.timestampMs, updated once per frame in
    // updateGpuTimingStats(). One-frame-stale by construction (same pattern as
    // peakMagnitude above): App resolves the query pool right after the fence wait,
    // before buildUI/recordCompute run, so these hold the previous completed frame's
    // GPU time when buildUI reads them, and get refreshed for the following frame's
    // display at the top of recordCompute().
    // The bucket count and the keys every JSON writer uses (the harness `perf` / `state`, perf snapshots, the
    // knockout sweep). Order = gpuMsSmoothed[]'s: the eight slot-to-slot buckets of VulkanContext's table, then
    // the three taken out of them (env probes + mesh scene out of scene depth, sharp reflections out of flare).
    static constexpr int kGpuBuckets = 11;
    static constexpr const char *kGpuBucketKeys[kGpuBuckets] = {
        "scene_depth", "beam_cloud_block", "orbit_compute", "cloud_march", "flare_compute", "sky_background_draw",
        "satellite_star_draw", "ui_overlay", "env_probes", "mesh_scene", "sharp_refl"};
    bool meshProbeStampWritten_ = false; // recordMeshScene wrote timestamp slot 10 this frame
    float gpuMsSmoothed[kGpuBuckets] = {}; // order: kGpuBucketKeys; kPerfLabels[] mirrors it
    float gpuMsTotalSmoothed = 0.0f; // whole-frame GPU time
    // UNSMOOTHED copies of the same eight deltas, written by the same updateGpuTimingStats() call.
    // The EMA above exists so the HUD numbers don't flicker; the automated knockout sweep wants
    // the opposite (a clean per-frame sample it can average over its OWN fixed window), and reading
    // an EMA there would have meant either waiting out its ~40-frame settle at every one of the
    // sweep's kDebugToggleCount+1 steps or silently letting the previous step bleed into the next.
    float gpuMsRaw[kGpuBuckets] = {};
    float gpuMsRawTotal = 0.0f;

    // ── CPU frame timing (2026-08-10) ─────────────────────────────────────────
    // The GPU side of the Anchorage worst-case work brought Medium to 15.5 ms GPU, at which point
    // the Release wall-clock frame was 18.3 ms — a ~2.8 ms non-GPU remainder that was NEARLY
    // IDENTICAL at Planetarium (2.73 ms against a 6.0 ms GPU frame, i.e. 31% of that frame). Fixed
    // per-frame cost that doesn't scale with rendering load is exactly the shape the GPU timestamp
    // buckets were built to expose, and nothing equivalent existed on the CPU side — so the
    // remainder was a single opaque number and any attempt to shrink it would have been guesswork.
    // This is the same instrument, same conventions: raw per-frame values, an EMA for the HUD, and
    // the sweep/snapshot logging the raw ones.
    //
    // ONE-FRAME-STALE, and deliberately so: timers accumulate into cpuAccumMs[] as the frame runs,
    // and beginCpuFrameTiming() (first thing in buildUI, the first sim call of a frame) publishes
    // the completed previous frame into cpuMsRaw[]/cpuMsSmoothed[] and clears the accumulator. That
    // matches gpuMsRaw[]'s own staleness, so a sweep step samples a CPU frame and a GPU frame from
    // the same moment rather than one lagging the other.
    enum CpuBucket
    {
        CPU_BUILD_UI = 0,     // Clay layout for the whole HUD/settings window
        CPU_UPDATE_POSITIONS, // sun/moon/planets/observer basis (O(1), not per-satellite)
        CPU_BEAM_READBACK,    // reflectBeamsBuf readback + sort + clustering + ground-beam top-K
        CPU_UPDATE_STARS,     // per-star ENU + suppression chain over the catalogue
        CPU_LIGHT_DOME,       // updateLightPollutionDome's 16 sectors x 4 radii
        CPU_UPDATE_PLANETS,   // 6 planets, render-ready entries
        CPU_ORBIT_REBAKE,     // uploadSatOrbits(): the 7-sim-day orbit rebake (every ~2 frames at 1 yr/s)
        CPU_KESSLER,          // the cascade's main-thread side: taking the worker's batches, the uploads
        CPU_LAUNCHES,         // launches: the schedule, the trains' and retirees' records, rockets and plumes
        CPU_COUNT,
    };
    float cpuAccumMs[CPU_COUNT] = {};    // accumulating, current (incomplete) frame
    float cpuMsRaw[CPU_COUNT] = {};      // last COMPLETE frame, unsmoothed — sweep reads this
    float cpuMsSmoothed[CPU_COUNT] = {}; // EMA, for the HUD
    void beginCpuFrameTiming();

    // Scoped accumulator. Deliberately adds rather than assigns, so a bucket whose work happens in
    // several places (or inside a loop) can be timed with several instances in the same frame.
    struct CpuTimer
    {
        float *acc;
        std::chrono::steady_clock::time_point t0;
        explicit CpuTimer(float &a) : acc(&a), t0(std::chrono::steady_clock::now()) {}
        ~CpuTimer()
        {
            *acc += std::chrono::duration<float, std::milli>(
                        std::chrono::steady_clock::now() - t0)
                        .count();
        }
        CpuTimer(const CpuTimer &) = delete;
        CpuTimer &operator=(const CpuTimer &) = delete;
    };

    // ── Perf knockout toggles (profiling-only; not persisted) ──────────────────
    // Bitmask sent to sat_sky.frag as SatDrawPC::debugDisableMask, so the individual cost of
    // the terrain march / atmosphere loop / sun optical-depth sub-march / ocean sky-reflection
    // loop / airglow-red supplemental march / aurora curtain march / cloud self-shadow light cone
    // / Reflect-Orbital beams / cloud shadow map can be measured in isolation via gpuMsSmoothed
    // deltas, without needing a GPU capture tool. See the dbgSkip* helpers near the top of
    // sat_sky.frag for the bit assignments (1,2,4,8,16,32); bit 64 (cloud self-shadow cone) and
    // bit 128 (Reflect-Orbital beam volumetric term) are checked directly in cloud_march.comp;
    // bit 128 (beam ground-spot term) and bit 256 (cloud shadow map) are also checked in
    // sat_sky.frag (128 gates both consumers of the same feature, checked in both shaders).
    // Bit 512 gates the beam_self_march.comp DISPATCH itself (2026-08-09 — repurposed from
    // beam_cloud_block.comp's own identical producer-side skip bit, now retired along with that
    // pass), in recordCompute() — no shader reads it. Bits 256 and 512 are the two producer-side
    // knockouts; every other bit disables a consumer block inside a shader.
    //
    // 2026-08-10 (Anchorage worst-case profiling session) added four bits for blocks that had no
    // knockout at all and were therefore permanently invisible inside a lumped timestamp bucket:
    // 8192 = the per-pixel Reflect-Orbital beam POINTING-RAY loop in cloud_march.comp (up to 2048
    // iterations per half-res pixel; bit 128 never reached it — CLAUDE.md flagged that gap and this
    // closes it), 16384 = cirrusMarchCS, 32768 = cloudMarchCS (the volumetric low/mid march itself),
    // 65536 = sat_sky.frag's unconditional 64-bin satellite sky-glow loop. 8192 and 65536 are also
    // the two blocks no graphics preset could reach, so they were paid in full even at Planetarium.
    //
    // Bit 1048576 (2026-09-23) is the Phase 3b occlusion between satellite parts in sat_orbit.comp;
    // it reaches the shader through GpuSatTypeHeader::occlusionOn, not through any UBO.
    //
    // The authoritative bit/label/json-key table is kDebugToggles at the top of SatelliteSimUI.cpp.
    uint32_t debugDisableMask = 0;
    static constexpr uint32_t kDebugBitSatOcclusion = 1048576u;
    static constexpr uint32_t kDebugBitMeshes = 2097152u; // Phase 4c: no satellite meshes in the scene
    // No meshes: the knockout and Potato (262144: sat_sky_minimal.frag has no mesh composite). SKY_LITE
    // (524288) draws them since 2026-11-21 (issue_20261121_160405: its sky shader composites the mesh targets), but
    // without env probes or sharp reflections (kNoEnvBits: each is a render of the FULL sky shader from the
    // satellite, which that tier exists to avoid; the models take the analytic Earth light of earth_env.glsl).
    static constexpr uint32_t kNoMeshBits = kDebugBitMeshes | 262144u;
    static constexpr uint32_t kNoEnvBits = kNoMeshBits | 524288u;
    // Occlusion between satellite parts (View popup & Photometry tab "Part occlusion",
    // persisted as photometry.sat_part_occlusion): 0 = Off, 1 = Starmind (default), 2 = All.
    // The knockout bit above can still force it off while this is on (profiling A/B).
    int satPartOcclusion = 1;
    float orbitDeltaTLo = 0.0f; // low half of this frame's orbit deltaT (GpuSatTypeHeader::deltaTLo)
    int satOcclusionMode() const
    {
        if (phone::active()) // none on a phone, whatever the setting says (up to 39,000 satellites ask at dusk: 1.1 s a frame on an S22)
            return 0;
        return (debugDisableMask & kDebugBitSatOcclusion) == 0 ? std::clamp(satPartOcclusion, 0, 2) : 0;
    }
    bool satOcclusionActive() const
    {
        return satOcclusionMode() > 0;
    }
    bool satOcclusionForType(const SatelliteType &type) const
    {
        const int m = satOcclusionMode();
        return m > 0 && !type.occlusion.occluders.empty() && (m >= 2 || type.isStarmindModel());
    }
    // Occlusion is skipped for satellites fainter than this, unoccluded (see occlusionFluxFloor).
    static constexpr double kOcclusionMagFloor = 10.0;
    // That magnitude in raw effectFlare units (0.008 = mag 6, brightnessScale applied).
    static double occlusionFluxFloor(float brightnessScale)
    {
        return 0.008 * std::pow(10.0, -0.4 * (kOcclusionMagFloor - 6.0)) * brightnessScale;
    }

    // ── Automated knockout sweep (profiling-only) ──────────────────────────────
    // "Run knockout sweep" (Display tab) walks the kDebugToggles table on its own — baseline first,
    // then one step per bit — holding each mask for a fixed frame window and averaging gpuMsRaw[]
    // over it, then appends ONE profile_log.jsonl record carrying every step's bucket breakdown
    // plus its delta against the baseline.
    //
    // Why this exists: doing it by hand is ~18 checkbox toggles x 8 numbers read off a HUD, which is
    // both slow and unreliable — the scene has to hold still for the whole session or the steps
    // aren't comparable, and the HUD values are EMA-smoothed, so a hand capture taken too soon
    // after a toggle silently reads a blend of two configurations. The sweep pauses sim time for
    // its duration (restored afterwards) so every step measures the same frame.
    //
    // THE BASELINE IS THE CURRENT MASK, NOT ZERO — this was a real defect in the first version
    // (2026-08-10) and is the single thing most likely to be "fixed" back into a bug. Zeroing the
    // mask for the baseline means that on any preset which knocks effects out (Planetarium disables
    // eight of them; Low three), the sweep silently RE-ENABLES all of them and then measures the
    // cost of removing each one again. That is a valid cost table for "this preset's slider values
    // with every effect on", but it is NOT a profile of the preset as shipped, and it inflates the
    // baseline — the Planetarium sweep read 18.73 ms against a real 10.4 ms. Anchoring to the live
    // mask instead makes every step answer the question actually being asked: "of what this preset
    // still renders, what does each piece cost me?" Bits already set in the baseline have nothing
    // left to remove, so they are skipped outright and reported as already_disabled rather than
    // logged as a meaningless ~0 ms row.
    //
    // kDebugToggleSlots sizes hovDebugToggle[] and the accumulators below; the static_assert in
    // startKnockoutSweep() keeps it honest.
    static constexpr int kDebugToggleSlots = 25;
    static constexpr int kSweepSettleFrames = 6;  // discard after a mask change — covers the
                                                  // one-frame-stale timestamp readback plus a
                                                  // little driver/clock hysteresis
    static constexpr int kSweepSampleFrames = 24; // then average this many consecutive frames
    // A sweep now measures the baseline TWICE — step 0 at the start and one extra step at the end,
    // both with the baseline mask — and logs the pair plus their drift. Two reasons, both seen in
    // real captures: (1) the 2026-08-10 Release Medium sweep showed a systematic ~+0.32 ms
    // orbit_compute delta on ten unrelated knockout rows, i.e. the FIRST window alone was elevated,
    // which silently inflates every cost_ms by the same amount; (2) "the scene drifted between
    // captures" has been the standing caveat on every cross-sweep comparison this session, and a
    // start/end pair measures that drift instead of leaving it to be argued about. Large drift
    // means the whole sweep is suspect and should be retaken.
    bool sweepActive = false;
    int sweepStep = 0;           // 0 = baseline, 1..sweepBitCount = sweepBits[step-1],
                                 // sweepBitCount+1 = baseline re-measure
    int sweepFrame = 0;          // frames elapsed within the current step
    uint32_t sweepSavedMask = 0; // the baseline mask — restored when the sweep finishes
    // Indices into kDebugToggles for the rows this sweep will actually measure: everything NOT
    // already disabled by sweepSavedMask. Sized for the whole table (the mask==0 case).
    int sweepBits[kDebugToggleSlots] = {};
    int sweepBitCount = 0;
    bool sweepSavedPaused = false;
    // Sized +2, not +1: baseline, every measured bit, and the trailing baseline re-measure.
    float sweepAccum[kDebugToggleSlots + 2][kGpuBuckets] = {}; // [step][bucket] running sum, ms
    float sweepAccumTotal[kDebugToggleSlots + 2] = {};
    // CPU wall-clock frame time, averaged over the SAME windows as the GPU buckets. Originally the
    // record carried only `cpuDt` — a single instantaneous frame sampled on whichever frame the
    // sweep happened to finish, right after a mask change, while every GPU number beside it was a
    // 24-frame average. Comparing the two produced a GPU-vs-CPU gap that jumped around by several
    // ms between otherwise-identical captures. Now that the GPU side of the Anchorage work is done
    // and CPU frame time is the binding constraint, that scalar has to be measured as carefully as
    // the GPU ones are.
    float sweepAccumCpu[kDebugToggleSlots + 2] = {};
    // Per-bucket CPU breakdown, same windows again. A knockout bit should barely move these (they
    // are almost all GPU-independent work), so a row that DOES move one is telling you the bit has
    // a CPU-side consumer you didn't know about — which is the other half of why this is logged.
    float sweepAccumCpuBucket[kDebugToggleSlots + 2][CPU_COUNT] = {};
    bool hovRunSweep = false;
    float sweepDoneMsgTimer = 0.0f; // seconds remaining to show the "Sweep saved" confirmation
    // NAME IS STALE, BEHAVIOR IS NOT A BUG — read this before "fixing" the default again. This
    // started as a literal debug-only visualization (a green line) back when the volumetric tube
    // it now replaces was live. When that tube was thrown out for graphics/perf reasons, this ray
    // was reworked in a later session (realistic color, altitude attenuation) into THE actual beam
    // visual — it is the genuine, production Reflect-Orbital beam rendering now, not a diagnostic
    // overlay, and correctly defaults to true. (A same-session pass mistakenly "fixed" this to
    // false, reasoning from the still-stale shader-side header comment in cloud_march.comp that
    // calls it "Opt-in and off by default" — reverted; see BEAM_CLOUD_PLAN.md 2026-08-09.) It
    // draws each active beam's ACTUAL current mirror-pointing direction as a long ray, occluded by
    // terrain ONLY — genuinely no cloud awareness at all, which is the real, still-open bug (this
    // ray is what a player actually sees, so its lack of cloud occlusion is why beams read as
    // passing straight through cloud regardless of the ground-spot/glow fixes elsewhere). Being
    // replaced by the per-beam march project — see BEAM_CLOUD_PLAN.md. Not persisted to
    // settings.json (unlike debugDisableMask, which is).
    // See GpuReflectBeam::reflectDirENU and cloud_march.comp (C12 follow-up #12).
    bool showBeamDebugRays = true;

    // ── Sky glow SSBO ─────────────────────────────────────────────────────────
    // Written by sat_flare.comp each frame via binned atomicMax; read by sat_sky.frag.
    VkBuffer glowBuf = VK_NULL_HANDLE;
    VmaAllocation glowMem = VK_NULL_HANDLE;
    void *glowMapped = nullptr;
    // Frames in flight: the readback ids (VulkanContext::readbackCreate) behind glowMapped / reflectBeamsMapped /
    // beamGlowDomeMapped; recordFrameReadbacks records their copies.
    int rbGlow = -1, rbReflectBeams = -1, rbBeamGlowDome = -1;

    // ── Light pollution dome SSBO ─────────────────────────────────────────────
    // Host-visible, updated each frame by updateLightPollutionDome() (CPU); read by
    // sat_flare.comp (satellites) and directly by updateStars() (stars, no upload needed —
    // same array, CPU already has it). 16 azimuth sectors (bumped from 8 — session 26 follow-up:
    // 8 hard-edged 45° wedges showed visible blocky transitions over wide, fairly uniform bright
    // regions like Europe); both consumers additionally interpolate between sector centers rather
    // than hard-binning, so this no longer needs to match GlowBuf's own (unrelated) 8-sector
    // azBin scheme — decoupled on purpose.
    static constexpr int kNumLightSectors = 16;
    VkBuffer lightDomeBuf = VK_NULL_HANDLE;
    VmaAllocation lightDomeMem = VK_NULL_HANDLE;
    void *lightDomeMapped = nullptr;
    float lightDomeAz[kNumLightSectors]{}; // CPU-side copy, shared with updateStars()
    // Second half of lightDomeBuf (which is therefore 2*kNumLightSectors floats, not
    // kNumLightSectors): the DARK-SKY dome. Same 16 sectors, but each entry is a normalized [0,1]
    // "how far from pristine toward inner-city" figure — the RAW, pre-lightPollutionGain city
    // brightness log-mapped against mwPollutionThresholdLo/Hi and then temporally eased with
    // mwFadeInTimeS/mwFadeOutTimeS. Consumed by sat_sky.frag (Milky Way, zodiacal) and
    // cloud_march.comp (aurora) through darkSkySkyMag() in shaders/include/darksky.glsl.
    //
    // A separate half rather than a second buffer: it is the same conceptual dome sampled by the
    // same sector geometry, every consumer that wants one already binds this buffer, and
    // sat_flare.comp needs no change at all because it declares only the first 16 floats (trailing
    // storage-buffer data is simply not read). Grown to 32 rather than reusing lightDomeAz because
    // the two halves must NOT be the same numbers: satellites/stars want the gain-scaled linear
    // value, dark-sky features want the ungained log-mapped one — that decoupling is deliberate
    // and predates this (see mwPollutionThresholdLo/Hi).
    //
    // Replaces mwPollutionRaw + mwSuppressEased, which together were a MAX over all 16 sectors
    // eased into one non-directional scalar — i.e. a city on the north horizon suppressed the dark
    // southern zenith identically. Easing moved here, onto the dome ITSELF (the input), so the
    // hysteresis still does its job without flattening the direction information out of it.
    float lightDomeEasedAz[kNumLightSectors]{};
    // The skyglow model (2026-10-28, CLAUDE.md "Light Pollution Dome"): every lit texel of the night map within 300 km
    // (assets/textures/skyglow_sources.bin, tools/make_skyglow_sources.py) summed with a Walker's-law kernel into the
    // ARTIFICIAL / natural sky brightness ratio: skyglowZ at the zenith, skyglowD[s] each sector's directional excess
    // (shaders/include/darksky.glsl darkSkyArtRatio: ratio = Z iso(el) + D(az) dome(el)). *Eased are the eased values
    // (mwFadeIn/OutTimeS); the GPU gets them x skyglowGain (lightDomeEasedAz[] = D, buffer float 32 = Z).
    struct SkyglowSrc { uint16_t loc; uint16_t groundM; float flux; };
    std::vector<SkyglowSrc> skyglowSrc;
    std::vector<uint32_t> skyglowTileOff;
    int skyglowW = 0, skyglowH = 0, skyglowTile = 64;
    float skyglowZ = 0.0f, skyglowD[kNumLightSectors]{};          // this place's target
    float skyglowZEased = 0.0f, skyglowDEased[kNumLightSectors]{};
    double skyglowLastLat = 1e9, skyglowLastLon = 1e9;
    float skyglowLastAlt = -1e9f;
    float skyglowGain = 1.0f;          // "Skyglow (x calibrated)", photometry.skyglow_gain
    double skyglowMs = 0.0;            // the last recompute's cost
    int skyglowSourcesUsed = 0;
    void loadSkyglowSources();
    void computeSkyglow(double latDeg, double lonDeg, float altM, float &Z, float *D, int *nUsed) const;
    // The sky in a direction (ENU), ratio artificial / natural, from the eased values x gain (the CPU mirror of
    // darkSkyArtRatio).
    float skyglowRatioAt(float bearingRad, float z) const;
    VkDescriptorSetLayout skyDescLayout = VK_NULL_HANDLE;
    VkDescriptorPool skyDescPool = VK_NULL_HANDLE;
    VkDescriptorSet skyDescSet = VK_NULL_HANDLE;
    // Noise texture (binding 1): RGBA PNG tiled for lens-flare angular corona variation.
    VkImage noiseTex = VK_NULL_HANDLE;
    VmaAllocation noiseTexMem = VK_NULL_HANDLE;
    VkImageView noiseTexView = VK_NULL_HANDLE;
    VkSampler noiseSampler = VK_NULL_HANDLE;
    // Moon texture (binding 2): near-side face disc image for surface detail.
    VkImage moonTex = VK_NULL_HANDLE;
    VmaAllocation moonTexMem = VK_NULL_HANDLE;
    VkImageView moonTexView = VK_NULL_HANDLE;
    // The Moon's albedo + LOLA elevation map (binding 2 since 2026-10-27; tools/make_moon_maps.py). moonTex above is the
    // old face-on photo, kept for Potato's sat_sky_minimal.frag (updateMoonDescriptor swaps binding 2) and as the map's
    // fallback.
    VkImage moonMap = VK_NULL_HANDLE;
    VmaAllocation moonMapMem = VK_NULL_HANDLE;
    VkImageView moonMapView = VK_NULL_HANDLE;
    VkSampler moonMapSampler = VK_NULL_HANDLE;
    uint32_t moonMapW = 0, moonMapH = 0;
    bool moonDescLegacy = false;
    void createMoonMap(VulkanContext &ctx, const std::vector<unsigned char> &legacy, int lw, int lh);
    void updateMoonDescriptor(VulkanContext &ctx, bool legacy);
    // Potato's sky tables (potato_sky.comp; SatelliteSimCloudsV2.cpp): one small picture with the full sky's colours, read by
    // sat_sky_minimal.frag at binding 15 (the city detail map's while any other sky is drawn). == include/potato_sky.glsl
    static constexpr uint32_t kPotatoSkyW = 64, kPotatoSkyH = 198, kPotatoSkyRowA = 64;
    VkImage potatoSkyImg = VK_NULL_HANDLE;
    VmaAllocation potatoSkyMem = VK_NULL_HANDLE;
    VkImageView potatoSkyView = VK_NULL_HANDLE;
    VkSampler potatoSkySampler = VK_NULL_HANDLE;
    VkDescriptorPool potatoSkyPool = VK_NULL_HANDLE;
    VkDescriptorSet potatoSkySet = VK_NULL_HANDLE;
    VkPipeline potatoSkyPipeline = VK_NULL_HANDLE;
    bool potatoSkyBound = false;                 // binding 15 holds the table
    bool potatoMesoBound = false;                // binding 8 holds the clouds' cells (cv2MesoTex)
    std::vector<float> potatoSkyKey[2];          // what the sky rows / the rows under them were baked with
    uint32_t potatoSkyBakes = 0, potatoSkyCause = 0;   // (harness `state`: how often, and the key's number that moved most)
    bool ensurePotatoSky(VulkanContext &ctx);
    void updatePotatoDescriptor(VulkanContext &ctx, bool potato);
    bool cv2SunLutStale() const;
    void recordSunLut(VkCommandBuffer cmd);
    void recordPotatoSky(VkCommandBuffer cmd, VulkanContext &ctx, CloudMarchPC cpc);
    void recordPotatoTable(VkCommandBuffer cmd, CloudMarchPC cpc);   // (its bake, once the frame's cloud parameters are filled)
    VkSampler moonSampler = VK_NULL_HANDLE;
    // Earth day texture (binding 3): 8K equirectangular colour map.
    VkImage earthDayImg = VK_NULL_HANDLE;
    VmaAllocation earthDayMem = VK_NULL_HANDLE;
    VkImageView earthDayView = VK_NULL_HANDLE;
    VkSampler earthDaySampler = VK_NULL_HANDLE;
    uint32_t earthDayMips = 1;
    // Earth night texture (binding 4): 8K equirectangular night-lights map.
    VkImage earthNightImg = VK_NULL_HANDLE;
    VmaAllocation earthNightMem = VK_NULL_HANDLE;
    VkImageView earthNightView = VK_NULL_HANDLE;
    VkSampler earthNightSampler = VK_NULL_HANDLE;
    uint32_t earthNightMips = 1;
    // City-detail world-fixed offset (metres): the observer's own cumulative north/east
    // displacement, accumulated every frame from consecutive obsLatDeg/obsLonDeg deltas. Added
    // to hitPt.xy in sat_sky.frag's "City detail texture blend" to cancel that coordinate's
    // observer-relative drift with a plain translation — see the comment there for why a
    // translation is sufficient (no basis/anchor-snap machinery needed). Packed into CloudParams
    // pad1/pad2. Double precision on CPU is cheap insurance against long play sessions; only
    // cast to float when uploading.
    double cityOffsetEastM = 0.0;
    double cityOffsetNorthM = 0.0;
    bool cityOffsetInit = false;
    glm::dvec3 cityPrevObsDir = glm::dvec3(0.0, 0.0, 1.0);
    // ── Sky TAA (2026-09-30): the background's temporal anti-aliasing (sky_taa.comp; SatelliteSim.cpp
    // "Sky TAA"). Display tab "Temporal AA (background)", display.sky_taa.
    struct SkyTaaPC
    {
        glm::vec4 c2e[3];   // camera -> ENU rows (this frame)
        glm::vec4 e2p[3];   // this frame's ENU -> last frame's camera, rows
        glm::vec4 eyeDelta; // xyz this eye - last eye (this ENU, m), w history valid
        glm::vec4 cam;      // tan(fovY/2), aspect, new-sample weight still / moving
    };
    static_assert(sizeof(SkyTaaPC) == 128, "SkyTaaPC must be exactly 128 bytes");
    bool skyTaaEnabled = true;
    float skyTaaWeightStill = 0.42f; // (was 0.1, 2026-11-10 bake)
    float skyTaaWeightMoving = 0.49f; // (was 0.35, 2026-11-10 bake)
    // Issue 20261022_174155 (2026-10-22): sky-depth pixels (translucent cloud, haze) and far surfaces take the eye's
    // parallax at this stand-in distance for their history weight / clip while the EYE moves (sky_taa.comp, e2p[1].w).
    // 0 = off (the old behaviour). display.sky_taa_parallax_floor_m.
    float skyTaaParallaxFloorM = 0.0f;   // 0 = off (2026-10-22 run B: the 1500-m floor doubled the climb error vs TAA-off; the eye-height fix is what fixed 174155)
    // Diagnostic (sky_taa.comp's debug modes 1-4; 0 = off). display.sky_taa_debug. Not for users.
    int skyTaaDebug = 0;
    // The sky TAA's eye height from the GPU's detailed ground (issue 20261022_174155; false = the CPU DEM's, the old
    // behaviour, for A/B). display.sky_taa_gpu_eye.
    bool skyTaaEyeFromGpuGround = true;
    bool skyTaaUsedThisFrame = false;
    bool skyTaaColourInPass_ = false;  // .. and the main pass draws it (a phone)
    bool skyTaaHistValid = false;
    int skyTaaHist = 0;
    uint32_t skyTaaFrame = 0;
    glm::mat4 skyTaaPrevView{1.0f};
    glm::dvec3 skyTaaPrevObsDir{0.0, 0.0, 1.0};
    double skyTaaPrevEyeR = 0.0;
    // The sim time the last resolve ran at, and this frame's step (recordCompute): the still flags follow what sim
    // time DID, not the pause flag (a cinematic or a harness path moves it while paused).
    double skyTaaPrevSimT = -1.0;
    float skyTaaFrameDt = 0.0f;
    float skyTaaPrevTanHF = 0.0f, skyTaaPrevAspect = 0.0f;
    VkImage skyTaaColorImg = VK_NULL_HANDLE, skyTaaDepthImg = VK_NULL_HANDLE, skyTaaStencilImg = VK_NULL_HANDLE;
    VmaAllocation skyTaaColorMem = VK_NULL_HANDLE, skyTaaDepthMem = VK_NULL_HANDLE, skyTaaStencilMem = VK_NULL_HANDLE;
    VkImageView skyTaaColorView = VK_NULL_HANDLE, skyTaaDepthView = VK_NULL_HANDLE, skyTaaStencilView = VK_NULL_HANDLE;
    VkFormat skyTaaStencilFmt = VK_FORMAT_UNDEFINED;
    VkImage skyTaaHistColorImg[2] = {}, skyTaaHistDepthImg[2] = {};
    VmaAllocation skyTaaHistColorMem[2] = {}, skyTaaHistDepthMem[2] = {};
    VkImageView skyTaaHistColorView[2] = {}, skyTaaHistDepthView[2] = {};
    VkRenderPass skyTaaRenderPass = VK_NULL_HANDLE;
    VkFramebuffer skyTaaFramebuffer = VK_NULL_HANDLE;
    VkPipeline skyTaaPipeline = VK_NULL_HANDLE;
    VkSampler skyTaaLinearSampler = VK_NULL_HANDLE, skyTaaNearestSampler = VK_NULL_HANDLE;
    VkDescriptorPool skyTaaPool = VK_NULL_HANDLE;
    VkDescriptorSetLayout skyTaaResolveLayout = VK_NULL_HANDLE, skyTaaRestoreLayout = VK_NULL_HANDLE;
    VkPipelineLayout skyTaaResolvePipeLayout = VK_NULL_HANDLE, skyTaaRestorePipeLayout = VK_NULL_HANDLE;
    VkPipeline skyTaaRestoreColourPipeline_ = VK_NULL_HANDLE;
    VkPipeline skyTaaFastPipeline_ = VK_NULL_HANDLE; // a phone's (sky_taa.comp -DTAA_FAST)
    VkPipeline skyTaaResolvePipeline = VK_NULL_HANDLE, skyTaaRestorePipeline = VK_NULL_HANDLE,
               skyTaaRestoreCloudPipeline = VK_NULL_HANDLE;
    VkDescriptorSet skyTaaResolveSet[2] = {}, skyTaaRestoreSet[2] = {};
    // Temporal UPSCALING (2026-10-04): below render scale 100% the sky pass renders into the top-left
    // skyTaaInExtent() of its (full-size) input images with a jitter in INPUT pixels, and the resolve
    // reconstructs the full-resolution frame from it and the history. Nothing is recreated on a scale
    // change (viewport/scissor are dynamic). skyTaaJitterNow = this frame's jitter (input px).
    VkExtent2D skyTaaInExtent(const VulkanContext &ctx) const;
    // What the resolve writes: the screen on a desktop. On a phone a share of it (skyTaaOutWanted: 1.5 x the detail of a
    // monitor per degree of sight), stretched to the screen by the blit: the resolve and its history then cost and hold
    // (1.5 / pxScale)^2 of the full size. The input renders into images of this size, so a scale step allocates nothing.
    VkExtent2D skyTaaOutExtent(const VulkanContext &ctx) const;
    float skyTaaOutWanted() const;
    float skyTaaOutScale_ = 1.0f;    // skyTaaOutWanted() when the images were made
    glm::vec2 skyTaaJitterNow{0.0f};
    bool skyTaaWanted() const;
    void createSkyTaaResources(VulkanContext &ctx);
    void destroySkyTaaResources(VkDevice device);
    bool recordSkyTaa(VkCommandBuffer cmd, VulkanContext &ctx, uint32_t imgIdx);
    bool hovSkyTaa = false;
    double cityPrevObsLatRad = 0.0;
    double cityPrevObsLonRad = 0.0;
    // City day/night detail textures (bindings 14/15): small tileable high-frequency maps,
    // blended onto dayColor/nightColor near cities (see terrain block in sat_sky.frag). Hardcoded
    // tiling scale + distance fade, no CloudParams UBO fields.
    VkImage cityDayDetailImg = VK_NULL_HANDLE;
    VmaAllocation cityDayDetailMem = VK_NULL_HANDLE;
    VkImageView cityDayDetailView = VK_NULL_HANDLE;
    VkSampler cityDayDetailSampler = VK_NULL_HANDLE;
    uint32_t cityDayDetailMips = 1;
    VkImage cityNightDetailImg = VK_NULL_HANDLE;
    VmaAllocation cityNightDetailMem = VK_NULL_HANDLE;
    VkImageView cityNightDetailView = VK_NULL_HANDLE;
    VkSampler cityNightDetailSampler = VK_NULL_HANDLE;
    uint32_t cityNightDetailMips = 1;
    // Earth specular texture (binding 6): 8K R8_UNORM ocean mask (white=ocean, black=land).
    // Used to gate the wave normal + specular glint material on sea-level sphere hits.
    VkImage earthSpecImg = VK_NULL_HANDLE;
    VmaAllocation earthSpecMem = VK_NULL_HANDLE;
    VkImageView earthSpecView = VK_NULL_HANDLE;
    VkSampler earthSpecSampler = VK_NULL_HANDLE;
    uint32_t earthSpecMips = 1;
    // Close-up terrain materials (terrain v2 P3, sky binding 27): RGBA8 2D array, two layers per
    // material (albedo ratio + height; normal XY + roughness + AO), baked by
    // tools/make_terrain_materials.py into assets/textures/terrain_materials.rgba8.
    VkImage terrainMatImg = VK_NULL_HANDLE;
    VmaAllocation terrainMatMem = VK_NULL_HANDLE;
    VkImageView terrainMatView = VK_NULL_HANDLE;
    VkSampler terrainMatSampler = VK_NULL_HANDLE;
    void createTerrainMaterials(VulkanContext &ctx);
    // Major roads for the procedural city lights (.plans/CITIES_PLAN.md, sky binding 28): one uint
    // storage buffer baked by tools/make_city_roads.py (header, lat/lon cell lists, float ECEF segments).
    VkBuffer cityRoadsBuf = VK_NULL_HANDLE;
    VmaAllocation cityRoadsMem = VK_NULL_HANDLE;
    void createCityRoads(VulkanContext &ctx);
    // City lights as satellite point sprites (city_sprites.comp, .plans/CITIES_PLAN.md): appended to
    // the compact visible list after sat_flare.comp; kCitySpriteMax extra slots are reserved there.
    static constexpr uint32_t kCitySpriteMax = 131072;
    static constexpr int kCitySpriteLevels = 7;          // 64 m .. 4096 m cells, reach 8 .. 1024 km (the last
                                                         // level is twice as wide: 4096 m is the anchor)
    VkDescriptorSetLayout citySpriteDescLayout = VK_NULL_HANDLE;
    VkDescriptorPool citySpriteDescPool = VK_NULL_HANDLE;
    VkDescriptorSet citySpriteDescSet = VK_NULL_HANDLE;
    VkPipelineLayout citySpritePipeLayout = VK_NULL_HANDLE;
    VkPipeline citySpritePipeline = VK_NULL_HANDLE;
    bool citySpritePhone_ = false; // built from -DCITY_PHONE (phoneCityBlocks)
    void createCitySprites(VulkanContext &ctx);
    // Earth cloud map (binding 7): 8K R8_UNORM grayscale cloud coverage map.
    VkImage earthCloudsImg = VK_NULL_HANDLE;
    VmaAllocation earthCloudsMem = VK_NULL_HANDLE;
    VkImageView earthCloudsView = VK_NULL_HANDLE;
    VkSampler earthCloudsSampler = VK_NULL_HANDLE;
    uint32_t earthCloudsMips = 1;
    // Cloud 3D noise volume (binding 8): 128³ RGBA Perlin-Worley/Worley, baked once at init.
    VkImage cloudNoiseImg = VK_NULL_HANDLE;
    VmaAllocation cloudNoiseMem = VK_NULL_HANDLE;
    VkImageView cloudNoiseView = VK_NULL_HANDLE;
    VkSampler cloudNoiseSampler = VK_NULL_HANDLE;
    // Cloud/cirrus domain-warp 3D noise volume (cloud_march.comp binding 9): 128³ RGB, tiling
    // period 16 cells, baked once at init. Replaces cloudWarpOffset's old 3 live warpPerlin3
    // calls with a single texture read — see cloud_warp_noise.comp for the tiling/repetition
    // trade-off this bake deliberately accepted.
    VkImage cloudWarpNoiseImg = VK_NULL_HANDLE;
    VmaAllocation cloudWarpNoiseMem = VK_NULL_HANDLE;
    VkImageView cloudWarpNoiseView = VK_NULL_HANDLE;
    VkSampler cloudWarpNoiseSampler = VK_NULL_HANDLE;
    // Aurora 3D noise volume (binding 16): 1024x16x256 RGBA8 — R=curtain fold base,
    // G/B=column-window colA/colB, baked once at init. See aurora_noise.comp.
    VkImage auroraNoiseImg = VK_NULL_HANDLE;
    VmaAllocation auroraNoiseMem = VK_NULL_HANDLE;
    VkImageView auroraNoiseView = VK_NULL_HANDLE;
    VkSampler auroraNoiseSampler = VK_NULL_HANDLE;
    // Milky Way skybox texture (binding 13): 8K equirectangular galactic panorama.
    VkImage milkyWayImg = VK_NULL_HANDLE;
    VmaAllocation milkyWayMem = VK_NULL_HANDLE;
    VkImageView milkyWayView = VK_NULL_HANDLE;
    VkSampler milkyWaySampler = VK_NULL_HANDLE;
    uint32_t milkyWayMips = 1;
    bool milkyWayBaked = false;   // the RGBA16F panorama with milky_way_glow.r16f in A (sat_sky.frag zoom path)
    bool createMilkyWayBaked(VulkanContext &ctx);
    // Cloud params UBO (binding 9): host-visible, persistently mapped, updated each frame.
    VkBuffer cloudParamsBuf = VK_NULL_HANDLE;
    VmaAllocation cloudParamsMem = VK_NULL_HANDLE;
    void *cloudParamsMapped = nullptr;
    // ── Half-resolution cloud march output (C15-perf) ─────────────────────────
    // Written by cloud_march.comp each frame at half ctx.swapExtent; sampled by sat_sky.frag as
    // bindings 10/11 (skyDescSet). Recreated in onResize (swapchain-size-dependent, unlike every
    // other image in this class). Target A: rgb=B_total additive radiance, a=tCloudOcclude.
    // Target B: rgb=A_total multiplicative attenuation, a=cloudBlock sun-dimming scalar.
    VkImage cloudMarchTargetAImg = VK_NULL_HANDLE;
    VmaAllocation cloudMarchTargetAMem = VK_NULL_HANDLE;
    VkImageView cloudMarchTargetAView = VK_NULL_HANDLE;
    VkImage cloudMarchTargetBImg = VK_NULL_HANDLE;
    VmaAllocation cloudMarchTargetBMem = VK_NULL_HANDLE;
    VkImageView cloudMarchTargetBView = VK_NULL_HANDLE;
    VkSampler cloudMarchSampler = VK_NULL_HANDLE; // shared by both targets; resolution-independent

    // ── Clouds v2 (SatelliteSimCloudsV2.cpp, .plans/CLOUDS_V2_PLAN.md) ──────────────────────────
    // Settings (persisted under "clouds_v2"; harness: set clouds_v2.<key> <value>; Clouds tab).
    // The only volumetric cloud renderer since 2026-09-27 (v1's cloudMarchCS was deleted).
    float cv2Coverage = 0.75f;          // x the weather map's brightness before the remap below (was 0.42, 2026-11-15 bake)
    float cv2CoverClear = 0.0f;       // map brightness that is clear sky ... (was 0.0026, 2026-11-10 bake)
    float cv2CoverFull = 0.54f;         // ... and that is overcast (thin cloud is grey in the imagery) (was 0.45, 2026-11-15 bake)
    float cv2Density = 0.5f;           // x every type's extinction (was 1.6, 2026-11-15 bake)
    float cv2Detail = 0.17f;            // erosion detail strength (was 0.18, 2026-12-22 bake)
    float cv2Wobble = 0.2f;           // 3D noise on a column's edge (fraction of the span): bulges, turrets (was 0.21, 2026-11-10 bake)
    float cv2Lean = 0.15f;             // horizontal shift of a tower per metre of height
    float cv2InteriorErosion = 0.41f;  // share of the erosion that applies deep inside a cloud (was 0.66, 2026-12-22 bake)
    float cv2ColumnEdge = 0.5f;        // 1 / the column edge's softness (fraction of the span) (was 1.7, 2026-11-10 bake)
    float cv2AmbientGain = 1.5f;       // sky light (zenith radiance x this) (was 1.7, 2026-11-15 bake)
    float cv2SunGain = 1.0f;
    float cv2MoonGain = 0.47f;          // x the terrain's moonlight (cloud.moonGain) as the night key light (was 0.9, 2026-12-22 bake)
    float cv2BounceGain = 1.8f;        // light reflected up from the ground (was 0.98, 2026-11-15 bake)
    float cv2Powder = 0.23f; // (was 0.21, 2026-11-10 bake)
    float cv2MsExtinction = 0.13f;     // multiple scattering: extinction ratio per octave ... (was 0.19, 2026-11-15 bake)
    float cv2MsStrength = 0.38f;        // ... and contribution ratio per octave (was 0.34, 2026-12-22 bake)
    float cv2PhaseG = 0.37f;            // forward-scattering lobe (silver lining) (was 0.39, 2026-11-15 bake)
    float cv2HistoryWeightMoving = 0.05f; // the same weight once the view moves (parallax past ~2 half-res px)
    float cv2HistoryWeight = 0.039f;     // weight of a new sample over its reprojected history (still view; (was 0.046, 2026-11-10 bake)
                                       // the resolve raises it toward 0.35 with motion)
    float cv2HqHistWeight = 0.0f;       // HQ cinematic export only (cineTick): replaces the still weight per settle frame
                                       // with a running mean's 1/n (and lifts the accumulation cap); 0 = off
    float cv2BeamEyeIrr = 0.0f;           // the Reflect beams' irradiance at the eye (Suns), per frame (rain particles)
    glm::vec3 cv2BeamEyeDir{0.0f, 0.0f, 1.0f};   // its weighted direction to the satellites (ENU)
    float cv2LightLenM = 1000.0f;      // light-march length (was 2500.0, 2026-11-10 bake)
    float cv2LightSteps = 7.0f;
    float cv2LightLodFootprintM = 0.0f;   // past this pixel footprint (m) a 2-step light march; 0 = off (the default since 2026-10-11:
                                          // at a long light march its second step is one sample for kilometres - the main source of grain)
    float cv2ShaftTempC = 15.0f;          // the air 500 m over the ground under the eye (deg C): the shafts' rain / snow
    float cv2SeaTempC = 15.0f;            // the sea-level air temperature under the eye (deg C; the droplet phase's glaciation)
    float cv2EyeTempC = 15.0f;            // the air temperature at the eye (deg C; rain / sleet / snow), per frame
    // Flashes per minute of an ORDINARY cell's full-strength (anvil-reaching) tower; 0 = off. x its storm's kind in the
    // lightning pass (kCv2KindRate: multicell 2, supercell 12, line systems 3, a cyclone's towers 0.35). 3.0 since
    // 2026-11-22 (it was 1.1 for every kind: a supercell flashed once a minute); weather.md "Lightning rates".
    float cv2LightningRate = 3.7f; // (was 3.0, 2026-11-25 bake)
    float cv2LightningGlow = 0.088f;      // the flash's light in the cloud
    float cv2LightningBolt = 1.4f;        // the cloud-to-ground channels (was 1.25, 2026-11-25 bake)
    float cv2LightningSprites = 0.01f;    // chance a ground stroke sets off a red sprite 50-90 km up (0 = never) (was 0.013, 2026-12-22 bake)
    float cv2EvoWindMps = 8.0f;           // the weather map's evolution: its advecting wind (m/s); 0 = static
    float cv2EvoGrowth = 0.043f;           // ... and how much its coverage grows and decays (0 = none) (was 0.12, 2026-11-10 bake)
    float cv2EvoWindowH = 0.1f;            // ... each advected copy's window (h): the displacement's bound (was 0.01, 2026-11-10 bake)
    float cv2EvoDiurnal = 0.6f;           // afternoon convection over land (0 = none)
    float cv2FogAmount = 0.26f;           // fog (cv2FogDust): how readily it forms (0 = none)
    float cv2FogDepthM = 200.0f;          // ... its depth over the smoothed ground (valleys fill deeper)
    float cv2FogDensity = 0.0013f;        // ... its extinction (1/m; ~2.3 km visibility)
    float cv2DustAmount = 0.5f;           // dust over dry land (0 = none)
    float cv2DustHeightM = 1500.0f;       // ... its scale height (m)
    float cv2IceFogAmount = 1.2f;         // ice fog / diamond dust over the ice sheets (0 = none), with ice optics (was 0.42, 2026-11-10 bake)
    float cv2IceFogDensity = 7.2e-4f;     // ... its extinction at the ground (1/m; ~20 km visibility) (was 0.000079, 2026-11-10 bake)
    float cv2DustDensity = 0.00025f;      // ... its extinction at the ground in a full plume (1/m; ~15 km visibility)
    float cv2AdaptiveRate = 0.0f;         // 1 = while moving, full rate only in tiles whose clouds show parallax (dynamic sampling)
    float cv2AdaptiveParallaxPx = 1.6f;   // ... past this many half-res pixels a frame (or history from off screen)
    float cv2HalfRateMoving = 0.0f;       // 1 = where the march would run at full rate, half (a checkerboard)
    // EXPERIMENT (2026-10-21, .plans/CLOUD_REBUILD_PLAN.md S1): the cloud density clipmap. Coarse march steps skip the field
    // in known-empty cells. 0 off, 1 = 9-point bake, 2 = 36-point bake (the measured choice: -4..-9 ms below orbit at full
    // rate, harness_runs/s0). Off until judged in motion.
    // (2026-11-11, hurrperf, issue_20261111_164105; cloud_v2_march.comp "DEEP LIGHT" / "OPACITY STOP"): a lit sample whose
    // transmittance within its cloud is below cv2DeepLightT borrows the light path of the lit sample before it (no light
    // march); cv2OpacityStopT > 0 ends the ray at that transmittance, its last sample taking the rest (0 = the 1% cut, off).
    float cv2DeepLightT = 0.1f;           // clouds_v2.deep_light_t
    float cv2OpacityStopT = 0.0f;         // clouds_v2.opacity_stop_t
    float cv2CdcSkip = 2.0f;   // the occupancy clipmap, on by default since 2026-10-22 (36-point bake)
    float cv2CdcBudget = 65536.0f;        // ... cells baked a frame at most
    float cv2CdcFp = -1.0f;               // ... the bake's read footprint: > 0 x the cell, < 0 x the march's own footprint there
    float cv2CdcMaxLevel = 6.0f;          // ... levels the march may use (0-8)
    // ... the bake's BASE BAND (2026-11-10, issue_20261110_182715, cloud_v2_cdc.comp): each cell's columns read again just over
    // the low field's base, where a cloud thinner than the pattern's 160-m height spacing lies (flat cumulus margins).
    // 0 = off (the cells then cut those clouds into cell-shaped blocks). No slider.
    float cv2CdcBaseBand = 1.0f;
    float cv2CdcFpUsed = -1.0f, cv2CdcMaxLevelUsed = -1.0f, cv2CdcSkipUsed = -1.0f, cv2CdcBaseBandUsed = -1.0f;
    float cv2CdcBracketUsed = -1.0f;       // the bake's footprint bracket (cdcC.w) the cells were baked with
    int   cv2CdcShapeFrameUsed = -1;       // the low shape volume's frame (cv2ShapeFrame) the cells were baked under
    float cv2CdcDustKeyUsed = -1.0f;   // the haboob field the clipmap's cells were baked with (dust on, gain, cloud form)
    float cv2CdcMaxRate = 4.0f;           // ... used only up to this time rate (x real time)
    float cv2CdcFarExpiry = 1.0f;         // ... "cdc_far_expiry" (no slider): 1 = cells expire after half a pixel's footprint from afar, 0 = the old
    int   cv2CdcStretchExp = 0;           // ... its cells' expiry stretched 2^this from afar (fillCloudsV2Params: half a pixel)
    float cv2CdcLight = 1.0f;             // S2 (2026-10-22): the light march reads the clipmap's mean beyond its first 2 steps
    float cv2CdcLightUsed = -1.0f;
    float cv2CdcLightLevels = 3.0f, cv2CdcLightLevelsUsed = -1.0f;   // ... on levels below this (cells to 400 m)
    float cv2CdcNearM = 0.0f;             // coarse steps skip only beyond this distance (m)
    float cv2FullRes = 1.0f;              // S9: full-resolution clouds (computeCloudExtent; on for High / Ultra, the compiled defaults)
    float cv2HistDepthTest = 0.0f;        // the resolve keeps a history whose reprojected distance matches (2026-11-04; an A/B, off: tstab storm walk 1.36 -> 1.57 at 2x2)
    float cv2SmoothMoving = 0.5f;         // smooth tiles while the eye moves (0 = only after 64 still frames; > 0: on, the threshold x this; 2026-11-04)
    float cv2SparseBlock = 2.0f;          // full-res clouds' sparse march: one ray per K x K block a frame (2, 3 or 4; 2026-11-04)
    float cv2SparseBlockStill = 3.0f;     // ... and once the view has been still kCv2StillBlockFrames (2026-11-08, issue_20261108_172846; 2 = off)
    // ... and from ORBIT (2026-11-09, issue_20261109_184851; 2 = off): above full_rate_above_km, while what the history cannot
    // reproject (the eye's parallax over the cloud layer, the volumes' slide under time warp) stays a small fraction of a
    // pixel a frame. See fillCloudsV2Params.
    // 4 x 4 and in motion too since 2026-11-23 (wave 20261122 c30, the user's pick of the first-ascent option A, with the
    // orbit render scale: perf.md "The first-ascent views"); both act only above full_rate_above_km.
    float cv2SparseBlockOrbit = 4.0f;
    float cv2SparseBlockOrbitMoving = 1.0f;   // 1 = the orbit block also in motion ("sparse_block_orbit_moving")
    // The orbit block's gate (2026-11-22, issue_20261122_114811; fillCloudsV2Params "THE TURN BUDGET"; no sliders).
    float cv2OrbitGate = 1.0f;           // "orbit_gate": 1 = the turn budget, 0 = the gate of before (64 quiet frames, any turn resets)
    float cv2OrbitTurnPxS = 480.0f;      // "orbit_turn_px_s": the turn the block rides through, cloud-grid pixels a second ...
    float cv2OrbitTurnPxFrame = 16.0f;   // "orbit_turn_px_frame": ... and a frame (what governs under 30 fps)
    float cv2OrbitBurstPx = 64.0f;       // "orbit_burst_px": pixels turned above that limit before the block is off
    float cv2OrbitWaitS = 0.8f;          // "orbit_wait_s": then no turn for this long ...
    float cv2OrbitWaitFrames = 16.0f;    // "orbit_wait_frames": ... and this many frames (8 of the held pixel + two rounds of the 2 x 2 grid)
    float cv2OrbitJumpFrames = 64.0f;    // "orbit_jump_frames": frames after a jump or an eye step (the count of before) ...
    float cv2OrbitJumpS = 1.0f;          // "orbit_jump_s": ... or this many seconds and orbit_wait_frames frames, if sooner (0 = frames only)
    float cv2OrbitZoomFrames = 32.0f;    // "orbit_zoom_frames": frames after a zoom (and orbit_wait_s)
    float cv2OrbitTurnAccum = 8.0f;      // "orbit_turn_accum": the resolve's accumulation cap while the block turns (0 = the still cap)
    float cv2HistoryJumpFrac = 0.0f;   // "history_jump_frac": an eye step is a jump past this share of the eye's height (0 = 20 km)
    float cv2HistoryTimeJumpS = 30.0f;   // "history_time_jump_s": a step of the clock past what the time warp ran is a jump past this many s (0 = only 600 s)
    double cv2SimAdvanceAcc = 0.0;       // sim seconds the clock RAN (dt x time scale) since fillCloudsV2Params last read it
    float cv2FullResMovingMode = 1.0f;    // full-res clouds while the view moves (issues 20261022_210358 / _220214): 0 sparse, rotating; 1 sparse, held pixel (default since 2026-11-07, any height); 2 full rate (every pixel, ~3x the march; above full_rate_above_km)
    bool  cv2CdcActive = false;           // this frame (fillCloudsV2Params)
    // 2026-10-22 (r1022 orbit, the matrix's "clouds thin out climbing from orbit"): the clipmap's bake reads the field at the
    // march's footprint FROM THE EYE AT BAKE TIME, and its cells never expire with time paused: climbing, cells baked lower
    // (finer footprint: gaps between resolved puffs) read "empty" where the coarser footprint now has cloud, and the march
    // skipped whole cloud masses. The guard drops the clipmap while the eye moves fast for its height and starts a new epoch
    // when it comes back or after the eye has moved a quarter of its distance scale. 0 = the old behaviour.
    float cv2CdcMotionGuard = 1.0f;
    // 2026-11-04 (issue 20261104_020257 "Performance in storms"): with the eye LOW (below cdc_motion_low_max_m and the shell
    // top + 2 km) the guard tolerates steps up to this fraction of its distance scale a frame (20 km there: 0.05 = 1 km a
    // frame, 30 km/s at 30 fps) instead of 0.4%, starts a new epoch only after cdc_motion_low_epoch x the scale of travel
    // (or a quarter of it in HEIGHT), and the bake brackets the footprint (cloud_v2_cdc.comp, cdcC.w). Flying at 4.9 km/s
    // between a storm's decks at 4.85 km the clipmap was off the whole time (cloud march ~38 -> ~28 ms), frames within ~1
    // level of the march without the clipmap; the report's 20 km/s trail at 600 m at the floor.
    // 2026-11-04 (qa clip-motion): at EVERY height inside the shell (max_m 6000 -> 30000: the shell top + 2 km decides) and
    // up to 25% of the scale a frame (5 km: the user's 9 km/s anvil walk at ~10 fps is ~1 km a frame, past the old 5%).
    // What lost cloud at 12 km over storm tops was not the bake's footprint but the low shape volume's frame
    // (cv2ShapeFrame), chosen at the observer and missing from the clipmap's epoch: the storm trail crosses a switch.
    // With it in the epoch the clipmap kept on in motion is CLOSER to the settled frames than the guard's (storm trail
    // 0.21% of pixels > 16 levels vs 1.36%, anvil walk 3.3% vs 5.9%; docs/subsystems/perf.md "Moving costs the clipmap").
    // 0 = the old guard everywhere (and no bracket). Above the shell top + 2 km nothing changes.
    float cv2CdcMotionLowFrac = 0.25f;
    float cv2CdcMotionLowEpoch = 4.0f;
    float cv2CdcMotionLowMaxM = 30000.0f;
    // Storms through the cumulus field (2026-11-04, issue 20261104_111947 "Anvil performance";
    // qa/waves/20261104/resolutions/storm-rework.md): the storm objects' towers and shields are a MARGIN the low field's
    // own lobes and erosion carve (cv2StormGeom + cv2FieldLow), not separate density functions with noise of their own.
    float cv2StormUnified = 1.0f;          // clouds_v2.storm_unified (0 = the old towers + shields)
    float cv2StormUnifiedScaleM = 4000.0f; // clouds_v2.storm_unified_scale_m: metres of storm surface per margin unit
    float cv2StormUnifiedRampM = 250.0f;   // clouds_v2.storm_unified_ramp_m: the storm surface's density ramp (m)
    float cv2StormUnifiedLobes = 1.0f;     // clouds_v2.storm_unified_lobes: x the storm lobes' strength
    // Storms in the cumulus look (2026-11-05, storm3; cv2AnvilFibre / cv2FieldLow): the anvil plate as fibrous spreading
    // ice, the towers carved by the cumulus bubbles.
    float cv2AnvilFibres = 0.67f;           // "Anvil fibres" (clouds_v2.anvil_fibres; 0 = the eroded plate as before) (was 1.0, 2026-11-10 bake) (was 0.65, 2026-11-25 bake)
    float cv2AnvilFibreAlongKm = 15.0f;    // clouds_v2.anvil_fibre_along_km: the fibres' along-wind period
    float cv2AnvilFibreAcrossM = 1500.0f;  // clouds_v2.anvil_fibre_across_m: their across-wind spacing
    float cv2StormBubbles = 0.5f;           // "Storm bubbles" (clouds_v2.storm_bubbles; 0 = off)
    float cv2AnvilErosion = 0.26f;          // "Anvil erosion" (clouds_v2.anvil_erosion): the plate's share of the Cb erosion (was 0.2, 2026-11-10 bake) (was 0.23, 2026-11-25 bake)
    float cv2AnvilLidLobes = 0.1f;         // clouds_v2.anvil_lid_lobes: the plate lid's share of the storm lobes
    float cv2AnvilUnderLobes = 0.7f;       // clouds_v2.anvil_under_lobes: the plate underside's share
    // clouds_v2.sun_volume_max_step_s: a JUMP of the clock past this many seconds restarts the Sun transmittance volume (a
    // time set, a scrub, a bookmark's time: the part of a frame's step the time scale did not run, when the screen history
    // drops for it too (history_time_jump_s, 30 s) and it is more than 4x the frame before's; Ultra 1e6 = never under
    // the 600-s rule). Time RUNNING never switches it off (2026-11-21,
    // issue_20261121_162947): from 2026-11-08 any frame advancing sim time by more than this did, so at 1 min/s at 30 fps
    // a storm lost its Sun shadow (the ground under it and its underside lit orange). That cut-off was for shadows
    // trailing growing towers at 5 min/s; measured again with time really running (the ITCZ report, 32-px tiles off the
    // settled image by > 10 levels): cut off 27%, volume kept 18% at 5 min/s; 29 / 25% at 1 min/s; 5.5 / 2.4% at 1 h/s.
    float cv2SunVolumeMaxStepS = 1.0f;
    float cv2SunVolumeTimelapse = 1.0f;    // diagnostic (clouds_v2.sun_volume_timelapse, no UI): 0 = the cut-off of 2026-11-08 .. 11-21
                                           // (the volume off while a frame's sim step is past sun_volume_max_step_s): the A/B
    float cv2SunVolumeOn = 1.0f;           // diagnostic (r1022): 0 = no Sun transmittance volume (clouds lit by the light march alone)
    // 2026-11-23 (nightvol): with the Sun down at the eye, the transmittance volume is baked along the night key light (the
    // brighter of the Moon and the 2041 supernova): far cloud shadows by moonlight, on moonlit ground, and the faint / rain /
    // deep light paths for moonlit samples (clouds_v2.night_volume; 0 = the Moon by its light march alone, the A/B).
    float cv2NightVolumeOn = 1.0f;
    int   cv2StvKeyUsed = -1;              // which light the volume holds: 0 the Sun, 1 the Moon, 2 the supernova (-1 none)
    // 2026-11-08 (tlbillows, issue_20261108_171948): the share of the noise slide's VERTICAL part the resolve reprojects
    // (clouds_v2.reproj_wind_vertical; 0 = horizontal only, the default; 1 = the old full 3D slide). The noise slides along a
    // fixed ECEF windDir, up to ~45% vertical by place, but the layers' height profile does not move: a deck's top stays
    // where it is while the lobes boil through it. Reprojected in 3D, the history of a deck seen at a grazing angle walked
    // up or down the screen by the slide's vertical part (~0.4 half-res px a frame at 1 min/s, 5 km out) and the billows
    // blurred away in time-lapse; the eye's-motion term also took it for parallax and clamped the history to grain.
    float cv2ReprojWindVertical = 0.0f;
    float cv2EyeHeightNow = 1.0f;          // the v2 eye from this frame's height offset, not last frame's GPU readback (0 = old)
    glm::dvec3 cv2CdcRefEye{0.0};          // the eye when the clipmap's current epoch began
    double cv2CdcRefS = 0.0;               // ... and its distance scale then
    bool  cv2CdcWasActive = false;
    int   cv2CdcSlowFrames = 0;
    float cv2MiePhase = 0.11f;             // "Mie phase" (2026-10-22): the droplets' Mie phase's share of single scattering
    float cv2MieOptics = 0.33f;            // "Mie optics": the tuned phase x the Mie table's structure (corona, cloudbow, glory)
    float cv2DropletReffUm = 9.1f;       // ... their effective radius (um): 4 continental .. 15+ maritime / rain-forming (was 9.7, 2026-11-10 bake)
    // 2026-10-11 (clouds_v2.glsl tune / mid2 / mid3 / samp; slots 270-282).
    // 2026-10-13 (issue 20261012_235712, slots 289-295, UBO cu / cu2): the cumulus shape.
    float cv2CuHeightVar = 0.0f;          // "Cumulus height variation": each cloud's top varies by this (x) across a field (was 0.6, 2026-11-10 bake)
    float cv2CuBreakup = 0.33f;            // "Cumulus break-up": the lobes' strength at the base (shallow sheets break into puffs) (was 0.6, 2026-11-10 bake)
    float cv2CuHeadroom = 0.6f;           // "Cumulus top headroom": how far the tops stay under the type's ceiling (0 = cut flat at it) (was 0.5, 2026-11-10 bake)
    float cv2CuFineLobes = 0.33f;          // "Storm cumulus fine lobes": the cumulus-scale lobes kept on deep convection's storm-scale ones (was 0.28, 2026-12-22 bake)
    float cv2CbFineLobes = 0.5f;          // "Cb tower fine lobes": the same on the towers
    float cv2CuWisps = 0.21f;              // "Cumulus wisps": erosion concentrated at the cloud's edge (frayed edges, solid cores) (was 0.5, 2026-11-10 bake)
    // Cumulus turrets (2026-11-04, issue 20261104_181014 "General Cloud Shapes"): a 3D field of towers at 0.36-2.9 km (the storm
    // shape volume read 2x, as thick cumulus' big lobes) on every convective cloud thicker than ~250 m, stretched upward and
    // leaned with the cells, skewed so few turrets rise high: the cell's dome becomes a cluster of towers of varied height.
    float cv2CuTurrets = 0.41f;            // "Cumulus turrets" (0 = the dome-per-cell shape as before) (was 1.0, 2026-11-10 bake)
    float cv2CuTurretStretch = 0.25f;      // "Turret stretch": the turret noise is read 1 / (1 - this) times slower upward (towers; (was 0.2, 2026-11-10 bake)
                                          // 0.5 until the bubbles, 2026-11-04: their spheres read 2x taller hung as smooth sausages)
    float cv2CuTurretLean = 0.0f;         // "Turret lean": the turrets lean this x the cells' "Lean" (was 2.0, 2026-11-10 bake)
    float cv2CuTurretSkew = 0.5f;         // "Turret skew": the turrets' positive excursions grow (few tall towers, many low) (was 1.0, 2026-11-10 bake)
    float cv2CuBody = 0.81f;               // "Cumulus body": the adiabatic water profile's gain (0 = off) (was 0.0, 2026-11-10 bake)
    float cv2CuEdge = 1.6f;               // "Cumulus edge": the cloud surface's sharpening x this (1 = as before) (was 1.0, 2026-11-10 bake)
    float cv2CuShowerCells = 0.19f;        // "Showers as cells": a convective type where the map rains is shaped as cells (was 0.0, 2026-11-10 bake)
    float cv2CuShowerCores = 0.34f;        // "Showers from cores": a convective type's map rain falls from the strong cells only (was 1.0, 2026-11-10 bake)
    // Fibrous cirrus and hurricane CDO tops (2026-11-05, night wave agent D "cirrus-hurr"; slots 520-524; GpuCloudV2Params
    // ciHu / ciHu2; clouds_v2.glsl cv2IceFibres, cv2HighSigma, cv2FieldLow; cv2_storms.glsl cv2ShieldAtR).
    float cv2CirrusFibres = 1.0f;         // "Cirrus fibres": the filaments' contrast (0 = smooth tufts, 1 = as tuned)
    float cv2CirrusHooks = 1.0f;          // "Cirrus hooks": the dense heads and the hooked fall streaks (0 = straight, no heads)
    // Vertical variation (2026-11-05, night wave agent E "vertical"; slots 528-535; GpuCloudV2Params vert / vert2 / oro0 / oro1;
    // clouds_v2.glsl cv2BaseShift, cv2LowA, cv2FarColumn, cv2MidSigma, cv2OroField).
    float cv2BaseLcl = 1.0f;              // "Cloud base condensation level": the LCL proxy's strength (sea / rain lower, dry land by day higher)
    float cv2BaseCellM = 120.0f;          // "Cloud base cell spread" (m): each cumulus cell's own base offset
    float cv2BaseRegional = 1.0f;         // "Cloud base regional spread": x the type's base variation (alt.w) at the cluster scale
    float cv2MidWisps = 1.0f;             // "Mid-level wisps": the mid layer's thin low mode between the cumulus tops and the altocumulus
    float cv2OroAmount = 1.0f;            // "Orographic clouds": lee-wave lenses in the mid layer, low cloud parting round massifs (0 = off)
    float cv2OroWindMps = 0.0f;           // "Ridge wind (m/s)": 0 = from the weather evolution's wind x 2.5
    float cv2OroWindDirDeg = -1.0f;       // "Ridge wind from (deg)": meteorological, -1 = the evolution's direction at the eye
    float cv2OroMoist = 0.75f;            // lens moisture (settings key only): how readily a lee-wave crest condenses the mid layer
    // Cumulus bubbles (2026-11-04, the large-scale structure round of issue 20261104_181014): a cumulus is a cluster of thermal
    // bubbles (a heavy-tailed union of spheres baked in the billow shape volume's R, read with the turrets), not one dome.
    float cv2CuBubbles = 0.63f;            // "Cumulus bubbles": the dome's margin is divided by 1 + x and the bubbles added x times (was 3.0, 2026-11-10 bake)
    float cv2CuBubbleGain = 0.22f;         // "Bubble relief": margin units per eighth of the turret period of bubble distance (was 0.2, 2026-11-10 bake)
    // Bubble hierarchy (2026-11-05, shape2): the fine bubbles (the bubble volume 4x finer) on the big ones' surface, the
    // big ones giving way to the fine on small clouds, and the bubbles fading toward the base (clouds.md "Bubble hierarchy").
    float cv2CuBubbleFine = 2.7f;         // "Bubble hierarchy": the fine bubbles' shell (0 = off: one bubble size) (was 1.0, 2026-11-10 bake)
    float cv2CuBubbleSize = 0.51f;         // "Bubbles follow cloud size": small clouds are built of the fine bubbles (0 = off) (was 1.0, 2026-11-10 bake)
    float cv2CuBubbleBase = 0.24f;         // "Bubble base flatness": the bubbles' share lost at the base (0 = uniform) (was 0.6, 2026-11-10 bake)
    // Cumulus envelope (2026-11-05, envelope): the large-scale silhouette, not the surface (clouds.md "Cumulus envelope").
    float cv2CuBubbleWarp = 130.0f;        // "Cumulus bubble warp" (m): the bubble read displaced by the lobes, x4 their +-spread (clouds_v2.glsl "BUBBLE WARP") (was 150.0, 2026-11-10 bake)
    float cv2CuHeadWidth = 0.52f;           // "Cumulus head width": a cell's top toward a plateau over the cell (clouds_v2.glsl "CUMULUS HEAD WIDTH") (was 0.5, 2026-11-10 bake)
    float cv2CuHeaps = 1.0f;               // "Shallow cumulus heaps" (slot 549): shallow cells domed from the base, not flat-walled pucks (clouds_v2.glsl "SHALLOW CUMULUS HEAPS")
    float cv2CuHeapDepth = 0.8f;           // "Shallow cumulus depth" (slot 550): a shallow cell's extra depth at full share (T x (1 + this))
    float cv2CuCore = 0.49f;                // "Cumulus core": the envelope's interior the bubbles / turrets / lobes cannot carve (0 = off; clouds_v2.glsl "CUMULUS CORE") (was 0.5, 2026-11-10 bake)
    float cv2CuEnvTowers = 0.045f;          // "Cumulus tower spread": each cloud's top varies by a km-scale field, x(1 - k) .. x(1 + 0.8 k) (0 = off) (was 0.75, 2026-11-10 bake)
    float cv2SilverLining = 0.2f;         // "Silver lining": forward-scattered sunlight leaking through thin cloud toward the Sun (was 0.5, 2026-11-10 bake) (was 0.76, 2026-11-25 bake)
    float cv2SmallCumulus = 0.0f;        // the near field makes low puffs this far under the coverage threshold (field units) (was 0.06, 2026-11-10 bake) (was 0.15, 2026-11-25 bake)
    float cv2ErosionVar = 0.24f;           // erosion strength and grain vary by region (0 = uniform) (was 0.37, 2026-12-22 bake)
    float cv2LobeVar = 0.29f;              // the lobes' strength varies by region (0 = uniform) (was 0.5, 2026-11-10 bake)
    float cv2CirrusDirWarp = 0.5f;        // the cirrus streaks' heading swings (their slope; 0 = along the flowed parallels)
    float cv2AsDensity = 2.5f;            // x the altostratus sheets' extinction (the altocumulus keeps "Mid layer density")
    float cv2MidThick = 1.0f;             // x the mid layer's thickness (450-1200 m)
    float cv2MidShadow = 0.3f;            // the share of the mid layer's extinction in the SHADOW it casts (1 = a hard-edged shadow)
    float cv2MidFieldKm = 2470.5884f;           // the mid layer's field size (km; 0 = the cluster field's patches) (was 0.0, 2026-11-10 bake; exact, not 2 s.f.: a noise / map coordinate scale, rounding re-rolls every cloud)
    float cv2MidCover = 0.0f;             // mid layer cover bias (sd of its regime noise; + = more sheet)
    float cv2SampAccum = 32.0f;           // the resolve's per-pixel accumulation: the sample count it caps at (0 = off) (was 39.0, 2026-11-10 bake)
    float cv2SampNewSmooth = 0.21f;        // how much a young pixel leans on its neighbourhood's estimate (was 0.42, 2026-11-10 bake)
    float cv2MsOctaves = 4.0f;            // multiple-scattering octaves (2-8): strength^k x exp(-od x extinction^k) (was 3.9, 2026-11-15 bake)
    // Multiple scattering as a delta-Eddington diffuse field (2026-10-26, cloud_v2_march.comp cv2DiffuseField): dark
    // wisps and edges, bright cores. 0 = the octaves above (with "Powder", which only that model uses).
    float cv2MsModel = 1.0f;              // 0 octaves, 1 delta-Eddington
    float cv2MsDiffG = 0.52f;             // the droplets' asymmetry g (delta-scaled: f = g^2) (was 0.85, 2026-11-10 bake)
    float cv2MsDiffGain = 1.4f;           // x the diffuse field (1 ~ the octaves' energy in a thick cloud; ~1.6 = path traced) (was 2.1, 2026-11-15 bake)
    float cv2MsBackM = 280.0f;           // how far the march away from the light reaches (m) (was 370, 2026-12-22 bake)
    // The droplet phase (2026-11-04, cloud_v2_march.comp cv2Micro*): each sample's droplet size from its height above its
    // cloud's base (adiabatic growth), ice above the glaciation height; the single scattering from the Mie table at that
    // size, the low orders at the composed droplet phase, the diffuse field at the droplets' own g and its fitted gain.
    float cv2DropletPhase = 1.0f;         // 0 = the tuned phase (the Mie share, the silver lining, "droplet g") as before
    float cv2DropletSize = 0.97f;          // x the adiabatic effective radius (fewer, larger droplets: maritime ~1.3) (was 1.0, 2026-11-10 bake)
    float cv2DropletMsGain = 2.4f;        // the diffuse field's gain in this model (x "Multi-scatter diffuse strength"; fitted, tools/cloud_micro_reference.py) (was 2.5, 2026-12-22 bake)
    // The sky's light on the clouds (2026-10-26): the hemispheres' mean radiance with multiple scattering
    // (cloud_v2_sunlut.comp layers 2-3); 0 = the zenith x "Sky ambient" with the twilight terms.
    float cv2SkyLightModel = 1.0f;        // 0 zenith, 1 hemispheres + multiple scattering
    float cv2SkyLightGain = 2.3f;         // x the hemispheres' light (1 = physical) (was 2.0, 2026-11-15 bake)
    float cv2SkyGroundAlbedo = 0.19f;     // the ground's albedo in the sky's multiple scattering and under the clouds (was 0.25, 2026-11-10 bake)
    // Cloud contrast (2026-11-04, cloud_v2_march.comp; clouds.md "Cloud contrast"): sky light diffused through cloud keeps the
    // sky's colour (cloud scattering is grey), and the diffuse field escapes a lobed cloud's sides before its shaded face.
    float cv2SkyLightHue = 0.7f;          // 0..1: 1 = the sky's light keeps its hue through cloud (0 = greyed with depth, as before) (was 1.0, 2026-11-10 bake)
    float cv2MsSideEscape = 0.33f;        // the diffuse field's side escape, e^(-k t) (0.11: fitted to lobed clouds lit from the side; 0.05 = the 2026-10-26 fit, the A/B) (was 0.31, 2026-11-15 bake)
    float cv2SkyMs = 1.0f;                // the SKY PASS's multiple scattering (sat_sky.frag, sky_ap.comp; 0 = single + the shadowed-air term)
    float cv2GroundOvercast = 1.0f;       // the ground's light under cloud (cloud_v2_lightning.comp's cv2Vt map; needs cv2SkyMs)
    // The tonemap (2026-10-26, sat_sky.frag): AgX (Sobotka's; Wrensch's fit) in place of 1 - e^-x per channel.
    float cv2Tonemap = 1.0f;              // 0 = 1 - e^-x (with "Highlight roll-off"), 1 = AgX
    float cv2ToneSat = 1.4f;             // AgX look: saturation about the luminance (1.15 before light3) (was 1.35, 2026-11-10 bake)
    float cv2ToneContrast = 1.5f;        // AgX look: power on the curve's output (contrast about mid grey) (was 1.15, 2026-11-10 bake)
    float cv2ToneRange = 0.95f;            // AgX range (light3; 1 = before): x the scene's log contrast about mid grey before the curve (was 1.4, 2026-11-10 bake)
    float cv2LobeOcclusion = 0.0f;        // sky light darker in the creases between lobes, brighter on their tips
    float cv2LightFootprint = 0.0f;       // the light march's samples read the field at this x its length (0 = point samples). 0.08 hid grain but a cumulus lost its self-shadow: flat, glowing (issue 20261013_181252)
    float cv2SampClampSd = 1.4f;         // the history clamp in motion (sd of the new samples around)
    // "Sun shadow cell (m)": the Sun transmittance volume's finest level's cell (levels 1-3: x4 / x16 / x64). Key
    // `shadow_ring1_cell_m`, kept from the shaft lattice's ring 1, which it replaced.
    float cv2ShadowRing1CellM = 250.0f;
    float cv2Godrays = 1.0f;              // "God rays": how much of the clouds' shadow the AIR takes (the sky pass reads the STV), 0..1
    float cv2HazeAloft = 1.9f;            // "Haze near clouds": extra aerosol in the sky pass where the weather is (x sea-level Mie)
    float cv2GodrayRangeKm = 400.0f;      // the light volume's half-extent about the eye (km)
    int   cv2ShapeFrame = 0;   // the low shape volume's frame this frame (harness state)
    // A change of that frame cross-fades (2026-11-06, issue_20261105_202810 shot 3 "Sudden shape change"): for
    // kCv2ShapeFadeFrames frames a share of the field reads still take the old frame (GpuCloudV2Params::shapeB).
    static constexpr int kCv2ShapeFadeFrames = 90;
    int   cv2ShapeFadeFrom = 0, cv2ShapeFadeLeft = 0;
    float cv2StepBaseM = 60.0f;        // step at the eye ...
    float cv2StepGrowth = 0.014f;       // ... growing by this per metre of distance ...
    float cv2StepMaxM = 1700.0f;       // ... capped here (and at 1.2% of the distance beyond)
    float cv2MaxIters = 430.0f;        // march budget per ray (what is left is filled, not dropped)
    float cv2MaxDistKm = 600.0f;
    float cv2FullRateAboveKm = 30.0f;  // above this eye altitude every pixel is marched every frame
    float cv2SparseWhenStill = 0.0f;   // > 0.5: while the view is still, march 1 pixel in 4 (history fills in)
    int   cv2StillFrames = 0;          // consecutive frames with no camera / eye / time-warp motion
    int   cv2EyeStillFrames = 0;       // consecutive frames whose EYE motion showed under 1/4 half-res px of parallax (no time warp, history kept)
    float cv2MidAmount = 0.6f;         // the mid-level layer (altocumulus / altostratus), 0 = off (was 0.75, 2026-11-10 bake)
    float cv2StormScale = 30.0f;        // deep convection's lobes and erosion are this much larger (was 12.0, 2026-11-10 bake)
    float cv2StormDetail = 0.054f;       // share of the erosion kept on deep convection (was 0.04, 2026-12-22 bake)
    float cv2Anvil = 0.42f;             // the anvil shield's density ("Anvils"), 0 = off. With storm objects each storm's (was 8.0, 2026-11-10 bake) (was 0.35, 2026-11-25 bake)
                                       // shield (cv2ShieldAt, 2026-10-23): a puffy layer round the towers' flared heads
                                       // that outlives them. 8 with the user's anvil tune (thickness 3.7 km, hang,
                                       // puffiness, lift, lobes, waist, overshoot, storm erosion), 2026-10-23
    float cv2BaseRoughness = 0.0f;     // bumps on cloud bases (decks most), x the default amplitude (was 0.38, 2026-11-10 bake)
    float cv2HighAmount = 1.3f;        // the high layer (cirrus / cirrostratus / cirrocumulus), 0 = off
    float cv2HighDensity = 0.32f;       // x its extinction
    float cv2CirrusStretch = 13.0f;     // cirrus fibres are this much longer along the wind than across (was 11.0, 2026-11-10 bake)
    float cv2CirrusFieldKm = 3700.0f;  // cirrus regions: the size of the areas the high layer covers (was the
                                       // ~cluster scale: splotches)
    float cv2CirrusFlow = 3.3f;        // the flow warp at cirrus level, x the low cloud's (the jet bends more)
    float cv2CirrusWindMps = 30.0f;    // the jet: cirrus moves this fast eastward over the map
    // 2026-11-08 (weather salvage, from weather-v2): the cirrus fibres ride the wind (wind_field.glsl) through a two-phase
    // flow map, renewed every cirrus_flow_window_h (0 = off: the even eastward slide alone). clouds_v2.cirrus_flow_window_h.
    float cv2CirrusFlowWindowH = 2.0f;
    float cv2CirrusFlowBlend = 0.15f;   // the share of a window each side of a renewal that cross-fades the two phases
    // 2026-11-08 (weather salvage, weather-v2's continuous storms): where the map types deep convection past congestus (a
    // hurricane's CDO) the cumulus field draws one storm mass (clouds_v2.glsl sK). clouds_v2.storm_mass, slot 548; 0 = off.
    float cv2StormMass = 0.62f; // (was 1.0, 2026-11-25 bake)
    // 2026-11-08 (hurricane, issue_20261108_173906): the CDO sheet's spiral outline, frays and swirl ripple (clouds_v2.glsl
    // cv2CdoShare; clouds_v2.hurricane_sheet_swirl, slot 556) and the eyewall drawn by the storm mass, its ring of tower
    // objects faded out of the march (cv2LowA "THE EYEWALL"; clouds_v2.hurricane_eyewall, slot 557). 0 = off.
    float cv2HurrSheetSwirl = 0.67f; // (was 1.0, 2026-11-25 bake)
    float cv2HurrEyewall = 0.56f; // (was 1.0, 2026-11-25 bake)
    // (2026-11-10, hurrshape; issues 20261109_184510 / 184650) a hurricane's low field: "Hurricane fill" (clouds_v2.hurricane_fill,
    // slot 600) = the storm mass's top as a smooth ramp rising to the CDO sheet at the eyewall, full overcast under it;
    // "Hurricane smoothing" (clouds_v2.hurricane_smoothing, slot 601) = less lobes / erosion / cut-through within the cyclone's
    // reach (cv2LowA "THE HURRICANE'S RAMP"). 0 = as before.
    float cv2HurrFill = 1.0f;
    float cv2HurrSmooth = 0.77f; // (was 0.7, 2026-11-25 bake)
    // 2026-11-11 (hurrlook, issue_20261111_165853): "Hurricane eye cloud" (clouds_v2.hurricane_eye_cloud, slot 608): the low
    // cloud on the eye's floor inside the eyewall's stadium (clouds_v2.glsl cv2LowA "THE EYE AS A BOWL"). 1 = as before (a
    // broken low deck in the eye, as many real eyes have), 0 = a clear eye, the sea showing; the wall is unchanged.
    float cv2HurrEyeCloud = 0.51f; // (was 1.0, 2026-11-25 bake)
    // 2026-11-10 (flowmaps, issue_20261109_184801): the cyclone flow map (clouds_v2.glsl cv2CycFlowAt; the resolve
    // reprojects it). Slots 560-563. hurricane_rotation: the cloud texture's angular rate as a share of the surface wind's
    // (vmax / rmw at the RMW; 0 = off); hurricane_flow_turns: the winding per flow-map window (turns; sets the window);
    // hurricane_flow_blend: the share of a window each side of a renewal that cross-fades the two phases.
    float cv2HurrRotation = 0.6f;
    float cv2HurrFlowTurns = 0.93f; // (was 0.25, 2026-11-25 bake)
    float cv2HurrFlowBlend = 0.11f; // (was 0.12, 2026-11-25 bake)
    std::unordered_map<uint32_t, double> cycFlowPhase;   // each active cyclone's flow-map clock (windows), by its seed
    float cv2FlowFadeS = 1.0f;   // the rotation's time-lapse fade (1 = full; toward 0 past a few degrees of turn a frame), smoothed
    // The vortices the flow map turns this frame (cyclones, then supercells' mesocyclones), Earth-fixed: the view-cap
    // count, the fade's rate and the resolve's pick read these (fillCloudsV2Params); updateStorms fills them.
    struct FlowVortex { glm::dvec3 earth, map, vEarth; float rmw, vmax, outer, hemi; };
    std::vector<FlowVortex> cv2FlowVortices;
    // The tornadoes' spin phases (weatherFillTornadoes, round 3): per tornado seed x part, integrated per frame with a
    // time-lapse fade; tornadoSpinDt is this frame's sim step for them (set once per fill from tornadoSpinPrevT).
    struct TornadoSpin { double turns = 0.0, fade = 1.0, seen = 0.0; bool live = false; };
    std::unordered_map<uint64_t, TornadoSpin> tornadoSpin;
    double tornadoSpinPrevT = -1e300, tornadoSpinDt = 0.0;
    float cv2RainAmount = 1.0f;         // rain shafts under precipitating cloud, 0 = none (was 3.0, 2026-11-25 bake)
    float cv2OpticsGain = 1.1f;        // halos, sundogs, circumzenithal arc, rainbows (was 1.0, 2026-11-25 bake)
    // (2026-11-10, optics) The ice halos from the traced crystal table (cv2_optics.glsl): 1 the table, 0 the analytic lobes;
    // the shares of singly oriented columns (tangent arcs) among a region's halo crystals and of Parry-oriented columns
    // (Parry arcs) among its well-aligned ones. clouds_v2.ice_optics_table / _columns / _parry, slots 584-586.
    float cv2IceOpticsTable = 1.0f;
    float cv2IceOpticsColumns = 0.33f; // (was 0.5, 2026-11-25 bake)
    float cv2IceOpticsParry = 0.14f; // (was 0.2, 2026-11-25 bake)
    float cv2RainStreaks = 3.1f;       // the rain particles' visibility (x their real coverage; "Drops at the eye")
    float moveSpeedPerHeight = 1.0f;   // WASD: this many times the height above the ground per second (at every
                                       // height since 2026-11-21; was capped at 0.08 rad/s): slow near the surface
    float cv2DropDistM = 33.0f;        // the rain particles' reach (m; each doubling is one more level, at most 64)
    float cv2RainParticlesK = 16.0f;   // drops in the nearest box, thousands (each farther level holds twice as many)
    float cv2RainShutterMs = 33.0f;    // a drop's streak: how far it falls in this time (ms)
    float cv2LightningStormRate = 3.0f;    // flashes / min per 20 x 20 km of a storm's deep cloud away from its towers (x its kind's share, kCv2KindArea; 0.53 until 2026-11-22, when no region flashed at all) (was 1.0, 2026-11-25 bake)
    // "Cloud-to-ground share" (clouds_v2.lightning_cg_share, slot 629, 2026-11-22): the share of an ordinary storm's
    // flashes that reach the ground (x 0.4 in a supercell: cloud_v2_lightning.comp kCv2KindCg); cv2.misc2.y.
    float cv2LightningCgShare = 0.30f;
    // "Lightning rate: heavy rain" (clouds_v2.lightning_rain_rate, slot 630, 2026-11-23, wave c31): flashes / min per
    // 20 x 20 km of the weather map's heavy rain outside the storms' envelopes, in deep cloud only (cloud_v2_lightning.comp
    // lattice 2; cv2.storms2.y). No storm objects: the user asked for more lightning without their cost.
    // Since wave c32 (2026-11-23) the rate is per 20 x 20 km of the pre-marked lightning ZONES (cv2RainZone: the storm
    // bins whose raining column passed the deep gate); 4.5 about doubled the globe's flashes (storms alone x 2.1). Rain
    // only since 2026-11-23 (no zone where the radar shows snow / a mix): 4.5 gave x 1.74, so 6.0 for about x 2.
    float cv2LightningRainRate = 6.0f;
    float cv2LightningTendrils = 1.23f;    // the channels' branching (x the branch and tendril counts)
    float cv2LightningLight = 1.0f;        // 1 = a flash lights the cloud through the cloud around it (flash_volume.glsl), 0 = by distance alone
    float cv2LightningColour = 1.0f;       // "Lightning glow colour": 0 = the near-white stroke of 2026-11-21, 1 = the physical colours (BoltColour)
    // The rain / snow particles' motion (2026-10-23 rework, SatelliteSimRain.cpp): new keys, so a settings file tuned
    // against the old model (fall x10 to hide the lumped far drops' slow drift) does not carry over.
    float cv2RainFallSpeed = 1.0f;      // x the drops' terminal velocities (1 = physical; heavier rain falls faster too)
    float cv2RainWindGain = 1.0f;       // x the surface wind at the eye (a few m/s, from place and time: surfaceWindAt)
    float cv2RainStormWind = 8.0f;      // a storm tower's outflow (m/s at full strength, a few km out), away from it
    float cv2RainGusts = 0.83f;          // the wind's turbulence (x; small continuous swings) (was 1, 2026-12-22 bake)
    float cv2GustFronts = 1.0f;         // gust fronts: sudden gusts (1-2 s onset, 5-20 s decay), more near storms
    float cv2DropPersistMs = 60.0f;     // how long one rain particle is drawn before it is redrawn elsewhere (0 = never)
    float cv2SnowWind = 0.7f;          // the flakes' drift x the surface wind ("snow_drift", 2026-10-23; was "snow_wind")
    float cv2ExposureEV = 0.95f;        // exposure compensation (stops) on the sky's auto exposure (was 0, 2026-12-22 bake)
    float cv2HighlightRolloff = 0.88f;  // 0 = the old tonemap; 1 = a long highlight shoulder (was 1.0, 2026-11-10 bake)
    float cv2WhiteBalance = 0.6f;      // 0..1: adapt to the low Sun's colour (2 km over sea level under the eye)
    float cv2WbAtEye = 1.0f;           // 1 = the white balance's reference sunlight is the eye's (before 2026-11-05); 0 = the Sun 2 km over sea level (was 0.0, 2026-11-10 bake)
    float cv2WbCloudSun = 0.0f;        // 1 = the white balance's reference is the clouds' sunlight (their Rayleigh + ozone; light3) (was 1.0, 2026-11-10 bake)
    float cv2WbHoldDeg = 2.5f;        // the white balance is full down to this Sun elevation, off at ~1 deg (was 11.5) (was 6.0, 2026-11-10 bake)
    float cv2BeamShafts = 1.0f;        // beams as light in the volumetric march (0 = the old drawn line)
    float cv2AutoExposure = 1.0f;      // 0..1: how far the metered auto exposure may darken a bright day
    float cv2AutoExposureTarget = 0.6f; // (0.32 before light3) the meter's goal: the displayed frame's linear mean (light3: was a constant) (was 0.4, 2026-12-22 bake)
    // ── Global exposure (2026-09-28) ──
    // The scene is an HDR composite: the sky is tonemapped from radiance, and the post-tonemap terms
    // (satellites, stars, planets, the Milky Way, zodiacal light) carry their own photometry. ONE
    // exposure offset in stops now applies to all of them: the user's Exposure (EV) plus the metered
    // auto exposure. The sky multiplies its radiance by 2^EV; the point sources shift the point style's
    // reference and limit magnitudes by 2.5 log10(2^EV) (brighter exposure = fainter stars show); the
    // Milky Way / zodiacal light scale with it. Auto exposure only DARKENS, and only by day: the night
    // exposures were tuned by hand and stay put.
    float autoExposureEV = 0.0f;       // runtime: the metered offset (<= 0), eased
    // The harness's `exposure auto|hold|fast` (2026-11-09; not saved): 0 = the controller as the player has it (eased in
    // wall-clock time, so a capture's exposure depends on the frame rate before it), 1 = the offset is HELD, 2 = it
    // settles by a fixed share per reading (deterministic in frames). Benchmarks that compare frames meter each view
    // (`exposure fast; wait 45; exposure hold`) instead of switching the auto exposure off, which blows out every
    // daytime frame.
    int harnessExposureMode = 0;
    float globalExposureEV() const { return cv2ExposureEV + autoExposureEV; }
    float exposureGainMag() const { return 2.5f * 0.30103f * globalExposureEV(); }
    // The meter: the frame's central 60%, blitted to 64x36 (linear RGBA16F when supported, else RGBA8), copied to the
    // host and read after the next fence (finalizeScreenshot).
    static constexpr uint32_t kMeterW = 64, kMeterH = 36;
    VkImage meterImg = VK_NULL_HANDLE;
    VmaAllocation meterImgMem = VK_NULL_HANDLE;
    bool meterFloat16_ = false;
    VkBuffer meterBuf = VK_NULL_HANDLE;   // slotted (one per frame slot): the slot's copy is read after its fence
    VmaAllocation meterBufMem = VK_NULL_HANDLE;
    void *meterMapped = nullptr;
    bool meterPendingS[VulkanContext::kMaxFramesInFlight] = {};
    double meterLastT = 0.0;
    float meterMeanLum = 0.0f, meterClipFrac = 0.0f;   // last reading (harness `state`)
    // Phones take the meter eight times a second and ease the exposure toward its last answer every frame: taking it cuts the
    // main pass in two (the whole screen out to memory and back before the UI). Elsewhere every frame, as ever.
    bool meterDue_ = true;           // this frame takes it (decided in readExposureMeter, before anything is recorded)
    double meterTakenT_ = -1.0;
    float meterWant_ = 0.0f;         // the last answer, EV
    bool meterHasWant_ = false;
    void easeExposure(float want, float dt);
    bool meterTakenPreUi_ = false;   // this frame's meter was copied before the UI (recordPreUiCopy)
    void recordExposureMeter(VkCommandBuffer cmd, VulkanContext &ctx, VkImage image);   // image in TRANSFER_SRC
    void readExposureMeter();
    float cv2BeamHaze = 1.0f;          // aerosol (haze, dust) in the beams' air scattering, x (was 1.6, 2026-11-25 bake)
    float cv2BeamLight = 280.0f;       // (was 29.0, 2026-11-25 bake; 32.0 before 2026-11-15) beam light on cloud, x the physical
                                       // irradiance (the night view's moon is ~2400x physical; 1 = beams dim beside it)
    // Per-layer scales, so tuning the cumulus does not move the cirrus or the altocumulus (all three
    // used to read the shape volume at cv2ShapePeriodM).
    float cv2CirrusPeriodM = 23438.914f;  // cirrus fibre spacing across the wind (along it: x stretch) (was 11000.0, 2026-11-10 bake; exact, not 2 s.f.: a noise / map coordinate scale, rounding re-rolls every cloud)
    float cv2MidPeriodM = 5300.0f;     // altocumulus cloudlets
    float cv2MidDensity = 0.72f;        // x the mid layer's extinction (the low system keeps "Density") (was 0.47, 2026-11-10 bake)
    float cv2CloudSunRayleigh = 0.65f;  // Rayleigh on the sunlight reaching cloud, x physical (the sky's own (was 0.86, 2026-11-10 bake)
                                       // gain no longer reddens every low-sun cloud)
    float cv2TwilightSky = 0.0f;       // extra sky light on cloud while the Sun is low or just set at it
    float cv2BeamLines = 0.25f;        // each beam's own faint streak beside the shafts (the shafts cluster converged beams)
    float cv2FlowWarp = 0.073f;        // the flow field's displacement, as a fraction of its period (curved systems) (was 0.018, 2026-11-10 bake)
    float cv2FlowPeriodKm = 6693.213f;   // the flow field's scale (swirls of about half this) (was 6000.0, 2026-11-10 bake; exact, not 2 s.f.: a noise / map coordinate scale, rounding re-rolls every cloud)
    float cv2LayerSpread = 0.42f;       // 0: mid/high cloud only over the low cloud; 1: spread around whole systems (was 0.57, 2026-11-10 bake)
    // Convective shape (pass 12): each cell is one cloud with a vertical profile — a narrower base,
    // widest high up, a domed top under the cell's own height — instead of a cone per column.
    float cv2TopHeavy = 0.0f;          // how much narrower the base is than the body (0 = straight sides) (was 1.0, 2026-11-10 bake)
    float cv2TowerTop = 0.43f;         // the tallest cell's top, as a fraction of its type's span (headroom) (was 0.85, 2026-11-10 bake)
    float cv2BaseFlatness = 1.0f;      // cumulus bases: how flat (the 3D lobes damped near the base) (was 0.91, 2026-11-10 bake)
    // Review 22: convective lobes taper up the cloud ("Lobes (3D)" units; replace it on cumulus types).
    float cv2CuLobesBottom = 0.39f, cv2CuLobesTop = 0.14f;   // slots 244 / 245, UBO farLight.zw (cv2CuLobesBottom was 0.044, cv2CuLobesTop was 0.23, 2026-11-10 bake) (was 0.99, 2026-12-22 bake)
    float sunCloudTEased = 1.0f;       // review 22: the Sun disc's cloud transmittance (CloudParams::sunCloudT)
    // Review 22: "Fast-flight cloud LOD" (slot 246, clouds_v2.fast_flight_lod): while boost is held and the eye
    // moves, or the eye moves > 150 m a frame, the march takes <= 2 light steps, 60% of its iteration budget and
    // a 1.5x base step (boosting up through cloud is the most expensive frame there is, and the history is useless).
    float cv2FastFlightLod = 0.0f;
    // Review 22 (experiment): "Foveated full rate (radius)" (slot 247, clouds_v2.fovea_radius, 0 = off): while the
    // adaptive rate runs (the view moves), tiles within this radius of the centre (x the half height) march at
    // full rate whatever their parallax.
    float cv2FoveaRadius = 0.0f;
    bool  boostHeldNow = false, cv2FastLodNow = false;
    // Cumulonimbus as three layers (pass 15): the cumulus field capped at cv2CbCumulusTopKm, discrete
    // concave towers on a lattice (cv2ColumnSigma), and the anvil hanging lower around their heads.
    float cv2CbColumns = 1.7f;         // Cb column density (0 = no towers: a storm is tall congestus; the pass-14 deep cores are gone) (was 2.0, 2026-11-10 bake)
    float cv2CbSpacingKm = 30.0f;      // lattice cell: about one tower per cell where storms are strong
    float cv2CbRadiusKm = 20.0f;        // a tower's base radius (waist ~0.7x, head ~1.6x) (was 15.0, 2026-11-10 bake)
    float cv2CbCumulusTopKm = 12.0f;    // the low (cumulus/congestus) field's top in storm regions
    float cv2CbWaist = 0.89f;           // a tower's waist, x its base radius (1 = none: <1 read as smokestacks)
    float cv2CbFlare = 1.1f;           // its head under the anvil, x its base radius (was 1.4, 2026-11-10 bake)
    float cv2CbHeadDriftKm = 7.9f;     // how far downwind the head is blown (was 15.0, 2026-11-10 bake)
    float cv2CbLobes = 0.068f;          // cauliflower lobes on the tower (fraction of its radius) (was 0.37, 2026-11-25 bake)
    float cv2CbHeadLobes = 0.12f;      // ... and on its flared head (the anvil): smoother reads as the anvil
    float cv2AnvilPuff = 0.47f;          // "Anvil puffiness" (2026-10-22): relief kept on the heads, x(1 + 1.5 it) head lobes, softer edge; 0 = before (was 0.45, 2026-11-10 bake) (was 0.36, 2026-11-25 bake)
    // S3 (2026-10-22): the Sun transmittance volume (cloud_lightning.glsl cv2Stv), the clouds' one Sun shadow. It replaced the
    // fine grid, the shaft rings, the cascade and the layer map (deleted 2026-10-22).
    double cv2StvLatA[4] = {}, cv2StvLatB[4] = {};   // the eye on each level's lattice (cells)
    int    cv2StvFrames[4] = {};
    float  cv2StvCellUsed[4] = {};
    double cv2StvHUsed = 0.0;
    bool   cv2StvOnNow = false;
    double cv2StvPrevJumpS = 0.0;                  // last frame's clock step that the time scale did not run (s): a jump is > 4x it
    glm::dvec3 cv2CdcAnchor{0.0, 0.0, 1.0};        // the clipmap plane's anchor (a unit vector in the DRIFTED frame)
    bool   cv2CdcAnchorSet = false;
    int    cv2StvBoost = 0;                        // frames left of levels 0-1's second bake (catching up)
    float cv2AnvilLiftM = 430.0f;       // "Anvil top lift (m)": how far the head lobes raise / lower its top (was 230.0, 2026-11-25 bake)
    float cv2CbSparsity = 0.33f;       // 0: a tower in every lattice cell of a storm; 1: only the strongest
    float cv2CbFill = 0.48f;            // share of 3x3 lattice blocks holding a storm cell (a dominant tower + a flanking line)
    float cv2CbCumulusVar = 0.62f;      // the storm cumulus top's regional variation (+- fraction of it) (was 0.8, 2026-11-10 bake)
    float cv2CbCumulusReachKm = 31.0f;  // how far beyond a tower's edge the low cloud takes the storm cumulus top
    float cv2CbOvershootKm = 0.0f;     // a tower's overshooting dome above the anvil lid (every tower meets it) (was 0.14, 2026-11-10 bake) (was 0.054, 2026-11-25 bake)
    float cv2AnvilThickKm = 0.05f;      // the anvil shield's thickness over the storm's core (was 3.7, 2026-11-10 bake) (was 1.1, 2026-11-25 bake)
    float cv2AnvilHangKm = 2.8f;       // how much lower it hangs around a tower's head (the mushroom) (was 0.87, 2026-11-10 bake) (was 0.49, 2026-11-25 bake)
    float cv2DetailLodStartM = 8900.0f; // detail erosion fades from here to 4x
    float cv2ShapePeriodM = 2700.0f;   // tiling periods of the noise volumes (was 1900.0, 2026-11-10 bake; exact, not 2 s.f.: a noise / map coordinate scale, rounding re-rolls every cloud) (was 3099.55, 2026-12-22 bake)
    float cv2DetailPeriodM = 552.941162f; // (was 1800.0, 2026-11-10 bake; exact, not 2 s.f.: a noise / map coordinate scale, rounding re-rolls every cloud) (was 341.176, 2026-12-22 bake)
    float cv2CellPeriodM = 32000.0f;
    float cv2ClusterPeriodM = 256000.0f;
    float cv2WindMps = 8.0f;           // noise advection (the weather map itself is static until phase 5)
    float cv2EdgeSharpness = 2.3f;     // density gain after erosion (clamped at 1): harder surfaces (was 1.5, 2026-11-10 bake)
    float cv2WeatherWarpKm = 100.0f;     // mesoscale warp of the weather lookup (hides its 5 km texels) (was 7.0, 2026-11-10 bake)
    int   cv2DebugView = 0;            // 1 iterations, 2 opacity, 3 depth zebra, 4 weather at shell entry
    GpuCloudV2Type cv2Types[kCloudV2Types] = {
        // alt: base, top, flatness (0 dome, 1 deck), base var | shape: ext, erosion, billow, anvil | look: ms, amb, conv, precip
        {{400.0f, 1300.0f, 1.0f, 150.0f}, {0.030f, 0.35f, 0.3f, 0.0f}, {1.0f, 1.0f, 0.0f, 0.5f}},  // stratus
        {{900.0f, 2200.0f, 0.7f, 250.0f}, {0.040f, 0.55f, 0.6f, 0.0f}, {1.0f, 1.0f, 0.5f, 0.5f}},  // stratocumulus
        {{1000.0f, 3200.0f, 0.0f, 300.0f}, {0.050f, 0.75f, 1.0f, 0.0f}, {1.0f, 1.0f, 1.0f, 0.5f}},  // cumulus
        {{1000.0f, 7000.0f, 0.0f, 300.0f}, {0.060f, 0.8f, 1.0f, 0.0f}, {1.0f, 1.0f, 1.0f, 1.0f}},   // congestus
        {{900.0f, 11500.0f, 0.15f, 300.0f}, {0.080f, 0.7f, 0.9f, 1.0f}, {1.0f, 0.9f, 0.9f, 2.0f}}};  // cumulonimbus

    // Frame-to-frame state for the temporal resolve.
    uint32_t cv2Frame = 0;
    bool cv2FullRateNow = false;       // this frame's march covers every half-res pixel
    int cv2OrbitQuietFrames = 0;       // frames in a row the orbit block's conditions held (cv2SparseBlockOrbit)
    bool cv2OrbitBlockNow = false;     // this frame marches the orbit block (harness `state`)
    float cv2OrbitDebtPx = 0.0f;       // the orbit gate (cv2OrbitGate): pixels turned above the limit, draining at it
    float cv2OrbitTurnPxNow = 0.0f;    // this frame's turn, cloud-grid pixels
    bool  cv2OrbitOver = false;        // the debt passed the burst: off until the view has not turned for the wait
    int   cv2OrbitStillFrames = 0;     // frames / seconds in a row without a turn
    float cv2OrbitStillS = 0.0f;
    int   cv2OrbitSinceJumpFrames = 0; // frames since a jump or an eye step (above full_rate_above_km)
    float cv2OrbitSinceJumpS = 0.0f;   // ... and seconds (frame dt, capped at 0.1 s a frame)
    int   cv2OrbitSinceZoomFrames = 100000;   // frames / seconds since a zoom
    float cv2OrbitSinceZoomS = 1000.0f;
    float cv2OrbitTurnLoad = 0.0f;     // turning frames, forgotten over 32 (the accumulation cap follows it)
    float cv2OrbitAccumNow = 0.0f;     // this frame's accumulation cap (cv2.samp.x)
    uint32_t cv2SparseBlockNow = 2;    // this frame's sparse block (K x K pixels a ray; "sparse_block" on the full-res grid's sparse march)
    bool cv2FullResHeldNow = false;    // this frame's full-res sparse sample is held at one pixel of each block (cv2FullResMovingMode 1)
    bool cv2HalfRateNow = false;       // ... or, "Half rate while moving", half of them (a checkerboard)
    bool cv2AdaptiveNow = false;       // ... or the adaptive rate: sparse, with full-rate tiles where the parallax is large
    bool cv2SmoothNow = false;         // ... or the full-res grid's smooth tiles at a quarter of its density (pass F)
    bool cv2HistoryValid = false;
    glm::mat4 cv2PrevSkyView{1.0f};
    glm::vec3 cv2PrevObsDir{0.0f, 0.0f, 1.0f};
    glm::dvec3 cv2PrevEye{0.0};
    float cv2PrevTanHalf = 1.0f, cv2PrevAspect = 1.0f;
    double cv2PrevSimT = 0.0;
    double cv2PrevDrift = 0.0;          // the map drift angle last frame (rad)
    uint64_t cv2SettingsHash = 0;      // a change drops the history
    // The Sun shadow grids live in the clouds' space, not on screen: a resize of the screen images (the HQ photo's
    // target, a render-scale step) or a change of the march RATE drops the screen history but not them.
    uint64_t cv2FieldHash = 0;         // cv2SettingsHash without the march rate
    bool cv2ScreenResetOnly = false;   // the history was dropped by recreating the screen images alone

    // Resources. Static: the bakes, the UBO, samplers. Swapchain-sized: the quarter-grid samples
    // and the half-grid resolved/history images.
    VkImage cv2WeatherImg = VK_NULL_HANDLE;
    // Weather EVOLUTION (cloud_v2_weather.comp, decision A): the bake's pipeline and per-mip sets stay
    // alive, and recordWeatherEvolution re-bakes one face per frame (all mips) as sim time moves.
    struct GpuWeatherPC
    {
        int32_t faceSize;
        float srcLod;
        int32_t face;          // -1 = all six
        float pad;             // the convective-variance ring's scale in texels (2 at the 2048 level, else 1)
        glm::vec4 evo0;        // the two advected copies' ages (s) and weights
        glm::vec4 evo1;        // x wind (m/s), y growth, z sim time (s, wrapped), w the faces to bake (bits; 0 = all six)
        glm::vec4 evo2;        // xyz the Sun three hours ago (map frame), w afternoon land convection
        glm::vec4 remap;       // x Coverage, y clear, z full (coarse levels store the true mean coverage), w mip
        glm::vec4 wx;          // xy cos / sin of the map's drift (cv2Drift), z the first row to bake (a slice), w unused
        glm::vec4 storm;       // the storms' own cloud (stormStamp): x tower radius (m), y storm cumulus reach (m),
                               // z head drift (m), w Cb flare
        glm::vec4 storm2;      // x "Storm cloud field" (0 = off), y its clear moat's strength
    };
    static_assert(sizeof(GpuWeatherPC) == 128, "GpuWeatherPC == cloud_v2_weather.comp's PC");
    GpuWeatherPC weatherEvoPC(int face, uint32_t mip) const;
    uint64_t weatherBakeHash() const;  // the settings the weather cube was baked with (a change re-bakes every face)
    void recordWeatherEvolution(VkCommandBuffer cmd);
    // A phone's clouds' own weather map, made and given back with them (phoneClouds_).
    struct PhoneWeather
    {
        static constexpr uint32_t kFace = 1024;
        VkImage img = VK_NULL_HANDLE;
        VmaAllocation mem = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        std::vector<VkImageView> mips;
        std::vector<VkDescriptorSet> sets;
        VkDescriptorPool pool = VK_NULL_HANDLE;
        uint32_t rev = 0; // counts when all six faces have been made anew (a jump, a setting, the storms of a paused moment)
        static constexpr int kPieces = 24, kPiecesAFrame = 4; // a quarter of a face each: some 5 ms on an S22
        int at = kPieces; // the next piece of that (kPieces: done)
    } phoneWx_;
    void createPhoneWeather(VulkanContext &ctx);
    void destroyPhoneWeather(VkDevice device);
    void phoneWxSwap(); // the bakes' image and sets: that one's for the small one's, and back
    void recordHazeWeather(VkCommandBuffer cmd); // a phone's without clouds: the one level the air's haze reads
    double phoneWxT_ = -1e30, phoneWxPrevT_ = -1e30;
    uint64_t phoneWxHash_ = 0, phoneWxSig_ = 0;
    void recordWeatherBakeDispatches(VkCommandBuffer cmd, int face, uint32_t faceMask, int slice = -1, uint32_t rectMask = 0u);
    // (2026-10-27, weather perf pass 2) In time warp a face in view bakes its two finest levels only over the rectangle
    // the eye can see (its horizon + the cloud tops beyond it + the flow's reach: weatherViewRect); the rest of the face
    // is due at the out-of-view rate. cv2WxRectT / cv2WxRect: the last such bake (level-0 texels [x0, y0, x1, y1)).
    bool weatherViewRect(int face, const glm::dvec3 &mapEye, double capRad, glm::ivec4 &rect) const;
    bool cv2WxRectBake = true;         // clouds_v2.weather_rect_bake (no UI): the A/B
    float cv2WxRectMaxShare = 0.5f;    // clouds_v2.weather_rect_max_share: a rectangle over this share of a face bakes whole
    float cv2WxRectMarginDeg = 12.0f;  // clouds_v2.weather_rect_margin_deg: the cap past the eye's horizon (deg)
    int cv2WxRectLevels = 5;           // clouds_v2.weather_rect_levels: the levels baked as the rectangle (from 0; >= 128 a side)
    double cv2WxRectT[6] = {-1e30, -1e30, -1e30, -1e30, -1e30, -1e30};
    glm::ivec4 cv2WxRect[6]{};
    uint32_t cv2WxRectBakes = 0;       // faces baked as a rectangle so far (harness state)
    // One face's re-bake outside time warp is spread over kCv2WxSlices frames of rows (a 2048 face is ~1.2 ms).
    static constexpr int kCv2WxSlices = 4;
    int cv2WxSliceFace = -1, cv2WxSliceNext = 0;
    uint64_t cv2WxStormSig = 0;   // the storms uploaded (counts), last frame
    VkImageView cv2WxL1View = VK_NULL_HANDLE;   // level 1 of the cube, read by the bake of level 0
    VkDescriptorSetLayout cv2WxSetLayout = VK_NULL_HANDLE;
    VkPipelineLayout cv2WxPipeLayout = VK_NULL_HANDLE;
    VkPipeline cv2WxPipeline = VK_NULL_HANDLE;
    VkDescriptorPool cv2WxPool = VK_NULL_HANDLE;
    std::vector<VkDescriptorSet> cv2WxSets;
    std::vector<VkImageView> cv2WxMipViews;
    double cv2WxBakedT[6] = {};        // sim time each face was last baked at
    double cv2WxPrevT = -1e300;        // sim time of the last frame's recordWeatherEvolution (its step: time warp)
    bool cv2WxOneFace = false;         // A/B (clouds_v2.weather_one_face): never bake all six faces together
    // "Weather cube tick (s)" (clouds_v2.weather_tick_s, 2026-10-25): with storm objects stamped, a face is re-baked once
    // it is this much sim time behind. It was 45 s: a hurricane moves ~45 m/s through the map's frame (the drift plus its
    // track), so every re-bake stepped its arms ~2 km and its eyewall round, which read from orbit as cells jumping.
    float cv2WxTickS = 10.0f;
    VkQueryPool cv2WxQuery = VK_NULL_HANDLE;   // two timestamps round a bake (harness state: weather.cube.bake_ms)
    // Two stamps per frame slot (frames in flight): a slot's are read when it comes round again, after its fence.
    uint32_t cv2WxSlot = 0;
    bool cv2WxStamped[VulkanContext::kMaxFramesInFlight] = {};
    float cv2WxStampedFaces[VulkanContext::kMaxFramesInFlight] = {}, cv2WxLastBakeFaces = 0.0f;   // faces in the stamped bake (a slice: a quarter)
    float cv2WxBakeMs = 0.0f;                  // the last bake's GPU time
    float cv2WxBakeMsPerFace = 0.0f;           // eased
    uint32_t cv2WxAllSixBakes = 0;     // frames that baked all six faces at once (harness state)
    uint64_t cv2WxHash = 0;            // the evolution settings the faces were baked with
    // ── Weather events: storm objects (SatelliteSimWeather.cpp, shaders/include/cv2_storms.glsl) ──
    // The towers alive this frame, uploaded with a spatial index; the cloud shaders draw towers only from it.
    struct GpuStormTower { glm::vec4 a, b, c; };   // = cv2_storms.glsl CV2Tower
    static_assert(sizeof(GpuStormTower) == 48, "GpuStormTower == cv2_storms.glsl's CV2Tower");
    static constexpr uint32_t kStormMaxTowers = 8192, kStormTableSize = 65536, kStormListSize = 196608,
                              kStormBinsPerFace = 256, kStormMaxPerBin = 12;   // = cv2_storms.glsl's constants
    static constexpr VkDeviceSize kStormTowersOffset = 16;
    static constexpr VkDeviceSize kStormTableOffset = kStormTowersOffset + 48ull * kStormMaxTowers;
    static constexpr VkDeviceSize kStormListOffset = kStormTableOffset + 8ull * kStormTableSize;
    // The anvil SHIELDS (2026-10-23, = cv2_storms.glsl CV2Shield / kCv2Shield*): one per storm, in coarser bins.
    struct GpuStormShield { glm::vec4 a, b, c, d; };
    static_assert(sizeof(GpuStormShield) == 64, "GpuStormShield == cv2_storms.glsl's CV2Shield");
    static constexpr uint32_t kShieldMax = 4096, kShieldTableSize = 32768, kShieldListSize = 131072,
                              kShieldBinsPerFace = 128, kShieldMaxPerBin = 31;   // (31: a cyclone's arm cirrus)
    static constexpr uint32_t kShieldEnvBinsPerFace = 64;   // the bake's envelope index (= kCv2ShieldEnvBinsPerFace)
    static constexpr VkDeviceSize kShieldHeadOffset = kStormListOffset + 4ull * kStormListSize;
    static constexpr VkDeviceSize kShieldsOffset = kShieldHeadOffset + 16;
    static constexpr VkDeviceSize kShieldTableOffset = kShieldsOffset + 64ull * kShieldMax;
    static constexpr VkDeviceSize kShieldListOffset = kShieldTableOffset + 8ull * kShieldTableSize;
    // Tropical cyclones (2026-10-23, = cv2_storms.glsl CV2Cyclone): the bake stamps their bands, eyewall and eye.
    // (2026-11-10, flowmaps: e = the cyclone's flow-map clock, window and velocity through the noise frame, cv2CycFlowAt.)
    struct GpuStormCyclone { glm::vec4 a, b, c, d, e; };
    static_assert(sizeof(GpuStormCyclone) == 80, "GpuStormCyclone == cv2_storms.glsl's CV2Cyclone");
    static constexpr uint32_t kCycloneMax = 8;
    static constexpr VkDeviceSize kCycHeadOffset = kShieldListOffset + 4ull * kShieldListSize;
    static constexpr VkDeviceSize kCyclonesOffset = kCycHeadOffset + 16;
    // The ENVELOPE index (2026-10-22): the same towers, each listed out to its envelope (cv2_storms.glsl
    // cv2StormEnvRadius: ~1.8x its reach), read only by the weather bake (its storm cloud field, stormStamp).
    static constexpr uint32_t kStormEnvTableSize = 131072, kStormEnvListSize = 393216;
    // The haboobs' DUST WALL grid (2026-10-24, = cv2_storms.glsl cv2DustHead / cv2DustFrame / cv2DustGrid): weatherFillDustGrid.
    static constexpr uint32_t kDustGridN = 512;   // = kCv2DustGridN
    static constexpr VkDeviceSize kDustHeadOffset = kCyclonesOffset + sizeof(GpuStormCyclone) * kCycloneMax;
    static constexpr VkDeviceSize kDustFrameOffset = kDustHeadOffset + 16;
    static constexpr VkDeviceSize kDustGridOffset = kDustFrameOffset + 64;
    static constexpr VkDeviceSize kStormEnvTableOffset = kDustGridOffset + 4ull * kDustGridN * kDustGridN;
    static constexpr VkDeviceSize kStormEnvListOffset = kStormEnvTableOffset + 8ull * kStormEnvTableSize;
    // The envelope index's own copy of the towers, a.xyz where the low cloud's weather lookup sees each (the flowed map,
    // cv2FlowDisp): the bake stamps there (buildStormEnvIndex).
    static constexpr VkDeviceSize kStormEnvTowersOffset = kStormEnvListOffset + 4ull * kStormEnvListSize;
    // The shields' copy for the bake (their spines at the flowed positions) and its index.
    static constexpr VkDeviceSize kShieldEnvTableOffset = kStormEnvTowersOffset + 48ull * kStormMaxTowers;
    static constexpr VkDeviceSize kShieldEnvListOffset = kShieldEnvTableOffset + 8ull * kShieldTableSize;
    static constexpr VkDeviceSize kShieldEnvOffset = kShieldEnvListOffset + 4ull * kShieldListSize;
    static constexpr VkDeviceSize kStormBufBytes = kShieldEnvOffset + 64ull * kShieldMax;
    static_assert(kShieldHeadOffset % 16 == 0 && kStormEnvTableOffset % 16 == 0 && kShieldEnvOffset % 16 == 0,
                  "std430: the storm buffer's vec4 arrays start on 16 bytes");
    VkBuffer stormBuf = VK_NULL_HANDLE;
    VmaAllocation stormMem = VK_NULL_HANDLE;
    void *stormMapped = nullptr;
    std::unique_ptr<wx::Catalog> stormCatalog;
    std::unique_ptr<wx::StormClimatology> stormClim;
    std::vector<wx::Tower> stormTowers;          // this frame's, strongest first
    struct StormEntry { uint32_t key, tower; };
    std::vector<StormEntry> stormEntries;
    std::vector<glm::uvec2> stormTable;
    std::vector<StormEntry> stormEnvEntries;     // the envelope index's (key, tower) pairs
    std::vector<GpuStormTower> stormGpuTowers;   // this frame's towers as uploaded (the envelope index copies them)
    std::vector<glm::uvec2> stormEnvTable;
    std::vector<uint32_t> stormCounts;
    // The slots each table filled last (fillStormIndex clears and re-uploads only those).
    std::vector<uint32_t> stormTableUsed, stormEnvTableUsed, shieldTableUsed, shieldEnvTableUsed;
    std::vector<wx::Shield> stormShields;        // this frame's anvil shields
    // (2026-10-26) the organised storms alive this frame (id, centre in the map frame): the haboobs' candidates, so a
    // storm whose towers have just died keeps its outflow's dust (haboobFrontOf's lagged towers)
    std::vector<std::pair<uint64_t, glm::dvec3>> stormOrganisedNow;
    std::vector<GpuStormShield> stormGpuShields; // as uploaded (the bake's flowed copy is made from these)
    std::vector<StormEntry> shieldEntries, shieldEnvEntries;
    std::vector<glm::uvec2> shieldTable, shieldEnvTable;
    float stormComplexes = 0.9f;                 // clouds_v2.storm_complexes: x the squall lines' / MCSs' spawn rate (was 1.0, 2026-11-10 bake)
    float stormCyclones = 1.0f;                  // clouds_v2.storm_cyclones: x each basin's tropical cyclones a season
    std::vector<wx::CycloneState> stormCyclonesNow;   // this frame's, strongest first
    float stormSurge = 1.0f;                     // clouds_v2.storm_surge: x the cyclones' storm surge (0 = none, 0..2)
    double surgeAtDir(const glm::dvec3 &earthDir, double *peakOut = nullptr) const;   // the rise at the coast (m), CPU
    glm::dvec3 stormFlowedDir(const glm::dvec3 &wd, double t) const;   // where the low cloud reads the cube for wd
    // Tornadoes and waterspouts (2026-10-23, SatelliteSimWeather.cpp): fixed by their storm's id; drawn as plume
    // Gaussians (the dust list after the launches').
    struct TornadoNow
    {
        bool active = false, spout = false, sea = false;
        double t0 = 0.0, t1 = 0.0;          // J2000 s
        uint32_t seed = 0;
        uint64_t stormId = 0;
        float r0 = 100.0f;                  // its width at the ground (m, radius)
        glm::dvec3 mapDir{0, 0, 1}, earthDir{0, 0, 1};
        // (2026-11-08) the inner place under the tower's own base (tornadoOf); earthDir above is the place DRAWN: the
        // outer place (mapDir) while a storm base stands over it, else this one (TornadoProbe::choice).
        glm::dvec3 mapDirIn{0, 0, 1}, earthDirIn{0, 0, 1};
        int placement = 0;                  // the place drawn: 0 outer (mapDir), 1 inner (mapDirIn)
        glm::dvec3 upwindMap{1, 0, 0};      // map-frame tangent away from the forward flank (the inflow side)
        // Drawn (weatherFillTornadoes, 2026-10-23): the DRAWN cloud's base over it (the GPU probe, eased; else the Cb
        // type's base), the optical depth of the cloud above, and the light on the funnel relative to clear sky.
        float baseAglM = 0.0f, tauAbove = 0.0f, lightK = 1.0f;
        bool  baseProbed = false;
        // (2026-10-27, issue 20261027_212628) 0..1: whether a real storm base stands over it (the probe found cloud within
        // kTornadoMaxBaseAglM of the ground with at least kTornadoMinTauAbove above it), eased. The funnel, wall cloud,
        // debris and roar are x this: no cloud over the column, no tornado.
        float present = 0.0f;
        float towerKm = 0.0f, towerKmIn = 0.0f, rcKm = 0.0f; // the places' distance from the tower's axis, its radius (km)
    };
    std::vector<TornadoNow> tornadoesNow;   // drawn this frame
    // The tornado probes (cloud_v2_lightning.comp threads 2-5): the columns asked for this frame (storm ids, 0 = none) and
    // what came back, per storm, eased (base altitude m ASL, optical depth above).
    // Per frame slot (frames in flight): the columns a frame asked for and whether its lightning pass answered
    // them; the slot's copy of the flash buffer's head holds that frame's answers.
    uint64_t tornadoProbeIdsS[VulkanContext::kMaxFramesInFlight][4] = {};
    uint8_t tornadoProbeCandS[VulkanContext::kMaxFramesInFlight][4] = {};   // which place each column was (0 outer, 1 inner)
    uint32_t tornadoProbeRot = 0;                                            // the columns' rotation over >2 tornadoes
    bool tornadoProbeRanS[VulkanContext::kMaxFramesInFlight] = {};
    bool harnessTornadoHidden_ = false;   // harness `storms tornado draw=0`: the funnels are listed but not drawn (A/B)
    // found: the LAST answer held a base (0xFFFF = no cloud in the column); present: the eased presence (see TornadoNow).
    // Per place (2026-11-08: c[0] the outer, c[1] the inner, tornadoOf) and which one is drawn (-1 none yet).
    struct TornadoProbe
    {
        struct Cand { float baseAsl = 0.0f, tau = 0.0f; bool valid = false, found = false; double wall = 0.0; } c[2];
        int choice = -1;
        float present = 0.0f;
        double wall = 0.0, presWall = 0.0;
    };
    std::unordered_map<uint64_t, TornadoProbe> tornadoProbes;
    // Each funnel's ground (2026-10-25): the full DEM under it (launchsim::demElevCpu), xyz = the Earth-fixed direction it
    // was read at, w = metres above sea level; re-read once the funnel has moved ~500 m. (weatherFillTornadoes)
    std::unordered_map<uint64_t, glm::dvec4> tornadoGround;
    bool tornadoOf(const wx::Storm &S, double t, TornadoNow &out) const;   // its tornado (if any) and where at t

    // ── The Weather window's FEATURED events (2026-10-23, SatelliteSimWeatherFeatured.cpp) ─────────────────────
    // Reserved slots, always in the same order and the same size (the user: "anytime a new storm appears the window's
    // extents change"; "we should always have a tornado, haboob ready to go to"; cool events over storms near you): the
    // next tornado, the strongest hurricane / typhoon, the next haboob, the strongest supercell, the strongest squall
    // line / MCS, the next waterspout, the biggest wildfire. Tornadoes, waterspouts and haboobs are searched FORWARD in
    // sim time (up to 24 / 24 / 48 h) on a second storm catalog (`wxScout`, same configuration: asking the main one for
    // another time evicts the bins the renderer needs), a few steps a frame while the window is open; the rest come from
    // the storms / cyclones alive now and the fires burning now (worker thread: firesWorld scans the globe).
    enum WxFeatKind { kFeatTornado = 0, kFeatHurricane, kFeatHaboob, kFeatSupercell, kFeatLine, kFeatSpout, kFeatFire, kFeatCount };
    struct WxFeatured
    {
        bool found = false;           // something to show
        bool searching = true;        // the forward search has not reached it yet
        double tEvent = 0.0, tEnd = 0.0;   // J2000 s: the moment to watch, and when it is over
        bool day = true;              // the Sun up there at tEvent
        glm::dvec3 earth{0.0, 0.0, 1.0};   // Earth-fixed, at tEvent
        bool hasStorm = false;
        wx::Storm storm;              // a copy (the catalogs evict)
        TornadoNow torn;              // tornado / waterspout slots
        bool spout = false, landOk = false;   // (its rank: a tornado over land beats one over water)
        int rank = -1;                // tornado / waterspout: day 8 + land 4 + drier region 2 + outside the tropics 1
        WxStormRow row;               // supercell / line slots (alive now)
        wx::Cyclone cyc, cycNext;     // hurricane slot: the strongest active one, and the next major one
        bool hasCyc = false, hasCycNext = false;
        wx::Fire fire;
        wx::FireState fireState;
    };
    WxFeatured wxFeat[kFeatCount];
    std::unique_ptr<wx::Catalog> wxScout;
    wx::Env wxScoutEnv;               // the main catalog's configuration (SatelliteSimWeather.cpp keeps a copy)
    wx::Settings wxScoutSettings;
    uint64_t wxScoutKey = 0;
    double wxScanBase = -1e300;       // the forward search's start (sim s)
    int wxScanStep = 0;               // the next 30-min step
    bool wxScanDone = true;
    int wxScanRestarts = 0;
    std::unordered_set<uint64_t> wxScanSeen;   // tornado / waterspout candidates already looked at
    // The search's state on its worker (perf4-cpu 2026-10-24: the steps ran on the main thread, up to ~12 ms each).
    struct WxScanState
    {
        double base = 0.0, now = 0.0;
        int step = 0;
        bool done = false;
        std::unordered_set<uint64_t> seen;
        WxFeatured ft, fs, fh;   // the tornado, waterspout and haboob slots as the search left them
    };
    std::future<WxScanState> wxScanJob;
    std::atomic<bool> wxScanCancel{false};
    bool wxScanJobStale = false;   // a restart while it ran: its result is dropped
    void weatherScanStep(WxScanState &S) const;
    void weatherFeaturedFinish(double maxS);   // harness: the search to its end
    double wxFeatNowWall = -1e300, wxFeatNowSim = -1e300;
    double wxFireSim = -1e300;
    std::future<std::vector<wx::Fire>> wxFireJob;
    double wxFireJobT = 0.0;
    int wxFeatPendingSlot = -1, wxFeatPendingAct = 0;   // applied after the layout
    std::vector<uint64_t> wxNearSlotIds;                // the Storms tab's sticky "near you" slots
    std::vector<WxStormRow> wxNearSlots;
    void weatherFeaturedUpdate();                       // per frame while the window is open (bounded)
    void weatherFeaturedNow(const std::vector<WxStormRow> &alive);   // the supercell / line slots (rows refresh)
    void weatherFeaturedRestart(double now);
    bool weatherFeaturedAct(int slot, int act, std::string &msg);
    bool weatherWatchTornadoOf(const wx::Storm &st, int mode, std::string &msg);   // 0 a minute before, 1 close, mid-way
    double weatherSunSin(const glm::dvec3 &earth, double t) const;
    void buildWeatherFeatured(const UIInput &inp, UIRenderer &ui);
    nlohmann::json weatherFeaturedJson();
    void weatherFillTornadoes(GpuDustCloud *out, uint32_t &n);
    double stormUploadedT = -1e300;
    std::chrono::steady_clock::time_point stormUploadedWall_{};
    uint64_t stormEnvKey = 0;
    bool  stormObjects = true;                   // weather.storm_objects (off = no towers at all)
    float stormFrequency = 0.2f;                 // weather.storm_frequency: x the calibrated spawn rate (was 1.0, 2026-11-10 bake) (was 0.18, 2026-11-25 bake)
    float stormLifeScale = 5.0f;                 // weather.storm_life: x every storm's lifetime (was 1.0, 2026-11-25 bake)
    // The anvil shield's spread and linger (2026-11-03, issue 20261030_210137; wx::Settings::anvilFormS / anvilLingerS):
    // clouds_v2.storm_anvil_form_min / storm_anvil_decay_min, slots 450 / 451. Were a fixed 15 / 35 min.
    float stormAnvilFormMin = 240.0f; // (was 60.0, 2026-11-10 bake)
    // The tower's drawn top climbs to the anvil over this (wx::Settings::towerRiseS, clouds_v2.storm_tower_rise_min,
    // slot 452; 0 = the old ~3-min climb with its strength).
    float stormTowerRiseMin = 120.0f; // (was 30.0, 2026-11-10 bake) (was 26.0, 2026-11-25 bake)
    float stormAnvilDecayMin = 240.0f; // (was 70.0, 2026-11-10 bake)
    // 2026-11-08 (weather salvage): which single cells spread an anvil (wx::Settings::singleAnvils: 0 none, 1 supercells,
    // 2 all) and the storm complexes' spacing (lineGapBins, 3-h bins); clouds_v2.storm_single_anvils / storm_complex_gap, slots 544 / 545.
    float stormSingleAnvils = 2.0f; // (was 1.0, 2026-11-10 bake)
    float stormComplexGap = 2.0f;
    float stormCloudField = 0.65f;                // clouds_v2.storm_field: each storm's own cloud in the weather cube (was 1.0, 2026-11-10 bake)
                                                 // (cloud_v2_weather.comp stormStamp; 0 = the map alone)
    float stormMoat = 0.0f;                      // clouds_v2.storm_moat: the clear moat round a storm (x the field) (was 1.0, 2026-11-25 bake)
    // 2026-11-10 (storms, issue_20261110_185127): the moat's width (km past the storm's cumulus), its feathering (0 = a hard
    // edge, 1 = soft across its whole width) and the share of storms that have one (by tower). Slots 568-570.
    float stormMoatWidthKm = 12.0f;              // clouds_v2.storm_moat_width_km
    float stormMoatFeather = 0.6f;               // clouds_v2.storm_moat_feather
    float stormMoatFrequency = 0.5f;             // clouds_v2.storm_moat_frequency
    // 2026-11-10 (storms, issue_20261110_183113): the cloud INSIDE a storm (a storm object's cumulus within its towers'
    // radius + half "Storm cumulus reach", whose outer half keeps "Storm cumulus top"; and a tropical cyclone's storm mass,
    // clouds_v2.glsl sK): its towers' height as a share of the cumulonimbus top (0.85 = the mass as it was), how full it is
    // (the canyons between its towers fill), the heads' overhang over narrower stems, and its lobes' size. Slots 571-574.
    float stormTowerHeight = 0.28f;              // clouds_v2.storm_tower_height (was 0.85, 2026-11-25 bake)
    float stormFullness = 0.28f;                  // clouds_v2.storm_fullness (was 0.6, 2026-11-25 bake)
    float stormOverhang = 0.43f;                  // clouds_v2.storm_overhang (was 0.4, 2026-11-25 bake)
    float stormPuffiness = 0.41f;                 // clouds_v2.storm_puffiness (was 0.4, 2026-11-25 bake)
    // 2026-11-12 (storms, issue_20261112_220642 "Storm shape"): the cumulus-scale lobes' weight on deep convection (the storm
    // mass, storm objects' towers), in place of "Storm cumulus fine lobes" there; the storm-scale lobes alone are kilometres
    // wide and left the towers smooth ridges. Slot 622.
    float stormBillowLobes = 1.8f;               // clouds_v2.storm_billow_lobes (was 2.0, 2026-11-25 bake)
    // (2026-11-14, cloudflip; no UI) the coverage over which the low field fades in from none at zero (clouds_v2.glsl
    // cv2ZeroCoverLift); 0 = the old step (any coverage over 0 drew a whole fair-weather field)
    float cv2ZeroCoverFade = 0.02f;              // clouds_v2.zero_cover_fade
    bool  stormIndexTight = true;                // clouds_v2.storm_index_tight: list a bin only where a tower / shield can reach it
                                                 // (2026-10-27; false = every bin of the bounding rectangle, the A/B)
    int   stormShieldBinsAB = 0;                 // clouds_v2.storm_shield_bins_ab (no UI): 64 = list shields in the old
                                                 // 156-km bins (an A/B); 0 = kShieldBinsPerFace (128)
    float stormArmCirrus = 0.67f;                 // clouds_v2.storm_arm_cirrus: the cirrus along a cyclone's arms (x, 0 = none) (was 1.0, 2026-11-25 bake)
    // A tropical cyclone's SHAPE (2026-11-03, issue 20261030_205220; wx::CycloneShape, Settings > Weather > Storm objects,
    // slots 455-461, clouds_v2.storm_cyc_*): the main arms (count; was 2 -> 5.4 with intensity), their tightness (x the
    // pitch's cotangent) and turning speed (x bandRot), the minor swirls between them, the upper deck's spiral (the CDO's
    // outline and the cirrus deck's arms), the outflow cirrus' coverage and its streaks.
    float stormCycArms = 0.0f; // (was 2.0, 2026-11-25 bake)
    float stormCycTightness = 0.88f; // (was 1.0, 2026-11-25 bake)
    float stormCycArmSpeed = 1.3f; // (was 1.0, 2026-11-25 bake)
    float stormCycMinorSwirls = 1.1f; // (was 1.0, 2026-11-25 bake)
    float stormCycDeckSpiral = 0.45f; // (was 0.6, 2026-11-25 bake)
    float stormCycOutflow = 0.92f; // (was 1.0, 2026-11-25 bake)
    float stormCycStreaks = 0.23f; // (was 0.6, 2026-11-25 bake)
    bool  stormCycSpiralAB = true;               // clouds_v2.storm_cyc_spiral (no UI): false = the pre-2026-11-03 upper deck
                                                 // (outflow disc + arm-cirrus capsule chains), the perf A/B
    wx::CycloneShape cycloneShape() const
    {
        wx::CycloneShape k;
        k.arms = stormCycArms;
        k.tightness = stormCycTightness;
        k.speed = stormCycArmSpeed;
        k.minor = stormCycMinorSwirls;
        k.deckSpiral = stormCycDeckSpiral;
        k.outflow = stormCycOutflow;
        k.streaks = stormCycStreaks;
        k.spiral = stormCycSpiralAB;
        return k;
    }
    // Wildfires (2026-10-23, Wildfire.h, SatelliteSimWildfire.cpp): hashed on the biome map's fuel x the season's
    // dryness; smoke as plume Gaussians (a contiguous range of the dust list, spectral: smoke.glsl), the front as point
    // sprites (kFireBuf) and its light as engine lights.
    // OFF by default since 2026-12-01 (issue_20261201_201332: the smoke's particle -> cloud-layer path costs up to
    // ~30 ms of cloud march and cuts blocky dark holes in the clouds; off until the plume rework). The key was renamed
    // from "wildfires" so every saved 1.0 (settings.json, cinematic / tour key patches) reads as off once; the Weather
    // window's slider still turns them on. At 0 every wildfire path returns early (weatherFillWildfires,
    // smokeLayerBuild, weatherFillFireParams, recordWildfireGround, recordSmokeLayer).
    float wildfireRate = 0.0f;     // clouds_v2.wildfire_rate: x the calibrated fire rate (0 = none)
    float wildfireSmoke = 0.0f;    // clouds_v2.wildfire_smoke (the user's look, baked 2026-11-18): x the smoke's optical depth (was 0.93, 2026-12-22 bake)
    float wildfireLight = 1.0f;    // clouds_v2.wildfire_light: x the fire front's light (points and the glow)
    // The smoke's look (2026-10-26, issues 20261026_204045 / _204239: "too beige", "do we have any controls for smoke?"):
    float wildfireSmokeBright = 0.70f;  // clouds_v2.wildfire_smoke_brightness (baked 2026-11-18): x the light the smoke scatters
    float wildfireSmokeTint = -0.52f;   // clouds_v2.wildfire_smoke_tint (baked 2026-11-18): -1 blue-grey .. 0 neutral grey .. +1 brown
    int wildfireFlameBand = 1;           // clouds_v2.wildfire_flame_band (no UI): 1 = the close-up flames as a band of tongues on screen, 0 = the old sparse tongues (A/B)
    float flameLodScale = 1.0f;          // x the close-up flames' spacing on screen: widened when they overflow their budget
    float flameNearScale = 1.0f;         // x the close-up flames' spacing floor near the eye (1.2 x the flame height): likewise
    bool flameOverflow = false, flameTight = false;   // this frame: the tongues did not fit / fitted only with fewer flames each
    int flameMaxSubLast = 4;             // this frame: the most flames a resolved tongue was given (harness `fires`)
    uint32_t flamesWantedLast = 0;
    // The dust list's share-out between the launches and the weather after them (2026-11-17, issue_20261117_195951):
    // the smoke's demand this frame (Gaussians: segments in view with their pieces, the palls, the smoke at the flames),
    // what the weather asked of the list (tornadoes + haboobs + that demand + the flames' floor; eased down 3% a frame),
    // which launchFillVisuals leaves free next frame, and the floor the smoke leaves the flame band.
    uint32_t smokeDemandLast = 0;
    uint32_t weatherDustWant = 0;
    static constexpr uint32_t kWildfireFlameFloor = 256;
    int wildfireDustShare = 1;   // clouds_v2.wildfire_dust_share (no UI): 1 = the share-out above, 0 = the old fixed split (A/B)
    int wildfireDebug = 0;              // clouds_v2.wildfire_debug (no UI, harness): bits 1 no flames, 2 no points, 4 no smoke, 8 no smoke at the flames, 16 no embers
    int wildfireSmokeCurtain = 1;        // clouds_v2.wildfire_smoke_curtain (no UI): 1 = smoke Gaussians from the smoke's own spread
                                         // (curtains along the front, nested nodes along a segment, 2026-10-28), 0 = the old pieces (A/B)
    bool wildfireScars = true;           // clouds_v2.wildfire_scars (no UI): the burn scars on the ground (off: isolate the smoke)
    int wildfireSmokeAlloc = 1;          // clouds_v2.wildfire_smoke_alloc (no UI): 1 = trail pieces shared by what is on screen, 0 = the old fair share (A/B)
    float wildfireSmokeSpread = 1.0f;   // clouds_v2.wildfire_smoke_spread: x the plumes' width (same mass: thinner)
    float wildfireSmokeSpectral = 0.72f; // clouds_v2.wildfire_smoke_spectral (baked 2026-11-18): x the Angstrom exponent (1 = ~1.6: the
                                        // Sun / sky through smoke reddened and its thin parts blue; 0 = grey)
    // The smoke LAYER (2026-11-17, issue_20261117_195951; SatelliteSimSmokeLayer.cpp, shaders/smoke_layer.comp): the smoke
    // older than ~1 h (the aged trail and each fire's pall) as a regional haze in curved coordinates, not Gaussians.
    float wildfireSmokeLayer = 1.0f;            // clouds_v2.wildfire_smoke_layer (no UI): x its optical depth; 0 = the trail and palls as Gaussians (A/B)
    float wildfireSmokeLayerSpreadKm = 60.0f;   // clouds_v2.wildfire_smoke_layer_spread_km (no UI): its spread past the pall's own width
    // The layer's map (eye-centred tangent plane, rebuilt each frame from the palls in reach) and its pass
    struct SmokePall
    {
        glm::dvec3 c{0.0}, a{0.0}, b{0.0};   // centre (unit ECEF), its axes (unit ECEF, tangent there)
        double sA = 0.0, sB = 0.0;            // the horizontal sigmas (m), the layer's spread included
        double Sigma = 0.0;                   // its cross-section (m^2): the column x the area
        double zM = 0.0, sZ = 0.0;            // mid height above sea level, vertical sigma (m)
    };
    std::vector<SmokePall> smokePalls;
    static constexpr uint32_t kSmokeLayerRes = 128;    // map texels a side
    static constexpr uint32_t kSmokeLayerHeader = 64;  // bytes before the texels (smoke_layer.comp SmokeLayerBuf)
    static constexpr uint32_t kSmokeShadowSlots = 32;  // the palls as Gaussians for smokeSunTransmit (dust buffer tail)
    static_assert(kMaxDustClouds + kMaxEngineLights + kDustSideSlots == 2490u, "sat_sky.frag kSkySmokePallBase");
    void *smokeLayerMapped = nullptr;
    VkBuffer smokeLayerBuf = VK_NULL_HANDLE;
    VmaAllocation smokeLayerMem = VK_NULL_HANDLE;
    VkDescriptorSetLayout smokeLayerDescLayout = VK_NULL_HANDLE;
    VkDescriptorPool smokeLayerDescPool = VK_NULL_HANDLE;
    VkDescriptorSet smokeLayerDescSet = VK_NULL_HANDLE;
    VkPipelineLayout smokeLayerPipeLayout = VK_NULL_HANDLE;
    VkPipeline smokeLayerPipe = VK_NULL_HANDLE;
    bool smokeLayerAny = false;      // this frame's map holds smoke
    float smokeLayerMaxTau = 0.0f, smokeLayerTopM = 0.0f, smokeLayerHalfM = 0.0f;
    double smokeLayerBuildMs = 0.0;
    void createSmokeLayer(VulkanContext &ctx);
    std::string buildSmokeLayerPipeline(VulkanContext &ctx, const std::string &spv);
    void writeSmokeLayerDescriptors(VulkanContext &ctx);
    void smokeLayerBuild(const glm::dvec3 &up);            // the map from smokePalls (weatherFillWildfires)
    void recordSmokeLayer(VkCommandBuffer cmd, const CloudMarchPC &cpc);
    void destroySmokeLayer(VkDevice dev);
    // Smoke trajectories (2026-10-26, SatelliteSimWildfire.cpp): each parcel advected from its emission through the wind
    // at its own place and time, cached and only extended (a pure function of its emission time).
    struct SmokeEmit
    {
        int nS = 0, mainSrc = 0;
        glm::dvec2 c[5]{};
        double w[5]{}, ext[5]{};
        glm::dvec2 ax[5]{};                    // each section's principal axis along the front (unit, xy)
        double extL[5]{}, extW[5]{};           // its rms spread along / across that axis (m)
        // Each section as 4 SUB-PIECES of equal heat along the front (2026-10-29): offset of the sub-piece's centre from
        // the section's centre (m), its share of the section's heat, and its 2x2 covariance (xx, xy, yy, m^2) about its
        // own centre. The curtain is drawn as a chain of these (merged 4 -> 2 -> 1 as it spreads), never as one straight
        // Gaussian across a curved front.
        glm::dvec2 subOff[5][4]{};
        double subW[5][4]{};
        glm::dvec3 subC[5][4]{};
        double H = 0.0, act = 0.0, Q = 0.0;
        glm::dvec2 wDir{0.0, 1.0};
        bool ready = false;
        uint32_t frame = 0;
    };
    struct SmokeTraj
    {
        const SmokeEmit *em = nullptr;
        const wx::Fire *f = nullptr;   // (valid while being extended this frame only)
        int si = 0;                    // the source; 5 = the low layer (main source), 6 = the pall's parcels
        double tE = 0.0, Hb = 0.0, w0 = 0.0;
        std::vector<glm::dvec2> p;     // positions at the schedule's ages a (fireSmokeStepS)
        std::vector<double> a;
        double need = 0.0;             // the age it must reach this frame
        uint32_t frame = 0;
    };
    std::unordered_map<uint64_t, SmokeEmit> smokeEmits;
    std::unordered_map<uint64_t, SmokeTraj> smokeTrajs;
    uint32_t smokeFrame = 0;
    uint32_t smokeTrajSteps = 0;       // steps integrated this frame (harness `fires`)
    std::vector<std::array<float, 9>> smokeSegDbg;   // the nearest fire's segments (harness `fires`)
    std::vector<wx::Fire> fireCache;           // born in [fireCacheB0, fireCacheB1] round (fireCacheLat, fireCacheLon)
    double fireCacheLat = 1e9, fireCacheLon = 1e9, fireCacheR = 0.0;
    int64_t fireCacheB0 = 0, fireCacheB1 = -1;
    float fireCacheRate = -1.0f;
    struct FireNow
    {
        wx::Fire f;
        wx::FireState s;
        double rangeKm = 0.0;
        double reachK = 1.0;                   // faded out over the last 20% of the reach (no pop)
        float groundM = 0.0f;                  // the ground under its ignition point (the full DEM, cached per fire)
        int gauss = 0, points = 0;
        std::vector<glm::vec4> knots;          // the upper smoke layer's knots (x, y m east / north of ignition, z, age s)
    };
    std::vector<FireNow> firesNow;             // alive and in reach this frame, nearest first
    std::unordered_map<uint64_t, float> fireGroundCache;   // fire id -> the full DEM's height there (a file read each)
    float fireLodScale = 1.0f;                 // x the front points' spacing: widened when a crowd of fires overflows
                                               // the frame's point budget, relaxed back slowly (the levels cross-fade)
    uint32_t firePointsLast = 0, fireFlamesLast = 0, fireLightsLast = 0, fireEmbersLast = 0, nearSmokeLast = 0;   // this frame (harness `fires`)
    std::vector<glm::vec4> fireGlowDbg;   // this frame's glow lights: ENU from the eye (m) xyz, w = r0 (harness `fires`)
    double firePeakFlare = 0.0, fireFlareSum = 0.0, fireGlowSum = 0.0;     // this frame's points / glow (harness `fires`)
    uint32_t smokeSegsLast = 0, smokePiecesLast = 0, smokeSinglesLast = 0, smokeOffViewLast = 0, smokeLostLast = 0;   // (harness `fires`)
    uint32_t fireSmokeSources = 0;                                          // this frame's smoke streaks (harness `fires`)
    // The night map's luminance (earthNightCpu: ~18 km, 0..255 sRGB; the land's blue base ~14): the built-up mask.
    float nightLumCpu(float latDeg, float lonDeg) const
    {
        if (earthNightCpu.empty()) return 0.0f;
        const int x = std::clamp((int)((lonDeg + 180.0f) / 360.0f * earthNightCpuW), 0, earthNightCpuW - 1);
        const int y = std::clamp((int)((90.0f - latDeg) / 180.0f * earthNightCpuH), 0, earthNightCpuH - 1);
        return (float)earthNightCpu[(size_t)y * earthNightCpuW + x];
    }
    // The fire's points and close-up flames stand on the DRAWN ground (2026-10-24): wildfire_ground.comp moves each one
    // to the detailed terrain (DEM + the procedural detail, terrain_detail.glsl) under it before they are drawn. The
    // CPU only knows the DEM (and the 18-km copy between): close up most points sat under the drawn surface and the
    // depth test hid them ("they disappear when you are close").
    uint32_t firePtFirst = 0, firePtCount = 0;     // kFireBuf's wildfire points this frame
    uint32_t flameFirst = 0, flameCount = 0;       // the dust list's flame Gaussians this frame
    VkDescriptorSetLayout fireGroundDescLayout = VK_NULL_HANDLE;
    VkDescriptorPool fireGroundDescPool = VK_NULL_HANDLE;
    VkDescriptorSet fireGroundDescSet = VK_NULL_HANDLE;
    std::array<uint64_t, 6> fireGroundBound_{}; // the handles its set was last written with
    VkPipelineLayout fireGroundPipeLayout = VK_NULL_HANDLE;
    VkPipeline fireGroundPipe = VK_NULL_HANDLE;
    bool fireGroundFailed = false;
    void createWildfireGround(VulkanContext &ctx);
    void recordWildfireGround(VkCommandBuffer cmd, VulkanContext &ctx);
    void weatherFillFireParams(GpuCloudParams &cp);   // the burn scars (sat_sky.frag fireScarAt): last frame's firesNow
    void destroyWildfireGround(VkDevice device);
    uint32_t smokeHdrBits = 0;
    uint32_t aerosolFirst = 0xFFFFFFFFu;       // this frame's first haboob Gaussian (weatherFillHaboobs; one range with the smoke)                 // the dust list header word 1's smoke range (smoke.glsl), this frame's
    struct FirePtSeg   // a segment's points (weatherFillWildfires builds the segments in parallel)
    {
        std::vector<GpuFireball> pts;
        std::vector<double> fl;
    };
    std::vector<FirePtSeg> firePtSeg;
    void weatherFillWildfires(GpuDustCloud *out, uint32_t &n, double pixFull);
    // Haboobs (2026-10-23, SatelliteSimHaboob.cpp): the dust walls on storms' gust fronts over the biome map's dust.
    struct HaboobPoint
    {
        glm::dvec3 dir{0, 0, 1}, out{1, 0, 0}, tan{0, 1, 0};   // Earth-fixed: position, outward (the front's motion), along
        double strength = 0.0;
    };
    float haboobGain = 1.0f;          // clouds_v2.haboobs: x the dust walls (0 = none)
    int haboobsNow = 0;               // storms drawing one this frame
    double haboobNearestKm = -1.0;
    // (towers: the towers to build it from; nullptr = this frame's, stormTowers. lagCat: the catalog the lingering
    // outflow's past towers come from; nullptr = the main catalog when towers is nullptr, else none)
    void haboobFrontOf(const wx::Storm &S, double t, std::vector<HaboobPoint> &pts,
                       const std::vector<wx::Tower> *towers = nullptr, wx::Catalog *lagCat = nullptr) const;
    double haboobPointK(const HaboobPoint &q) const;   // the dust raised there: the biome map's dust x the front's strength x gain
    // The haboob of storm S at t: the front point with the most dust (false: none drawn). Builds the storm's towers
    // itself, from cat (nullptr = the main catalog; the Weather window's forward search passes its scout).
    bool haboobStrongestPoint(const wx::Storm &S, double t, HaboobPoint &best, double &bestK, wx::Catalog *cat = nullptr) const;
    // The Sun on a haboob's face at an Earth-fixed point, clear of its storm's anvil (0..1), and the storm's parts for it.
    double haboobSunOnFace(const glm::dvec3 &pE, double t, const std::vector<wx::Tower> &tw,
                           const std::vector<wx::Shield> &sh) const;
    void haboobStormParts(wx::Catalog &cat, const wx::Storm &S, double t, std::vector<wx::Tower> &tw,
                          std::vector<wx::Shield> &sh) const;
    void weatherFillHaboobs(GpuDustCloud *out, uint32_t &n);
    // The haboobs as CLOUD (2026-10-24): their dust walls rasterised into the storm buffer's dust grid round the observer
    // (cv2_storms.glsl cv2DustWallAt), drawn by the clouds v2 march (clouds_v2.glsl cv2DustWallSigma). Within the grid the
    // plume Gaussians give way to it.
    bool haboobField = true;          // clouds_v2.haboob_field (0 = the plume Gaussians everywhere, the old look)
    void weatherFillDustGrid();
    std::vector<uint32_t> dustGridCpu;           // the grid as written (kDustGridN^2)
    glm::ivec4 dustBox{0, 0, 0, 0};              // the cells written last time (lo x, lo y, hi x, hi y; hi exclusive)
    glm::dvec3 dustGridE{1, 0, 0}, dustGridN{0, 1, 0}, dustGridUp{0, 0, 1};
    double dustGridCellM = 0.0;                  // 0 = no grid this frame
    double dustGridT = -1e300;                   // the sim time the grid was built for
    glm::dvec3 dustGridEye{0, 0, 0};
    glm::dvec3 dustNoiseOff{0, 0, 0};            // the lobe noise's displacement (m, ECEF): the wall's motion + the rise
    glm::dvec3 dustNoiseVel{0, 0, 0};            // the nearest wall's motion over the ground (m/s, ECEF)
    static constexpr double kDustLobePeriodM = 4000.0;   // the walls' lobe noise period: lobes of ~1 km, 500 m, 250 m
    double dustNoiseT = -1e300;
    int dustWallsNow = 0, dustCellsNow = 0;      // storms in the grid, cells with dust (harness `fires`)
    bool dustGpuOn = false;                      // the grid's head says a wall: the march with the haboob code (perf pass 4)
    double dustGridMs = 0.0;
    nlohmann::json wildfiresJson(bool world);
    double stormPrevUploadT = -1e300;            // the previous upload's sim time (a jump re-bakes the weather cube)
    double stormLastFrameT = -1e300;             // last frame's sim time, and how many frames in a row moved > 2 h:
    int    stormFastFrames = 0;                  // past one, the storms are hidden (time warp of ~1 week/s and up)
    struct StormStats { int towers = 0, bins = 0, entries = 0, truncated = 0, lost = 0, dropped = 0; double cpuMs = 0;
                        int envBins = 0, envEntries = 0, envTruncated = 0, envLost = 0;
                        int shields = 0, shieldBins = 0, shieldEntries = 0, shieldTruncated = 0, lineSystems = 0;
                        double msCatalog = 0, msTowerIndex = 0, msShields = 0; int cyclones = 0; } stormStats;
    void createStormBuffer(VulkanContext &ctx);
    void destroyStormBuffer(VkDevice device);
    void updateStorms();                         // per frame, before the clouds are recorded
    void buildStormEnvIndex();                   // on a frame the weather bake runs (its storm cloud field)
    // (2026-10-27, weather perf pass 2) The envelope index is built on a worker (stormEnvJob), its own threads, not the
    // storm pool (the main thread uses that later in the frame), and joined before the frame's uploads
    // (finishStormEnvIndex: recordScreenshotCopy; also at the top of updateStorms and before a new job). It reads only
    // what updateStorms left this frame. clouds_v2.storm_env_async (no UI): false = built on the frame, the A/B.
    struct StormEnvDirty { uint32_t n = 0, listUsed = 0, nS = 0, shieldListUsed = 0; };
    StormEnvDirty buildStormEnvIndexWork(bool ownThreads);
    void finishStormEnvIndex();
    std::future<StormEnvDirty> stormEnvJob;
    // (2026-10-27) A job still running kStormEnvJoinWaitMs into the frame's end is not waited for (it was 11.7 ms in one
    // frame at 1 mo/s): the
    // frame's bake reads the previous index (the GPU copy: the job's ranges were not marked dirty), the job is joined at
    // the next updateStorms and uploaded that frame, and that frame starts no new job (stormEnvHoldFrame: the shadow
    // ranges it uploads must not be written meanwhile).
    bool stormEnvLate = false, stormEnvHoldFrame = false;
    static constexpr float kStormEnvJoinWaitMs = 1.0f;   // the most the frame waits for the job at its end
    uint64_t stormEnvLateCount = 0;   // (harness state weather.cube.env_late)
    double stormEnvJobT = -1e300;
    float stormEnvJobMs = 0.0f;     // the last envelope index's own time (harness state weather.cube.env_job_ms)   // the sim time the job in flight was started for
    bool cv2WxLastAllSix = false;
    bool stormsUpdatedEarly = false;   // updateStorms ran at the top of this frame's recordCompute (time warp)
    bool stormsMainPathLast = false;   // last frame went through recordCloudsV2 (not Potato's flat path)   // last frame's bake was a time-warp bake (the index's job starts early)
    void startStormEnvJob();
    bool stormEnvAsync = true;
    uint64_t stormEnvHash() const;
    // The towers nearest the observer (Earth-fixed lat / lon, distance, bearing, strength ...); dominantOnly: role 1.
    nlohmann::json stormNearestJson(int n, float minStrength = 0.0f, float rangeKm = 1e9f, bool dominantOnly = false) const;
    uint32_t cv2WxRebakes = 0;         // faces re-baked so far (harness state)
    VmaAllocation cv2WeatherMem = VK_NULL_HANDLE;
    VkImageView cv2WeatherView = VK_NULL_HANDLE;
    VkImage cv2ShapeImg = VK_NULL_HANDLE, cv2DetailImg = VK_NULL_HANDLE, cv2MesoImg = VK_NULL_HANDLE;
    VmaAllocation cv2ShapeMem = VK_NULL_HANDLE, cv2DetailMem = VK_NULL_HANDLE, cv2MesoMem = VK_NULL_HANDLE;
    VkImageView cv2ShapeView = VK_NULL_HANDLE, cv2DetailView = VK_NULL_HANDLE, cv2MesoView = VK_NULL_HANDLE;
    // Review 17: cloud morphology (closed / open cells, streets, cumulus fields), assets/textures/cloud_morph.rgba8.
    // The cloud droplets' Mie phase (2026-10-22, tools/make_mie_lut.py -> assets/textures/cloud_mie.rgba16f): NA angles x
    // one row per effective radius, march binding 24. cv2MieReff: the rows' radii (um).
    // The shape volume with cap-profile lobes (2026-10-22, noise mode 3, "shape_caps"): baked beside cv2ShapeImg with
    // the same seed; cv2SyncShapeVolume (top of recordCompute, before anything binds the sets) swaps the descriptors.
    // The billow-lobe bake (2026-11-04, noise mode 4, "shape_lobes" 2, the default): hemisphere unions matched to the WDAS
    // cumulus (clouds.md "Billow lobes"). cv2ShapeCaps is the "shape_lobes" setting: 0 cones, 1 caps, 2 billows.
    // With it, the detail (erosion) volume's billow bake (noise mode 5): the same lobes below the shape volume's ~60 m.
    VkImage cv2ShapeCapsImg = VK_NULL_HANDLE, cv2ShapeBillowImg = VK_NULL_HANDLE, cv2DetailBillowImg = VK_NULL_HANDLE;
    VmaAllocation cv2ShapeCapsMem = VK_NULL_HANDLE, cv2ShapeBillowMem = VK_NULL_HANDLE, cv2DetailBillowMem = VK_NULL_HANDLE;
    VkImageView cv2ShapeCapsView = VK_NULL_HANDLE, cv2ShapeBillowView = VK_NULL_HANDLE, cv2DetailBillowView = VK_NULL_HANDLE;
    float cv2ShapeCaps = 2.0f, cv2ShapeCapsUsed = 0.0f;
    VkImageView cv2ShapeActiveView() const
    {
        if (cv2ShapeCaps > 1.5f && cv2ShapeBillowView) return cv2ShapeBillowView;
        if (cv2ShapeCaps > 0.5f && cv2ShapeCapsView) return cv2ShapeCapsView;
        if (cv2ShapeView) return cv2ShapeView;
        return cv2BvDummyView;
    }
    VkImageView cv2DetailActiveView() const
    {
        if (cv2ShapeCaps > 1.5f && cv2DetailBillowView) return cv2DetailBillowView;
        if (cv2DetailView) return cv2DetailView;
        return cv2BvDummyView;
    }
    void bakeCv2NoiseMode(VulkanContext &ctx, int mode);
    void ensureCv2ActiveNoiseVolumes(VulkanContext &ctx);
    void cv2SyncShapeVolume(VulkanContext &ctx);
    VkImage cv2MieImg = VK_NULL_HANDLE;
    VmaAllocation cv2MieMem = VK_NULL_HANDLE;
    VkImageView cv2MieView = VK_NULL_HANDLE;
    std::vector<float> cv2MieReff;
    void createCloudMie(VulkanContext &ctx);
    // A Mie table (make_mie_lut.py's 'SLMI' file) as an NA x 2 NR RGBA16F image; missing: 1x1, reff left empty
    void loadMieTable(VulkanContext &ctx, const char *path, VkImage &img, VmaAllocation &mem, VkImageView &view,
                      std::vector<float> &reff);
    // The ice crystals' traced halo table (2026-11-10, tools/make_ice_optics.py -> assets/textures/ice_optics.rgba8): a 3D
    // RGBA8 texture (theta from the light x phi about it per crystal population x the light's elevation), march binding 28,
    // rain particles binding 6. cv2IceOpticsLoaded: the asset was found with the layout cv2_optics.glsl expects.
    VkImage cv2IceOpticsImg = VK_NULL_HANDLE;
    VmaAllocation cv2IceOpticsMem = VK_NULL_HANDLE;
    VkImageView cv2IceOpticsView = VK_NULL_HANDLE;
    bool cv2IceOpticsLoaded = false;
    void createCloudIceOptics(VulkanContext &ctx);
    VkImage cv2MorphImg = VK_NULL_HANDLE;
    VmaAllocation cv2MorphMem = VK_NULL_HANDLE;
    VkImageView cv2MorphView = VK_NULL_HANDLE;
    void createCloudMorph(VulkanContext &ctx);
    float cv2MorphOrbit = 0.8f;        // "Morphology (orbit)": its share of the far field's presence
    // "Imagery share" (review 19): the morphology's fixed weight in the low cloud's placement, added to the
    // cells thresholded by the map (0.3 x it in field units). The same at every distance, so the clouds stay
    // put with altitude; higher, the imagery's 5-50 km structure shows more up close and from orbit alike.
    float cv2ImageryShare = 0.5f;
    float cv2MorphPeriodKm = 320.0f;   // "Morphology period (km)": one tile of the texture
    // "Far-field sharpness" (review 18, octaves): the far field's 2D reads are filtered to the footprint x
    // 2^(1 - this). 0 = twice the footprint (each visit's ray then reads about the same value: no flicker);
    // higher = sharper, the history's sub-texel jitter supersampling the finer structure, at some grain.
    float cv2MorphBreakup = 0.0f;
    // The FAR CLOUD LAYER (review 18, cloud_v2_far.comp): from afar the low clouds are a full-resolution 2D
    // layer evaluated from the same field as the march's far field (the map's fraction + the imagery
    // morphology), shaded as a slab, instead of the half-res volumetric march — the march cannot resolve
    // the 1-5 km structure from orbit, and costs more. Fades in from "Far cloud layer from (km)" of eye
    // altitude, full (and the march skipped) at "... full at (km)".
    // 2026-11-30 (issue_20261130_225726 "Mirrors are sharper"): from 200 km, full at 600 km (was 600 / 8900, review 24b).
    // A Reflect mirror from orbit shows the far layer (cloud_refl.comp, Part B): its 1-5 km cells are what the user
    // picked over the march's soft blobs from LEO. The storms stay the march's (cv2FarKeepStorms).
    float cv2FarLayerFromKm = 200.0f;
    // Review 24 (slots 251-254): the far layer's apparent coverage at a slant (the cells' sides fill the gaps), a bias
    // on its coverage (field units), its optical depth and the softness of its sub-pixel edges.
    // The bias is 0 since issue 20261021_173412: cv2FarColumn finds the march's own (eroded) cloud edge, and the old
    // +0.12 doubled the far layer's cloud against the march's.
    // 2026-11-30: fitted to the march (the same frames with the layer off) over 4 views, 300-1500 km, by the lighting of
    // include/cv2_far_lit.glsl (tile statistics + cloud colour; clouds.md "The far layer lit by the march's terms").
    // (Were 0.91 / -0.1 / 1.2 / 1.0, review 24b, on the old slab model.)
    float cv2FarSlant = 0.0f, cv2FarCoverBias = -0.19f, cv2FarDensity = 0.26f, cv2FarSoftness = 1.5f; // (was 1.7, 2026-12-22 bake)
    float cv2FarLowSun = 0.21f;   // (fitted 2026-11-30; was 0.38)   // slot 255: the far layer's key light goes as mu0^(1 / (1 + this)) (0 = a flat slab)
    // 2026-11-30: x the march's own key / sky terms (include/cv2_far_lit.glsl); 1 = the march. (Were 4.1 / 0.6 on the old
    // two-stream slab model, review 24b; 10 / 0.3 before.)
    float cv2FarKeyGain = 0.46f, cv2FarSkyGain = 0.75f;   // (fitted 2026-11-30: the slab misses the 3D tops' self-shadow)   // "Far cloud layer sunlight / sky light" (review 21: matched to the march's cloud radiance at 1460 km and its image at 3000-8000 km)
    float cv2FarLayerFullKm = 400.0f;    // 2026-11-30 (was 8900, review 24b; 1500 before) (was 600, 2026-12-22 bake)
    // clouds_v2.far_keep_storms (2026-11-30): the far layer does not draw the storms' towers and shields, so the march keeps
    // them: it thins every other cloud by the far share inside the field (clouds_v2_layers.glsl CV2_FAR_KEEP) instead of
    // fading its output, and keeps running past full share while storm towers exist. 0 = the march's output fades as before.
    float cv2FarKeepStorms = 1.0f;
    float cv2FarLayerMinBlend = 0.03f;   // the far layer's share below which its pass is not run (cloudFarBlend)
    // The sea's cloud reflection (2026-11-15, cloud_v2_searefl.comp): a quarter-res march of the field along the mirrored
    // ray ("clouds_v2.sea_refl_march", 1 = on; 0 = the clear reflected sky, dimmed under cloud shadow).
    float cv2SeaReflMarch = 1.0f;
    // The volumetric clouds are off (knockout 32768: Planetarium, Potato, or the Performance tab). Then nothing of
    // clouds v2 runs on the GPU — march, resolve, far layer, lightning, rain map — and every host consumer of
    // their outputs (lightning bolts, rain particles, thunder, the rain ambience, the Sun's cloud transmittance)
    // treats them as absent rather than reading the last frame they were written.
    bool cloudsV2Off() const { return (debugDisableMask & 32768u) != 0u; }
    // Tier gating (2026-10-29): the Weather window and its Settings tab are greyed out without the volumetric
    // clouds (Planetarium, Potato): storms, rain, fog and the radar are all drawn by them.
    bool weatherUnavailable() const { return cloudsV2Off(); }
    // A phone has a page of storms (phonePageWeather) while its prototype storms are on, and no other way into Weather: its Settings tab and window
    // (the key) never.
    bool weatherSettingsHidden() const { return phone::active(); }
    bool weatherHidden() const { return phone::active() && !phoneStormsWanted(); }
    // The Potato sky (knockout 262144): no meshes, no cloud composite, no dust / plume list.
    bool potatoSkyOn() const { return (debugDisableMask & 262144u) != 0u; }
    // SKY_LITE (Planetarium until 2026-12-23) or Potato: no env probes (kNoEnvBits), no procedural ground.
    bool lightSkyOn() const { return (debugDisableMask & (262144u | 524288u)) != 0u; }
    // Wildfire smoke (the streaks, the smoke at the flames, the palls and the smoke layer) is built and drawn: not on
    // Planetarium or Potato (2026-11-21, issue_20261121_160405 shot 8). The fires themselves (points, flames, embers,
    // their light) are: none of them reads the smoke.
    bool wildfireSmokeDrawn() const { return !lightSkyOn() && !cloudlessOn(); }
    // Launch plumes (the exhaust parcels and their Gaussians, the plume bricks, the launches' noctilucent clouds) are
    // built and drawn: not on Planetarium or Potato (2026-11-22, issue_20261121_160405: near a twilight launch the
    // plume pass was 9.9 ms of Planetarium's 13.5-ms frame). The rocket's point, its 3D model, its flame's Gaussians and
    // its engine light are drawn there: none of them reads the plume.
    bool launchPlumesDrawn() const { return (!lightSkyOn() && !cloudlessOn()) || phonePlumesDesktop(); }
    // A phone's own exhaust (SatelliteSimPhonePlumes.cpp), behind its switch: neither the parcels' Gaussians nor the bricks.
    bool phonePlumesOn() const { return phoneProtoPlumes && phone::active() && cloudlessOn() && !lightSkyOn() && !phonePlumesDesktop() && launchPlumeGain > 0.0f; }
    static bool phonePlumesDesktop(); // SATLIGHTSIM_PHONE_PLUMES=desktop (a test): the desktop's plumes on a phone's Planetarium
    // How a twilight launch is watched: from further back, for its sunlit exhaust, where one is drawn; else beside the pad.
    double twilightWatchS() const { return launchPlumesDrawn() || phoneProtoPlumes ? kWatchTwilightS : kWatchLiftoffS; }
    // Both cloud marches knocked out: a graphics mode without clouds (Planetarium, Potato), not the Performance tab's
    // single knockout (32768 alone, which leaves the flat stand-in and the plumes).
    bool cloudlessOn() const { return (debugDisableMask & (32768u | 16384u)) == (32768u | 16384u); }
    // No cloud of any kind is drawn (2026-11-22): Planetarium. Its flat layers are off too (GpuCloudParams::layers), so no
    // cloud setting draws anything there. Not Potato (sat_sky_minimal.frag keeps its flat deck).
    bool cloudsNotDrawn() const { return cloudlessOn() && !potatoSkyOn(); }
    // What a Watch / Go needs to land on something visible. tierNeedReason = nullptr when this graphics mode draws
    // it, else a short line for the disabled button's tooltip (SatelliteSimBookmarks.cpp, SatelliteSimSkyEvents.cpp,
    // SatelliteSimMissions.cpp).
    enum TierNeed : uint32_t
    {
        kNeedClouds = 1u,  // the volumetric clouds (storms, rain, snow, rainbows): off on Planetarium and Potato
        kNeedAurora = 2u,  // the aurora (knockout 32): off on Potato
        kNeedEclipse = 4u, // the Moon over the Sun / in the Earth's shadow: sat_sky_minimal.frag draws neither
    };
    static_assert(kNeedEclipse == 4u, "SatelliteSimSkyEvents.cpp skyKindNeeds() writes it as 4u");
    const char *tierNeedReason(uint32_t needs) const
    {
        if ((needs & kNeedClouds) && cloudsV2Off())
            return tx(phoneProtoClouds ? Txt::PhCloudsNoWeather : phone::active() ? Txt::PhNoClouds : Txt::TipTierNeedClouds);
        if ((needs & kNeedAurora) && (debugDisableMask & 32u) != 0u)
            return tx(Txt::TipTierNeedAurora);
        if ((needs & kNeedEclipse) && potatoSkyOn())
            return tx(Txt::TipTierNeedEclipse);
        return nullptr;
    }
    static uint32_t defaultBookmarkNeeds(const std::string &id);
    // The lightning pass (and so the rain map, the flash list and the Sun profile in cv2FlashBuf) runs this frame.
    bool cloudsV2LightningActive() const { return cloudsV2MarchRuns(); }
    float cloudFarBlendAt(double altM) const
    {
        if (cloudsV2Off())
            return 0.0f;
        const double a = (double)cv2FarLayerFromKm * 1000.0, b = std::max((double)cv2FarLayerFullKm * 1000.0, a + 1000.0);
        const double x = std::clamp((altM - a) / (b - a), 0.0, 1.0);
        const double kFarBlendMin = std::clamp((double)cv2FarLayerMinBlend, 0.0, 0.5);
        const double s = x * x * (3.0 - 2.0 * x);
        return s <= kFarBlendMin ? 0.0f : (float)((s - kFarBlendMin) / (1.0 - kFarBlendMin));
    }
    float cloudFarBlend() const
    {
        return cloudFarBlendAt((double)obsEyeRadiusM() - satphot::kEarthRadiusM);
    }
    // The far share the march hands over inside its field, keeping the storms (CloudParams auroraLight.w; 0 = off).
    float cloudFarKeep() const
    {
        return (cv2FarKeepStorms > 0.5f && cv2StormUnified > 0.5f && !stormTowers.empty()) ? cloudFarBlend() : 0.0f;
    }
    // The v2 march (and resolve) runs this frame: below full far share, or past it while it keeps the storms.
    bool cloudsV2MarchRuns() const { return !cloudsV2Off() && (cloudFarBlend() < 0.999f || cloudFarKeep() > 0.0f); }
    VkSampler cv2RepeatSampler = VK_NULL_HANDLE; // trilinear REPEAT (noise) — also the weather cube
    VkSampler cv2ClampSampler = VK_NULL_HANDLE;  // bilinear CLAMP (screen targets)
    VkBuffer cv2ParamsBuf = VK_NULL_HANDLE;
    VmaAllocation cv2ParamsMem = VK_NULL_HANDLE;
    void *cv2ParamsMapped = nullptr;
    VkImage cv2NewImg = VK_NULL_HANDLE, cv2NewDepthImg = VK_NULL_HANDLE;
    VkImage cv2AgeImg = VK_NULL_HANDLE, cv2AgeHistImg = VK_NULL_HANDLE;   // the resolve's sample ages (R32F)
    VmaAllocation cv2AgeMem = VK_NULL_HANDLE, cv2AgeHistMem = VK_NULL_HANDLE;
    VkImageView cv2AgeView = VK_NULL_HANDLE, cv2AgeHistView = VK_NULL_HANDLE;
    VkImage cv2ResolvedImg = VK_NULL_HANDLE, cv2ResolvedDepthImg = VK_NULL_HANDLE, cv2HistoryImg = VK_NULL_HANDLE;
    VmaAllocation cv2NewMem = VK_NULL_HANDLE, cv2NewDepthMem = VK_NULL_HANDLE;
    VmaAllocation cv2ResolvedMem = VK_NULL_HANDLE, cv2ResolvedDepthMem = VK_NULL_HANDLE, cv2HistoryMem = VK_NULL_HANDLE;
    VkImageView cv2NewView = VK_NULL_HANDLE, cv2NewDepthView = VK_NULL_HANDLE;
    VkImageView cv2ResolvedView = VK_NULL_HANDLE, cv2ResolvedDepthView = VK_NULL_HANDLE, cv2HistoryView = VK_NULL_HANDLE;
    uint32_t cv2HalfW = 0, cv2HalfH = 0, cv2QuarterW = 0, cv2QuarterH = 0;
    VkDescriptorSetLayout cv2MarchDescLayout = VK_NULL_HANDLE, cv2ResolveDescLayout = VK_NULL_HANDLE;
    VkDescriptorPool cv2DescPool = VK_NULL_HANDLE;
    VkDescriptorSet cv2MarchDescSet = VK_NULL_HANDLE, cv2ResolveDescSet = VK_NULL_HANDLE;
    // Ping-pong partner sets (parity 1): swap Resolved<->History and Age<->AgeHist so resolve writes
    // directly into the next slot with zero per-frame vkCmdCopyImage copies.
    VkDescriptorSet cv2MarchDescSetAlt = VK_NULL_HANDLE, cv2ResolveDescSetAlt = VK_NULL_HANDLE;
    uint32_t cv2HistParity = 0;
    bool cv2FullDeferred = false;
    bool cv2BvAllocated = false;
    VkImage cv2BvDummyImg = VK_NULL_HANDLE;
    VmaAllocation cv2BvDummyMem = VK_NULL_HANDLE;
    VkImageView cv2BvDummyView = VK_NULL_HANDLE;
    VkBuffer cv2BvDummyBuf = VK_NULL_HANDLE;
    VmaAllocation cv2BvDummyBufMem = VK_NULL_HANDLE;
    void initCloudsV2FullResources(VulkanContext &ctx);
    void ensureCloudsV2Full(VulkanContext &ctx);
    void ensureCv2BeamVol(VulkanContext &ctx);
    // Tier 2 bounced-ray Cloud v2 mirror reflection pass (shaders/cloud_refl.comp): dedicated lean descriptor set
    // (only 2 storage images — well under MoltenVK's 8-storage-image ceiling).
    VkDescriptorSetLayout cloudReflDescLayout = VK_NULL_HANDLE;
    VkDescriptorPool cloudReflDescPool = VK_NULL_HANDLE;
    VkDescriptorSet cloudReflDescSet = VK_NULL_HANDLE;
    VkPipelineLayout cloudReflPipeLayout = VK_NULL_HANDLE;
    VkPipeline cloudReflPipeline = VK_NULL_HANDLE;
    void initCloudReflLayout(VulkanContext &ctx);
    void writeCloudReflDescriptors(VulkanContext &ctx);
    VkPipelineLayout cv2MarchPipeLayout = VK_NULL_HANDLE, cv2ResolvePipeLayout = VK_NULL_HANDLE;
    VkPipeline cv2MarchPipeline = VK_NULL_HANDLE, cv2ResolvePipeline = VK_NULL_HANDLE;
    VkPipeline cv2MarchPassBPipeline = VK_NULL_HANDLE;   // the adaptive rate's full-rate tiles (spec constant 2)
    // The same two without the haboob code (spec constant 3 = 0, perf pass 4): bound while no dust wall is in the grid.
    VkPipeline cv2MarchNoDustPipeline = VK_NULL_HANDLE, cv2MarchPassBNoDustPipeline = VK_NULL_HANDLE;
    VkPipeline cv2TilesPipeline = VK_NULL_HANDLE;        // ... and its tile classification (cloud_v2_tiles.comp)
    // Smooth tiles (2026-10-25, the full-res grid): pass F (spec constant 2 = 2, with and without the haboob code), the
    // tiles' classification (cloud_v2_tiles.comp kMode 1) and the sparse grid's fill (kMode 2).
    VkPipeline cv2MarchPassFPipeline = VK_NULL_HANDLE, cv2MarchPassFNoDustPipeline = VK_NULL_HANDLE;
    VkPipeline cv2TilesSmoothPipeline = VK_NULL_HANDLE, cv2TilesFillPipeline = VK_NULL_HANDLE;
    // THE STAGED MARCH (2026-12-22, cloud_v2_march.comp CV2_STAGE 1-3, cv2_rays.glsl): the walk (passes A and B; F apart), the
    // light march of the samples it kept (indirect, one thread a sample) and their shading, [0] without and [1] with the
    // haboob code (built on first use). It runs in place of the one shader, which is built only when something asks for it: a
    // debug view, a `shaders reload march=` variant, clouds_v2.march_stages 0.
    float cv2MarchStages = 1.0f;
    float cv2PassOverlap = 1.0f;                            // clouds_v2.pass_overlap: the small passes beside its stages (recordCloudsV2)
    float cv2MarchMb = 0.0f;                                // clouds_v2.march_mb: a smaller budget for its rays (0 = kCv2RayMaxBytes)
    VkPipeline cv2WalkPipelines[2][2] = {}, cv2LightPipelines[2] = {}, cv2ShadePipelines[2][2] = {};   // [dust][A / B, F]
    struct GpuCv2RayHeader   // == CV2Rays' head (cv2_rays.glsl)
    {
        uint32_t argX, argY, argZ, chunks, lit, probe, capChunk, capLit, capProbe, oNext, oSmp, oLit, oGrp, row0, row1, kind;
    };
    static_assert(sizeof(GpuCv2RayHeader) == 64);
    // Rays, samples and light list, march set binding 34. The grid goes through it in one round, or in several (bands of
    // rows) when one round's need passes the budget; each round's header says how the buffer is split. What a ray keeps is
    // taken from the last completed frame's headers (cv2EnsureRayBuffer), with room to spare.
    VkBuffer cv2RayBuf = VK_NULL_HANDLE;
    VmaAllocation cv2RayMem = VK_NULL_HANDLE;
    VkDeviceSize cv2RayLimit_ = 0;                          // kCv2RayMaxBytes, or the device's storage range
    VkDeviceSize cv2RayBytes = 0, cv2RayWantBytes = 0;      // what there is; what one round of the last grid would take
    VkDeviceSize cv2RayPeakBytes = 0;                       // the most that was in the last kCv2RayPeakFrames: above twice that, it shrinks
    uint32_t cv2RayPeakAge = 0;
    static constexpr uint32_t kCv2RayPeakFrames = 900;
#ifdef __EMSCRIPTEN__
    static constexpr VkDeviceSize kCv2RayMaxBytes = 128ull << 20;   // WebGPU's default maxStorageBufferBindingSize
#else
    static constexpr VkDeviceSize kCv2RayMaxBytes = 256ull << 20;
#endif
    static constexpr uint32_t kCv2RayMaxRounds = 16;
    int cv2RbRay = -1;                                      // the headers' readback (ctx.readbackCreate), a round each
    void *cv2RayMapped = nullptr;
    struct Cv2RayRun { uint32_t rounds = 0, rays = 0, raysB = 0; };   // the grid's rounds and rays, pass B's (0: did not run)
    Cv2RayRun cv2RayRunS[VulkanContext::kMaxFramesInFlight];
    // Per ray of the grid (A) and of pass B: chunks, light entries, probe entries; how much more the fullest round took than
    // the mean one.
    float cv2RayPer[2][3] = {{1.25f, 1.0f, 0.25f}, {0.5f, 0.4f, 0.1f}}, cv2RayUneven = 1.5f;
    uint32_t cv2RayUsed[3] = {}, cv2RayRoundsNow = 0;       // (for `state`)
    bool cv2StagedNow = false;
    VkDeviceSize cv2RayLayout(uint32_t rays, const float per[3], float share, VkDeviceSize have, GpuCv2RayHeader &h) const;
    void cv2EnsureRayBuffer(VulkanContext &ctx);
    void cv2EnsureStagePipelines(VulkanContext &ctx, bool dust, bool smooth);
    void cv2EnsureOneMarch(VulkanContext &ctx, bool dust);
    bool recordCv2StagedMarch(VkCommandBuffer cmd, VulkanContext &ctx, uint32_t gw, uint32_t gh, bool dust, const std::function<void(int)> &beside);
    void destroyCv2StagePipelines(VkDevice device);
    std::string cv2StageSpv[3];                             // `shaders reload walk= light= shade=` overrides
    // Adaptive rate: the tiles pass A listed (header {pad, dispatch x, y, z}, 4096 tile ids, 4096 flags),
    // and pass B's full-rate targets.
    VkBuffer cv2TileBuf = VK_NULL_HANDLE;
    VmaAllocation cv2TileMem = VK_NULL_HANDLE;
    static constexpr uint32_t kCv2MaxTiles = 4096;
    VkImage cv2FullImg = VK_NULL_HANDLE, cv2FullDepthImg = VK_NULL_HANDLE;
    VmaAllocation cv2FullMem = VK_NULL_HANDLE, cv2FullDepthMem = VK_NULL_HANDLE;
    VkImageView cv2FullView = VK_NULL_HANDLE, cv2FullDepthView = VK_NULL_HANDLE;
    // The far cloud layer (review 18, cloud_v2_far.comp): full swap resolution, rgb radiance + a transmittance,
    // march set binding 21, sky set binding 29 (imageLoad), GENERAL layout.
    VkImage cv2FarImg = VK_NULL_HANDLE;
    VmaAllocation cv2FarMem = VK_NULL_HANDLE;
    VkImageView cv2FarView = VK_NULL_HANDLE;
    VkPipeline cv2FarPipeline = VK_NULL_HANDLE;
    // The sea's cloud reflection (cloud_v2_searefl.comp): two quarter-size regions of cv2FarImg written in turn (this
    // frame's and the history), never while the far layer runs. cv2SeaReflMode = CloudV2Params.shade.w (0 = not run).
    VkPipeline cv2SeaReflPipeline = VK_NULL_HANDLE;
    VkPipeline cv2SeaReflMipPipeline = VK_NULL_HANDLE;   // the same shader, specialization 2 = 1: its mips 4-6 from level 3
    float cv2SeaReflMode = 0.0f;
    uint32_t cv2SeaReflRegion = 0;
    bool cv2SeaReflRanLast = false;
    // Lightning (include/cloud_lightning.glsl): cloud_v2_lightning.comp writes this frame's flashes
    // into cv2FlashBuf (host-visible: the host reads them back next frame for thunder), bound as
    // binding 12 of the march set and 21 of cloud_march's.
    // (The browser builds the pass's five jobs as a pipeline each, side by side: cloud_v2_lightning.comp CV2_LT_PART.)
#ifdef __EMSCRIPTEN__
    static constexpr int kCv2LtParts = 5;
#else
    static constexpr int kCv2LtParts = 1;
#endif
    std::array<VkPipeline, kCv2LtParts> cv2LightningPipelines{};
    VkPipeline cv2FroxPipeline = VK_NULL_HANDLE;   // the god rays' froxel volume (2026-10-22, cloud_v2_froxel.comp)
    // Phase 4: Hardware-filtered 3D RGBA16F aerial-perspective + orbital-limb LUT (18.05 MiB, down from 97 MiB SSBO).
    // Stacked into one 160x154x96 3D image (Y: 0..89 main, 90..153 limb; Z: 3 x 32 slices for A0, A1, B).
    static constexpr uint32_t kSkyApX = 160, kSkyApY = 90, kSkyApZ = 32;   // == include/sky_ap.glsl
    static constexpr uint32_t kSkyApLimbA = 160, kSkyApLimbE = 64;
    static constexpr uint32_t kSkyApH = kSkyApY + kSkyApLimbE;
    static constexpr uint32_t kSkyApD = 3 * kSkyApZ;
    static constexpr VkDeviceSize kSkyApBytes = (VkDeviceSize)kSkyApX * kSkyApH * kSkyApD * 8;
    float cv2SkyApLimb = 1.0f;
    VkPipeline            skyApPipeline   = VK_NULL_HANDLE;
    VkPipeline            skyApNcPipeline = VK_NULL_HANDLE;   // -DSKY_NO_CLOUDS, a phone's: skyApCols() columns, made at first use
    uint32_t              skyApCols() const { return skyNc_ && skyTaaWanted() ? 80u : kSkyApX; }   // == include/sky_ap.glsl SKY_AP_COLS
    VkPipelineLayout      skyApPipeLayout = VK_NULL_HANDLE;
    VkDescriptorSetLayout skyApSetLayout  = VK_NULL_HANDLE;
    VkDescriptorPool      skyApPool       = VK_NULL_HANDLE;
    VkDescriptorSet       skyApSet        = VK_NULL_HANDLE;
    VkImage               skyApImg        = VK_NULL_HANDLE;
    VmaAllocation         skyApMem        = VK_NULL_HANDLE;
    VkImageView           skyApView       = VK_NULL_HANDLE;
    VkSampler             skyApSampler    = VK_NULL_HANDLE;
    // "Aerial perspective volume" (clouds_v2.sky_ap, slot 337): on by default; 0 = the per-pixel loop everywhere (the A/B).
    float cv2SkyAp = 1.0f;
    // "... horizon band (deg)" (clouds_v2.sky_ap_band_deg, slot 338): the band either side of the horizon / limb (and the
    // atmosphere's top seen from above it) where the sky pass keeps its own loop; at least 1.5 tiles.
    float cv2SkyApBandDeg = 2.0f;
    // The loop's step factor inside the band (clouds_v2.sky_ap_band_steps, no UI): it matches the volume's accuracy there.
    float cv2SkyApBandSteps = 1.0f;
    bool  skyApRanThisFrame = false;
    bool  skyApLimbRanThisFrame = false;
    bool  ensureSkyAp(VulkanContext &ctx);         // makes the 3D texture + set the first time; false = not available
    VkPipeline cv2TshPipeline = VK_NULL_HANDLE;    // the terrain Sun-horizon map (2026-10-22, cloud_v2_terrsun.comp)
    float cv2TerrainGodrays = 1.0f;                // "Terrain god rays" (clouds_v2.terrain_godrays): the terrain shadows the air,
                                                   // the fog / dust through the Sun-horizon map (not the ground: it has its own)
    bool  cv2TshOnNow = false;                     // the map is baked this frame (fillCloudsV2Params)
    bool  cv2FroxActiveNow = false;                // god-ray froxel volume active this frame (sub-60km & shadow active)
    uint32_t cv2FroxFrame = 0;                     // the froxels' sample sequence index (cv2FroxJitter, cloud_lightning.glsl)
    // "Near cirrus stride" (2026-10-24, the perf pass; key near_cirrus_stride, slot 335): a pure thin-ice sample within a
    // 12-m footprint (the eye inside the high layer, where it is a soft haze) stands for this many view steps. 1 = off (the
    // look). From 12.4 km under an anvil (issue 20261023_230322): cloud march 34.6 -> 27.8 ms at 2, 25.0 at 4.
    float cv2NearCirrusStride = 4.0f;
    // "Smooth tiles at half density" (2026-10-25, perf-storm; keys smooth_tiles / smooth_tile_threshold, slots 339-340):
    // with full-resolution clouds, the 32x32 tiles whose last resolved frame varies by less than the threshold (display
    // levels / 255 over any 4x4 window; transmittance twice that) are marched at the half-res sparse grid's density and
    // filled (cloud_v2_tiles.comp). Full res cost 4-7 ms over half res in the user's storm views (1920x1009).
    float cv2SmoothTiles = 1.0f;
    // "Terrain shadows at half resolution" (2026-10-25, key clouds.terrain_shadow_half_res, slot 341): the terrain's soft sun
    // shadow marched once per half-res texel by scene_depth.comp (.g of the depth) and read by sat_sky.frag at the texels
    // matching its pixel's surface; 0 = marched per full-res pixel (1.7-2.5 ms of the sky pass on sunlit ground).
    float terrainShadowHalfRes = 1.0f;
    float cv2SmoothTileThresh = 30.0f;   // settled captures at the noise floor up to 40; motion +0.05 levels (tstab, 20-40)
    // "God ray reads (near)" (2026-10-24, perf pass 3; key godray_reads, slot 336): the sky pass's reads of the Sun shadow
    // (froxels or volume) per atmosphere step within 30 km, half that beyond. 8 = the look as built; 4 is ~0.4-1 ms of the
    // sky pass cheaper (1920x1009 High) with settled captures within noise: fewer reads per frame, so the sky TAA has more to
    // average in motion (the user's to judge; opt-in).
    float cv2GodrayReads = 8.0f;
    float cv2GodrayFroxels = 1.0f;                 // on by default since 2026-10-22: "godray_froxels": the sky pass reads the volume
    // Per-pass GPU time inside the cloud bucket (2026-10-21, .plans/CLOUD_REBUILD_PLAN.md S0): kCv2PassStamps timestamps
    // at fixed points of recordCloudsV2 + one after cloud_march.comp; a pass skipped this frame is a zero interval.
    // Harness `state` -> clouds_v2.pass_ms (eased over ~30 frames) / pass_ms_raw.
    static constexpr uint32_t kCv2PassStamps = 15;
    VkQueryPool cv2PassQuery = VK_NULL_HANDLE;
    uint32_t cv2PassStampNext = kCv2PassStamps;   // the next stamp this frame writes (cv2PassStampTo)
    bool  cv2PassStampsWrittenS[VulkanContext::kMaxFramesInFlight] = {}; // per slot: that frame wrote all of them
    float cv2PassMsRaw[kCv2PassStamps - 1] = {}, cv2PassMsEased[kCv2PassStamps - 1] = {};
    void cv2PassStampTo(VkCommandBuffer cmd, uint32_t id);   // writes stamps cv2PassStampNext .. id
    // The Sun / sky colour table (cloud_v2_sunlut.comp, include/cv2_sunlut.glsl): the Sun's colour and the zenith
    // sky's radiance by height and Sun cosine, a 2-layer array baked when the scattering gains change
    // (cv2SunLutKey); march set bindings 13 (storage, the bake) and 14 (sampled, the march). It took the
    // bindings of the light volume (cloud_v2_lightvol.comp, 2026-09-29: unbaked since the god rays moved to
    // the Sun shadow cascade, deleted 2026-10-13).
    // The beam light volume (2026-11-24, cloud_v2_beamvol.comp / include/beam_vol.glsl): march set bindings 29 (light,
    // storage), 30 (light, sampled), 31 (density, storage), 32 (density, sampled), 33 (the beams' ray maps).
    VkPipeline cv2BvPipelines[5] = {};   // density, ray maps, gather, shafts, ground
    VkImage cv2BvLightImg = VK_NULL_HANDLE, cv2BvDensImg = VK_NULL_HANDLE;
    VmaAllocation cv2BvLightMem = VK_NULL_HANDLE, cv2BvDensMem = VK_NULL_HANDLE;
    VkImageView cv2BvLightView = VK_NULL_HANDLE, cv2BvDensView = VK_NULL_HANDLE;
    VkBuffer cv2BvMapBuf = VK_NULL_HANDLE;
    VkImage cv2BvShaftImg = VK_NULL_HANDLE;        // the shafts (kMode 3): march set bindings 34 (storage), 35 (sampled)
    VmaAllocation cv2BvShaftMem = VK_NULL_HANDLE;
    VkImageView cv2BvShaftView = VK_NULL_HANDLE;
    VmaAllocation cv2BvMapMem = VK_NULL_HANDLE;
    uint32_t cv2BvSites = 0, cv2BvBeams = 0, cv2BvFrame = 0;   // this frame's fill (the dispatches' sizes)
    float cv2BeamNearWeight = 0.0f;                            // [0,1] active beam site near observer (night auto-exposure)
    float cv2BeamNearestDistM = 1e9f;                          // distance (m) to nearest active beam volume site
    int bvSlotTarget[kBvSites] = {-1, -1, -1, -1};             // the reflector target each box slot holds (-1 = none)
    // A slot's handover (2026-12-16, issue_20261207_195556; SatelliteSim.cpp "The beam light volume's sites"): the share
    // of its site's light the box is baked with (1 = all; a holder losing its slot falls to 0 over ~1 s before the slot is
    // reused, the next one rises from 0), whether its holder is on its way out, and the eye's ECEF position a frame ago
    // (a jump is a cut: no fade on that frame and the bvFadeCutFrames after it).
    float bvSlotFade[kBvSites] = {1.0f, 1.0f, 1.0f, 1.0f};
    bool bvSlotLeaving[kBvSites] = {};
    glm::dvec3 bvFadePrevEye{0.0};
    int bvFadeCutFrames = 0;
    float cv2BeamVolOn = 1.0f;                                 // settings: clouds_v2.beam_volume
    bool cv2BvHdrLive = false;
    // The gain set the beam volume was last gathered with (the sensor's physical render or the eye's) and the frames
    // left of a full gather after it changed (2026-12-16; cloud_v2_beamvol.comp kMode 2, cloud.sensorSkyTint[0].w + 0.25).
    bool cv2BvPhysGains = false, cv2BvGainFlipNow = false;
    int cv2BvGainFlipFrames = 0;
    bool cv2BvFullBake = false, cv2BvFullBakeNow = false;     // a box slot changed hands: bake its whole density this frame                                 // the ground's site headers (flash buffer) hold a site
    VkPipeline cv2SunLutPipeline = VK_NULL_HANDLE;
    VkImage cv2SunLutImg = VK_NULL_HANDLE;
    VmaAllocation cv2SunLutMem = VK_NULL_HANDLE;
    VkImageView cv2SunLutView = VK_NULL_HANDLE;
    static constexpr uint32_t kCv2SunLutW = 256, kCv2SunLutH = 76;   // == cv2_sunlut.glsl
    float cv2SunLutKey[5] = {-1.0f, -1.0f, -1.0f, -1.0f, -1.0f};             // the gains it was baked with (+ photo's G)
    VkBuffer cv2FlashBuf = VK_NULL_HANDLE;
    // The cloud density clipmap (2026-10-21, EXPERIMENT, include/cv2_cdc.glsl): device-local, march set binding 23,
    // baked by cloud_v2_cdc.comp. 8 levels x 128 x 128 x 64 uints.
    VkBuffer cv2CdcBuf = VK_NULL_HANDLE;
    VmaAllocation cv2CdcMem = VK_NULL_HANDLE;
    VkPipeline cv2CdcPipeline = VK_NULL_HANDLE;
    static constexpr uint32_t kCv2CdcCells = 8u * 128u * 128u * 64u;
    static constexpr uint32_t kCv2CdcListCap = 65536u;   // == kCv2CdcListCap (cv2_cdc.glsl)
    // The list header + list, then cells, S2's sums and sums of squares (cv2_cdc.glsl's cv2CdcData). Only the head is
    // allocated until the clipmap is first switched on (cv2EnsureCdcBuffer): ~100 MB of VRAM for an experiment that is off.
    static constexpr VkDeviceSize kCv2CdcHeadBytes = 16 + (VkDeviceSize)kCv2CdcListCap * 4;
    static constexpr VkDeviceSize kCv2CdcBufBytes = kCv2CdcHeadBytes + (VkDeviceSize)kCv2CdcCells * 12;
    bool cv2CdcBufFull = false;
    void cv2EnsureCdcBuffer(VulkanContext &ctx);
    VkPipeline cv2CdcBakePipeline = VK_NULL_HANDLE;   // pass 1 (cv2CdcPipeline is pass 0, the check)
    uint32_t cv2CdcEpoch = 0;
    bool     cv2CdcClockHold = false;    // a burst of clock steps: the clipmap off until 64 frames after the last
    int      cv2CdcClockFrames = 1000;   // frames since a sim-time step bumped the clipmap epoch (fillCloudsV2Params, "A CLOCK STEP")
    VmaAllocation cv2FlashMem = VK_NULL_HANDLE;
    // The host's view of the flash buffer: a per-slot copy of its first kCv2FlashHeadBytes (the flash list, rain map
    // and light, tornado columns, eval counters), the values of ctx.completedFrame(); host writes go through
    // ctx.uploadPatch / uploadFill. cv2FlashRealMapped maps the GPU's buffer itself (init, and the harness after
    // draining the frames in flight).
    void *cv2FlashMapped = nullptr;
    void *cv2FlashRealMapped = nullptr;
    VkBuffer cv2FlashHeadBuf = VK_NULL_HANDLE;
    VmaAllocation cv2FlashHeadMem = VK_NULL_HANDLE;
    VkBuffer cv2BlueNoiseBuf = VK_NULL_HANDLE;   // 64x64 blue-noise tile (march binding 15)
    // The march's per-ray cloud opacity profile (2026-10-26): one uvec2 per 2x2 block of the cloud grid, march binding 22,
    // cloud_march.comp binding 26 (the unified volumetric composite). Sized with the cloud targets.
    VkBuffer       cv2ProfileBuf = VK_NULL_HANDLE;
    VmaAllocation cv2ProfileMem = VK_NULL_HANDLE;
    VmaAllocation cv2BlueNoiseMem = VK_NULL_HANDLE;
    static constexpr uint32_t kCv2FlashMax = 128;             // == kCv2FlashMax in cloud_lightning.glsl
    // + review 22's rain map (cloud_lightning.glsl): 4 workgroup maxima and 32 x 32 rain rates after the flashes.
    static constexpr uint32_t kCv2FlashFloats = 24;           // one CV2Flash: 6 vec4 (96 B since 2026-11-21: + e, f)
    static constexpr VkDeviceSize kCv2RainMapOffset = 16 + kCv2FlashMax * (kCv2FlashFloats * 4) + 16 + 80;   // + review 22b's Sun profile
    static constexpr VkDeviceSize kCv2RainLightOffset = kCv2RainMapOffset + 1024 * 4;   // cv2RainKey .. cv2RainMisc
    static constexpr VkDeviceSize kCv2EvalCountOffset = kCv2RainLightOffset + 4 * 16;                 // cv2EvalCount
    static constexpr VkDeviceSize kCv2FlashHeadBytes = kCv2EvalCountOffset + 32 * 4;                  // what the host reads
    static constexpr uint32_t kCv2FroxX = 320, kCv2FroxY = 180, kCv2FroxZ = 64;   // == cloud_lightning.glsl (the god rays' froxels)
    static constexpr VkDeviceSize kCv2FroxBytes = (VkDeviceSize)kCv2FroxX * kCv2FroxY * kCv2FroxZ * 4;   // cv2GodFrox
    static constexpr VkDeviceSize kCv2StvOffset = kCv2EvalCountOffset + 32 * 4 + kCv2FroxBytes;      // cv2Stv (S3)
    static constexpr VkDeviceSize kCv2StvLevelBytes = 128ull * 128 * 48 * 4;                          // one level: 128^2 rays x 48 knots
    static constexpr VkDeviceSize kCv2TshOffset = kCv2StvOffset + 4 * kCv2StvLevelBytes;               // cv2TerrSun (terrain Sun horizon)
    static constexpr VkDeviceSize kCv2TshBytes = 4ull * 128 * 128 * 4;                                 // 4 levels of 128^2 rays, one float
    static constexpr VkDeviceSize kCv2SkyPsiOffset = kCv2TshOffset + kCv2TshBytes;                     // cv2SkyPsi (the sky's multiple scattering)
    static constexpr VkDeviceSize kCv2GroundSkyOffset = kCv2SkyPsiOffset + 32ull * 32 * 16;             // cv2GroundSky (the ground's sky light)
    // sat_sky.frag's SKY_LITE variant declares only these two tables, by offset (its CV2FlashLite block).
    // (+ 4096 since 2026-11-21: CV2Flash is 96 B, kCv2FlashFloats.)
    static_assert(kCv2SkyPsiOffset == 27607344ull && kCv2GroundSkyOffset == 27623728ull,
                  "sat_sky.frag SKY_LITE: CV2FlashLite's layout(offset = ...) of cv2SkyPsi / cv2GroundSky");
    static constexpr VkDeviceSize kCv2VtOffset = kCv2GroundSkyOffset + 64ull * 16 * 16;                // cv2VtHdr + cv2Vt (the cloud over the ground)
    static constexpr VkDeviceSize kCv2BvGroundOffset = kCv2VtOffset + 5ull * 4 * 16 + 2ull * 5 * 32 * 32 * 16 + 5ull * 32 * 32 * 4;
    static constexpr VkDeviceSize kCv2BvHdrOffset = kCv2BvGroundOffset + 4ull * 128 * 128 * 8;
    static_assert(kCv2BvGroundOffset == 27824752ull && kCv2BvHdrOffset == 28349040ull,
                  "sat_sky.frag SKY_REFL: CV2FlashRefl's layout(offset = ...) of cv2BvGround / cv2BvHdr");
    // + the heavy rain's lightning zones (wave c32, declared by cloud_v2_lightning.comp alone): cv2RainZone (6 x 256^2
    // storm bins) and cv2RainZoneReg (6 x 64^2 regions), one uint each.
    static constexpr VkDeviceSize kCv2FlashBufBytes = kCv2BvHdrOffset + 16ull * 16                  // cv2BvGround, cv2BvHdr (2026-11-24)
                                                    + 6ull * 256 * 256 * 4 + 6ull * 64 * 64 * 4; // + ... cv2GroundSky, cv2VtHdr, cv2Vt, cv2VtUp, cv2VtStamp, cv2BvGround, cv2BvHdr, cv2RainZone(Reg)
    VkDescriptorSetLayout cloudMarchDescLayout = VK_NULL_HANDLE;
    VkDescriptorPool cloudMarchDescPool = VK_NULL_HANDLE;
    VkDescriptorSet cloudMarchDescSet = VK_NULL_HANDLE, cloudMarchDescSetAlt = VK_NULL_HANDLE;
    VkPipelineLayout cloudMarchPipeLayout = VK_NULL_HANDLE;
    VkPipeline cloudMarchPipeline = VK_NULL_HANDLE;
    // ── Shared scene depth (pipeline unification) ─────────────────────────────
    // Half ctx.swapExtent, R32_SFLOAT, written by scene_depth.comp at the very top of
    // recordCompute. Holds the LINEAR distance in metres along each view ray to the first
    // terrain/ocean surface, or kNoSurfaceT (1e30) for rays that reach space.
    //
    // Same sizing rule as cloudMarchTargetA/B — half of the SWAP extent, deliberately
    // independent of renderScale — so cloud_march.comp reads it 1:1 with texelFetch on its own
    // dispatch grid, while fragment consumers use gl_FragCoord.xy / pc.screenSizePx.
    //
    // R32, not R16: distances reach 3.6e6 m from LEO and half-float saturates at 65504. That
    // overflow is exactly the bug this buffer retires (see tEnterCombined) — do not shrink it.
    // Recreated in onResize alongside the cloud targets; see there for the descriptor patches.
    // 16 B, device-local: x = the observer's eye ground height with terrain detail (obsEffH),
    // computed once per frame by scene_depth.comp and read by sat_sky.frag (binding 26) instead of
    // evaluating the eight detail octaves again in every pixel (measured 1.5 ms at 1600x900).
    // y = the detailed ground alone (no height offset). Copied every frame into the host-mapped
    // terrainFrameRead*, which the harness reads (exact `observer agl=`, `state`'s ground).
    VkBuffer terrainFrameBuf = VK_NULL_HANDLE;
    VmaAllocation terrainFrameMem = VK_NULL_HANDLE;
    VkBuffer terrainFrameReadBuf = VK_NULL_HANDLE;
    VmaAllocation terrainFrameReadMem = VK_NULL_HANDLE;
    const float *terrainFrameMapped = nullptr; // last completed frame's terrainFrameBuf
    bool harnessGpuGroundValid() const { return terrainFrameMapped && (debugDisableMask & 1024u) == 0; }
    VkImage sceneDepthImg = VK_NULL_HANDLE;
    VmaAllocation sceneDepthMem = VK_NULL_HANDLE;
    VkImageView sceneDepthView = VK_NULL_HANDLE;
    // Quarter-resolution pre-pass of scene_depth.comp (2026-09-25): the same march at 1/16 of the
    // pixels, whose result seeds the half-resolution pass (as the half-res one seeds sat_sky.frag).
    // Two sets: sceneDepthQDescSet writes this image and samples the half-res one at binding 7 (not
    // read in quarter mode, but it must be a valid view in the layout it is in at that moment);
    // sceneDepthDescSet writes the half-res image and samples this one at binding 7.
    VkImage sceneDepthQImg = VK_NULL_HANDLE;
    VmaAllocation sceneDepthQMem = VK_NULL_HANDLE;
    VkImageView sceneDepthQView = VK_NULL_HANDLE;
    VkDescriptorSet sceneDepthQDescSet = VK_NULL_HANDLE;
    VkSampler sceneDepthSampler = VK_NULL_HANDLE; // resolution-independent; created once
    VkDescriptorSetLayout sceneDepthDescLayout = VK_NULL_HANDLE;
    VkDescriptorPool sceneDepthDescPool = VK_NULL_HANDLE;
    VkDescriptorSet sceneDepthDescSet = VK_NULL_HANDLE;
    VkPipelineLayout sceneDepthPipeLayout = VK_NULL_HANDLE;
    // ── The terrain height clipmap (2026-11-10; SatelliteSimTerrainClip.cpp, shaders/include/terrain_clip.glsl) ──
    // The procedural terrain detail baked into kTcLevels nested toroidal textures round the observer; the TD_CLIPMAP
    // variants of scene_depth.comp and sat_sky.frag read them (set 1 of their pipeline layouts) instead of evaluating
    // the octaves at every march step. "clouds.terrain_clipmap" 1 (0 = the procedural shaders).
    static constexpr int kTcLevels = SAT_TERRAIN_STREAM ? 13 : 11;   // (terrain_clip.glsl's TD_STREAM)
    static constexpr int kTcBFirst = 3;   // B (the shadow surface + the coarse gradient) has layers from this level
    static constexpr int kTcN = 1024;
    static constexpr double kTcLod0 = 1.0;
    struct GpuTerrainClip   // std140 mirror of terrain_clip.glsl's TdClip
    {
        glm::vec4 axE, axN, axU, obs;
        glm::vec4 level[kTcLevels];
        glm::ivec4 cell[kTcLevels];
#if SAT_TERRAIN_STREAM
        glm::vec4 px[7];     // terrain_stream.glsl's windows: tsPx, tsWin
        glm::ivec4 win[7];
        glm::vec4 giPx[9];   // ground_imagery.glsl's
        glm::ivec4 giWin[9];
        glm::ivec4 stWin[5]; // ground_streets.glsl's
        glm::vec4 stPar;
#endif
    };
    struct TerrainClipBakePC
    {
        glm::ivec4 rect;
        glm::ivec4 lvl;
        glm::vec4 obsECEFDir;
    };
    bool tcSupported = false;            // the device offers the two samplers past sat_sky.frag's sixteen
    float terrainClipmap = 1.0f;         // "clouds.terrain_clipmap"
    bool terrainClipActive() const { return tcSupported && terrainClipmap > 0.5f; }
    bool tcSkyBuiltClip = false;         // the variant the sky pipelines were last built from
    VkImage tcImgA = VK_NULL_HANDLE, tcImgB = VK_NULL_HANDLE;
    VmaAllocation tcMemA = VK_NULL_HANDLE, tcMemB = VK_NULL_HANDLE;
    VkImageView tcViewA = VK_NULL_HANDLE, tcViewB = VK_NULL_HANDLE;
    VkSampler tcSamplerA = VK_NULL_HANDLE, tcSamplerB = VK_NULL_HANDLE;
    VkBuffer tcUboBuf = VK_NULL_HANDLE;
    VmaAllocation tcUboMem = VK_NULL_HANDLE;
    void *tcUboMapped = nullptr;
    VkDescriptorSetLayout tcSetLayout = VK_NULL_HANDLE, tcBakeLayout = VK_NULL_HANDLE;
    VkDescriptorPool tcPool = VK_NULL_HANDLE;
    VkDescriptorSet tcSet = VK_NULL_HANDLE, tcBakeSet = VK_NULL_HANDLE;
    VkPipelineLayout tcBakePipeLayout = VK_NULL_HANDLE;
    VkPipeline tcBakePipeline = VK_NULL_HANDLE;
    VkPipeline sceneDepthClipPipeline = VK_NULL_HANDLE;   // scene_depth.comp -DTD_CLIPMAP
    bool tcAnchorValid = false;
    glm::dvec3 tcAxE{1.0, 0.0, 0.0}, tcAxN{0.0, 1.0, 0.0}, tcAxU{0.0, 0.0, 1.0};
    uint64_t tcEpoch = 0;
    bool tcWinValid[kTcLevels] = {};
    int64_t tcWinX[kTcLevels] = {}, tcWinY[kTcLevels] = {};
    bool tcPrevValid = false;
    double tcPrevOx = 0.0, tcPrevOy = 0.0;
    int tcFinest = 0;                    // the finest level baked this frame (harness state)
    uint32_t tcBakedTexels = 0;          // texels baked this frame (harness state)
    // ── Streamed elevation (SatelliteSimTerrainStream.cpp, shaders/include/terrain_stream.glsl) ──
    // Public elevation tiles round the observer, baked into the clipmap in place of the DEM and its procedural detail.
    // Compiled in where there is a tile source (SAT_TERRAIN_STREAM: the browser build, Windows). "clouds.terrain_stream" 1.
    float terrainStream = 1.0f;
    bool terrainStreamActive() const { return SAT_TERRAIN_STREAM && terrainClipActive() && terrainStream > 0.5f; }
    nlohmann::json terrainStreamState() const;
    // ── Streamed ground colour (SatelliteSimGroundImagery.cpp, shaders/include/ground_imagery.glsl) ──
    // Satellite pictures round the observer over the day map, where there is a tile source. "clouds.ground_imagery" 1.
    float groundImagery = 1.0f;
    bool groundImageryActive() const { return SAT_TERRAIN_STREAM && terrainClipActive() && groundImagery > 0.5f; }
    // ── The real streets (SatelliteSimStreets.cpp, shaders/include/ground_streets.glsl) ──
    // OpenStreetMap's: the cities' lights at night and the asphalt by day. "clouds.ground_streets" 1.
    float groundStreets = 1.0f;
    bool streetsActive() const { return SAT_TERRAIN_STREAM && terrainClipActive() && groundStreets > 0.5f; }
#if SAT_TERRAIN_STREAM
    static constexpr int kTsZooms = 7, kTsTiles = 6, kTsZoomMax = 13;
    static constexpr float kTsCpuM = 1.0f / 6.5f;   // the CPU copy's step (m): 16 bits from -500 m
    struct TsSlot
    {
        int x = INT32_MIN, y = INT32_MIN;      // the tile held
        int want = -1, wantX = 0, wantY = 0;   // the request in flight
        bool ready = false;
        double retryAt = 0.0;
        std::vector<uint16_t> h;               // for cpuTerrainHeightM
    };
    struct TsBytes { int id = -1, len = 0, z = 0, x = 0, y = 0, wait = 0; unsigned char *data = nullptr; };   // (len 0: it failed; wait: the server's Retry-After)
    struct TsTile { int id = -1; std::vector<float> h; };
    struct GiTile { int id = -1, z = 0, x = 0, y = 0, wait = -1; std::vector<uint8_t> px; };   // (wait >= 0: the request failed)
    struct TcDirty { bool any = false; int64_t x0 = 0, y0 = 0, x1 = 0, y1 = 0; };   // absolute plane cells
    TsSlot tsSlots[kTsZooms][kTsTiles * kTsTiles];
    TcDirty tcDirty[kTcLevels];
    int tcDirtyNext = 0;
    TcDirty tcPhoneBake_;                // what a phone has left to bake of tcPhoneLevel_
    int tcPhoneLevel_ = 0;
    int tsWinX[kTsZooms] = {}, tsWinY[kTsZooms] = {};
    int tsSerial = 0, tsLoading = 0, tsLoaded = 0, tsFailed = 0, tsMissing = 0;
    size_t tsBytesGot = 0;
    double tsLastT = 0.0;
    glm::dvec3 tsLastUp{0.0};
    bool tsLastValid = false;
    VkImage tsImg = VK_NULL_HANDLE;
    VmaAllocation tsMem = VK_NULL_HANDLE;
    VkImageView tsView = VK_NULL_HANDLE;
    std::thread tsThread;
    std::mutex tsMutex;
    std::condition_variable tsCv;
    std::deque<TsBytes> tsIn;
    std::deque<TsTile> tsOut;
    bool tsQuit = false;
    double tsPixelsPerRad(int k) const;
    const TsSlot *tsHeld(int k, int x, int y) const;
    void tsDecodeLoop();
    void tsBarrier(VkCommandBuffer cmd, VkImageLayout from, VkImageLayout to);
    void createTerrainStream(VulkanContext &ctx);
    void destroyTerrainStream(VulkanContext &ctx);
    void updateTerrainStream(VkCommandBuffer cmd, VulkanContext &ctx, const glm::dvec3 &up, int finest, GpuTerrainClip &u);
    void updateEyeGround(const glm::dvec3 &up);
    glm::dvec2 tsEyeTile(int k) const;
    void tsAsk(int k, int si, int x, int y);
    void tsTake(TsSlot &s, const TsTile &t);
    void keepEyeOverGround(float was, float now);
    bool tsGroundNew_ = false; // the ground was brought in and no tile is under the eye yet: its height is over the global map's
    bool terrainStreamHeightM(double latDeg, double lonDeg, float &out) const;
    bool tsHeightFrom(int k0, double latDeg, double lonDeg, float &out, int &zoom, float &lo, float &hi) const;
    // A tile server that does not answer (docs/subsystems/terrain.md "When a tile fails"): what fails together counts once, then one
    // request asks whether it is back, after 3 s, 6, 12, ... 60, or what Retry-After says. Times in seconds of glfwGetTime.
    struct TilePatience
    {
        double step = 0.0, until = 0.0, probeAt = -1.0;
        int asked = 0, answers = 0, mark = -1;  // requests so far, those answered, and the last asked for at the failure that counted
        bool old(int id, int serials) const { return mark >= 0 && ((mark - (id >> 10)) & (serials - 1)) < serials / 2; }   // (asked before it)
        void failed(int id, int serials, int serial, double now, int wait)
        {
            if (!old(id, serials))
                step = step > 0.0 ? std::min(step * 2.0, 60.0) : 3.0, until = now + step, mark = serial, probeAt = -1.0;
            until = std::max(until, now + (double)std::min(wait, 3600));
        }
        void came(int id, int serials)
        {
            ++answers;
            if (!old(id, serials))
                step = 0.0, mark = -1;
        }
        // How many to ask for now, of `n` there is room for. (A lost probe is not waited for longer than half a minute.)
        int room(double now, int n) const { return now < until ? 0 : step <= 0.0 ? n : probeAt < 0.0 || now - probeAt > 30.0 ? 1 : 0; }
        void ask(double now) { if (step > 0.0) probeAt = now; ++asked; }
    };
    // When a slot asks again: with the server's next try the first time, then later and later (this tile may be the one that is bad).
    static double tileRetryAt(int fails, double now, double until) { return fails <= 1 ? until : std::max(until, now + 20.0 * std::min(1 << (fails - 2), 16)); }
    // The ground's colour tiles.
    nlohmann::json groundImageryState() const;
    static constexpr int kGiZooms = 9, kGiTiles = 8, kGiZoomMax = 14;
    struct GiSlot
    {
        int x = INT32_MIN, y = INT32_MIN;      // the tile held
        int want = -1, wantX = 0, wantY = 0;   // the request in flight
        int fails = 0, failX = 0, failY = 0, failAnswers = 0;   // how often the tile asked for last has failed
        bool ready = false;
        double retryAt = 0.0;
        void failed(double now, double until, int answers)
        {
            // (Its own fault only where others were answered since: a server that refuses all refuses the nearest tile each time.)
            fails = fails > 0 && failX == wantX && failY == wantY ? answers != failAnswers ? fails + 1 : std::max(fails, 2) : 1;
            failAnswers = answers;
            failX = wantX, failY = wantY, retryAt = tileRetryAt(fails, now, until);
        }
        bool waits(int tx, int ty, double now) const { return now < retryAt && failX == tx && failY == ty; }
    };
    GiSlot giSlots[kGiZooms][kGiTiles * kGiTiles];
    int giWinX[kGiZooms] = {}, giWinY[kGiZooms] = {};
    int giSerial = 0, giLoading = 0, giLoaded = 0, giFailed = 0, giMissing = 0;
    size_t giBytesGot = 0;
    double giLastT = 0.0;
    TilePatience giPatience;
    double giDecodeMs = 0.0;             // the last tile's (under tsMutex)
    std::deque<GiTile> giOut;            // (under tsMutex)
    bool giBlocks = false, giAstc = false;   // (BC7, or ASTC on a phone without it)
    VkImage giImg = VK_NULL_HANDLE;
    VmaAllocation giMem = VK_NULL_HANDLE;
    VkImageView giView = VK_NULL_HANDLE;
    VkSampler giSampler = VK_NULL_HANDLE;
    double giPixelsPerRad(int k) const;
    static bool giIsImagery(int id);
    void giDecode(const TsBytes &in, GiTile &out);
    void giBarrier(VkCommandBuffer cmd, VkImageLayout from, VkImageLayout to);
    void createGroundImagery(VulkanContext &ctx);
    void destroyGroundImagery(VulkanContext &ctx);
    void updateGroundImagery(VkCommandBuffer cmd, VulkanContext &ctx, const glm::dvec3 &up, double speed, GpuTerrainClip &u);
    // The streets' tiles: kStLayers of light (zoom 14, 12, 10, 8, the imagery's windows of those zooms) and the near one's.
    static constexpr int kStLayers = 4, kStNearTiles = 4;
    struct StSlot : GiSlot { std::vector<float> mean; };    // (16 x 16 means of its light, for stSolveGain)
    struct StTile { int id = -1, wait = -1; bool ok = false; std::vector<uint16_t> light; std::vector<float> mean; std::vector<uint8_t> near; };
    StSlot stSlots[kStLayers + 1][kGiTiles * kGiTiles];
    int stNearX = 0, stNearY = 0;
    int stSerial = 0, stLoading = 0, stLoaded = 0, stFailed = 0, stMissing = 0, stSolves = 0;
    double stSolvedAt = -1.0; // (a phone solves four layers a second at most)
    size_t stBytesGot = 0;
    double stLastT = 0.0;
    TilePatience stPatience;
    double stDecodeMs = 0.0;             // the last tile's (under tsMutex)
    std::deque<StTile> stOut;            // (under tsMutex)
    uint64_t stChange[kStLayers + 1] = {}, stGainKey[kStLayers] = {};
    std::vector<float> stGain[kStLayers];
    std::vector<uint32_t> stGainPx;
    std::vector<uint8_t> stNight;        // night_light.png
    int stNightW = 0, stNightH = 0;
    std::once_flag stNightOnce;
    VkImage stLightImg = VK_NULL_HANDLE, stGainImg = VK_NULL_HANDLE, stNearImg = VK_NULL_HANDLE;
    VmaAllocation stLightMem = VK_NULL_HANDLE, stGainMem = VK_NULL_HANDLE, stNearMem = VK_NULL_HANDLE;
    VkImageView stLightView = VK_NULL_HANDLE, stGainView = VK_NULL_HANDLE, stNearView = VK_NULL_HANDLE;
    VkSampler stSampler = VK_NULL_HANDLE, stFlatSampler = VK_NULL_HANDLE;
    static bool stIsStreets(int id);
    void stDecode(const TsBytes &in, StTile &out);
    void stBarrier(VkCommandBuffer cmd, VkImage img, VkImageLayout from, VkImageLayout to);
    float stNightLight(double X, double Y);
    void stSolveGain(int j, float cosLat);
    void createStreets(VulkanContext &ctx);
    void destroyStreets(VulkanContext &ctx);
    void updateStreets(VkCommandBuffer cmd, VulkanContext &ctx, const glm::dvec3 &up, double speed, GpuTerrainClip &u);
    nlohmann::json streetsState() const;
#endif
    uint32_t tcBakesDone_ = 0;           // counts the levels a phone has finished
    uint32_t tcBakes = 0;                // counts the frames that baked: what holds a frame's depth over checks it
    bool tcGroundHeld_ = true;           // the ground's images are there (a phone in Potato: placeholders)
    bool groundWanted() const;
    void setGroundHeld(VulkanContext &ctx, bool held);
    void createTerrainGround(VulkanContext &ctx);
    void destroyTerrainGround(VulkanContext &ctx);
    void writeTerrainGroundSets(VkDevice dev);
    void createTerrainClip(VulkanContext &ctx);
    void destroyTerrainClip(VulkanContext &ctx);
    void recordTerrainClip(VkCommandBuffer cmd, VulkanContext &ctx, const glm::vec3 &obsDir, const GpuCloudParams &cp);
    // ── The rasterized terrain depth (render rework Phase 3; SatelliteSimTerrainRaster.cpp, shaders/terrain_raster.*) ──
    // A polar grid round the observer, displaced by the terrain the marches see and lifted above it, rasterized at the
    // sky pass's resolution with its rays: the distance to it seeds scene_depth.comp's half-res march (in place of the
    // quarter-res march) and sat_sky.frag's full-res one (tcSet binding 3, flag tcAxE.w). "clouds.terrain_raster" 1;
    // SATLIGHTSIM_NO_TERRAIN_RASTER=1 forces the marched reference.
    static constexpr int kTrCols = 512;      // bearings (a power of two: sectors of kTrCols / kTrSectors; isotropic 1.23% cellT)
    static constexpr int kTrRings = 448;     // distances, sinh-spaced (~1.65% cellR)
    static constexpr int kTrSectors = 32;    // the culling unit: a wedge of kTrCols / kTrSectors columns
    static constexpr float kTrMaxEyeM = 30000.0f;   // above this the quarter-res march (cheap from orbit) runs
    struct TerrainRasterPC   // terrain_raster.vert
    {
        glm::mat4 skyView;
        glm::vec4 proj;        // x 1 / (tanH aspect), y 1 / tanH, z near, w lift per metre of cell
        glm::vec4 jit;         // xy jitter (NDC), z rMax, w rings - 1
        glm::vec4 obsECEFDir;
        glm::vec4 grid;        // x columns, y sinh-scale floor (m), z sinh scale / eye AGL
    };
    float terrainRaster = 1.0f;          // "clouds.terrain_raster"
    float terrainRasterLift = 0.03f;     // "clouds.terrain_raster_lift": the mesh's lift per metre of cell
    float terrainRasterSamples = 5.0f;   // "clouds.terrain_raster_samples": heights per vertex, 5 or 1 (+ a wider bound)
    bool trSupported = false;            // tcSupported + a fifth fragment storage image (tcSet binding 3)
    bool trEnvOff = false;               // SATLIGHTSIM_NO_TERRAIN_RASTER=1
    bool trActiveNow = false;            // rasterized this frame
    uint32_t trSectorsDrawn = 0;         // harness state
    VkRenderPass trPass = VK_NULL_HANDLE;
    VkFramebuffer trFb = VK_NULL_HANDLE;
    VkImage trDistImg = VK_NULL_HANDLE, trDepthImg = VK_NULL_HANDLE;
    VmaAllocation trDistMem = VK_NULL_HANDLE, trDepthMem = VK_NULL_HANDLE;
    VkImageView trDistView = VK_NULL_HANDLE, trDepthView = VK_NULL_HANDLE;
    uint32_t trW = 0, trH = 0;
    VkDescriptorSetLayout trSetLayout = VK_NULL_HANDLE;
    VkDescriptorPool trPool = VK_NULL_HANDLE;
    VkDescriptorSet trSet = VK_NULL_HANDLE;
    VkPipelineLayout trPipeLayout = VK_NULL_HANDLE;
    VkPipeline trPipeline = VK_NULL_HANDLE;
    VkBuffer trIndexBuf = VK_NULL_HANDLE;
    VmaAllocation trIndexMem = VK_NULL_HANDLE;
    VkDescriptorSet sceneDepthRDescSet = VK_NULL_HANDLE;   // scene_depth.comp's half-res set, binding 7 = trDistImg
    void createTerrainRaster(VulkanContext &ctx);
    void destroyTerrainRaster(VulkanContext &ctx);
    bool ensureTerrainRasterTarget(VulkanContext &ctx, uint32_t w, uint32_t h);
    void writeTerrainRasterDescriptors(VulkanContext &ctx);
    bool terrainRasterWanted(const GpuCloudParams &cp) const;
    void recordTerrainRaster(VkCommandBuffer cmd, VulkanContext &ctx, const GpuCloudParams &cp);
    VkPipeline sceneDepthPipeline = VK_NULL_HANDLE;

    // ── Flare/corona render-to-texture pipeline (flare architecture overhaul) ─────────────────
    // See FlareSourcePC's comment above for the three-stage design. flareExtent is a QUARTER of
    // ctx.swapExtent (one step smaller than scene_depth/cloud_march's half-res convention — this
    // buffer is deliberately going to be blurred, not sampled 1:1), independent of renderScale,
    // recreated in onResize alongside those.
    VkExtent2D flareExtent{};
    VkImage flareSourceImg = VK_NULL_HANDLE; // RGBA16F, COLOR_ATTACHMENT|STORAGE|SAMPLED
    VmaAllocation flareSourceMem = VK_NULL_HANDLE;
    VkImageView flareSourceView = VK_NULL_HANDLE;
    VkImage flareScratchImg = VK_NULL_HANDLE; // RGBA16F, STORAGE|SAMPLED — compute ping-pong + final composite source
    VmaAllocation flareScratchMem = VK_NULL_HANDLE;
    VkImageView flareScratchView = VK_NULL_HANDLE;
    VkSampler flareSampler = VK_NULL_HANDLE;             // shared by both images; resolution-independent, created once
    VkRenderPass flareSourceRenderPass = VK_NULL_HANDLE; // single color attachment, CLEAR, finalLayout=COLOR_ATTACHMENT_OPTIMAL
    VkFramebuffer flareSourceFramebuffer = VK_NULL_HANDLE;
    // The glare sprites' sum (2026-11-15, issue_20261115_131830): glare.frag / glare_mesh.frag draw into
    // this full-resolution RGBA16F target (recordCompute, right after the glare clusters), and
    // flare_composite.frag adds it to the frame in one write. Drawn straight into the 8-bit sRGB swapchain,
    // every overlapping sprite's add was rounded to 8 bits on its own: a crowd of dim halo tails summed into
    // stepped rings with a rim (a contribution under half a level vanished, one over it counted as a whole).
    VkImage glareAccumImg = VK_NULL_HANDLE; // RGBA16F, COLOR_ATTACHMENT|SAMPLED, swap extent
    VmaAllocation glareAccumMem = VK_NULL_HANDLE;
    VkImageView glareAccumView = VK_NULL_HANDLE;
    VkRenderPass glareAccumRenderPass = VK_NULL_HANDLE; // CLEAR -> SHADER_READ_ONLY_OPTIMAL
    VkFramebuffer glareAccumFramebuffer = VK_NULL_HANDLE;
    // Stage 1 (render): reuses the EXISTING descLayout/descSet (satVisibleBuf binding 1,
    // cloudTargetA/B bindings 5/6 are already there for sat_point.frag; binding 7 (sceneDepthTex)
    // is new — see createDescriptors()) — own pipeline layout only because the push constant type
    // (FlareSourcePC) differs from drawPipeLayout's SatDrawPC.
    VkPipelineLayout flareSourcePipeLayout = VK_NULL_HANDLE;
    VkPipeline flareSourcePipeline = VK_NULL_HANDLE;
    // Stage 2 (blur/streak): own tiny descriptor set — two STORAGE_IMAGE bindings, nothing this
    // codebase's existing sets already provide.
    VkDescriptorSetLayout flareBlurDescLayout = VK_NULL_HANDLE;
    VkDescriptorPool flareBlurDescPool = VK_NULL_HANDLE;
    VkDescriptorSet flareBlurDescSet = VK_NULL_HANDLE;
    VkPipelineLayout flareBlurPipeLayout = VK_NULL_HANDLE;
    VkPipeline flareBlurPipeline = VK_NULL_HANDLE;
    VkPipeline flareTwoPipe_[2] = {}; // a phone's: flare_blur_two.comp across, then down (one image read, the other written)
    void writeFlareBlurSet(VulkanContext &ctx);
    // Stage 3 (composite): own tiny descriptor set — one COMBINED_IMAGE_SAMPLER binding
    // (flareScratchImg, sampled directly in VK_IMAGE_LAYOUT_GENERAL — legal, and this image is
    // small enough that skipping a layout-transition barrier costs nothing measurable). Targets
    // the MAIN render pass (ctx.renderPass), same render-pass-compatibility trick drawPipeline
    // already relies on to also work under ctx.renderPassLoad at renderScale<1.
    VkDescriptorSetLayout flareCompositeDescLayout = VK_NULL_HANDLE;
    VkDescriptorPool flareCompositeDescPool = VK_NULL_HANDLE;
    VkDescriptorSet flareCompositeDescSet = VK_NULL_HANDLE;
    VkPipelineLayout flareCompositePipeLayout = VK_NULL_HANDLE;
    VkPipeline flareCompositePipeline = VK_NULL_HANDLE;
    VkPipeline glarePipeline = VK_NULL_HANDLE; // per-satellite glare sprites (glareAccumRenderPass)
    // Mesh-glint glare (2026-09-24): glare_find.comp lists the concentrated glints mesh_bloom.frag put
    // in the flare source's alpha; glare_mesh.vert/.frag draws them like glare.vert's sprites.
    VkBuffer glintBuf = VK_NULL_HANDLE;
    VmaAllocation glintMem = VK_NULL_HANDLE;
    // Its host copy (2026-10-06): the harness reports the main view's glints (`state` -> glints), so a
    // glare's position can be checked against where the Sun's image is (the mirror shot of the release
    // cinematic). Copied at the end of recordCompute when glare_find ran; glintReadValid says whether the
    // copy is this frame's.
    VkBuffer glintReadBuf = VK_NULL_HANDLE;
    VmaAllocation glintReadMem = VK_NULL_HANDLE;
    void *glintReadMapped = nullptr;
    bool glintReadValid = false;     // the frame being recorded copies it
    bool glintReadValidSlot[VulkanContext::kMaxFramesInFlight] = {}; // per slot: glintReadMapped holds a list
    VkDescriptorSetLayout glareFindDescLayout = VK_NULL_HANDLE, glareMeshDescLayout = VK_NULL_HANDLE;
    VkDescriptorPool glintDescPool = VK_NULL_HANDLE;
    VkDescriptorSet glareFindDescSet = VK_NULL_HANDLE, glareMeshDescSet = VK_NULL_HANDLE;
    VkPipelineLayout glareFindPipeLayout = VK_NULL_HANDLE, glareMeshPipeLayout = VK_NULL_HANDLE;
    VkPipeline glareFindPipeline = VK_NULL_HANDLE;     // compute: per-instance bright-region accumulate
    VkPipeline glareFinalizePipeline = VK_NULL_HANDLE; // compute: MeshGlareAccum -> GpuGlintList
    static constexpr uint32_t kMaxMeshGlareSlots = 512;
    VkBuffer meshGlareAccumBuf = VK_NULL_HANDLE;
    VmaAllocation meshGlareAccumMem = VK_NULL_HANDLE;
    VkPipeline glareMeshPipeline = VK_NULL_HANDLE; // graphics: recreated with glarePipeline
    // Glare clusters (2026-10-20, include/glare.glsl, glare_cluster.comp): the screen grid every glaring
    // source is summed into (3 uints a tile, kGlareGridMaxTiles at most; binding 1 of glareMeshDescLayout),
    // the compute that fills it and the glare sprites' own layout (descLayout + the grid's set).
    static constexpr uint32_t kGlareGridMaxTiles = 1u << 18;
    VkBuffer glareGridBuf = VK_NULL_HANDLE;
    VmaAllocation glareGridMem = VK_NULL_HANDLE;
    VkPipelineLayout glareClusterPipeLayout = VK_NULL_HANDLE, glarePipeLayout = VK_NULL_HANDLE;
    bool glareClusterPhone_ = false; // built with -DPHONE_PIECES
    VkPipeline glareClusterPipeline = VK_NULL_HANDLE; // compute: not recreated on resize
    GlarePC buildGlarePC(const VulkanContext &ctx, float eyeAdapt) const;
    float glareGridTilePx = 0.0f;                     // this frame's grid (0 = not filled: no clusters)
    uint32_t glareGridW = 0, glareGridH = 0;
    bool meshGlareListed = false;                  // glare_find.comp ran this frame (recordCompute)
    float meshGlareRangeM = 0.0f;                  // the nearest mesh drawn this frame (0 = none): its
                                                   // glint list's records carry it so a mesh's glare gets
                                                   // the proximity size a sprite's rangeM gives its own
                                                   // (updateMeshes -> recordCompute -> glare_find.comp)
    // Harness: the SELECTED satellite's mesh hand-off this frame (state's selection.mesh): its fade, the
    // sprite's keep, glare keep, on-screen size, and the ENU directions of its centre and its sprite.
    struct SelMeshDbg
    {
        bool  drawn = false;
        float fade = 0.0f, keep = 1.0f, glareKeep = 1.0f, px = 0.0f, glintW = 0.0f, glintShare = 0.0f;
        glm::vec3 centreEnu{0.0f}, spriteEnu{0.0f};
    } selMeshDbg;
    // Ocean-glint list (see GpuOceanGlintBuf) — device-local, zeroed every frame like glowBuf.
    VkBuffer oceanGlintBuf = VK_NULL_HANDLE;
    VmaAllocation oceanGlintMem = VK_NULL_HANDLE;
    // ... and its host-visible copy (8 KB, copied at the end of every recordCompute that ran
    // sat_flare.comp): every satellite at effectFlare >= 1 with its sky direction — a superset of the
    // ones that glare. The ambience's glare pad counts the ones glaring ON SCREEN from it (one frame
    // stale, like pickedVisibleBuf). computeAmbienceContext zeroes the count after reading, so a frame
    // whose flare pass was skipped reads an empty list rather than a stale one.
    VkBuffer glareReadBuf = VK_NULL_HANDLE;
    VmaAllocation glareReadMem = VK_NULL_HANDLE;
    void *glareReadMapped = nullptr;
    // User tunables (Settings > Display), persisted in settings.json. First-pass defaults —
    // expected to need retuning once seen in-app, same as every other constant this session.
    float flareGlowGain = 0.0071f;      // (was 0.0074, 2026-12-22 bake) post-composite overall multiplier — was 1.0f, 100x the
                                        // UI slider's actual [0, 0.01] range (SatelliteSimUI.cpp),
                                        // so a fresh settings.json (or any older save predating
                                        // this key) booted the flare glow fully maxed out
    // Glare sprites (glare.vert/.frag, glare_mesh.*, include/glare.glsl, 2026-09-24): a sharp core, a
    // tight halo and thin spikes, at full resolution over the broad bloom, for bright satellites and
    // bright mesh glints alike. Threshold is in the bloom's log response (0 at effectFlare 1 ~ mag 0.8,
    // 4 at its cap). Falloff: spike brightness along its length, (1 - r/length)^falloff - higher keeps
    // a crowd of glares from summing into a white patch the size of the sprite.
    // Defaults are the values tuned on screen for satellites seen from the ground at a distance (the
    // user's own settings.json, 2026-09-26: gain 0.684, size 29.79, threshold 1.765, falloff 4.678,
    // near gain 8.0, near range 21.86 km).
    float glareGain = 0.18f; // (was 0.11, 2026-12-22 bake)
    float glareSizePx = 57.0f; // sprite radius per unit of response past the threshold (was 29.79, 2026-11-25 bake)
    float glareThreshold = 1.9f; // (was 1.765, 2026-11-25 bake)
    float glareFalloff = 3.9f; // (was 4.678, 2026-11-25 bake)
    float glareSpikes = 8.4f; // (was 8, 2026-12-22 bake)
    // Glare clusters (2026-10-20, issue 20261019_222938): how strongly a glare in a crowd gives up its spikes to
    // the brighter / summed light around it (include/glare.glsl). 0 = every source draws its own star (as before).
    float glareClusterMerge = 0.72f; // (was 1.0, 2026-11-25 bake)
    // The Milky Way's look (2026-10-28, GpuCloudParams::mwLook; Photometry tab, photometry.milky_way_*). Defaults since
    // 2026-10-30 are the tuned look in the user's settings.json: a dimmer, bluer band under the air than the photograph,
    // star clouds 1.0 and zoom detail 0.99 (they started as 1.0 / 2.5 / 0.5 / 0.7 / 0.6).
    float mwGainGround = 0.18f; // (was 0.470588, 2026-12-22 bake)
    float mwGainSpace = 0.7963801f;
    float mwContrastSpace = 1.25f;
    float mwNightVision = 0.33f; // (2026-11-12 bake from settings.json; was 0.57)
    // The eye's night sky in photo mode's colours (2026-12-12, photo/eyelook; sky-bodies.md "The eye's night colours";
    // settings photometry.eye_photo_colours, no slider): 0 = default (the eye's own scotopic night palette and Milky Way
    // night-vision pull), 1 = recolour clear sky rays to photo mode's daylight-balanced colour-lens spectra.
    float eyePhotoColours = 0.0f;
    float mwStarClouds = 1.0f;
    float mwZoomDetail = 0.91f; // (was 0.98642534, 2026-11-10 bake)
    bool mwZoomOn = true;   // photometry.milky_way_zoom (no UI): false = the old single fetch at every field of view (A/B)
    // The zoomed star clouds' tunables (2026-10-28, issue 20261028_191142; GpuCloudParams::mwStar0-2, Photometry tab,
    // photometry.milky_way_star_*). Defaults since 2026-10-30 are the tuned settings.json values: the zoomed view is in
    // from 8 px/texel and complete at 1.03, a dense near-equal-point lattice, the faint sky all points, nebulae 0.93 (the
    // 2026-10-28 constants, 0.6 / 0.3 / 0.9 / 0.65 / 0.003 / 0.02 / 1.0, are what these replaced).
    float mwZoomFrom = 8.0f;        // the zoomed view starts at this input pixel / panorama texel ...
    float mwZoomFull = 1.02760184f; // ... and is complete at this one
    float mwStarFill = 0.892533958f; // share of lattice cells holding a point
    float mwStarSize = 0.3f;        // a point's sigma (input px) (was 0.9, 2026-12-22 bake)
    float mwStarCellPx = 1.6f;      // lattice cell (input px): smaller = denser, fainter points (was 4, 2026-12-22 bake)
    float mwStarLumExp = 0.561991f; // the points' brightness distribution: w = (1 - a) u^-a (0 = all equal)
    float mwStarFaintLo = 0.0f;     // the band's glow below which the sky stays smooth (no points) ...
    float mwStarFaintHi = 0.02f;   // ... and above which it has its full share of points (was 0.002, 2026-12-22 bake)
    float mwStarNebula = 0.9276018f; // how fully the magenta emission nebulae stay a smooth glow (0 = points there too)
    // Seeing (2026-11-03, issue 20261103_191106): the strength is refraction.turbulence (x Cn^2: the warp's rms goes as
    // its square root, the twinkle's sigma_R^2 linearly); these two set the warp's eddy size (x the physical aperture-to-
    // outer-scale band) and how fast the field and the stars' twinkle evolve on SIM time (refraction.cell_size / .speed).
    // They replace photometry.star_twinkle_rate and photometry.turbulence_warp (an rms exaggeration), no longer read.
    float turbCellSize = 0.5f; // (was 1, 2026-12-22 bake)
    float turbSpeed = 0.31f; // (was 1, 2026-12-22 bake)
    // The twinkle's 3.7 / 7.1 / 11.3 Hz (star_point.vert) x this at speed 1: the old "Star twinkle rate"'s default.
    static constexpr double kTwinkleRate = 0.3;
    // ...and they stay exactly that for a source at `glareNearRangeKm` or beyond: proximity scales the
    // sprite's SIZE alone, so a satellite up in the sky is untouched while one resolved metres away (the
    // 3D viewer) or closing in on a zoomed 3D mesh spreads a much wider glare than a distant point
    // (glare.glsl's glareNearScale: 1 → glareNearGain over 0..nearRangeM, smoothstepped).
    float glareNearGain = 8.0f;      // the size multiplier at zero range (1 = off)
    // "Model glare" (2026-11-12, issue 20261112_195153, mesh_bloom.frag): a resolved model's pixels past twice the
    // white point seed the bloom by their own displayed brightness (the sprite's log response per unit of area), so
    // a sunlit white model or a mirror holding the Sun glows in proportion to its size. 0 = only the energy-matched
    // sprite seed (the old look: a close Reflect mirror was a white quad with no glow). Slider slot 620.
    float meshGlareGain = 4.0f; // (was 1, 2026-12-22 bake)
    float glareNearRangeKm = 0.1f; // where the multiplier is 1 again: a satellite seen from the ground (was 1, 2026-12-22 bake)
                                     // is never this close, so the tuned look above is intact
    float flareStreakGain = 0.37f;      // per-tap streak/godray strength (flare_blur.comp mode=2) (was 0.35, 2026-11-25 bake)
    float sunFlareRefIntensity = 40.0f; // fixed reference brightness for the sun's virtual point
                                        // in the flare-source buffer — NOT a slider (kept small in
                                        // scope this round); tune in code if the sun's godray/glow
                                        // contribution looks under- or over-powered relative to
                                        // satellites once seen in-app.

    // ── Per-beam cloud occlusion march (2026-08-09) ────────────────────────────
    // Replaces the per-target beam_cloud_block.comp pass (retired) — own small descriptor set/
    // pipeline, same shape (SSBO + 3 cloud textures + CloudParams UBO), but binding 0 is
    // reflectBeamsBuf itself (read+write) instead of a separate target buffer + output buffer, and
    // it's dispatched over BEAM_MAX_ACTIVE (2048) threads instead of 201 targets. See
    // beam_self_march.comp's header for the full design.
    VkDescriptorSetLayout beamSelfMarchDescLayout = VK_NULL_HANDLE;
    VkDescriptorPool beamSelfMarchDescPool = VK_NULL_HANDLE;
    VkDescriptorSet beamSelfMarchDescSet = VK_NULL_HANDLE;
    VkPipelineLayout beamSelfMarchPipeLayout = VK_NULL_HANDLE;
    VkPipeline beamSelfMarchPipeline = VK_NULL_HANDLE;
    // Earth elevation texture (binding 5): 21600×10800 R8_UNORM land-elevation DEM.
    // Pixel p → elevation_m = p * 8848; ocean stored as 0. Terrain shell = R_EARTH + 9000 m.
    VkImage earthElevImg = VK_NULL_HANDLE;
    VmaAllocation earthElevMem = VK_NULL_HANDLE;
    VkImageView earthElevView = VK_NULL_HANDLE;
    VkSampler earthElevSampler = VK_NULL_HANDLE;
    uint32_t earthElevMips = 1;
    int earthElevW = 0, earthElevH = 0; // the DEM's size (terrainObsTexel)
    // CPU-side downsampled elevation for observer height lookup (2160×1080, ~18km/px)
    std::vector<uint8_t> earthElevCpu;
    std::vector<uint8_t> earthElevMaxCpu; // the DEM's highest value per block of 16 texels (waterLandTopM)
    int earthElevMaxW = 0, earthElevMaxH = 0;
    int earthElevCpuW = 0, earthElevCpuH = 0;
    // CPU-side downsampled night-lights luminance for observer light-pollution lookup
    // (2160×1080, ~18km/px) — single byte per texel, precomputed Rec.709 luminance. Box-filtered
    // (not nearest-neighbor) so it doesn't itself alias before anything samples it.
    std::vector<uint8_t> earthNightCpu;
    int earthNightCpuW = 0, earthNightCpuH = 0;
    // Full-resolution (14999x7500, ~2.7 km/px) ocean mask from the DEM, one bit per texel (DEM
    // pixel <= 15/255, the ocean baseline — lakes are land here), ~14 MB. The ambience's
    // ocean/beach drivers; the 18 km/px earthElevCpu turns every coastal town into half ocean.
    std::vector<uint64_t> oceanMaskCpu;
    int oceanMaskW = 0, oceanMaskH = 0;
    // Box-filtered 2048x1024 RGB copy of the day map: the ambience's land cover (veg / forest /
    // desert / ice drivers), classified from the same colours the ground is drawn with.
    std::vector<uint8_t> earthDayCpu;
    int earthDayCpuW = 0, earthDayCpuH = 0;
    // The land-cover map for the weather hazards (Biome.h: wildfires' fuel, haboobs' dust), built at load from the
    // day map, the elevation and the ocean mask.
    wx::BiomeMap biomeMap;
    // Box-filtered 1024x512 byte copy of the CLOUD MAP (~39 km/px), the 2D coverage the clouds are
    // drawn from: the ambience's `cloud` driver, i.e. how cloudy the sky is over the listener. The
    // ground wind bed follows it, so it is windy in some places and a light breeze in others — the
    // same weather the eye sees (the driver samples it with the same `cloudPhase` drift the surface
    // overlay and the volumetric march use).
    std::vector<uint8_t> earthCloudsCpu;
    int earthCloudsCpuW = 0, earthCloudsCpuH = 0;

    // ── UI visibility & settings ──────────────────────────────────────────────
    // UC3: persisted (see loadSettings/saveSettings) so this only auto-plays on first run —
    // defaults true (compiled-in default), and the "no settings.json at all" branch of
    // loadSettings() never touches it, so a genuine first run always shows it; any existing
    // settings.json (even pre-UC3) loads a persisted value that defaults to false so upgrading
    // users don't suddenly get an opening that didn't exist before. Replayable via the Display
    // tab's "Replay Intro" button (startIntroReplay). True while the opening's captions play.
    bool showIntro = true;
    bool uiVisible = true;
    bool iconsLoaded = false;
    // UI scale (2026-10-21, low resolutions; 2026-12-03, high-DPI): `uiScaleUser` is the player's setting
    // (display.ui_scale, "Text scale", kUiScaleUserMin-Max); `uiDpiScale` is the OS display scaling of the window's
    // monitor (glfwGetWindowContentScale: 1.5 at Windows' 150%; GLFW 3.4 makes the process per-monitor DPI aware, so
    // the window is in real pixels and nothing else stretches it). The player's own size is uiScaleUser x uiDpiScale;
    // `uiScale`, what every builder reads, is that x uiAutoScaleFactor(window height / uiDpiScale) when `uiScaleAuto`
    // (display.ui_auto_scale, default on): 1 at 1000 logical px and taller, down to 0.7 at 700. So a 4K screen at
    // 150% is laid out as a 1440p one at 100%, at 1.5x the pixels. Set once per frame at the top of buildUI
    // (updateUiScale). fs() never lets the auto factor take text below kAutoFontFloorPx (12 px; 16 before the SDF font).
    static constexpr float kUiScaleUserMin = 0.75f, kUiScaleUserMax = 4.0f; // max 2.0 until 2026-12-03
    float uiScale = 1.5f;     // effective (per frame)
    float uiScaleUser = 1.5f; // the setting
    float uiScaleOwn = 1.5f;  // uiScaleUser x uiDpiScale (per frame): the player's size before the window-height factor
    float uiDpiScale = 1.0f;  // the monitor's display scaling (per frame)
    float uiDpiOverride = 0.0f; // harness `ui scale ... dpi=`: > 0 pins uiDpiScale (0 = follow the monitor)
    bool uiScaleAuto = true;
    static float uiAutoScaleFactor(float screenH) { return screenH > 0.0f ? std::clamp(screenH / 1000.0f, 0.7f, 1.0f) : 1.0f; }
    float monitorDpiScale() const
    {
#ifdef __APPLE__
        return 1.0f; // GLFW_COCOA_RETINA_FRAMEBUFFER is off: the framebuffer is already in points
#else
        float sx = 1.0f, sy = 1.0f;
        if (win)
            glfwGetWindowContentScale(win, &sx, &sy);
        return std::isfinite(sy) && sy > 0.0f ? std::clamp(sy, 0.5f, 4.0f) : 1.0f;
#endif
    }
    void updateUiScale(float screenH)
    {
        if (phone::active()) // the layout is in CSS pixels: 1.2 at the default setting makes the kit's 11 px 13
        {
            uiDpiScale = 1.0f;
            uiScale = uiScaleOwn = std::clamp(uiScaleUser * 0.8f, 1.0f, 2.0f);
            return;
        }
        uiDpiScale = uiDpiOverride > 0.0f ? uiDpiOverride : monitorDpiScale();
        uiScaleOwn = uiScaleUser * uiDpiScale;
        uiScale = uiScaleOwn * (uiScaleAuto ? uiAutoScaleFactor(screenH / uiDpiScale) : 1.0f);
    }
    // UI colour theme (UIPalette.h: 0 Default, 1 Navy, 2 Night red, 3 Midnight = the default), display.ui_theme. buildUI applies it
    // (applyUiTheme + the renderer's night filter) whenever it differs from what is applied.
    int uiTheme = 3; // Midnight (the default since 2026-10-15)
    // Window opacity (2026-10-20, display.window_opacity, Display tab): the windows' panel alpha. 1 = opaque: at the
    // themes' 245/255 the text of a window under another showed through it (bright text at ~4%).
    float windowOpacity = 1.0f;
    void syncUiTheme();
    float masterVol_ = 0.4f; // mirrors AudioSystem default (display fallback)
    float musicVol_ = 0.7f;
    float sfxVol_ = 1.0f;
    float ambienceVol_ = 0.7f;
    // Sound tab (advanced) — persisted under "audio". Defaults are the user's own settings.json
    // (2026-09-26), rounded to 2 s.f. per the cloud/photometry rule: fades 0.27/0.32, root 41 Hz,
    // group gains (Ambience::groupNames() order) 0.93 / 1.0 / 1.0 / 1.6 / 1.2 / 2.0, then beams 1.2 (2026-12-02: the
    // Reflect beam pad + site hum moved out of "space" into their own group, at space's default so the mix is unchanged).
    float musicGapS = 30.0f;          // silence between tracks, for the ambience
    float ambFadeInScale = 0.27f;     // multiplies every layer's fade_in_s
    float ambFadeOutScale = 0.32f;    // ... and fade_out_s
    float musicAltFade = 1.0f;        // music bus multiplier from altitude (updateAmbience)
    float ambRootHz = 41.0f;          // the tonal root every pitched ambience voice is a multiple of
    float ambGroupGain[7] = {0.93f, 1.0f, 1.0f, 1.6f, 1.2f, 2.0f, 1.2f}; // Ambience::groupNames() order
    // ── Ambient sound (SatelliteSimAmbience.cpp, the layer table in Ambience.h) ─────────────────
    // The sim's side: the context drivers, computed each frame from the CAMERA (in follow mode the
    // camera, not the parked telescope — ambience is what the listener hears).
    Ambience *ambience_ = nullptr;
    // Thunder (thunderStep, 2026-10-10): every flash's channel is a SOUND SOURCE whose shell expands at 343 m/s
    // in sim time; each frame the pieces of channel the shell carries across the listener — where the listener
    // is NOW — are what is heard, streamed to the "thunder" layer's synth. So the roll follows the listener's
    // motion (flying toward a storm it comes sooner and compressed; outrunning the sound, it never comes) and
    // the time scale; paused, nothing arrives.
    struct ThunderSource
    {
        uint32_t id = 0;
        double t0 = 0.0;                 // sim time the return stroke sounded
        glm::dvec3 origin{0.0};          // ECEF, m
        float extentM = 0.0f, energy = 1.0f;
        std::vector<glm::vec4> pts;      // xyz a channel piece's midpoint from the origin (ECEF axes, m), w its power weight
        std::vector<glm::vec4> dirh;     // xyz its direction, w its half-length (m)
        bool heard = false;
        // The roll's playhead (2026-11-21, issue_20261121_163317): metres of path difference behind the channel's
        // nearest piece heard so far (< 0: not started). It follows the front, never back, at most 3x sound.
        double play = -1.0;
        float pw = 0.0f;                 // the arriving power per second, eased (15 ms up, 80 ms down)
        float lastKm = 0.0f, lastPan = 0.0f, lastDM = 0.0f; // what last arrived: its mean distance and pan; the centre's distance
        bool done = false;               // the whole roll was heard
        bool passed = false;             // the front was already past the listener when first met (a jump): silent
        bool struck = false;             // its strike (the snap, crackle and boom of a channel within 8 km) was sent
        bool seen = false;               // met by a step at least once
        bool before = false;             // on the last step the front had not reached the listener
        int kind = 0;
    };
    static constexpr int kThunderVoices = 8;      // == ThunderSynth::kVoices
    static constexpr size_t kThunderMaxSources = 96;
    std::vector<ThunderSource> thunderSources_;
    struct ThunderVoice { uint32_t id = 0; bool used = false; float level = 0.0f; double lastSoundT = 0.0; float km = 5.0f; } thunderVoice_[kThunderVoices];
    // Rockets (2026-11-21): their own layer (`rocket`, a thunder synth whose voices are rockets; driver `rocket`),
    // one voice a burning stage: heard from any height, never fighting the flashes for a voice.
    ThunderVoice rocketVoice_[kThunderVoices];
    float rocketHoldS_ = 0.0f, rocketLevelNow_ = 0.0f;
    void rocketStep(double nowS, const glm::dvec3 &eye, const glm::dvec3 &camR, float realDt);
    // Sound tab "Distant sounds arrive within 3 s" (audio.sound_quick, default on): thunder and rocket noise arrive
    // after distance / 343 m/s but never later than kSoundQuickS; off = the full delay (a flash 20 km off is heard a
    // minute later, if the listener is still there).
    bool ambSoundQuick = true;
    static constexpr double kSoundQuickS = 3.0;
    // Sound tab "Sounds arrive instantly" (audio.sound_instant, default on since 2026-11-24, issue_20261124_192804): the
    // speed of sound is ignored, every distance-delayed sound (thunder, the rockets' roar and thumps) starts with its
    // event, kSoundInstantS after it at any distance; a thunder roll keeps its length (the channel's path differences).
    // Not 0: the thunder / rocket layers open (0.1 s fade-in) as a front is about to arrive, so a strike's snap is not
    // swallowed by the fade, and the roar's retarded-time search needs a sign change. Off: the delay above.
    bool ambSoundInstant = true;
    static constexpr double kSoundInstantS = 0.15;
    // The longest a sound waits for its trip through the air: kSoundInstantS, kSoundQuickS, or unbounded.
    double soundDelayCapS() const { return ambSoundInstant ? kSoundInstantS : ambSoundQuick ? kSoundQuickS : 1e18; }
    double thunderPrevS_ = 0.0, thunderRealT_ = 0.0;
    glm::dvec3 thunderPrevEye_{0.0};
    bool thunderPrevValid_ = false;
    float thunderHoldS_ = 0.0f;                   // the `thunder` driver: arriving or sounding within the last seconds
    float thunderLevelNow_ = 0.0f;                // the loudest voice's level this frame (harness `lightning`)
    uint32_t thunderRolls_ = 0;                   // flashes heard so far (harness `lightning`)
    uint32_t thunderStrikes_ = 0;                 // strikes sent (a channel within 8 km: the snap, crackle and boom)
    void updateThunder(float dt);
    void thunderStep(double nowS, const glm::dvec3 &eye, float realDt);
    void thunderRecordTick(float dt);             // harness `audio record`: the render's own clock carries the sound
    double thunderRecordS_ = 0.0;
    bool thunderRecording_ = false;
    // Instrumentation (2026-11-21, issue_20261121_163317; harness `lightning thunder log|sim|state`): with the log on,
    // every source made is kept (thunderRec_) and gets a row of what became of it (thunderStats_: what arrived at the
    // listener against what was sent to the synth). `sim` runs the kept sources again through thunderStep on a virtual
    // clock (any frame time, a moving listener, a hold) into a private synth, so the same flashes are compared.
    struct ThunderStat
    {
        uint32_t id = 0;
        int kind = 0;
        double t0 = 0.0, addS = 0.0;                     // the return stroke; when the source was made (sim s)
        float d0Km = 0.0f, extentKm = 0.0f, dFirstKm = 0.0f;
        uint32_t pieces = 0;
        double firstS = -1.0, lastS = -1.0;              // sim time of the first / last step something arrived
        uint32_t fArrive = 0, fPushed = 0, fMerged = 0, fNoVoice = 0, fNoSynth = 0, fQueueFull = 0, fMuted = 0;
        double eArrive = 0.0, ePushed = 0.0;             // sum level^2 x real dt: arriving / sent (x the layer's gain^2)
        float peak = 0.0f;
        uint8_t end = 0;                                 // 0 live, 1 expired, 2 evicted by the cap unheard, 3 evicted after
    };
    bool thunderLogOn_ = false;
    std::vector<ThunderStat> thunderStats_;
    std::vector<ThunderSource> thunderRec_;
    std::vector<double> thunderRecAddS_;
    std::vector<int> thunderRecKind_;
    double thunderLogStartS_ = 0.0;
    glm::dvec3 thunderLogEye_{0.0};
    uint32_t thunderSteals_ = 0;                  // a sounding flash's voice taken by another (log on)
    class AmbientSynth *thunderSink_ = nullptr;   // `sim`: the synth the events go to instead of the layer's
    bool thunderSimulating_ = false;
    float thunderSimGain_ = 1.0f;                 // `sim`: the layer's gain as emulated
    ThunderStat *thunderStat(uint32_t id);
    void thunderInsertSource(ThunderSource &&s, int kind);
    nlohmann::json thunderStatsJson() const;
    harness::Status harnessThunder(harness::Active &a);
    struct AmbienceDrivers
    {
        int altM = -1, aglM = -1, groundM = -1, latDeg = -1, lonDeg = -1, sunElDeg = -1, oceanNear = -1, oceanWide = -1,
            urban = -1, beam = -1, aurora = -1, wind = -1, cloud = -1, timeScale = -1, following = -1, intro = -1, veg = -1,
            forest = -1, desert = -1, ice = -1, speed = -1, eas = -1, glareN = -1, glareSum = -1, beamSite = -1, musicGap = -1, rain = -1,
            thunder = -1, rocketMag = -1, stageMag = -1, fireballMag = -1, dustMag = -1, gust = -1, surfaceWind = -1,
            rainDriven = -1, tornado = -1, impact = -1, rocket = -1, beamNear = -1,
            shoreM = -1, variety = -1, blackout = -1, sunLimb = -1, debrisCount = -1;
        int biome[7] = {-1, -1, -1, -1, -1, -1, -1}; // grass savanna shrub boreal temperate tropical tundra
    } ambD_;
    // (2026-12-19) The shoreline the eye sees, for the ear: metres inland of the sea's edge (< 0 = at sea) from the
    // water map's distance field, the launch coasts' patches and the coves (terrain_detail.glsl tdShoreOffset). Read
    // when the camera has moved 15 m, at most 10 times a second.
    double shoreInlandM(double latDeg, double lonDeg) const; // (SatelliteSimLaunches.cpp, with the file readers)
    glm::dvec3 ambShoreAt_{0.0};
    double ambShoreWall_ = -1.0;
    float ambShoreM_ = 19500.0f;
    // The share of roster satellites [i0, i1) there at t that still WORK (Kessler's dead / destroyed do not), from 512
    // of them, a range at most twice a second.
    float ambWorkingShare(uint32_t i0, uint32_t i1, double t);
    struct AmbShare
    {
        double wall = -1.0;
        int32_t sec = 0;
        float share = 1.0f;
    };
    std::unordered_map<uint64_t, AmbShare> ambShares_;
    // Wreckage near the camera (driver debris_count): pieces >= 1 m and dead satellites within kAmbDebrisHearM,
    // estimated from a fixed sample of the pool and the roster, a slice a frame.
    static constexpr double kAmbDebrisHearM = 300000.0;
    void ambDebrisTick(double t, double camR, double camLat, float dt);
    uint32_t ambDebrisK_ = 0;
    double ambDebrisAcc_ = 0.0;
    float ambDebrisRaw_ = 0.0f, ambDebrisEased_ = 0.0f;
    // Collision sounds (2026-11-03, issue_20261030_180204; SatelliteSimAmbience.cpp impactStep): one hit on the "impact"
    // layer's synth per pair collision drawn up close (kCollVis) whose impact falls in the step's sim interval. The
    // parameters it was sent are kept for the harness (`kessler state` -> collision_sounds).
    struct ImpactSound
    {
        size_t ev = 0;
        double te = 0.0, distKm = 0.0, energyJ = 0.0, massKg = 0.0;
        float gain = 0.0f, bass = 0.0f, cutoffHz = 0.0f, reverb = 0.0f, attackS = 0.0f, decayS = 0.0f, pan = 0.0f,
              thumpHz = 0.0f, crack = 0.0f;
        bool ground = false, sent = false;
    };
    std::vector<ImpactSound> impactSounds_; // the latest (at most 8)
    float impactHoldS_ = 0.0f;              // the `impact` driver: a collision about to happen near the eye, or just done
    void impactStep(double nowP, double now, float realDt, const glm::dvec3 &eyeEcef, const glm::dvec3 &camR, bool resync);
    bool impactParams(const KCollVis &c, const glm::dvec3 &eye, ImpactSound &s) const;
    // The hit's shape from its size (e01), bass, distance and where the listener is: shared by the collisions and the
    // launches' distant booms, so the two families sound alike.
    static void impactShape(double e01, double bass, double distM, bool ground, ImpactSound &s);
    // The upwell's other sources (2026-10-21, issue 20261021_002542 "Upwells": the stem should rise during launches,
    // near firing engines, by collision dust and re-entries). The code that DRAWS each source lists it here every frame
    // (ambUpwellSource: its direction from the eye in ENU, range, and apparent magnitude as seen from the camera, with
    // no daylight suppression); computeAmbienceContext weights each by being on screen (the glare's soft frame edge)
    // or near (a per-kind range), sums the fluxes per kind and publishes them as equivalent magnitudes:
    //   rocket_mag    burning engines (ascent, boostback, entry and landing burns; the flame's magnitude at 100 km)
    //   stage_mag     sunlit rocket stages and fairing halves coasting (the bodies' magnitudes, before the mesh fade)
    //   fireball_mag  re-entry fireballs (every glowing fragment) and the ship / capsule entry glows
    //   dust_mag      Kessler collision dust clouds (each tube piece's light, Earth-shadowed at its centre)
    // 30 = nothing. The table's "music_upwell" maps each to a gain. Consumed (cleared) by the ambience each frame.
    struct AmbUpSrc
    {
        glm::vec3 dir; // ENU unit vector from the eye
        float rangeM;  // to the source (dust: to the piece's near edge)
        float mag;     // apparent magnitude at the camera
        uint8_t kind;  // 0 rocket, 1 stage, 2 fireball, 3 dust
    };
    std::vector<AmbUpSrc> ambUpSrc_;
    void ambUpwellSource(uint8_t kind, const glm::dvec3 &relEnu, double rangeM, double mag)
    {
        if (ambUpSrc_.size() < 32768 && rangeM > 0.0 && mag < 25.0)
            ambUpSrc_.push_back({glm::vec3(relEnu / std::max(glm::length(relEnu), 1e-9)), (float)rangeM, (float)mag, kind});
    }
    float ambUpFlux_[4] = {};    // eased weighted flux per kind (10^(-0.4 m) units)
    float ambUpFluxRaw_[4] = {}; // this frame's
    int ambUpCount_[4] = {};     // sources weighed in this frame
    glm::dvec3 ambPrevCamEcef{0.0}; // wind rush: the camera's last position (ECEF, m)
    bool ambPrevValid = false;
    float ambSpeedEased = 0.0f;     // m/s, eased over ~0.3 s
    float ambSpeedRaw[3] = {};      // the last three raw speeds (median-of-3: one-frame spikes out)
    float ambCloudEased = -1.0f;    // sky coverage over the listener, eased over ~1.5 s (-1 = unset)
    float ambRainEased = 0.0f;      // the rain rate at the eye (cloud_v2_march.comp -> terrainFrame.w), eased ~2 s
    // The glare pad (layer beam_glare, synth "pad"): the flares GLARING ON SCREEN, from the host copy
    // of the bright-flare list (glareReadBuf) — `glare_n` is how many (each counts in full once it is
    // 0.4 past the glare threshold, partially below, so the count never steps), `glare_sum` their
    // combined strength past the threshold (the glare sprite's own `s`). Eased: up in ~0.1 s (a flare
    // is fleeting), down in ~0.6 s. Raw values and the count of glaring sources are for the Beams
    // tab's readout.
    float ambGlareN = 0.0f, ambGlareSum = 0.0f;
    float ambGlareNRaw = 0.0f, ambGlareSumRaw = 0.0f;
    int ambGlareCount = 0;
    // The beam-site hum (layer beam_site_hum, synth "bass"): converged beams on sites near the
    // listener, accumulated in the beam readback loop (SatelliteSim.cpp), eased ~1.5 s here.
    float ambBeamSiteRaw = 0.0f;
    float ambBeamSite = -1.0f; // -1 = unset
    // In a lit beam site (2026-11-24, issue_20261124_190033): converged beams whose site is within 5 km of the eye
    // (none past 12 km), summed in the same loop, eased ~1.5 s. One of the music upwell's sources (`beam_near`).
    float ambBeamNearRaw = 0.0f;
    float ambBeamNear = -1.0f; // -1 = unset
    // Music vs the beam sound (2026-09-27, the user's rule): while a track plays, glare raises the
    // track's UPWELL stem (ambUpwellGain -> AudioSystem::setUpwellGain, mapped by ambience.json's
    // "music_upwell"); the beam pad and site hum speak only between tracks, under `music_gap` — a
    // triangle over the silent gap (0 at its start, 1 halfway, 0 at its end), 1 when no music is
    // audible (off, paused, muted, faded out in high orbit), slewed so a pause never steps it.
    float ambMusicGap = -1.0f;  // -1 = unset
    float ambIntroFade = -1.0f; // ambience bus multiplier: 0.5 during the intro (Gravity Wave leads); -1 = unset
    float ambUpwellGain = 0.0f;

    // ── Tonality: the ambience's key follows the soundtrack (MusicAnalysis.h) ─────────────────────
    // Every {"root": k} voice and the pad's masks come from here. With ambRootFollowMusic on, the root
    // is the playing track's tonic (at its live tuning-curve pitch), and it glides to the next track's
    // tonic through the silent gap between them; off (or before the analysis is ready) it is the
    // Sound tab's ambRootHz with the table's fallback scale.
    music::Library *musicLib_ = nullptr;
    std::vector<std::string> musicTracks_; // the playlist, as handed to AudioSystem (and the library)
    bool ambRootFollowMusic = true;        // Sound tab (advanced), persisted
    struct TonalState
    {
        double rootLog2 = -1.0;  // log2(Hz) as played; < 0 = unset
        double targetLog2 = 0.0; // where it is gliding to
        int octave = 0;          // octave shift applied to the current source (chosen when it changes)
        std::string sourceKey;   // what the target is derived from ("t:1", "g:1>2", "manual")
        uint16_t scale = 0x5AD, chord = 0x81; // relative to the root
        std::string source, key, chordName, scaleText;
        float tuningCents = 0.0f;
    } tonal_;
    void startMusicAnalysis();
    void updateTonality(float dt);
    nlohmann::json tonalityJson() const;
    std::string tonalityLine() const; // Sound tab readout
    std::vector<std::vector<int>> ambGroupConsts_; // per shell group: constellation indices it matches
    void initAmbience();
    void prepareUI(UIRenderer &ui) override; // (2026-10-21) the icon atlas, at load
    void loadUiIcons(UIRenderer &ui);
    void updateAmbience(float dt);
    void computeAmbienceContext(float dt);
    bool oceanAt(double latRad, double lonRad) const;
    // Whether the DEM has any land (oceanMaskCpu: a texel above the sea baseline) within radiusM of a point (2026-10-23:
    // the terrain Sun-horizon map is not baked over open ocean). A box in lat / lon around the circle, word-wise.
    bool landWithin(double latRad, double lonRad, double radiusM) const;
    // Whether earthElevCpu (18 km/px, nearest-sampled: a peak narrower than a texel can be missed) has terrain of minM
    // or more in the terrain Sun-horizon map's reach: +-acrossM across the Sun (axis ga), from backM away from the Sun
    // to aheadM toward it (axis s), about the eye's ground point up (all ECEF unit vectors).
    bool terrainInSunBox(const glm::dvec3 &up, const glm::dvec3 &s, const glm::dvec3 &ga, double acrossM, double backM,
                         double aheadM, float minM) const;
    glm::dvec3 tshLandCheckSun_{0.0};
    glm::dvec3 tshPrevUp_{0.0};
    bool tshLandNear_ = true;                 // landWithin around the eye, re-checked past ~25 km of motion
    glm::dvec3 tshLandCheckUp_{0.0};
    float oceanFraction(double latRad, double lonRad, double radiusM, int rings) const;
    std::string ambienceNowPlaying() const; // Sound tab readout
    // ── Photometry tuning (synced to SatFlarePC each frame) ───────────────────
    // Defaults below are the user-tuned values baked in from settings.json rather than placeholder
    // guesses — re-synced 2026-08-10 (extinctionCoeff, lightPollutionGain, and the Milky Way
    // pollution-response block moved noticeably; the rest were already current), then rounded to
    // 2 significant figures 2026-08-15 (see the cloud block's note below — same pass, same rule).
    float brightnessScale = 1.01f;
    float daySuppression = 570.0f;
    float mirrorBoost = 1000.0f;
    float visThresh = 0.0001f;
    float highlightFlare = 0.01f;
    float moonSuppression = 16.0f;    // sky background suppression from moonlight (mirrors daySuppression, (was 6.6, 2026-11-10 bake)
                                     // user-tuned value — moon is ~14 magnitudes dimmer than the sun)
    float extinctionCoeff = 0.18f;  // sea-level ZENITH extinction, magnitudes (atmosphere.glsl);
                                     // ~0.2-0.3 is typical clear-sky V band. One line-of-sight
                                     // formula for satellites, stars, planets and the Milky Way.
    // Shared point-source model (point_style.glsl, GpuPointStyle): one magnitude → appearance
    // mapping for satellites, stars and planets, so equal magnitudes look equal. Defaults
    // approximate the stars' previous look at magnitudes 0 and 6.
    float pointRefMag = 1.5f;        // "Point peak mag": magnitude whose core peaks at 1
    float pointGamma = 0.8f;         // "Point contrast": drawn flux ∝ flux^gamma (1 = linear)
    float pointLimitMag = 8.0f;      // "Point limit mag": faintest drawn
    float pointSigmaPx = 0.4f;      // "Point size (px)": base PSF sigma (was 0.45, 2026-11-10 bake)
    float pointSigmaMaxPx = 6.0f;    // "Point max size (px)": PSF growth cap
    // THE PIXEL SCALE (web/MOBILE.md "Points on a phone"): how many of this screen's pixels cover one of a desktop
    // monitor's as the eye sees them. Every size given in pixels for the look of a point of light (point, bloom, glare,
    // orbit lines, the sizes at which a point becomes a model or a planet's disc) is in the monitor's pixels and is
    // multiplied by it where it is drawn, so a magnitude keeps its angular size and its light. 1 with phone mode off.
    float pointScreenScale = 0.0f;   // photometry.point_screen_scale, "Point scale (0 = by screen)"
    float pxScaleNow_ = 1.0f;        // pxScale(), once a frame (refreshPxScale)
    float pxScale() const { return pxScaleNow_; }
    void refreshPxScale(VulkanContext &ctx); // ... and the bloom's and glare's targets when it changes
    VkExtent2D glareExtent{};                // glareAccumImg: the swapchain / pxScale
    void recreateFlareTargets(VulkanContext &ctx);
    // Zoom optics (Phase 4): zooming is magnification M = tan(35°)/tan(fov/2) (1 at the default 70°
    // FOV and wider), and the view is modelled as an instrument whose aperture grows with it at the
    // eye's 7 mm exit pupil — D = min(7 mm · M, zoomApertureMaxMm) — like binoculars/telescopes.
    // A point source collects D² more light, so it draws 5·log10(D / 7 mm) magnitudes brighter; the
    // sky background's surface brightness does not change (fixed exit pupil), so zoomed-in points
    // stand out against a daytime or light-polluted sky as they do through a real telescope. Applied
    // by shifting the point model's reference and limit magnitudes (pointEff*), so every consumer —
    // satellites, stars, planets, GPU and CPU — gets it with no shader change. Magnitude READOUTS
    // stay physical (naked-eye). 7 mm = off. Resolved meshes (Phase 4c) must use the same D: their
    // per-pixel brightness stays constant while D grows with M and dims once D is capped.
    float zoomApertureMaxMm = 200.0f; // "Zoom aperture max (mm)" — 7 = zoom does not gather light
    static constexpr float kEyePupilMm = 7.0f;
    float zoomMagnification() const
    {
        return std::max(1.0f, tanf(glm::radians(35.0f)) / tanf(glm::radians(camera.fovYDeg) * 0.5f));
    }
    float opticsGainMag() const
    {
        float d = std::min(kEyePupilMm * zoomMagnification(), std::max(zoomApertureMaxMm, kEyePupilMm));
        return 5.0f * log10f(d / kEyePupilMm);
    }
    float pointEffRefMag() const { return pointRefMag + opticsGainMag() + exposureGainMag() - satAdaptMag; }
    float pointEffLimitMag() const { return pointLimitMag + opticsGainMag() + exposureGainMag() - satAdaptMag; }
    // ── Satellite display (2026-10-07) ──────────────────────────────────────────────────────────
    // sat_flare.comp writes a DISPLAYED effectFlare (point_style.glsl): x 10^(0.4 satDisplayGainMag()) — the
    // exposure and the adaptation below, which the points' reference magnitude also carries — and, for a satellite
    // whose model resolves, faded into the model's own surface brightness (satResolvedStrength).
    float satResolvedStrength = 1.0f; // "Resolved satellites look like their model" (photometry.sat_resolved)
    // Adaptation: bright RESOLVED satellites in view (the meshes' light in the sky exposure's units, as a share of
    // the frame) raise the points' limiting magnitude, as an eye or camera adapts to a sunlit object: a StarMind
    // cluster 500 m away hides the mag-5 satellites behind it. "Satellite adaptation" (photometry.sat_adaptation).
    float satAdaptationStrength = 1.0f;
    float satAdaptMag = 0.0f;        // eased (magnitudes the points lose)
    float satAdaptLum = 0.0f;        // last frame's resolved-satellite light / its adaptation field (20 deg cone)
    float satAdaptFrameLum = 0.0f;   // the same light / the whole frame (harness: the rule before 2026-12-10)
    float satAdaptFrameMag = 0.0f;   // above the air: the frame's own displayed luminance's share (harness)
    float formationMergeStrength = 1.0f; // "Merge unresolved formations" (photometry.formation_merge)
    // The naked-eye gate's cluster rule (sat_orbit.comp gateF, 2026-12-12, issue_20261212_223232): a formation reads as
    // ONE point to the eye while it spans its summation diameter (Ricco's area), as separate points past 3x that. The
    // diameter follows the adaptation: 3' where the cones set the limit (the darkest direction brighter than 17.3
    // mag/arcsec^2: twilight, a city, the Moon; the fovea's few arcmin), 8' under a dark sky (the rods pool wider;
    // 8' = 2 px at the reference view, fov 70 at 1080 px, where the screen rule it replaces had it), linear in the
    // sky's magnitude between 17.3 and 19.3. updateStars sets it; through a zoom the cluster is M x wider.
    float formationGateArcmin = 8.0f;
    float formationGateRad() const { return glm::radians(formationGateArcmin / 60.0f) / zoomMagnification(); }
    float satDisplayGainMag() const { return exposureGainMag() - satAdaptMag; }
    // sat_orbit.comp's formation merge for one member (the GPU-parity check): flux factor.
    double formationMergeFactor(const SatOrbit &o, int satIdx, double rangeM) const;
    // A formation member's whole cluster, above the air (CPU photometry of every member, summed): +inf when dark
    // or not in a formation; count = its members.
    double formationMagnitude(int satIdx, const SatPhotInputs &in, double tJ2000, int &count) const;
    // CPU mirror of point_style.glsl's pointPsf(): x = peak, y = sigma (px).
    glm::vec2 pointPsf(float mag) const
    {
        const float k = 1.3287712f; // 0.4 * log2(10)
        const float refMag = pointEffRefMag(), limitMag = pointEffLimitMag();
        float d = exp2f(-k * pointGamma * (mag - refMag));
        float dl = exp2f(-k * pointGamma * (limitMag - refMag));
        d = std::max(d - dl, 0.0f);
        const float s0 = pointSigmaPx * pxScaleNow_;
        if (d <= 1.0f)
            return {d, s0};
        float s = std::min(s0 * sqrtf(d), pointSigmaMaxPx * pxScaleNow_);
        return {std::min(d * s0 * s0 / (s * s), 1.0f), s}; // point_style.glsl: stops at white
    }
    static float pointSpriteSizePx(float sigma) { return 2.0f * (3.0f * sigma + 1.0f); }
    void uploadPointStyle(); // → pointStyleBuf (every frame, and once at creation)
    // Ground-directed flare mitigation attitude control for space datacenters (AttitudeMode::
    // SunTrackingTilted). A single global operator-policy knob rather than a per-satellite-type
    // JSON constant — real operators would tune one mitigation posture across a fleet, and it
    // needs to be live-tunable to compare against the unmitigated (0°) baseline. Pitches the
    // sun-tracking normal away from nadir toward zenith by this many degrees; power output drops
    // by cos(tiltDeg) (Lambert's cosine law — see the enum comment and sat_orbit.comp's
    // computeNormal()), read back for the selection-panel "Power output" line in
    // formatSelectedSatInfo(). 0° = no mitigation, bit-identical to plain SunTracking.
    float flareMitigationTiltDeg = 0.0f;
    // Brightness-mitigated constellation variants (photometry.brightness_mitigation, 2026-11-30; Settings >
    // Constellations, a row under each group that has one): every entry with a "type_mitigated" flies that type
    // instead (ConstellationConfig::typeIdxMitigated; Starmind's coated satellites with their per-orbit attitude).
    // Applied at the top of recordCompute (applyConstMitigation: a roster rebuild when it changes). Off = the filed
    // design as published, which states no mitigation. On by default since the 2026-12-22 bake of the user's settings.
    bool constMitigation = true;
    bool constMitigationApplied = false;
    // photometry.starmind_bus_pitch_deg (2026-12-13, Settings > Photometry & Mitigation Lab):
    // independent live attitude profiles for mitigated Starmind SSO X-ring vs 30 deg shells.
    // Applied directly into satTypeBuf (applyStarmindBusPitch): zero roster rebuild, Kessler untouched.
    float starmindBusPitchDeg = 12.0f;       // SSO X-ring bus pitch (0..40 deg)
    float starmindBusPitch30Deg = 12.0f;     // 30 deg shells bus pitch (0..40 deg)
    float starmindArrayTiltSsoDeg = 15.0f;   // SSO X-ring array tilt (0..40 deg; model default 15 deg)
    float starmindArrayTilt30Deg = 15.0f;    // 30 deg shells array tilt (0..15 deg; capped at 15 deg)
    // ── Dark-sky exposure gate (Milky Way / zodiacal / aurora) ────────────────
    // The city half of the sky background is the skyglow model since 2026-10-28 (skyglowGain, updateLightPollutionDome,
    // shaders/include/darksky.glsl): mwPollutionThresholdLo/Hi and darkSkyCityMag (a log ramp of the night map from
    // 1e-6 toward an artistic 13 mag/arcsec^2) are gone, with their settings keys.
    // Twilight half of the same gate — the sun's own contribution to sky brightness. See
    // darkSkyTwilightMag() in shaders/include/darksky.glsl for the model and why the old
    // nightFactorEff ramp alone was not enough (it stops suppressing anything with the sun only
    // 11.5 deg down, and is the same in every direction).
    // 2026-12-12: fitted to the rendered twilight, itself checked against measured twilight (sky-bodies.md "Twilight").
    float darkSkyTwilightMag0 = 7.1f;    // the zenith's brightness with the sun ON the horizon (mag/arcsec^2)
    float darkSkyTwilightEndDeg = 24.0f; // the span of darksky.glsl's 9-knot table (a knot every 3 deg); the zenith
                                         // reaches the 26.0 floor at 18 deg, the directional terms fade over 18..24
    float darkSkyTwilightAniso = 1.1f;   // magnitudes the antisolar sky is darker than the solar side
    // Temporal easing, now applied to the DOME (the gate's input) rather than to a final
    // visibility scalar — so the hysteresis still smooths a flight over a city boundary without
    // flattening the per-direction/per-sample structure the gate exists to produce.
    float mwFadeInTimeS = 2.1f;             // seconds to fade back IN once local pollution drops (bright
                                            // area -> dark, or ascending into space)
    float mwFadeOutTimeS = 0.26f;            // seconds to fade back OUT once local pollution rises
    float sunlitBgVisibility = 0.15f;       // Stars/Milky Way visibility fraction in space when the sun is
                                            // off-screen but the observer is still in direct sunlight — 0 =
                                            // fully hidden (like being fully day-suppressed), 1 = as visible as
                                            // true night. Sun-on-screen always forces 0 regardless of this
                                            // slider. See recordCompute()'s sky-glare gate and updateStars().
    // ── Reflect-Orbital ground beams (C12) ────────────────────────────────────
    // groundIrradiance * beamGain is NOT the same quantity as mirrorBoost/mirrorPeak (that's the
    // view-dependent specular term the OBSERVER sees the mirror glint by; this is the physical
    // irradiance the mirror delivers to its ground target, independent of view angle — see
    // sat_orbit.comp's beam-writer comment). Uploaded via SatOrbitPC.
    float beamGain = 0.009f; // (was 0.0088, 2026-11-25 bake)
    // C12 follow-up #34: beamFootprintRadM (a flat, tunable constant) removed — the ground
    // footprint is now physically derived in sat_orbit.comp from mirror area + range to target.
    float beamMaxRangeM = 1100000.0f; // C12 follow-up #6 — render-time "is the observer close
                                        // enough to this site" cutoff (site-referenced beams have
                                        // no observer-side write gate any more, see sat_orbit.comp)
    // C12 follow-up #17: simple atmospheric-scattering beam sky glow (replaces the removed real
    // cloud-density march from follow-ups #14-#16, reverted per user request — no cloud lighting
    // yet). Own gain, separate from beamGain (that's the physical ground-irradiance term feeding
    // the ground spot; this purely scales the visual glow's brightness) — dim default, tunable.
    float beamSkyGlowGain = 0.0034f; // (was 0.0055, 2026-11-25 bake)
    // 2026-08-06 reversibility rework: replaced the old rate-limited mirror slew (deg/sec,
    // integrated frame-by-frame — inherently history-dependent, so it could not be made
    // reversible) with a fixed-width sim-time window a satellite commits to one target for. See
    // sat_orbit.comp's TargetedReflector block and CLAUDE.md for the full design. Same settings
    // slider slot (Settings → Beams), retitled "Target lock window (s)".
    float reflectorLockWindowS = 60.0f; // (2026-12-06 audit: tighter acquisition/release at 0.75 deg/s; was 90.0) (was 45, 2026-12-22 bake)
    // 2026-08-06 same-day follow-up: real angular-rate cap for the rate-limited ease that smooths
    // a TargetedReflector mirror's orientation across a target change — see sat_orbit.comp's
    // TargetedReflector block (nearFallbackIdeal/startAim/destAtStart) for how the ease duration
    // is derived from this and the actual angle to cover. The window-crossfade-only version
    // shipped earlier the same day only covered one of several transition cases and wasn't tied to
    // real angular distance, which read as satellites snapping to target.
    float mirrorMaxRateDegPerSec = 0.25f; // (2026-12-06 audit: physical reaction-wheel rate; was 0.001) (was 0.75, 2026-12-22 bake)
    // S1 follow-up (RELEASE_v1_1_PLAN.md): minimum acceptable local elevation angle of the
    // satellite as seen FROM a candidate ground target, in degrees. Below this, a target is
    // rejected outright by sat_orbit.comp's TargetedReflector selection (grazing beams suffer
    // heavy atmospheric extinction and aren't worth taking even as a last resort) rather than
    // being deprioritized — see that shader's own comment for the full rationale, including why
    // this replaced a pure "nearest target" rule. Sent as sin(radians(this)) via
    // SatOrbitPC::minBeamElevSin (recordCompute fills it; the sin conversion happens there, not
    // per-candidate in the shader). This is now the ONLY floor — the 2026-08-06 reversibility
    // rework removed the separate release floor/hysteresis margin along with the persisted lock it
    // existed to protect (temporal stability now comes from reflectorLockWindowS instead).
    float reflectorMinElevDeg = 20.0f; // (2026-12-06 audit: ~5-6 min passes at 600-625 km; was 10.0)
    // (beamExtinctionMult lived here — user-tunable extra extinction for the deleted analytic
    // beam sky tube. Removed in C12 follow-up #44 along with the tube itself: the replacement
    // per-sample beam-cloud term is a real volumetric contribution composited through the cloud
    // march's own transmittance, with no separate closed-form extinction exponent to tune.)
    // C12 follow-up #30: gain for the near-field directional sky-glow bleed — the replacement for
    // the tube glow's near-field behavior (which has structural artifacts up close: "cut in half,"
    // a "hard shell," darkening in the middle — a single-point analytic approximation was never
    // designed for a camera near/inside the volume). The tube fades out approaching a beam
    // (crossfade in the shader) while this purely angular (no segment geometry) glow term fades
    // in — own gain per [[feedback_shared_gain_sliders]], not a reuse of beamSkyGlowGain.
    float beamGlowBleedGain = 0.001f; // (was 0.00048, 2026-11-25 bake)
    // C12 follow-up #40: radius (meters) of the crossfade blend zone around a beam's own 3D line —
    // was a hardcoded kNearFieldCrossoverM constant in cloud_march.comp, now user-tunable.
    // Per-pixel cloud shadow fade distance. Was 80 km (matching the deleted 128x128 grid's
    // half-extent, so anything the grid shadowed still was). Measured 2026-08-06: pushing this to
    // the slider ceiling costs nothing, because the shadow march is per-terrain-pixel and gated on
    // `tScene < kNoSurfaceT` — raising the range does not add samples, it only stops the fade from
    // killing shadows the march already computed. So it now defaults maxed, and it is deliberately
    // NOT in applyGraphicsPreset's table; Planetarium still removes the whole pass via bit 256.
    float cloudShadowRangeM = 300000.0f;
    float beamNearFieldFadeM = 1000.0f;
    // 2026-08-09: exposed per explicit user request ("How can we control the thresholding on what
    // gets considered a group?"). Beams converged on the same real target must not all blend into
    // one cloud light when they arrive from very different parts of the sky — satellites on
    // different orbital passes genuinely illuminate that cloud from different directions, and with
    // hgG~0.99 averaging them together doesn't read as "slightly off", it reads as light arriving
    // from the wrong place entirely (in-app test #8, BEAM_CLOUD_PLAN.md).
    //
    // 2026-08-12 — SEMANTICS CHANGED, same slider, same settings key, same direction of effect.
    // Was: the maximum angle between a candidate beam and a cluster's RUNNING-AVERAGE direction for
    // the two to merge. That test depended on which beams had already joined, which is precisely
    // what made the partition order-dependent and discontinuous. Now: the angular SIZE of a fixed
    // direction bucket in the target site's own local frame. A beam's bucket is a pure function of
    // its own direction, so a cluster can no longer repartition when a member leaves. Lower =
    // finer buckets (more, more coherent clusters); higher = coarser (fewer, cheaper, more
    // blending). Stored in degrees for the UI; converted to bucket counts once per frame.
    float beamClusterDirThresholdDeg = 15.0f;
    // 2026-08-12: cross-frame fade for the cloud-light list. Now that every light has a stable
    // integer identity (see TrackedBeamLight), a light that appears, disappears or changes strength
    // can be eased instead of snapping. Deliberately asymmetric fast-in/slow-out, the same
    // convention mwFadeInTimeS/mwFadeOutTimeS and skyGlareEased already use here: a beam becoming
    // relevant should register promptly, but one dropping out should linger rather than blink off.
    // A pure appearance-smoothing knob — it does not change which lights exist, only how quickly
    // their contribution ramps.
    float beamClusterFadeInS = 0.71f;
    float beamClusterFadeOutS = 1.4f;
    // Geometry (position/direction/block altitude/opacity) eases on its own, much shorter constant,
    // deliberately NOT user-exposed. It exists to absorb the small residual steps that survive
    // stable keying — a beam entering or leaving a bucket shifts that bucket's intensity-weighted
    // mean geometry slightly — without letting a light visibly lag genuinely fast beam motion. If
    // this ever needs tuning it should become a slider rather than being folded into the fade
    // times above, which answer a different question.
    static constexpr float kTrackedLightGeomEaseS = 0.12f;
    // C12 follow-up #41: 0-1, how close the observer is to ANY active beam's actual 3D line —
    // smoothstepped from lastNearestBeamDistM/beamNearFieldFadeM each frame in recordCompute().
    // Drives the non-directional sky-glow wash in sat_sky.frag, replacing #39/#40's directional
    // dome-based approach (which read as a narrow pillar and faded incorrectly with altitude).
    float beamProximityGlow = 0.0f;
    // ── Milky Way skybox basis (session 27) ────────────────────────────────────
    // ENU->galactic rotation, recomputed each frame in updatePositions() and uploaded to
    // CloudParams. Orientation confirmed by eye against the real star field — no runtime
    // tuning knobs needed (see updatePositions() for the fixed longitude-mirror correction).
    glm::vec3 mwRow0{1.0f, 0.0f, 0.0f};
    glm::vec3 mwRow1{0.0f, 1.0f, 0.0f};
    glm::vec3 mwRow2{0.0f, 0.0f, 1.0f};
    // ── Zodiacal light ecliptic pole (session follow-up) ────────────────────────
    // ENU-frame unit vector to the ecliptic north pole, recomputed each frame in
    // updatePositions() alongside the Milky Way basis above. Unlike mwRow0-2 this is not a full
    // lon/lat basis — zodiacal light is a pure analytic falloff (elongation from the sun +
    // ecliptic latitude asin(dot(dir, eclipticPoleENU))), not texture-sampled, so only the pole
    // direction is needed.
    glm::vec3 eclipticPoleENU{0.0f, 0.0f, 1.0f};
    // Cloud tunables (CPU-side; uploaded to cloudParamsBuf each frame)
    // Defaults below are the user-tuned values baked in from settings.json (most recently
    // 2026-08-10 — cloudDensity, cloudAmbientGain, airglowCoverageGain/PolarGain, and most of the
    // Reflect-Orbital beam gains/ranges moved; the rest of the block was already current) rather
    // than placeholder guesses. They are
    // a measured, self-consistent SET — the flat-2D scales calibrate against the volumetric path,
    // and the lighting gains against each other. Do not re-derive any one of them in isolation.
    //
    // 2026-08-15: every default here (and in the photometry/beam blocks above) is rounded to
    // 2 SIGNIFICANT FIGURES, deliberately. Baking a slider position straight out of settings.json
    // produces values like 0.838158 / 157.302979 / 151902.171875 whose extra digits are the
    // slider's pixel quantization, not tuning intent, and which make the block unreadable. Keep new
    // defaults to 2 s.f. as well; if a value genuinely needs more precision than that to behave
    // correctly, say so in a comment on that line rather than silently reintroducing noise digits.
    // Anything here that GraphicsPreset::High also lists must change in both places at once:
    // High's table row is documented as "the compiled-in class member defaults, verbatim."
    float cloudCoverage = 1.0f;
    float cloudDensity = 1.3f;
    float cloudBaseAltM = 6000.0f; // layer 0 shell altitude (low cloud / stratus)
    float cloudTopAltM = 15000.0f; // layer 1 shell altitude (high cirrus)
    float cloudDriftRate = 6.5e-06f; // the user's value again at the 2026-11-25 bake (3.7104073e-06 from the 2026-11-10 bake; 6.5e-06 before, the rate kCloudDriftPhaseDefault was derived at); exact, not 2 s.f.: a noise / map coordinate scale, rounding re-rolls every cloud
    // The map's drift phase = rate x (t - kCloudDriftEpochS) + this offset (session state, never
    // saved). The default puts the default rate's map exactly where rate x (t - J2000 - kGmstShiftS) did,
    // i.e. where it was before the Earth rotation gained its GMST term (an old time + kGmstShiftS shows the
    // same ground, Sun and clouds it used to).
    static constexpr double kCloudDriftEpochS = 1150891200.0;   // 2036-06-21 00:00 UTC, the start epoch
    static constexpr double kCloudDriftPhaseDefault = 3.6793436499; // fmod(float(6.5e-6) x (1150891200 - kGmstShiftS), 2pi)
    // 2026-10-03: the Earth rotation angle gained GMST at J2000 (280.46 deg). This shift, added to a time,
    // turns the Earth to where the old angle put it at that time; the start time moved by it.
    static constexpr double kGmstShiftS = 18901.0;
    double cloudDriftPhaseOffset = kCloudDriftPhaseDefault;
    double cloudDriftPhase() const;
    float cloudSunGain = 1.1f;       // near-horizon/sunset sun-gain endpoint — blended toward
                                     // cloudSunGainZenith by sun elevation (see cloud_march.comp)
    float cloudSunGainZenith = 1.0f; // sun-gain endpoint when the sun is near zenith (midday)
    float cloudAmbientGain = 1.0f;
    float cloudTwilightAmbientGain = 0.40f; // manual gain on sky-lit cloud during twilight (was piggybacking
                                            // on cloudAmbientGain, which also drives city-light
                                            // upwelling — see kNightSkyAmbientColor in cloud_march.comp)
    float cloudBaseVariance = 0.27f;        // noise-driven cloud base height undulation, hNorm units
                                            // (0 = old perfectly flat base) — see cloudMarchCS
    float cloudErosionEdge = 0.89f;         // cloudDensity() erosion strength at the silhouette edge
    float sunGainElevBand = 0.02f;          // ~1.1 deg elevation band — user-tuned 2026-08-04
    // Brought forward from the original hardcoded 0.15 so the sky term overlaps the tail of
    // direct sunlight instead of starting after it; 0.35 is ~20 deg of sun elevation.
    float twilightBandHi = 0.14f;
    float twilightBandLo = -0.25f; // user-tuned 2026-08-04
    // 1.0 rather than 0.0: a compromise starting point. Lower = more small-scale structure and
    // a closer match to the flat layer, at the cost of worse texture-cache behaviour (mip 0 of
    // the 8K map is ~33 MB and is sampled once per in-cloud march step).
    float coverageMipLod = 0.0f;
    // Measured against the volumetric at MIP 0: volumetric (coverage 1.00, sun gain 0.46)
    // matched flat (coverage 0.69, sun gain 1.84). Defaults encode those ratios so the shared
    // sliders now move both paths together instead of only ever suiting one of them.
    float flatCoverageScale = 0.18f;
    float flatSunGainScale = 1.5f; // (was 1.3, 2026-12-22 bake)
    // Clouds at 11 km have a ground-level horizon of ~374 km, so this band puts the transition
    // near the horizon when standing on the surface, and makes everything 2D from orbit.
    float cloudDistFadeStartM = 150000.0f;
    float cloudDistFadeEndM = 400000.0f;
    // S4 (RELEASE_v1_1_PLAN.md, session 31): terrain-relief march distance fade. Below the start
    // distance the march gets its full step budget; between start and end the budget fades out;
    // past the end it is skipped entirely and the ray falls back to the sea-level sphere (exactly
    // what the "terrain off" knockout produces). So a LOWER start is CHEAPER.
    // The start was 300000 (chosen so ground views, whose grazing rays cap at ~250 km reach, were
    // untouched) until the 2026-08-06 pass took it to 50000 for a long, gradual roll-off instead of
    // a late abrupt one — distant relief now dissolves into the sphere over 50-900 km rather than
    // holding full detail to 300 km and then dropping. NOTE this is now lower than Medium's and
    // Low's start distances in applyGraphicsPreset; see the comment on that table.
    float terrainDistFadeStartM = 50000.0f;
    float terrainDistFadeEndM = 900000.0f;
    // Procedural terrain detail (terrain_detail.glsl; Terrain tab; clouds.terrain_detail_* keys).
    float terrainDetailStrength = 1.0f;
    float terrainDetailAmpM = 160.0f;
    float terrainDetailGain = 0.5f;
    float terrainDetailErode = 0.7f;
    float terrainShadowStrength = 1.0f;
    float terrainMaterialStrength = 1.0f;
    float terrainErosionStrength = 0.6f; // erosion octaves (tdErosion): fraction of the detail amplitude
    float groundPatternRangeM = 800.0f;  // review 8: farm fields stop past this pixel footprint (m); was a fixed 400
    float terrainErosionSize = 1.0f;     // ... x their cell size (512/256 m); powers of two: 0.5, 1, 2, 4
    float terrainErosionBranch = 1.0f;   // how much each erosion octave follows the gullies before it
    float terrainSkyLight = 8.0f;        // x the terrain's sky ambient (zenith integral x 0.4) — terrain v2 P1
    float terrainTextureStrength = 1.0f; // close-up material textures (terrain v2 P3)
    float cityLightsStrength = 1.0f;     // procedural city street lights (.plans/CITIES_PLAN.md)
    float cityRoadsStrength = 2.0f;      // the major roads' share of them
    float citySpriteGain = 4.0f;         // city lights as satellite point sprites (0 = off)
    float citySpriteGround = 1.0f;      // the ground glitter's share kept where the sprites carry the light (was 0.98, 2026-12-22 bake)
    float cityTwinkleRate = 4.0f;        // glitter + sprite scintillation rate (1 = 0.5-1.2 rad/s)
    float citySpriteStartFootM = 8.3f;  // sprites begin where a pixel spans this much ground (m): far only (was 10, 2026-12-22 bake)
    // City light LOD (review 13, Night lights tab): the ground footprint (m per pixel) where each layer ends.
    float cityPostsFootM = 27.0f;        // lamp posts and their pools
    float cityGridFootM = 310.0f;        // the street grid (past it: the glitter alone) (was 400, 2026-12-22 bake)
    float cityRoadsFootM = 1600.0f;       // the real major roads (was 1300, 2026-12-22 bake)
    float cityLayoutFootM = 2000.0f;      // the street layout (past it: the far glitter only)
    float cityStreetShareNear = 0.32f;    // the streets' share of the light close up (was 0.081, 2026-12-22 bake)
    float cityStreetShareFar = 0.018f;    // ... and as they start to fade out (was 0.036, 2026-12-22 bake)
    // The city light sprites take over where a pixel spans citySpriteStartFootM of ground (the ground's
    // own footprint, stretched at grazing angles — where its glitter points smear into blobs); nearer
    // lights are the ground's glitter alone: up close a point sprite read as a floating lantern (user
    // review 2). The view's radians per pixel, and the nearest range that can qualify (the grazing
    // stretch is capped at 5x, as the ground's footprint).
    float cityPixAng(const VulkanContext &c) const
    {
        return glm::radians(camera.fovYDeg) / std::max(1.0f, (float)c.swapExtent.height);
    }
    float citySpriteMinRangeM(const VulkanContext &c) const
    {
        return glm::clamp(citySpriteStartFootM / std::max(5.0f * cityPixAng(c), 1e-6f), 500.0f, 400000.0f);
    }
    // The sprites' gain after the eye-altitude fade (off by 150 km: from orbit the ground's glitter).
    float citySpriteGainAt() const
    {
        return citySpriteGain * cityLightsStrength
             * (1.0f - glm::smoothstep(100000.0f, 150000.0f, (float)obsHeightOffset));
    }
    float terrainNightSkyLight = 0.19f;   // moonless night sky on the day albedo, fraction of the full Moon overhead (was 0.2, 2026-12-22 bake)
    int terrainDebugView = 0; // harness `debugview` only; not persisted
    // Cloud opacity scale (see GpuCloudParams::cloudOpacityScale) — multiplies the volumetric
    // cloud march's extinction-per-metre constant directly (and, since this same value also
    // scales layer 0's flat-2D-crossfade alphaMax ceiling in recordCompute(), the flat layer used
    // at higher observer altitude too), since raising `cloudDensity` alone cannot push a
    // saturated column past full opacity. 1.0 reproduces the original hardcoded extinction/alphaMax
    // exactly. This briefly defaulted to 7.0 (2026-08-02) to force opacity through moderately dense
    // cloud; the 2026-08-06 tuning pass took it back to ~1.0 and got the opacity from `density`/
    // erosion instead, which does not harden thin/wispy edges the way a raw extinction multiplier
    // does. The 2026-08-15 2-s.f. rounding pass took the residual 1.014 to exactly neutral — the
    // knob is still live if it's ever needed.
    float cloudOpacityScale = 0.46f;
    // (cityLightBlurLod, the city lights' blur under cloud, was removed 2026-10-06: from orbit it drew every
    // city under thin cloud as a ~1000-km grey blob. GpuCloudParams::cityLightBlurLod is unread, written 0.)
    // Atmospheric scattering strength gains (see GpuCloudParams::atmosRayleighGain/atmosMieGain
    // and common.glsl's BETA_R_BASE/BETA_M_BASE) — 1.0 reproduces the original hardcoded physical
    // constants exactly. Rayleigh gain controls how much red/orange the sky and horizon clouds
    // pick up at grazing angles/low sun elevation (preserves the R:G:B ratio, just deepens or
    // shallows the effect); Mie gain controls how much wavelength-neutral haze dilutes that color
    // back toward white/grey.
    // Domain-warp shear controls (see GpuCloudParams::cloudWarpStrength and cloud_params.glsl's
    // folding-threshold note). Were hardcoded kWarpStrength/kWarpFreq in cloud_march.comp.
    // Frequency defaulted to 6.0 until the warp was measured against the noise domains it feeds:
    // that put the detail lookup at a shear ratio of 0.8 and the per-column lookup at 4.8, i.e.
    // badly folded — the reported pinching/banding/"wavy chips". 3.0 halves the shear while
    // leaving displacement magnitude (the large-scale structure movement) untouched.
    float cloudWarpStrength = 32.0f;
    float cloudWarpFreq = 3.7f;
    // Erosion redesign (see GpuCloudParams and cloud_params.glsl). cloudSurfaceCarve = 0 and
    // cloudErosionBillow = 0 together reproduce the previous erosion exactly, so the two of them
    // bisect this change; cloudErosionFreq = 1.5 was the old hardcoded coordinate scale (the
    // 2026-08-06 pass took it to 0.5, i.e. coarser erosion lumps than the original constant).
    // 1.0 (fully subtractive) per in-app review — it also happened to mask the density-clamp
    // plateau documented in cloudDensity(), which is now fixed at its source.
    float cloudSurfaceCarve = 1.0f;
    float cloudErosionBillow = 1.0f;
    float cloudErosionBillowH = 0.45f;
    float cloudErosionFreq = 0.5f;
    // Directional-shading contrast. Previous hardcoded equivalents were 1.0 / 0.05 / 0.35 / 1.0.
    // These were first pushed hard toward contrast (clouds were shading near-uniform at sunset),
    // then pulled back by the 2026-08-06 pass once the erosion redesign and the terminator gate
    // were supplying that contrast structurally: shadowFloorT/grazeShadow/coneLenScale now sit
    // near or below the original constants and multiScatter roughly halved. See cloud_params.glsl.
    float cloudMultiScatter = 0.55f;
    float cloudShadowFloorT = 0.11f;
    float cloudGrazeShadow = 0.33f;
    float cloudConeLenScale = 0.79f;
    // Height-only shading was the "lasagna" cause; halved and now sun-elevation weighted, with a
    // density-driven occlusion term supplying the horizontal variation it never had.
    float cloudVertShadeGain = 0.53f;
    float cloudDensityAO = 0.50f;
    float cloudAOPower = 0.05f;
    // 1.0 = previous coupled behaviour. Raise after lowering `density` for the volumetric path.
    float flatDensityScale = 2.0f;
    // Flat 2D layer's own Rayleigh multiplier, stacked on atmosRayleighGain (see
    // GpuCloudParams::flatRayleighGain). 1.0 = the previous fully-coupled behaviour; raise or
    // lower it to close the hue/depth step across the 3D->2D crossfade.
    float flatRayleighGain = 0.18f;
    // Flat 2D layer's twilight sky ambient, stacked on cloudTwilightAmbientGain (see
    // GpuCloudParams::flatTwilightAmbientGain). The flat path had no ambient term at all before
    // this, so there is no prior behaviour to preserve — 1.0 starts it at the same strength the
    // volumetric shell gets, which is the matched-crossfade starting point; 0 disables it.
    float flatTwilightAmbientGain = 2.1f;
    // Orbital terminator gate (see GpuCloudParams::atmosTermStrength). Defaulted ON at the "mid"
    // setting measured during design — SZA 92 about 23x down, day side untouched — because the
    // whole point is to look at it. Drag strength to 0 for an exact A/B against the old look;
    // nothing else in the frame changes when you do.
    float atmosTermStrength = 1.0f;
    float atmosTermWidth = 0.071f;
    float atmosRayleighGain = 0.98f;
    float atmosMieGain = 1.0f;
    // C11 ground fog layer — real per-sample volumetric march in cloud_march.comp's fogMarchCS.
    // (Originally also reused beamCloudLighting() for beam godrays through fog; that reuse was
    // removed with the function itself 2026-08-09 — fog no longer carries a beam term.) Retuned
    // in-app 2026-08-06: a much taller (1.4 km) but far thinner (density ~0.07)
    // layer than the first-pass 300 m / 1.0 guess — the thin tall version reads as real haze the
    // camera can fly up through, where the thick shallow one read as a hard ground-hugging slab.
    // (v1's ground fog shell — fogTopAltM/Density/Coverage/SunGain — was retired 2026-09-29 for the v2
    // field's fog + dust, cv2Fog*/cv2Dust*; its GpuCloudParams fields are unread.)
    float cloudErosionCore = 1.0f;    // cloudDensity() erosion strength at the dense core
    float cloudHgG = 0.99f;
    float cloudCirrusWindDeg = 40.0f;  // C13: cirrus streak wind azimuth (degrees, converted to radians for the UBO)
    float cloudCirrusStretch = 2.4f;   // C13: cirrus noise anisotropic elongation factor (1 = no stretch)
    float airglowGain = 0.25f;         // C15: master airglow brightness multiplier (2026-12-22, the user's own level; 0.77 read as a green sky)
    float airglowGreenGain = 0.053f;   // C15: green (557.7nm) band gain
    float airglowRedGain = 0.005f;     // C15: red (630.0nm) band gain — diffuse/broad, keep subtle
    float airglowSodiumGain = 0.095f;  // C15: sodium (589.3nm) band gain — kept dim relative to green
    float airglowCoverageGain = 0.47f; // patchy-coverage strength for all 3 airglow bands, [0,1]
    float airglowPolarGain = 2.4f;     // red band only: extra boost toward the geomagnetic pole
    float zodiacalGain = 0.0023f;        // master brightness multiplier for the zodiacal light cone (was 0.01, 2026-12-22 bake)
    // Milky Way reflected in the ocean surface (sat_sky.frag's sky-reflection block). Small by
    // nature: it is multiplied by reflStr (Fresnel, capped at 0.5, times exp(-dist/40000)) AND by
    // featureReflFade (altitude + distance to the ocean point) on the way into surfColor, and the
    // panorama's own linear luminance peaks around 0.05 — so this exists to make a faint band
    // possible on calm near water rather than to be left at 1.0. 0 disables the reflection
    // entirely. Was 1.6 through 2026-09-07 — dropped after the reflected band read far too bright
    // against the real sky it mirrors.
    float oceanMwReflGain = 0.4f;
    // Satellite mirror-flare glints on the water (sat_sky.frag's OceanGlintBuf loop — the entries
    // sat_flare.comp appends, composited onto sea-level hits only). Added 2026-09-26: the ocean end
    // of a flare was the one part of the photometry with no control at all, so a mild satellite's
    // glint could only be turned down by dimming the satellite itself (point sprite, bloom, glare
    // and the reflection share brightnessScale/flareGlowGain). See the Ocean tab's "Ocean flare refl"
    // / "Flare refl floor", and tools/settings_defaults_diff.py to compare any settings.json against
    // the defaults below.
    //
    // THEY SHIPPED AT THE VALUES THEY REPLACED — 1.0 × the whole contribution and a 2.0 effectFlare
    // floor, the two constants hardcoded at the use site — so that the new sliders could not change
    // anybody's look on their own. Later the same day they were re-defaulted to the tuned pair out
    // of build-win-release/Release/settings.json, verbatim and float32-exact:
    // 0.02017543837428093 and 37.894737243652344 (= 0.020175438f / 37.894737f below — the literals
    // are written to the digits that round to those same floats). A slider drag produced the stored
    // digits, so the tail is pixel noise rather than intent: read them as "the glint term at ~2 % of
    // what it was" and "only entries at ~60 % of fIntens' range or brighter draw at all". The tuned
    // file carries both keys, so this changes nothing for it; a settings.json written by an older
    // build (neither key present) now gets this look instead of the old hardcoded one.
    float oceanGlintGain = 0.072f;  // multiplier on the whole glint term (0 = no flare glints on water) (was 0.020175438, 2026-11-10 bake)
    // "Sea glitter (Sun)" (2026-10-27, issue 20261027_001448 shot 1): x the Sun's glint on the waves (the smooth path and
    // its sparkles alike), clouds.ocean_sun_glitter, UBO surgeInfo.z. 1 = the physical microfacet lobe.
    float oceanSunGlitter = 3.0f;
    float oceanGlintMinFlux = 37.894737f; // min effectFlare of an entry that draws at all (the writer's
                                          // own floor, OCEAN_GLINT_THRESH, is 1.0)
    float zodiacalWidthDeg = 10.0f;    // ecliptic-latitude Gaussian sigma near the sun (degrees)
    float zodiacalOuterFadeDeg = 80.0f; // elongation at which the cone has fully faded (degrees)
    // Sun self-shadow cone (N_CONE) fades out beyond this distance. Was 22 km, when the cone
    // marched a fixed stride and distance directly bought samples. The cone now absorbs distance
    // into its stride (see cloud_march.comp's shadowFade comment), so this became a reach knob
    // rather than a cost knob and the 2026-08-06 pass effectively unbounded it — self-shadowing
    // now survives all the way out to the cloud shell's own horizon instead of dropping off a
    // cliff at 22 km and leaving distant cloud flat-lit.
    float cloudShadowMaxDistM = 6000000.0f;
    float cloudMaxRenderDistM = 800000.0f; // cloudMarch tExit distance cap — raised to ~400km
                                           // (session 28 follow-up #10): the low-cloud shell's own
                                           // geometric horizon distance at 11km altitude is
                                           // ~sqrt(2*R_EARTH*11000)≈374km; the prior 165km default
                                           // cut the march off well short of that, letting
                                           // aurora/Milky Way/stars show straight through clouds
                                           // near the horizon instead of them thinning out naturally
    // Perf follow-up (session 24): main atmosphere loop + ocean wave quality, all previously
    // hardcoded compile-time constants.
    // N_VIEW is now adaptive per-ray (round 2): a fixed sample count badly serves a loop whose
    // path length (tEnd) varies from ~100km (straight up) to 2000+km (grazing/horizon/orbit) —
    // see the adaptive-N_VIEW comment in sat_sky.frag for the full reasoning. viewSamplesMin is
    // the user-validated "looks convincing" floor for short ground-level rays (4 showed visible
    // artifacts in testing; 6 was clean — round 3); viewSamplesMax is the ceiling for long/grazing
    // rays. That ceiling was the prior universal fixed value (124) until the 2026-08-06 tuning
    // pass raised it to ~157 (rounded to 160 by the 2026-08-15 2-s.f. pass): the orbital
    // terminator gate (atmosTermStrength) puts real structure in the deep-twilight tail of the
    // integral, where 124 samples banded on long limb rays.
    float viewSamplesMin = 6.5f;
    float viewSamplesMax = 160.0f;
    float lightSamples = 2.4f;               // N_LIGHT: optDepth sun-side sub-march count
    float oceanSeaOctaves = 3.0f;            // seaMap() octave count (height-trace geometry)
    float oceanDetailOctaves = 5.0f;         // seaMapDetail() octave count (wave normal)
    float orbitGrade = 1.0f;
    // The Moon as a body (updatePositions): true topocentric position and size, eclipses.
    float moonSizeScale = 1.0f;             // "Moon size (x real)" (slot 220; the old disc was 3x). 1 = true size by default since 2026-10-27 (conjunctions, occultations, eclipses as they are); review 16 had 2.5
    float sunSizeScale = 1.0f;              // "Sun size (x real)" (slot 627, clouds.sun_size; 2026-11-18): the drawn disc is this x the true radius (UBO surgeInfo.w = sunAngRTrue x it). It was a fixed 0.007 rad, ~1.5x
    // The farthest the player's eye may climb above sea level (review 16: Q/E boost reached the Moon). Past GEO
    // and the full-disc views the high-orbit ambience is built for, a quarter of the way to the Moon.
    static constexpr float kMaxObsHeightM = 1.0e8f;
    double moonDistM = 3.844e8;
    float moonIllumFrac = 0.5f;             // the Moon's lit fraction (moonDirENU.w is its light vs full, review 16)
    float moonAngR = 0.004578f;
    float sunAngRTrue = 0.0046542f; // the Sun's true angular radius (rad) this frame, from its distance
    glm::vec3 moonCenterENUkm{0.0f};
    glm::vec3 moonPoleENU{0.0f, 0.0f, 1.0f};   // the Moon's body frame in the observer's ENU (IAU rotation model)
    glm::vec3 moonPrimeENU{1.0f, 0.0f, 0.0f};
    double moonLibLonDeg = 0.0, moonLibLatDeg = 0.0, moonPolePADeg = 0.0;   // the sub-Earth point (geocentric optical libration)
    float moonRelief = 1.0f;                // "Moon relief" (x the LOLA heights on the disc; slot 355)
    float moonShadows = 1.0f;               // "Moon shadows" (0/1: the heightfield's cast shadows; slot 356)
    float moonEclipseSolarObs = 1.0f;
    float moonEclipseSkyObs = 1.0f;   // the sky light's share at the observer in a solar eclipse (eclipse.glsl's blurred visibility)
    bool moonEclipseSolarPossible = false, moonEclipseLunarPossible = false;
    // A lunar eclipse's light (2026-11-24): the disc's eclipse shading integrated over the disc, RGB vs the uneclipsed
    // Moon (1 outside an eclipse). Its luminance scales moonDirENU.w; moonEclipseTint (its colour at luminance 1) tints the
    // night key (cloud.moonTint). moonLightUneclipsed: moonDirENU.w before the eclipse (harness state).
    glm::vec3 moonEclipseLight{1.0f};
    glm::vec3 moonEclipseTint{1.0f};
    float moonEclipseLum = 1.0f;     // what moonDirENU.w was multiplied by: max(the disc's luminance factor, the floor)
    float moonEclipseFloor = 0.04f;
    // The aurora's light from above (2026-11-25, auroraSkyLightCpu; cloud.auroraLight): "clouds.aurora_light" x the
    // per-line scales (luminance, x full Moon, per unit of the band's integrated weight). 557.7-nm O(1S) green sits
    // at peak human photopic sensitivity (~4x 630-nm O(1D) red) and illuminates snow/clouds/sky strongly in IBC III-IV
    // displays (2026-12-16, issues 20261216_181946 / 20261207_204202).
    float auroraLightGain = 1.0f;
    static constexpr float kAuroraLightGreen = 0.032f, kAuroraLightRed = 0.012f;
    glm::vec3 auroraLight{0.0f};
    glm::dvec2 auroraLightLines{0.0};  // "clouds.moon_eclipse_floor": the eclipsed Moon's light never below this x full (2026-11-25)
    float moonLightUneclipsed = 1.0f;
    glm::dvec3 moonGeoEciM(double t) const;
    double findEclipse(bool solar, double t0) const;                // orbit colour grade (Atmosphere tab, slot 219; the Artemis II photos)
    float auroraSheetGain = 1.7f;           // aurora sheets (Atmosphere tab, slots 215-218): strength, 0 = off
    float auroraSheetSpacingDeg = 0.35f;     // colatitude between sheets
    float auroraSheetCrisp = 0.61f;          // share of crisp (thin) sheets
    float auroraSheetFold = 1.2f;           // curls / spirals
    // Aurora storms (Atmosphere tab, slots 298-301, 2026-10-14; cloud_params.glsl auroraStorm).
    float auroraStormFeatures = 1.2f;       // tall red-topped curtains + magenta borders above Kp ~5
    float auroraBlueRayChance = 0.004f;     // rare giant rayed bands with sunlit blue tops (per ~220-km sheet stretch)
    float auroraArcSystems = 1.0f;          // sheets grouped into a few bright arc systems (0 = all alike; 0..1, was
                                            // 2 outside its 0-1 slider until 2026-10-21: the shader maps 1 to that look)
    float auroraStormRedGain = 0.96f;        // storm-time 630-nm red equatorward of the oval
    float oceanSeaStateGain = 1.0f;          // waves follow the weather (Ocean tab, slot 213; 0 = fixed sea)
    float oceanWhitecapGain = 1.0f;          // whitecap foam gain (Ocean tab, slot 214)
    float oceanWaveRangeKm = 45.0f;         // review 21: waves fade to flat from 0.6x this (was a fixed 3-8 km; slot 237) (was 100.0, 2026-11-25 bake)
    // Review 24 (Ocean tab, slots 248-250): the resolvable ripple where the octaves are filtered away (0 = the mirror),
    // and the wave field's 2D warp at 24 / 8 cells (octave-0 cells, ~18 m).
    float oceanFarRipple = 0.0f, oceanWarp = 2.8f, oceanWarpDetail = 1.7f; // (was oceanFarRipple 1.7, oceanWarp 3.5, oceanWarpDetail 1.2, 2026-11-25 bake)
    float oceanFarRippleSize = 1.5f;   // review 27 (slot 256): the far ripple's cell, in along-view pixel footprints
    float oceanStormTrails = 1.0f;     // 2026-10-04 (slot 260): "Storm sea trails", the sky TAA keeps a stormy sea's history
                                       // unclipped (crests smear like spray and chop); 0 = off, x the sea state's storm share
    float oceanWaveRangeFade = 0.27f;   // review 28 (slot 257): the share of the wave range the waves fade over (0.4 = from 0.6x) (was 0.4, 2026-11-25 bake)
    float oceanMotionFilter = 0.0f;          // 2026-10-22: the wave octaves at the pixel footprint while the eye moves (cp.oceanWaveFootK) (was 1.0, 2026-11-25 bake)
    float seaMotionK = 0.0f;                 // its eased share (SatelliteSim.cpp, the CloudParams fill)
    glm::dvec3 seaMotionPrevEye{0.0};
    bool seaMotionPrevValid = false;
    float oceanWaveSharpness = 0.1f;         // review 21: x the footprint the wave octaves are filtered at (1 = review 14; slot 243)
    float oceanReflSamples = 6.0f;           // ocean sky-reflection loop sample count (N_REFL)
    float moonGain = 0.013f;                // shared moonlight brightness: terrain direct term + cloud (was 0.0053, 2026-11-25 bake)
                                             // moonContrib (default matches the prior hardcoded cloud value)
    float stormStrength = 0.29f;             // C16: aurora fold chaos / coverage fill [0,1]; DERIVED each frame
                                             // from the activity index (Kp - 1) / 9 (max 0.85) since 2026-10-03
    // Aurora activity (2026-10-03, SpaceWeather.h): "Space weather (0 manual / 1 auto)" picks between the
    // deterministic space-weather history over sim time and a fixed "Aurora Kp (manual)"; "Storm frequency"
    // scales the CME and coronal-hole odds. spaceWeather_ / auroraGpu_ are this frame's.
    float auroraActivityAuto = 1.0f;         // slot 258
    float auroraKpManual = 3.0f;             // slot 25 (was "Storm strength")
    float auroraStormRate = 1.0f;            // slot 259
    SpaceWeather spaceWeather_{};
    AuroraGpu auroraGpu_{};
    float auroraGain = 0.1f;                 // C16: master aurora brightness multiplier
    float auroraCloudGain = 0.0018f;         // C16: ambient aurora light on clouds only (no albedo term
                                             // in that formula, so it needs a much lower default than
                                             // terrain/ocean to land in the same plausible range)
    float auroraGroundGain = 0.0075f;        // C16: ambient aurora light on terrain/ocean only
    float auroraCoverageFreq = 0.42f;        // C16: coverage patch size (per-degree colat frequency)
    float auroraCoverageAzFreq = 3.1f;       // C16: coverage azimuthal wobble frequency
    float auroraCoverageDriftRate = 0.0012f; // C16: coverage evolution speed (wall-clock rad/s)
    float auroraShimmerRate = 0.041f;       // C16: curtain fold noise evolution speed (wall-clock rad/s)
    VulkanContext *ctx_ = nullptr;           // set in init(), used for lazy icon loading
    AudioSystem *audio_ = nullptr;           // set via setAudio(), used in buildUI()
    std::string exeDir_;                     // directory containing the exe (read-only game data); set in init()
    std::string userDataDir_;                // per-user writable dir for settings/perf (see Paths.h); set in init()

    // ── NEW-3: crash-safe mode ──────────────────────────────────────────────
    // A sentinel file is created at the top of init() and deleted at the bottom of cleanup()
    // (the clean-exit path). If it's already present at the NEXT launch, the previous run never
    // reached cleanup() — crash, hang + force-kill, power loss — so this run steps the preset down one
    // tier (crashRecoveryPreset: full -> Planetarium -> Potato) and shows a one-line notice, converting "launch -> crash -> uninstall"
    // into a recoverable outcome. See applySettings-adjacent logic in init()/cleanup().
    char crashNoticeBuf[192] = {};          // its text (Clay keeps the pointer until record)
    float crashRecoveryNoticeTimer = 0.0f; // seconds remaining to show the notice banner; see buildCrashRecoveryNotice
    bool crashRecoveryMode = false;        // mirrors the crashDetected local in init(); read by finishIntro()
                                           // so a crash-recovery launch never runs the UC1 benchmark promote/
                                           // demote (that launch already forced Planetarium for a different reason)

    // ── UC3: the opening (2026-11-16; folds in UC1 mechanism 2, the first-run benchmark) ──
    // showIntro = the opening's captions are playing. updateIntro sets the scene on its first frame (introBasisValid:
    // the moment, the cloud phase, key 0's place and look, FPS mode on, 1x running) and from then on only runs the
    // caption clock; the player has the camera and the clock throughout. The Display tab's "Replay Intro" clears
    // introBasisValid, so a replay starts from the same moment wherever the player has since gone.
    bool introBasisValid = false;
    float introElapsed = 0.0f;    // seconds of captions played (real frame time: it stays with the music)
    int introCaptionIndex = 0;    // index into kIntroKeyframes of the most recently reached caption
    bool introToolbarsShown = false; // the corner toolbars are back (first menu mode, or the captions' end); sticks
    bool introIsReplay = false;   // set by the Display tab's "Replay Intro" button; suppresses the
                                  // benchmark regardless of how the replay ends (see finishIntro) —
                                  // it's a one-shot first-run decision, not something a replay should redo
    bool introBenchHarness_ = false; // harness `intro play bench=1`: this playback measures and decides as a first run
    bool introFirstHarness_ = false; // harness `intro play first=1`: this playback ends as a first run's (no benchmark)
    float introBenchMsSum = 0.0f; // accumulates gpuMsTotalSmoothed over the caption period (see updateIntro)
    int introBenchFrames = 0;
    struct IntroBenchResult       // the last decision finishIntro took (harness `intro state` -> bench.last)
    {
        bool valid = false;
        float meanMs = 0.0f;
        int frames = 0;
        int fromPreset = -1, toPreset = -1;
    } introBenchLast_;

    // Post-intro "graphics set to X" notice (UC1 mechanism 3: always tell the user, never
    // silently re-decide) — same dismissible-banner pattern as buildCrashRecoveryNotice, separate
    // timer/text since the two can in principle be showing different things.
    // (2026-11-18) Also the light-preset notice: a first run's opening that ends on Planetarium or Potato says what the
    // preset leaves out and where to change it (finishIntro), once a session, held kLightPresetNoticeS.
    float graphicsAutoNoticeTimer = 0.0f;
    char graphicsAutoNoticeText[400] = {};
    bool lightPresetNoticed_ = false;
    static constexpr float kLightPresetNoticeS = 20.0f;

    // ── UC6: screenshots ────────────────────────────────────────────────────────
    // See Simulation.h's wantsCleanScreenshot/recordScreenshotCopy/finalizeScreenshot doc
    // comments for the three-phase (request -> copy -> readback) protocol this drives.
    bool screenshotRequested = false;                     // set by dispatchKeyAction(KB_SCREENSHOT); consumed by
                                                          // recordScreenshotCopy (also gates wantsCleanScreenshot)
    bool screenshotCopyPending = false;
    uint64_t screenshotCopyFrame = 0;   // the frame index whose command buffer holds the copy (frames in flight)
    // The copy's readback (the part of finalizeScreenshot after the exposure meter). force: wait for the frames in
    // flight first, so a recorded path or an export moves on in the same frame (one rendered frame per recorded frame,
    // as with a single frame in flight).
    void finalizeScreenshotCopy(bool force = false);                   // true between "copy recorded" and "readback finalized"
    VkBuffer screenshotStagingBuf = VK_NULL_HANDLE;       // host-visible; freed/recreated per capture —
    VmaAllocation screenshotStagingMem = VK_NULL_HANDLE; // screenshots are rare, not a hot path
    uint32_t screenshotW = 0, screenshotH = 0;
    VkFormat screenshotFormat = VK_FORMAT_UNDEFINED;
    std::string screenshotPath; // full output path, built at request time
    float screenshotToastTimer = 0.0f;
    char screenshotToastText[160] = {};
    bool screenshotToastWarn = false; // amber instead of green: a failure or input that was not understood
    bool snapshotKeyPending = false;   // KB_SAVE_SNAPSHOT: saved in buildUI, which has the frame's dt
    // PNG encoding (stbi_write_png) is genuinely slow in an unoptimized Debug build — easily
    // tens of seconds at 1080p+, which reads as "the game froze" since finalizeScreenshot() used
    // to run it synchronously on the main thread. Moved to a detached background thread: the main
    // thread only maps the GPU buffer, swizzles into a plain std::vector it hands off by move, and
    // returns immediately. screenshotEncoding guards against starting a second capture while one
    // is still encoding (the vector handoff means the GPU staging buffer itself is free again
    // immediately, but re-entrant encodes would still race on the toast result below).
    // screenshotResultReady/screenshotResultMutex/screenshotResultText are the thread's one-shot
    // handoff back to the main thread (checked once per frame in buildUI) — the atomic gates
    // whether it's worth taking the mutex at all, avoiding any per-frame lock when idle.
    std::atomic<bool> screenshotEncoding{false};
    std::atomic<bool> screenshotResultReady{false};
    std::mutex screenshotResultMutex;
    std::string screenshotResultText;
    // Kept joinable (never .detach()ed) so cleanup() can join it before the object it captures
    // (`this`, for the mutex/atomics/string above) is destroyed — a detached thread still running
    // past that point would be a use-after-free. screenshotEncoding already prevents two threads
    // existing at once, so join() here is always fast (the previous one has either already
    // finished or is about to).
    std::thread screenshotThread;
    // Harness captures (docs/HARNESS.md `capture`): keep the UI in the shot, crop and rescale before
    // the encode. Reset after every request.
    bool screenshotIncludeUI = false;
    bool screenshotHideOverlays_ = false; // set with screenshotIncludeUI by a player's shot (shotHidesOverlays)
    // Display tab "SCREENSHOTS": keep the UI in F12 screenshots / in issue-report shots (F9 / F7). The
    // "Screenshot with UI" key (KB_SCREENSHOT_UI) always keeps it. display.screenshot_ui / report_shot_ui.
    bool screenshotUiSetting = false;
    bool reportShotUiSetting = false;
    int screenshotCrop[4] = {0, 0, 0, 0}; // x, y, w, h in frame pixels; w == 0 = the whole frame
    float screenshotScale = 1.0f;          // < 1 box-filtered down, > 1 nearest-neighbour up (pixel peeping)
    uint32_t screenshotLastW_ = 0, screenshotLastH_ = 0; // the last copy's encoded size (finalizeScreenshotCopy)
    uint64_t screenshotSerial_ = 0;                      // +1 per copy handed to the encoder

    // ── Video export (SatelliteSimVideo.cpp, 2026-10-25) ────────────────────────────────────────────
    // An .mp4 of the frames as they are shown: VideoRecorder copies a frame into a ring of host buffers (FrameCapture,
    // read back two frames later) and encodes on a worker thread (Media Foundation's H.264 on Windows, else an
    // ffmpeg on PATH). Nothing on the frame thread waits: a frame with no free buffer is dropped and the next one
    // repeated for it. KB_VIDEO / the HUD's video button record to <user data>/videos/; the harness's `video` and
    // `path play ... video=` to <run>/videos/.
    VideoRecorder video_;
    bool videoUiSetting = false;     // display.video_ui: the UI in the video (else the frame before the UI)
    float videoFpsSetting = 60.0f;   // display.video_fps
    float videoScaleSetting = 1.0f;  // display.video_scale (of the window)
    int videoSoundSetting = 1;       // display.video_sound: 0 off, 1 everything heard, 2 ambience only (no music / UI)
    bool videoSoundOn_ = false;      // this recording captures sound (the AudioSystem tap is on)
    bool videoByHarness_ = false;    // started by the harness: no REC badge, no toast
    bool hovVideoBtn = false;
    std::string videoLastFile_;
    bool quitHeldForVideo_ = false;  // the app was asked to close while a video was busy: it closes once it is written
    bool videoCancelOnQuit_ = false; // ...and was closed again while held: cleanup cancels the file instead
    // forced: an every-frame recording (below). A recording of either kind is stopped by either key and the button.
    void videoToggle(bool forced = false);                 // KB_VIDEO / the HUD button; KB_VIDEO_FORCED
    // sound: 0 off, 1 everything, 2 ambience only, -1 = videoSoundSetting.
    bool videoStart(const VideoRecordOptions &o, bool byHarness, std::string &err, int sound = -1, bool forced = false);
    // ── Every-frame ("forced") recording (KB_VIDEO_FORCED, harness `video start forced=on`, 2026-12-11) ──
    // For a view the machine cannot draw at the video's frame rate. Every frame drawn is one video frame (the
    // recorder's lossless mode) and the frame's dt is 1 / fps whatever the frame took (frameDt), so the file plays at a
    // steady rate with the sim's own motion in it; the player sees the app in slow motion meanwhile (30 fps drawn into
    // a 60-fps video: half speed). Silent: the sound runs on the device's clock, not the video's (as a cinematic
    // export). The frame thread waits for a free readback buffer here (videoForcedStep), never drops.
    bool videoForced_ = false;         // this recording is an every-frame one
    float videoForcedDt_ = 0.0f;       // its frame step, 1 / fps
    float videoLookScale_ = 1.0f;      // this frame's step / the wall time it took: the mouse look's scale (buildUI)
    float videoForcedSpeed_ = 1.0f;    // the same, eased: the badge's "0.52x"
    double videoForcedLastWall_ = 0.0; // steady-clock seconds at the last videoForcedStep (0 = none yet)
    double videoClockSkewS_ = 0.0;     // wall seconds the shown clock did not take (presentClockS)
    bool videoForcedActive() const { return videoForced_ && video_.recording(); }
    float videoForcedStep(float realDt);                   // frameDt: the step; waits for a readback buffer
    // Steady-clock seconds on the clock the picture is shown at: the wall's, except that a frame of an every-frame
    // recording advances it by the frame's step. For fades timed outside the sim clock (the tornado's presence).
    double presentClockS() const;
    void videoStop();
    void videoFrameTick(float dt);                         // recordCompute: the recorder's clock
    void videoPostUiCopy(VkCommandBuffer cmd, VulkanContext &ctx, VkImage image); // recordScreenshotCopy (ui=on)
    void videoAfterFence();                                // finalizeScreenshot: readbacks, a finished file
    void buildVideoHud(const UIInput &inp, UIRenderer &ui); // the REC badge
    // The harness's settle probe (`wait settle auto`): a small copy of every settle frame before the UI, compared with
    // the frames 8 and 32 before (mean |luminance difference|, 0-255) to stop once the image has stopped changing.
    FrameCapture settleProbe_;
    bool settleProbeWanted_ = false;
    std::deque<std::vector<float>> settleLum_;
    std::vector<float> settleTrace_;                       // per probed frame: the 8-frame difference (-1 = no history)
    std::vector<float> settleTrace32_;                     // ... and the 32-frame one (drift vs noise)
    void settleProbeReset();
    void settleProbeCollect();

    // ── Automation harness (docs/HARNESS.md; all code in SatelliteSimHarness.cpp) ──────────────
    // Null outside a harness run: every hook below is then a no-op.
    harness::Runner *harnessRunner_ = nullptr;
    bool harnessQuit_ = false;
    bool harnessStateStv_ = false; // `state sun_volume=1`: harnessStateJson reads the Sun volume's levels back (slow)
    // `wait settle`: frames left. While > 0 the frame time is kHarnessSettleDt and sim time is held,
    // so every eased quantity (sky glare, dark-sky dome, mesh fades, beam-light fades, env probes)
    // converges without the scene moving.
    int harnessSettleFrames_ = 0;
    bool harnessGroundHold_ = false; // the settle waits for tiles: no time passes, or every ease would end where the network left it
    bool harnessSettleSavedPaused_ = false;
    // The height above the ground the last `observer agl=` asked for (0: none), while the eye is where that left it: tiles
    // of streamed ground move the ground under it (updateTerrainStream), and `wait settle` puts it back exactly.
    float harnessEyeAgl_ = 0.0f, harnessEyeOff_ = 0.0f, harnessEyeLat_ = 0.0f, harnessEyeLon_ = 0.0f;
    bool harnessHoldsAgl() const
    {
        return harnessEyeAgl_ > 0.0f && obsHeightOffset == harnessEyeOff_ && std::abs(obsLatDeg - harnessEyeLat_) < 1e-4f && std::abs(obsLonDeg - harnessEyeLon_) < 1e-4f;
    }
    static constexpr float kHarnessSettleDt = 0.5f;
    // `camera track`: re-aim every frame. 0 off, 1 selection, 2 sun, 3 moon, 4 planet.
    int harnessTrack_ = 0;
    int harnessTrackPlanet_ = -1;
    std::string lastSweepRecordJson; // the knockout sweep's last record (for `sweep`)
    // `path key` / `path play` (docs/HARNESS.md "Camera paths"): keyframes in path seconds, cubic
    // Hermite (Catmull-Rom tangents) per channel; angles unwrapped against the previous key, altitude
    // interpolated in log space (2 m to LEO is five orders of magnitude).
    // The harness's camera path IS the cinematic's current shot (review 17, Cinematic.h): `path key` edits
    // the keys the Cinematics window shows, and either can play or export them.
    using HarnessCamKey = CineKey;
    float harnessFixedDtOverride_ = 0.0f; // > 0 while a path plays: 1 / fps

    // ── Cinematics (review 17, SatelliteSimCinematic.cpp) ──────────────────────────────────────────────
    Cinematic cine_;
    int cineShot_ = 0;                    // the shot being edited
    std::vector<CineKey> &cineKeys();     // its keys (a shot is created if there is none)
    CineKey cineCurrentPose() const;      // the current observer, camera and sim time as a key
    enum class CineRun { Idle, Play, ExportPreview, ExportHQ };
    CineRun cineRun_ = CineRun::Idle;
    bool   cineLoop_ = false;
    bool   cinePlayOneShot_ = false;      // play / export only the current shot
    double cineT_ = 0.0;                  // global time into the cinematic (or the shot)
    int    cineFrame_ = 0, cineFrames_ = 0, cineSettle_ = 0, cineLastShot_ = -1, cinePrerollShot_ = -1;
    int    cineHqShot_ = -2, cineHqPrior_ = 0;   // the HQ export's running-mean prior (cineTick)
    double cineShotSim_ = 0.0;            // the shot's sim time at its start (when no key sets it)
    float  cineFixedDt_ = 0.0f;           // > 0 while exporting: 1 / fps (frameDt)
    bool   cineSavedPaused_ = false;
    // The player's own look while a cinematic runs (issue_20261210_185039): cineLookSettings() and the cloud map's
    // drift at cineStart, put back by cineStop on every way out and written by saveSettings in place of the shot's.
    nlohmann::json cineSavedLook_;
    double cineSavedDriftOffset_ = 0.0;
    float  cineSavedDriftRate_ = 0.0f;
    bool   cineVideoExport_ = false; // the preview export writes one .mp4 (video_) instead of PNG frames (2026-10-25)
    float  cineSavedFullRateKm_ = 0.0f, cineSavedSparse_ = 0.0f;
    float  cineSavedPointSigma_ = 0.0f, cineSavedPointMax_ = 0.0f, cineSavedGlare_ = 0.0f;
    std::string cineOutDir_, cineStatus_;
    float  cineScrub_ = 0.0f, cineExportFps_ = 30.0f, cineSimRateUi_ = 1.0f, cineEaseUi_ = 0.5f;
    // Motion blur (review 17): each exported frame is the mean of cineBlurSubs_ subframes spread over a 180-degree
    // shutter (half a frame), accumulated in LINEAR light in finalizeScreenshot (cineAccum_) before the encode.
    float  cineBlurSubs_ = 1.0f;
    float  cineVideoScale_ = 1.0f;   // the video export's output scale (harness `cine preview scale=`; 1 = the window)
    std::string cineVideoTag_;       // appended to the video export's file name (harness `cine preview shot=N` -> _shotN)
    int    cineSub_ = 0, cineAccumSubs_ = 0, cineAccumCount_ = 0;
    std::vector<float> cineAccum_;
    bool   cineHqSettingsSaved_ = false;
    WindowChrome cineChrome;
    bool   hovCineClose = false, hovCineBtn[40] = {}, hovTimeCine = false, hovCineKey[24][5] = {}, hovCineFile[16][2] = {};
    bool   hovCineShotTab[16] = {}, hovCineHudStop = false;
    float  cineKeyGap_ = 2.0f;           // "+ Key at view": seconds after the last key
    int    cineDragSlider_ = -1;
    std::vector<std::string> cineFiles_;  // <user data>/cinematics/*.json, refreshed when the window opens
    char   cineInfoBuf_[256] = {}, cineKeyBuf_[24][128] = {};
    // 2026-10-03: the file the cinematic was loaded from / saved to (empty = never saved), an export's wall-clock
    // start (progress, ETA), and the timeline's drag state.
    std::string cineFile_;
    double cineExportT0_ = 0.0;
    int    cineTimelineDrag_ = -1;            // -2 = the playhead, >= 0 = a key being dragged
    bool   hovCineTimeline_ = false;
    std::string cineDeleteArmed_;             // a file whose Delete was clicked once (a second click deletes)
    double cineEstimateHqS() const;           // the HQ export's expected wall time at the last measured frame cost
    bool   cineKeyFollowMismatch(std::string &why) const;   // a follow shot's key can only be taken while following
    bool cineActive() const { return cineRun_ != CineRun::Idle; }
    bool cineUpHeld_ = false; // the shot's keys carry the camera's up: nothing levels it while it plays
    void cineStart(CineRun mode, bool oneShot);
    void cineStop(const char *why);
    void cineTick(float dt);              // buildUI, right after harnessTick: plays / exports
    void cineApplyAt(double t, bool force);
    bool cineSave(const std::string &file, std::string &err);
    bool cineLoad(const std::string &file, std::string &err);
    std::string cineDir() const;
    void cineRefreshFiles();
    void buildCinematicWindow(const UIInput &inp, UIRenderer &ui);
    void buildCineHud(const UIInput &inp, UIRenderer &ui);   // playback / export progress, over everything
    static std::string cineFileStem(const std::string &name);   // a cinematic's name as a file name
    nlohmann::json cineLookSettings();    // the settings a shot stores: clouds, photometry, rosters, render
    HarnessCamKey harnessEvalPath(double t) const;
    void harnessApplyCam(const HarnessCamKey &k);
    // `snapshot` / `report load`: put the sim in a perf snapshot record's view (settings unless told not to,
    // sim time paused, observer, camera, cloud drift phase). raw = settings as saved, past their range guards.
    // Returns where the drift phase came from.
    std::string harnessApplyViewRecord(const nlohmann::json &rec, bool applySettings, bool raw, bool driftDefault);
    // `overlay`: screen text and labels that follow a sky target, drawn even with the HUD hidden (so
    // `ui hide` + `capture ui=on` gives a clean titled frame for videos).
    struct HarnessOverlay
    {
        std::string id, text;
        float x = 0.5f, y = 0.1f; // screen fractions (text), or the offset in px from the target (label)
        float size = 28.0f;
        int target = -1;           // -1 = screen text; else the camera-track code (1 sel, 2 sun, 3 moon, 4 planet)
        int planet = -1;
        bool center = true;
        glm::vec4 color{255.0f, 255.0f, 255.0f, 255.0f}; // 0-255 RGBA (Clay_Color at draw time)
    };
    std::vector<HarnessOverlay> harnessOverlays_;
    void buildHarnessOverlays(const UIInput &inp, UIRenderer &ui);
    // `probe x y`: terrain_probe.comp re-runs the terrain march for one pixel (one thread, only when
    // requested, right after scene_depth.comp) into a host-visible buffer read back next frame.
    VkDescriptorSetLayout probeDescLayout = VK_NULL_HANDLE;
    VkDescriptorPool probeDescPool = VK_NULL_HANDLE;
    VkDescriptorSet probeDescSet = VK_NULL_HANDLE;
    VkPipelineLayout probePipeLayout = VK_NULL_HANDLE;
    VkPipeline probePipeline = VK_NULL_HANDLE;
    bool probeClip = false;   // terrain_probe_clip.comp: the clipmap's (streamed) ground
    VkBuffer probeBuf = VK_NULL_HANDLE;
    VmaAllocation probeMem = VK_NULL_HANDLE;
    void *probeMapped = nullptr;
    bool probeRequested = false;
    glm::vec2 probePx{0.0f};
    void createTerrainProbe(VulkanContext &ctx);
    void recordTerrainProbe(VkCommandBuffer cmd, VulkanContext &ctx);
    void destroyTerrainProbe(VkDevice device);
    int sweepsCompleted = 0;
    // The ~ console: the same command language typed by a person (docs/HARNESS.md). Outside a
    // harness run its first command lazily creates a runner writing to harness_runs/console_<time>
    // next to the exe, in real time (no fixed frame step).
    UIRenderer *harnessUi_ = nullptr; // this frame's renderer (buildUI's argument), for `ui dump`
    bool consoleOpen_ = false;
    std::string consoleInput_;
    std::vector<std::string> consoleHistory_;
    int consoleHistIdx_ = -1;
    std::vector<std::string> consoleView_; // this frame's lines; Clay keeps raw pointers into them
    bool consoleKey(int key, int action); // true = consumed
    void ensureConsoleRunner();
    void buildHarnessConsole(const UIInput &inp, UIRenderer &ui);
    // The run HUD (top left, harness launches only): run folder, progress, the statement executing now and
    // the last one finished, for the person watching a run. Never in a capture: clean shots skip all UI, and
    // it hides itself on frames whose image or layout keeps the UI (ui=on shots, UI video, `ui dump`).
    std::vector<std::string> harnessHudView_; // this frame's lines (Clay keeps raw pointers)
    std::vector<int> harnessHudKind_;         // per line: 0 header, 1 info, 2 current, 3 last ok, 4 last error
    void buildHarnessHud(const UIInput &inp, UIRenderer &ui);
    // (see harnessOverlays_)
    void harnessInit();
    void harnessTick();
    harness::Status harnessExec(harness::Active &a);
    // The stall guard (2026-11-18): a command's wall budget (maxs=, its own default, else the script's) and the undo
    // of one failed over it.
    double harnessCmdBudgetS(const harness::Command &c, double scriptDefault) const;
    void harnessAbortCmd(harness::Active &a);
    bool harnessLookDir(int track, int planet, glm::vec3 &enuDir); // false if unavailable
    nlohmann::json harnessStateJson();
    nlohmann::json auroraStateJson() const; // SatelliteSimHarness.cpp: the aurora activity (SpaceWeather.h)
    float cpuTerrainHeightM(float latDeg, float lonDeg) const;
    nlohmann::json buildSettingsJson();
    void applySettingsJson(const nlohmann::json &j, bool isPatch);

    // ── Key bindings (editable in the settings window) ────────────────────────
    // All interactive keys go here — both event keys (pressed once) and held keys
    // (polled each frame).  Adding a new control is one line in the keybindings
    // initializer; the settings window and rebind UI are driven entirely from this
    // vector so no other plumbing is needed.
    //
    // held=false  → dispatched in onKey() via pressed(idx)
    // held=true   → polled in recordCompute() via glfwGetKey(win, keybindings[idx].key)
    //
    // gpButton mirrors key but for an Xbox-style gamepad (GLFW_GAMEPAD_BUTTON_*, -1 =
    // unbound) — either input fires the same action, so rebinding one never disturbs the
    // other. listening/listeningPad are mutually exclusive across the whole vector (the UI
    // clears every other flag before setting one), each capturing the next keyboard key or
    // gamepad button respectively — see onKey() and pollGamepad().
    struct KeyBinding
    {
        const char *action;
        int key;
        int gpButton = -1;
        bool held = false; // true = polled (held modifier), false = event (pressed once)
        bool listening = false;
        bool listeningPad = false;
    };
    std::vector<KeyBinding> keybindings;

    // Canonical index constants — keeps onKey / recordCompute in sync with the
    // keybindings array without magic numbers.
    enum KB
    {
        KB_TOGGLE_UI = 0,
        KB_PAUSE = 1,
        KB_SLOWER = 2,
        KB_FASTER = 3,
        KB_REVERSE = 4,
        KB_MOVE_BOOST = 5,     // held
        KB_MOVE_FINE = 6,      // event — toggles fine (slow) movement mode; see fineMoveToggled
        KB_CINEMATIC = 7,      // event — toggles camera drift mode while panning
        KB_RAISE_ELEV = 8,     // Q — held — raise observer above terrain (gamepad: analog right trigger, see gpElevRaise, not this binding's gpButton)
        KB_LOWER_ELEV = 9,     // E — held — lower observer toward terrain (gamepad: analog left trigger, see gpElevLower)
        KB_RESET_ELEV = 10,    // X — event — snap observer back to terrain elevation (Z until key layout 3: Z is Roll Left)
        KB_ZOOM_IN = 11,       // held — narrows FOV (zoom in)
        KB_ZOOM_OUT = 12,      // held — widens FOV (zoom out)
        KB_ZOOM_RESET = 13,    // event — snap FOV back to default
        KB_SELECT_SAT = 14,    // event — select the satellite nearest the center of the screen
        KB_SCREENSHOT = 15,    // event — UC6: capture screenshots/satlight_<timestamp>.png (clean, no UI)
        KB_TOGGLE_CURSOR = 16, // event — UC5: gamepad virtual-cursor mode toggle (default: Menu/Start)
        KB_PHOTO_MODE = 17,    // event — the photo mode window open / closed (default: F; the slot the old
                               // Star Trails toggle had, removed 2026-12-12: a saved "Star Trails" key carries over)
        KB_SAVE_SNAPSHOT = 18, // event — a shot into the active issue report (+ a line in perf_profiles/profile_log.jsonl)
        KB_PHOTO = 19,         // event — HQ photo: a supersampled, settled screenshot (requestPhoto)
        KB_REPORT_NEW = 20,    // event — a snapshot that starts a NEW issue report (KB_SAVE_SNAPSHOT adds to the active one)
        KB_SCREENSHOT_UI = 21, // event — a screenshot that keeps the UI (default F10)
        KB_MISSIONS = 22,      // event — the Missions window (launches, crew flights, the Sun's Fury) open / closed
        KB_FOLLOW_STAY = 23,   // event — G: with a satellite selected, Go to it; while following, leave Go to where the
                               // camera is (stopFollowHere). One key in and out (2026-10-28, issue 20261028_223530)
        KB_FOLLOW_RETURN = 24, // event — Go to: back to the followed object, or follow the last one again; H
        KB_MILESTONE_NEXT = 25, // event — the selected / followed launch object's next mission milestone; ]
        KB_MILESTONE_PREV = 26, // event — ... its previous one; [
        KB_WEATHER = 27,       // event — the Weather window (radar, storms) open / closed; N
        KB_VIDEO = 28,         // event — start / stop a video recording (videoToggle); F6
        KB_SKY_EVENTS = 29,    // event — the Sky events window (eclipses, conjunctions, occultations) open / closed; K
        KB_INFO = 30,          // event — the selected satellite's Info window open / closed; I
        KB_TRACK = 31,         // event — Track (lock the camera on the selection) on / off; T
        KB_ROLL_LEFT = 32,     // held — roll the camera left while the horizon is free (above auto-level); Z
        KB_ROLL_RIGHT = 33,    // held — ... right; C
        KB_VIDEO_FORCED = 34,  // event — start / stop an every-frame video recording (videoToggle(true)); F5
        KB_COUNT = 35,
    };

    // Dispatches the event-style action for keybindings[bindIdx] — shared by onKey()
    // (keyboard) and pollGamepad() (gamepad edge-detect) so the two input paths can never
    // drift apart. No-op for held bindings (MOVE_BOOST, RAISE/LOWER_ELEV, ZOOM_IN/OUT):
    // those are polled directly, not dispatched. fromPad: a gamepad button (KB_TOGGLE_CURSOR is the virtual
    // cursor on the pad, the FPS mode on the keyboard). A hotkey that opens a window ends the FPS mode.
    void dispatchKeyAction(int bindIdx, bool fromPad = false);

    // Polled once per frame from recordCompute(). Scans for a connected gamepad, edge-detects
    // event-style button presses (dispatchKeyAction) and rebind capture (listeningPad), and
    // fills gpMoveFwd/gpMoveRight/gpLookYawDeg/gpLookPitchDeg from the sticks for the
    // movement/look code in recordCompute()/buildUI() to consume.
    void pollGamepad(float dt);
    // True if the gamepad button bound to keybindings[bindIdx] is currently held down.
    bool gpHeld(int bindIdx) const;
    // UC4: reports the virtual cursor's screen position/click state (updated in pollGamepad);
    // see Simulation.h for the calling convention.
    bool virtualCursor(float &x, float &y, bool &lmb) const override;
    bool uiPointerInert() const override; // the FPS mode (SatelliteSimFps.cpp)
    void mouseButtonOverride(bool &lmb, bool &rmb) const override;
    // Harness `ui click` (docs/HARNESS.md): a scripted pointer that overrides the mouse for a few frames.
    bool  harnessPtrActive_ = false, harnessPtrDown_ = false;
    float harnessPtrX_ = 0.0f, harnessPtrY_ = 0.0f;

    // ── Text entry (2026-10-03, SatelliteSimUI.cpp "Text fields") ───────────────────────────────────────────
    // One field at a time has the keyboard. Enter / Tab / a click elsewhere commits, Esc cancels. A field learns
    // that its edit ended when it is next drawn (doneId), so the commit needs no callback.
    struct TextEdit
    {
        uint32_t id = 0;              // Clay id of the focused field (0 = none)
        std::string buf;
        int  caret = 0;
        bool selAll = false;          // the whole text is selected: the first key replaces it
        int  anchor = -1;             // the other end of a selection (Shift+move, a mouse drag); -1 = none
        bool enterCommits = false;    // multiline: Enter commits and Shift+Enter is the new line (the note bar)
        bool ensureCaret = false;     // a key moved the caret: its text box scrolls it into view when next drawn
        bool drawn = false, hovered = false;   // the focused field this frame
        uint32_t doneId = 0;          // a field whose edit was committed: it applies doneBuf when next drawn
        std::string doneBuf;
        int  doneAge = 0;
        double t0 = 0.0;              // caret blink phase
        bool multiline = false;       // a textArea: Enter is a new line (Ctrl+Enter / Tab / a click elsewhere commit)
        // Only Enter (or the field's own button, which calls textEditCommit) commits; a click elsewhere or Tab
        // drops the edit (2026-12-02: the Look up field, where a stray click must not teleport). The field sets it
        // each frame it is focused; textEditFocus clears it.
        bool blurCancels = false;
        size_t maxLen = 120;
    } textEdit_;
    bool textEditing() const { return textEdit_.id != 0; }
    void textEditFocus(uint32_t id, const std::string &text);
    void textEditCommit();
    void textEditCancel();       // drop the edit: nothing is applied
    void textEditBlur() { textEdit_.blurCancels ? textEditCancel() : textEditCommit(); } // focus left the field
    bool textEditKey(int key, int action);  // onKey: true = consumed
    bool textEditSel(int &lo, int &hi) const; // the selected range [lo, hi), false = none
    bool textEditDropSel();                 // erase it (the caret lands at its start): true = there was one
    void textEditEndFrame(const UIInput &inp);
    // A one-line text box: true (and value set) on the frame an edit is committed.
    bool textField(const UIInput &inp, UIRenderer &ui, Clay_ElementId id, std::string &value, float width, float fontPx,
                   const char *tip = nullptr, size_t maxLen = 64);
    // A number shown as text that turns into a text box on click (sliders' value labels): true on commit, v set
    // (clamped to [vmin, vmax]). `devUnbound`: a tuning slider's value, which dev mode (devUnboundedValues) lets
    // a typed number leave the range of.
    bool numberField(const UIInput &inp, UIRenderer &ui, Clay_ElementId id, float &v, float vmin, float vmax,
                     const char *fmt, float width, float fontPx, Clay_Color color, bool devUnbound = false);
    bool numberFieldD(const UIInput &inp, UIRenderer &ui, Clay_ElementId id, double &v, double vmin, double vmax,
                      const char *fmt, float width, float fontPx, Clay_Color color, bool devUnbound = false);
    // A slider row's -/+ step: clamped to the range, except in dev mode from a value already outside it (so a
    // typed out-of-range value can be nudged without snapping back).
    float sliderStep(float v, float delta, float vmin, float vmax) const
    {
        if (devUnboundedValues && (v < vmin || v > vmax))
            return v + delta;
        return glm::clamp(v + delta, vmin, vmax);
    }
    // Text shown as-is (a readout) that turns into a text box on click: true on commit, `out` = the typed text.
    // `editText` is what the box starts with (the readout may carry units or a hemisphere letter).
    bool inlineTextField(const UIInput &inp, UIRenderer &ui, Clay_ElementId id, const char *shown, const std::string &editText,
                         std::string &out, float width, float fontPx, Clay_Color color, const char *tip);
    char textFieldBufs_[256][128] = {};    // per-frame display strings (Clay keeps raw pointers until record)
    int  textFieldBufN_ = 0;
    const char *textFieldStr(const std::string &s);
    // A multi-line text box (2026-10-12; rebuilt 2026-10-13): the text wraps to `width`, the box grows from
    // minLines to maxLines and then scrolls (wheel, a thumb on its right edge, and it follows the caret). A click
    // puts the caret there, a drag or Shift+arrows select, a double click takes a word; Left / Right / Up / Down
    // (Ctrl: by word), Home / End, Ctrl+A / C / X / V. Enter adds a line and Ctrl+Enter / Tab / a click elsewhere
    // commit (`enterCommits`: Enter commits, Shift+Enter adds the line); Esc cancels. `readOnlyColor`: no editing,
    // no frame — a long text shown in that colour.
    // It wraps and draws its own lines (UITextBlock) and only the visible ones: nothing here goes through Clay's
    // text measurement, whose cache a long text that changes with every key press filled within a minute
    // ("Clay ran out of capacity while attempting to measure text elements").
    bool textArea(const UIInput &inp, UIRenderer &ui, Clay_ElementId id, std::string &value, float width, int minLines,
                  float fontPx, const char *placeholder, size_t maxLen = 4000, int maxLines = 10, bool enterCommits = false,
                  const Clay_Color *readOnlyColor = nullptr, int16_t layerZ = 10); // layerZ: its root's z (scroll thumb)
    struct TextAreaDraw
    {
        UITextBlock block;
        std::vector<UITextRun> runs;
        std::vector<UITextQuad> quads;
        std::string text;                  // what the runs point into (Clay keeps the block until record)
    };
    std::vector<std::unique_ptr<TextAreaDraw>> textAreaDraws_; // one per text box drawn this frame (addresses stable)
    int  textAreaDrawN_ = 0;
    std::vector<std::pair<int, int>> taLines_;                 // scratch: wrapped lines [first, last) of a text
    static void textWrapLines(const UIRenderer &ui, const std::string &s, float fontPx, float maxW,
                              std::vector<std::pair<int, int>> &lines);
    const UIRenderer *taUi_ = nullptr;     // the focused box's wrap, for Up / Down (set when it is drawn)
    float taWrapW_ = 0.0f, taFontPx_ = 12.0f;
    bool  taDragging_ = false;             // a mouse selection in the focused box
    double taClickT_ = 0.0;
    int   taClickIdx_ = -1;

    // ── UI kit (2026-10-03, SatelliteSimUI.cpp "UI kit") ───────────────────────────────────────────────────
    // The blocks every window and settings tab is built from, in the Cinematics window's style: a section is a
    // small-caps title over a 1-px rule; a readout is a label column and a value column; a stat tile is a label
    // over a large value in a dark inset; toggles, choices and buttons are 20-px pills. Ids are hashed from
    // (`key`, index), so a helper needs no hover member of its own: the previous frame's hover (for the rollover
    // sound) lives in uiHov_.
    void uiSection(const char *key, int idx, const char *title);
    // A foldable uiSection (2026-10-30: the Clouds tab's "+ / -" headers for hand-built rows): returns whether its rows
    // are shown. Starts folded; with a search it is a plain heading and always "open".
    bool uiFold(const UIInput &inp, const char *key, int idx, const char *title);
    void uiKV(const char *key, int idx, const char *label, const char *value, float labelW = 0.0f,
              const Clay_Color *valueColor = nullptr); // nullptr = Pal::volValue
    void uiStatTile(const char *key, int idx, const char *label, const char *value, Clay_Color valueColor);

    // ── Standardized Data Readout Kit (2026-12-11, SatelliteSimUIKit.cpp) ─────────────────────────────────
    // Shared icon indices for plot overlays & collapsible chevrons (loaded in SatelliteSimUI.cpp).
    static constexpr int kUiIconZoomIn       = 48;
    static constexpr int kUiIconZoomOut      = 49;
    static constexpr int kUiIconResetView    = 50;
    static constexpr int kUiIconExport       = 51;
    static constexpr int kUiIconRetrace      = 52;
    static constexpr int kUiIconChevronRight = 53;
    static constexpr int kUiIconChevronDown  = 54;
    static PlotWidgetIcons plotWidgetIcons() { return {kUiIconZoomIn, kUiIconZoomOut, kUiIconResetView}; }

    // Borderless typographic metric strip (replaces boxed uiStatTile readouts). Returns clicked interactive index or -1.
    int uiMetricStrip(const UIInput &inp, UIRenderer &ui, const char *key, const UIMetricItem *items, int count);
    // Clean underline tab bar with optional right-aligned trailing content. Returns newly clicked tab index or -1.
    int uiTabs(const UIInput &inp, UIRenderer &ui, const char *key, const char *const *labels, int count, int activeIdx,
               const std::function<void()> &trailing = nullptr);
    // Single-track segmented control for mutually exclusive choices. Returns newly clicked index or -1.
    int uiSegmented(const UIInput &inp, UIRenderer &ui, const char *key, const char *const *labels,
                    const char *const *tips, int count, int activeIdx);
    // Standardized table header (bottom hairline, quiet labels, optional sort indicator). Returns clicked sortable col or -1.
    int uiTableHeader(const UIInput &inp, UIRenderer &ui, const char *key, const UITableColumn *cols, int colCount,
                      int sortCol = -1, bool sortAsc = false, bool leadSwatchSpace = false);
    // Standardized table row (aligned columns, tabular digits, optional swatch, inline bar, structured tooltip, trailing action).
    bool uiTableRow(const UIInput &inp, UIRenderer &ui, const char *key, int rowIdx, const UITableColumn *cols,
                    const UITableCell *cells, int colCount, const UITableRowOpts *opts = nullptr,
                    const std::function<void()> &trailing = nullptr);
    // Standardized key-value readout sheet (tabular right-aligned values, optional 2-column compact pairing).
    void uiDataList(const char *key, int baseIdx, const UIDataRow *rows, int rowCount, bool twoCol = false);
    // Lightweight chevron-collapsible group (subtle hairline + chevron icon, no loud box).
    // `hdrKey` overrides the header Clay ID prefix (e.g. "InfoSectHdr" to preserve harness script IDs).
    void uiGroup(const UIInput &inp, const char *hdrKey, int idx, const char *title, bool &open,
                 const std::function<void()> &body);
    bool uiButton(const UIInput &inp, UIRenderer &ui, const char *key, int idx, const char *label, const char *tip,
                  bool on = false, bool enabled = true, bool grow = false);
    // A destructive action's pill (Pal::btnDanger*): `armed` = the first click of two has been made.
    bool uiDangerButton(const UIInput &inp, UIRenderer &ui, const char *key, int idx, const char *label, const char *tip,
                        bool armed, bool enabled = true, bool grow = false);
    bool uiToggleRow(const UIInput &inp, UIRenderer &ui, const char *key, int idx, const char *label, bool &v,
                     const char *tip = nullptr, const char *onText = "On", const char *offText = "Off");
    int  uiChoiceRow(const UIInput &inp, UIRenderer &ui, const char *key, int idx, const char *label,
                     const char *const *options, int count, int current, const char *tip = nullptr);
    bool uiHovRoll(uint32_t id, bool nowHov);   // rollover sound + the hover memory; returns nowHov
    // The HUD's black rounded panel (2026-11-16): Pal::panelBg, Style::panelCornerRadius, padding {10,10,8,8}, FIT x FIT,
    // top to bottom, no border, floating by `fl`. The caller may change the layout after (HudPopupPanel's fixed width).
    // LeftPanel, SelSatPanel and HudPopupPanel are built on it; RightPanel (38-px row) is not.
    static Clay_ElementDeclaration uiHudPanel(const Clay_FloatingElementConfig &fl, uint16_t childGap = 3);
    // A keycap or pad button (the hints' keys, 2026-11-16): `target` = the
    // input to use (amber, pulsing by `pulse` 0..1), `down` = held now (green); `fl` floats it on the element being
    // built. `label` must outlive the frame (Clay reads it after buildUI): a literal, tx(), or caller-owned storage.
    static void uiKeycap(Clay_ElementId id, float w, float h, Clay_CornerRadius rad, const char *label, uint16_t fsz,
                         bool target, bool down, float pulse, const Clay_FloatingElementConfig *fl = nullptr,
                         float alpha = 1.0f); // alpha: x every colour (the hint popup's fade)
    // The label of a KB_ action's binding: its key (keyDisplayName) or, with `gamepad`, its pad button
    // (gamepadButtonDisplayName); "-" when unbound. Returned by value, so keyDisplayName's rotating letter pool cannot
    // overwrite it; to hand it to Clay, copy `.s` into storage that lives past buildUI.
    struct ActionLabel
    {
        char s[24];
        const char *c_str() const { return s; }
    };
    ActionLabel actionLabel(int kb, bool gamepad) const;
    ActionLabel actionLabel(int kb) const { return actionLabel(kb, lastInputWasGamepad); } // by the last input used
    // How far above the screen's bottom a bottom-centred card must sit to clear both corner panels (LeftPanel,
    // RightPanel; last frame's boxes): max(minClear, screenH - panel top + gap). The caption band; the hint popup.
    static float uiBottomClearance(float screenH, float minClear = 24.0f, float gap = 12.0f);
    std::unordered_map<uint32_t, bool> uiHov_;
    std::unordered_map<uint32_t, bool> uiFoldOpen_; // uiFold: open sections (view state, not persisted)

    // ── Settings search (2026-10-28, issue 20261028_222345; SatelliteSimUI.cpp "Settings search") ─────────────
    // The search box over the Settings window's tab strip: with a query, the body builds every tab in turn and
    // each ROW asks searchRow() whether to draw itself. The kit rows (uiToggleRow, uiChoiceRow, uiKV, uiButton at
    // the top level), buildCloudSliderRows / Sections and the Photometry rows do it themselves, so a row added with
    // them is searchable with no extra code; a hand-built row calls searchRow(its id, its label) and skips itself,
    // and hand-built text that is not a row skips itself while searchActive(). Headings (the tab, a uiSection, a
    // slider section) are deferred and drawn above their first matching row. Outside the Settings body (other
    // windows use the same kit) nothing is filtered: `on` is set only while the body is built.
    struct SettingsSearch
    {
        std::string query;                     // as committed (the box's live text while it is focused)
        std::vector<std::string> words;        // lowercased; a row matches when every word is in its text
        bool on = false;                       // building the Settings body in search mode
        bool countOnly = false;                // an advanced tab while they are hidden: count matches, draw nothing
        int  rowDepth = 0;                     // > 0 inside a row: nested kit calls (a choice's pills) never filter
        int  tab = -1;                         // the tab being built
        bool tabShown = false;
        std::string sec;                       // the pending section heading
        bool secShown = false, secMatch = false;
        int  matches = 0, hiddenMatches = 0, hdrN = 0;
        std::unordered_set<uint32_t> seen;     // rows drawn this frame (a slot shown in two tabs is listed once)
        std::deque<std::string> text;          // this frame's heading strings (Clay keeps the pointers until record)
    } search_;
    bool searchActive() const { return search_.on; }
    int  searchClickPending_ = -1;   // a tab link clicked in the results: open it (and clear the query) after the layout
    bool uiInputLmbPressed_ = false;
    bool searchRow(uint32_t id, const char *label, const char *tip = nullptr); // true = draw this row
    void searchSection(const char *title);                                       // a heading, deferred
    bool searchMatch(const char *text) const;
    struct SearchRowScope // nested kit calls inside a row draw unconditionally
    {
        SatelliteSim &s;
        explicit SearchRowScope(SatelliteSim &ss) : s(ss) { ++s.search_.rowDepth; }
        ~SearchRowScope() { --s.search_.rowDepth; }
    };
    void buildSettingsSearchBody(const UIInput &inp, UIRenderer &ui);
    void buildSettingsTabBody(const UIInput &inp, UIRenderer &ui, int tab);
    char uiKitBufs_[160][96] = {};              // per-frame strings the kit formats (labels with suffixes)
    int  uiKitBufN_ = 0;
    const char *uiKitStr(const char *fmt, ...);

    // ── Bookmarks (2026-10-03, SatelliteSimBookmarks.cpp) ──────────────────────────────────────────────────
    // A place at a moment: the observer (ECEF direction + height), the camera, the sim time and the cloud map's
    // drift (session state, like a snapshot's view: without it a storm bookmark frames clear sky), with a
    // thumbnail of the clean frame. Stored in <user data>/bookmarks/bookmarks.json + <id>.png. Thumbnails live in
    // one 2048x2048 SRGB atlas (kBmThumbW x kBmThumbH cells), drawn through a single UIImage id with sub-rects.
    static constexpr int kBmThumbW = 256, kBmThumbH = 144, kBmAtlasW = 2048, kBmAtlasH = 2048;
    static constexpr int kBmMax = (kBmAtlasW / kBmThumbW) * (kBmAtlasH / kBmThumbH); // 8 x 14 = 112
    struct Bookmark
    {
        std::string id, name;
        double simT = 0.0;
        glm::dvec3 obsDir{0.0, 0.0, 1.0};
        float heightM = 0.0f, az = 0.0f, el = 0.0f, fov = 60.0f;
        double driftPhase = 0.0;
        float driftRate = 0.0f;
        bool hasDrift = false;
        int slot = -1;           // atlas cell, -1 = no thumbnail yet
        bool thumbTried = false; // its PNG was looked for (loaded lazily, a few per frame)
        UIImage img;             // the thumbnail's sub-rect (Clay keeps a pointer: lives in the vector)
        char meta[2][64] = {};   // "2036-11-22 02:06 UTC", "34.05 N 118.24 W  1.2 km"
        // Optional "look" (the shipped defaults, 2026-10-06): the clock a Go sets, so an event bookmark (an eclipse,
        // a flash of lightning) is not flown past at a fast time scale. -1 = leave the clock alone (user bookmarks).
        int lookTimeScaleIdx = -1;
        int lookPaused = -1;
    };
    std::vector<Bookmark> bookmarks_;
    bool bookmarksLoaded_ = false;
    WindowChrome bmChrome;
    bool hovBmClose = false, hovTimeBookmark = false;
    std::string bmNewName_;               // the name field beside "Add" (empty = "Bookmark N")
    std::string bmCaptureFor_;            // the bookmark the screenshot copy in flight is for (finalizeScreenshot)
    std::string bmPendingThumb_;          // a bookmark whose thumbnail the next clean frame provides
    int bmPendingDelay_ = 0;              // frames to wait before capturing it (a Go settles first)
    std::vector<uint8_t> bmThumbPixels_;  // the captured thumbnail (RGBA, kBmThumbW x kBmThumbH), uploaded in buildUI
    std::string bmThumbPixelsFor_;
    std::string bmDeleteArmed_, bmStatus_;
    std::string bmUpdateArmed_;      // on a phone Update asks once more, as Delete does
    int bmDeletePending_ = -1;            // the window's Delete / Add, applied by the next bookmarkTick (before any
    bool bmAddPending_ = false;           // layout: Clay keeps pointers into bookmarks_ until the frame is recorded)
    bool bmRestorePending_ = false;       // "Restore default bookmarks", applied the same way (it grows the vector)
    // The atlas: one image, registered once with the UI.
    VkImage bmAtlasImg = VK_NULL_HANDLE;
    VmaAllocation bmAtlasMem = VK_NULL_HANDLE;
    VkImageView bmAtlasView = VK_NULL_HANDLE;
    VkSampler bmAtlasSampler = VK_NULL_HANDLE;
    uint32_t bmAtlasUiId = 0;
    std::string bookmarkDir() const;
    void bookmarksLoad();
    void bookmarksSave();
    // The shipped defaults (data/bookmarks -> <exe dir>/default_bookmarks: bookmarks.json + <id>.png). They seed the
    // list when the user has no bookmarks.json yet; bookmarkRestoreDefaults re-adds any default whose id is missing
    // (copying its thumbnail) and returns how many it added, leaving the user's own bookmarks alone.
    static constexpr const char *kBmDefaultsDir = "default_bookmarks";
    int  bookmarkRestoreDefaults();
    int  bookmarkAdd(const std::string &name);           // the current view; returns its index
    void bookmarkUpdate(int i);                          // replace a bookmark's view (and thumbnail) with the current one
    void bookmarkGo(int i);
    void bookmarkFill(Bookmark &b) const;
    void bookmarkApply(const Bookmark &b);
#ifdef __EMSCRIPTEN__
public:
    std::string webWhere() const; // where the app is, for the page that follows a lost one (SatelliteSimBookmarks.cpp)
private:
    void webReturn();
    glm::vec3 webBackDir_{0.0f};               // where webReturn put the eye, the height it is to have there and has now
    float webBackH_ = 0.0f, webBackSet_ = 0.0f;
    int webModeNow() const; // 0 full, 1 Planetarium, 2 Potato: the start menu's answers
#endif
    void bookmarkDelete(int i);
    void bookmarkFormatMeta(Bookmark &b) const;
    void bookmarkRequestThumb(const std::string &id, int delayFrames = 0);
    void bookmarkCaptureThumb(const std::vector<uint8_t> &rgba, uint32_t w, uint32_t h); // finalizeScreenshot
    void bookmarkTick(UIRenderer &ui);                   // buildUI: thumbnail requests and uploads
    bool bookmarkEnsureAtlas(UIRenderer &ui);
    void bookmarkUploadThumb(int slot, const uint8_t *rgba);
    void bookmarkLoadThumb(Bookmark &b);
    int  bookmarkFreeSlot() const;
    void bookmarksDestroy(VkDevice device);
    void buildBookmarksWindow(const UIInput &inp, UIRenderer &ui);

    // ── Issue reports (2026-10-12, SatelliteSimReports.cpp) ────────────────────────────────────────────────
    // An ISSUE is a folder <user data>/reports/<id>/ holding report.json (title, description, status, shots)
    // and one full-resolution PNG per SHOT. A shot is the perf snapshot record + the harness state + the
    // camera's last seconds (the trail) + a one-line note, and its image is the frame presented right after
    // the key press: nothing is paused, settled or reset for it. Save Snapshot (F9) adds a shot to the active
    // issue, New Issue Snapshot (F7) starts another; harness `report` replays one.
    struct ReportPose
    {
        double t, lat, lon, alt, az, el, fov, simT; // t: seconds on the report clock (frame dt summed)
    };
    static constexpr double kReportTrailSeconds = 12.0;
    static constexpr double kReportTrailStepS = 1.0 / 30.0;
    std::vector<ReportPose> reportTrail_;
    double reportClock_ = 0.0;
    float  reportFrameMs_[240] = {};      // the last frames' wall dt (a ring)
    int    reportFrameN_ = 0;
    bool   reportPhotoPrev_ = false;      // last frame was an HQ photo's (its first frame after is the restore: not counted either)
    std::string reportActiveId_;          // the issue new shots go to ("" = the next shot starts one)
    int    reportShotPending_ = 0;        // 1 = a shot into the active issue, 2 = into a new issue
    bool   reportNewKeyPending = false;   // KB_REPORT_NEW
    bool   reportPendingBar_ = true;      // open the note bar for the pending shot (the harness may not)
    std::string reportPendingNote_, reportPendingTitle_;
    // The note bar shown after a shot (title + this shot's note; Enter saves, Esc closes).
    bool   reportBarOpen_ = false, reportBarFocusPending_ = false;
    int    reportBarShot_ = 0;            // 1-based shot the note field edits
    std::string reportBarTitle_, reportBarNote_;
    std::string reportDir() const;
    // What a report's texts may hold (typed, pasted or read from a file: reportSetField and reportsLoad cut to it).
    static constexpr size_t kReportTitleMax = 120, kReportNoteMax = 4000, kReportDescMax = 20000;
    ReportPose reportPoseNow() const;
    void reportTick(float dt);                            // buildUI: the trail, the keys, a pending shot
    bool reportTakeShot(bool newIssue, bool openBar);     // false = the screenshot path is busy (try next frame)
    void reportSetField(const std::string &id, int shot, const char *key, const std::string &value); // shot 0 = the issue
    void buildReportBar(const UIInput &inp, UIRenderer &ui);
    // The bar must never trap the player: it opens unfocused when a movement key or the look button is held,
    // gives the keyboard back on a right-click (look) as on a click elsewhere, and stays up unfocused for
    // reportBarTimer_ seconds (Enter or a click focuses the note). onKey asks reportBarKey first.
    float  reportBarTimer_ = 0.0f;
    bool   reportBarCloseOnCommit_ = false;   // Enter / Esc in a field: close the bar, not just the edit
    bool   reportBarKey(int key, int action);  // true = consumed

    // ── The outbox (step 2): the Issue reports window ──────────────────────────────────────────────────────
    // The list is a light copy of every report.json under reportDir() (texts, shot notes, pins: never the
    // records). It is reloaded in reportTick, BEFORE any layout, whenever reportsDirty_ is set: Clay keeps
    // pointers into it (thumbnail UIImages, strings) until the frame is recorded, so nothing may grow or shrink
    // it later in the frame — the window's New / Delete are queued in reportOp_ for the next tick.
    struct ReportShotInfo
    {
        int n = 0;
        std::string note, image;
        char meta[2][64] = {};         // "2036-11-22 02:06 UTC", "34.05 N 118.24 W  1.2 km"
        bool hasPin = false;
        float pinX = 0.0f, pinY = 0.0f; // 0..1 across the image, from its top left
        bool hasRect = false;          // an area of the frame (drag on the image): shot_NN_crop.png holds it
        float rectX = 0.0f, rectY = 0.0f, rectW = 0.0f, rectH = 0.0f;
        int imgW = 0, imgH = 0;
        int cell = -1;                 // thumbnail cell in the atlas, -1 = none yet
        bool thumbTried = false;       // its image file was read (and failed, if cell is still -1)
        bool onScreen = true;          // its thumbnail box was inside the scroll view last frame (only those get cells)
        UIImage img;
    };
    struct ReportIssueInfo
    {
        std::string id, title, description, category, status, resolution;
        char resLine[160] = {};        // "Resolved in 1a2b3c4 by <who>, 2026-10-13 04:00" (tools/harness/reports.py resolve)
        std::vector<ReportShotInfo> shots;
        char line[96] = {};            // "3 shots   clouds   open"
    };
    std::vector<ReportIssueInfo> reportIssues_;
    bool reportsLoaded_ = false, reportsDirty_ = false;
    // The report text field being edited (title, description or a shot's note), so its text is saved even when
    // the field is not drawn again to take its commit (Back, another issue, Export, the window closed):
    // reportFlushEdit writes the live (or committed, not yet applied) text into report.json.
    struct ReportEditTarget
    {
        uint32_t id = 0;               // the field's Clay id
        std::string issue, field;      // "title" / "description" / "note"
        int shot = 0;                  // n, for a note
        size_t maxLen = 0;
        bool trim = false;             // a textArea: trailing newlines / spaces dropped as it does
    } reportEditTarget_;
    void reportNoteEditTarget(uint32_t id, const std::string &issue, int shot, const char *field, size_t maxLen, bool trim);
    void reportFlushEdit();
    WindowChrome rpChrome;
    bool hovRpClose = false, hovTimeReport = false;
    std::string reportViewId_;          // the issue the window shows ("" = the list)
    int  reportViewShot_ = 0;           // its shot in the large preview (n)
    std::string reportPreviewKey_;      // "<id>/<n>" the atlas's preview region holds
    bool reportPreviewOk_ = false;
    UIImage reportPreviewImg_;
    std::string reportDeleteArmed_, reportStatus_;
    struct ReportOp
    {
        int kind = 0;                   // 1 delete issue, 2 delete shot, 3 new issue from this view
        std::string id;
        int shot = 0;
    } reportOp_;
    std::string reportThumbPath_;       // finalizeScreenshot: also write this frame's thumbnail here
    // One atlas, registered once with the UI: a 1024 x 576 preview at its top left, thumbnail cells in the rest.
    static constexpr int kRpAtlas = 2048, kRpPrevW = 1024, kRpPrevH = 576, kRpThumbW = 256, kRpThumbH = 144;
    static constexpr int kRpCells = 16 + 80; // 4 x 4 right of the preview, 8 x 10 below it
    struct ReportCell
    {
        std::string key;                // "<id>/<n>"
        uint64_t used = 0;              // reportCellClock_ when last drawn
    } reportCells_[kRpCells];
    uint64_t reportCellClock_ = 0;
    VkImage rpAtlasImg = VK_NULL_HANDLE;
    VmaAllocation rpAtlasMem = VK_NULL_HANDLE;
    VkImageView rpAtlasView = VK_NULL_HANDLE;
    VkSampler rpAtlasSampler = VK_NULL_HANDLE;
    uint32_t rpAtlasUiId = 0;
    void reportsLoad();
    ReportIssueInfo *reportFind(const std::string &id);
    void reportWriteThumb(const std::vector<uint8_t> &rgba, uint32_t w, uint32_t h); // finalizeScreenshot
    bool reportEnsureAtlas(UIRenderer &ui);
    void reportUpload(int x, int y, int w, int h, const uint8_t *rgba);
    void reportThumbTick(UIRenderer &ui);                 // lazy thumbnails + the preview, a file per frame
    void reportGo(const std::string &id, int shot, bool withSettings);
    void reportSetPin(const std::string &id, int shot, bool set, float x, float y);
    // The area of a shot's frame the problem is in (0..1 from the image's top left), and its full-resolution
    // crop beside the shot's PNG (shot_NN_crop.png: what a reader of the report looks at first).
    void reportSetRect(const std::string &id, int shot, bool set, float x, float y, float w, float h);
    bool  rpMarkDrag_ = false;          // a press on the shot's frame: a click = the pin, a drag = the area
    float rpMarkX0_ = 0.0f, rpMarkY0_ = 0.0f;
    TextAreaDraw rpMarks_;              // the pin, the area and the rubber band, drawn over the frame
    void reportDeleteIssue(const std::string &id);
    void reportDeleteShot(const std::string &id, int shot);
    void reportsDestroy(VkDevice device);
    // Step 3: one file to send. <user data>/report_exports/<id>.zip (stored, not compressed: the PNGs already
    // are) = the issue's folder + log_tail.txt (the session log's end, the exe / user folders redacted).
    // Returns the zip's path, "" on failure (reportStatus_ says why). An open issue becomes "sent".
    std::string reportExportZip(const std::string &id);
    void buildReportsWindow(const UIInput &inp, UIRenderer &ui);
    // applySettingsJson's range guards. A report replay sets settingsRawImport_, so a value typed past its
    // range in dev mode (devUnboundedValues) comes back as it was saved.
    bool settingsRawImport_ = false;
    template <class T>
    T settingClamp(T v, T lo, T hi) const { return settingsRawImport_ ? v : std::clamp(v, lo, hi); }

    // ── HUD text entry (2026-10-03): the time bar's UTC clock, latitude, longitude and altitude ────────────
    bool setSimTimeFromText(const std::string &text);    // "2036-11-22 02:06", "02:06:30" (today), ISO; false = unparsed
    bool setLatLonFromText(const std::string &text, bool isLat); // "34.05", "34.05 S", "34.05, -118.24"
    bool setAltitudeFromText(const std::string &text);   // in the HUD's unit (km / mi), or with m/km/ft/mi
    void setObserverLatLon(double latDeg, double lonDeg);

    // ── Places (2026-12-02, SatelliteSimPlaces.cpp): the bottom bar's Look up field + nearest-place label ─────
    // One index of cities (data/cities.tsv, GeoNames), reflector sites (the loaded reflector_targets.json) and
    // launch sites (launches.json "sites"), built on first use. placesTick (each frame) refreshes the nearest-place
    // label at 4 Hz once the observer moved, and lands a look-up on the GPU's ground a few frames after the jump.
    struct PlaceIndex;                         // (opaque; shared_ptr so the incomplete type can be destroyed here)
    std::shared_ptr<PlaceIndex> places_;
    char nearestPlaceName_[48] = {};           // the label ("" = hidden: above kNearestPlaceMaxAltM, or nothing near)
    char nearestPlaceDist_[16] = {};           // "4 km" ("" under 1 km)
    char nearestPlaceTip_[160] = {};           // the tooltip: full name, region / country, kind
    float nearestPlaceAge_ = 1e9f;             // seconds since the last recompute
    float nearestPlaceScanUs_ = 0.0f;          // the last recompute's scan, microseconds (harness state)
    glm::dvec3 nearestPlaceAt_{0.0};           // the observer's unit vector at the last recompute
    bool  lookupOpen_ = false;                 // the Look up panel is open over the magnifier (SatelliteSimUI.cpp)
    bool  hovLookupBtn_ = false;
    float lookupNotFoundT_ = 0.0f;             // > 0: the field reads "Not found" (seconds left)
    int lookupGroundFrames_ = 0;               // > 0: frames until the look-up's altitude is re-based on the GPU ground
    double lookupLat_ = 0.0, lookupLon_ = 0.0; // where the last look-up went (the refine checks we are still there)
    static constexpr float kLookupAglM = 200.0f;            // a look-up lands this far above the ground
    static constexpr float kNearestPlaceMaxAltM = 100000.0f; // the label shows below this altitude (MSL)
    static constexpr double kNearestPlaceMaxKm = 500.0;     // ... and when the nearest place is this close
    void placesEnsure();
    void placesTick(float dt);
    bool lookupPlace(const std::string &query, std::string *went = nullptr); // false = nothing matched
    struct PlaceHit { int idx = -1; std::string name; };
    void placeSearch(const std::string &query, int most, std::vector<PlaceHit> &out); // best first
    void placeGo(const PlaceHit &hit);
    void placeGoTo(double lat, double lon, float floorM, float aglM);
    bool lookupOnGround(float now);
    float lookupEye_ = -1.0f;                  // the eye's height as the last look-up set it

    // ── ECI → ENU rotation (updated each frame in updatePositions) ────────────
    // Encodes the surface-fixed observer's local frame in ECI coordinates.
    glm::vec4 eci2enuX{1, 0, 0, 0}; // East  basis in ECI
    glm::vec4 eci2enuY{0, 1, 0, 0}; // North basis in ECI
    glm::vec4 eci2enuZ{0, 0, 1, 0}; // Up    basis in ECI

    // ── Sun + observer state (updated each frame in updatePositions) ──────────
    glm::vec3 sunDirECI{1, 0, 0};    // unit vector from Earth toward Sun in ECI
    glm::vec4 sunDirENU{0, 1, 0, 0}; // sun direction in ENU (xyz), w = sin(elevation)

    // ── Refraction, mirages and optical turbulence (2026-10-26, SatelliteSimRefraction.cpp, Refraction.h) ──
    bool  refrEnabled = true;       // refraction.enabled: the Sun's disc and the stars bent by the air's profile
    float refrMirage = 1.0f;        // refraction.mirage: x the surface layer's and the inversion's temperature steps
    float refrTurbulence = 3.0f;    // refraction.turbulence: x Cn^2 (shimmer, the stars' twinkle and jitter) (was 1, 2026-12-22 bake)
    float refrDispersion = 1.0f;    // refraction.dispersion: x the physical dispersion (the green rim)
    float sunDiscGain = 1.0f;       // refraction.sun_disc_gain: x the Sun disc's physical radiance
    float furySpotMsh = 12000.0f;   // refraction.fury_spot_msh: the Sun's Fury's sunspot group, millionths of the hemisphere (fillSunspots)
    float refrForceDt = -100.0f;    // refraction.force_sea_air_dt: < -50 = from place and time (K)
    float refrForceInvZ = -1.0f;    // refraction.force_inversion_m: < 0 from place and time, 0 none, > 0 its height (m)
    float refrForceInvDT = 2.0f;    // refraction.force_inversion_dt (K, with force_inversion_m > 0)
    float refrForceInvDz = 15.0f;   // refraction.force_inversion_dz (m)
    refr::Table refrTable;
    refr::Profile refrProfileUsed;
    std::future<refr::Table> refrJob;
    refr::Profile refrJobProfile;
    std::chrono::steady_clock::time_point refrLastStart{};
    std::vector<glm::dvec2> refrInv;     // (true, apparent) elevation of the primary image, ascending
    GpuRefraction refrGpu{};
    double refrSunR = 0.0, refrSunVis = 1.0;
    int sunspotGroups = 0;   // fillSunspots: the groups sent this frame
    std::atomic<float> refrBuildMs{0.0f};
    std::atomic<int> refrBuilds{0};
    refr::Profile refrProfileAt(double simT) const;
    void updateRefraction();
    void fillSunspots(double simT);
    void fillCorona(double simT);          // SatelliteSimCorona.cpp: refrGpu.cor* (the corona's structure now)
    nlohmann::json coronaJson() const;     // harness `corona`
    int coronaStreamers = 0, coronaCmes = 0;
    // The coronagraph's radial display lift (the inertial lock's occulter): x r^this, as coronagraph images are
    // displayed (the K corona falls ~1000x from 2 to 9 radii). settings photometry.corona_display_lift (no UI).
    float coronaDisplayLift = 1.2f;
    void refrDerive();                          // the inverse map and the Sun's quantities, from refrTable
    bool refractEnu(glm::vec3 &enu, float &aoa, float &scint) const;   // a source at infinity: false = below the apparent horizon
    nlohmann::json refractionJson() const;
    glm::vec3 obsECI{0, 0, 6371000}; // observer ECI position (meters)

    // ── Planets (updated each frame in updatePositions/updatePlanets) ─────────
    PlanetState planetStates[kPlanetCount]{};                                // ephemeris; direction/distance/phase
    bool planetEnabled[kPlanetCount] = {true, true, true, true, true, true}; // per-planet toggle
    bool showPlanets = true;                                                 // global toggle, settings-persisted
    bool planetDiscs = true;          // resolved planet discs (settings planets.resolved_discs)
    float planetDiscGain = 1.5f;      // x their physical surface brightness (planets.disc_gain)
    PlanetView planetView[kPlanetCount]{};
    GalileanState galilean[kGalileanCount]{};
    int selectedPlanetIndex = -1;                                            // index into planetStates[]/kPlanetNames[], -1 = none selected;
                                                                             // mutually exclusive with selectedSatIndex (see its declaration)

    // ── Sky-background sun-glare gate (hysteresis state, not persisted) ───────
    // Eased toward its per-frame target in recordCompute(), right after updatePositions() and
    // before updateStars(). Consumed by updateStars() (folded into nightFactorEff) and pushed to
    // sat_sky.frag via SatDrawPC for the Milky Way. See recordCompute() for the target/easing
    // logic and rationale (asymmetric fast-dim/slow-recover rates).
    float skyGlareEased = 1.0f;

    // ── TargetedReflector ground targets ──────────────────────────────────────
    // S1 (RELEASE_v1_1_PLAN.md): real solar-farm sites loaded from reflector_targets.json (falls
    // back to random points — see loadReflectorTargets()), stored as unit ECEF vectors. Rotated to
    // ECI each frame in updatePositions; filtered to those on the night side.
    // kNumReflectorTargets is a CAPACITY (buffer sizing), not the real count — see
    // reflectorTargetCount below. Modders can supply anywhere up to this many sites.
    static constexpr int kNumReflectorTargets = 201;
    // Real number of loaded targets this run (<= kNumReflectorTargets); set by loadReflectorTargets()
    // /generateReflectorTargetsRandomFallback(). Only [0, reflectorTargetCount) of the arrays below
    // are meaningful — entries beyond it are zero-initialized and never read.
    int reflectorTargetCount = 0;
    // Index into the loaded array that's the observer-spawn pin (reflector_targets.json's
    // "observer_spawn": true entry, or index 0 in the random fallback) — -1 if somehow neither
    // path set one. Purely informational/logging today; the pin works simply by being a real,
    // correctly-populated entry like any other (see loadReflectorTargets()'s doc comment for the
    // bug this replaced: index 0 used to be silently left as a degenerate zero-vector).
    int reflectorObserverSpawnIdx = -1;
    // reflectorActiveCount (S1's per-frame night-side compaction count) was removed 2026-08-06 —
    // sat_orbit.comp now scans all reflectorTargetCount targets itself each frame, gating night-
    // side per-candidate from the live/eval-time sun direction instead of relying on a CPU-
    // precompacted subset. See sat_orbit.comp's TargetedReflector block and CLAUDE.md.
    glm::vec3 reflectorTargetsECEF[kNumReflectorTargets]{}; // unit ECEF, set by initConstellation
    // Real ground radius per target (C12 follow-up #18) — kEarthRadius + actual terrain elevation
    // at that target's lat/lon, looked up once via earthElevCpu when targets are generated
    // (buildOrbits() runs after createGlowResources() has loaded earthElevCpu — see init()'s call
    // order). Fixes targets on any elevated terrain (mountains, plateaus) being placed at the
    // sea-level sphere, which put the "ground" endpoint of every beam-related ray for that target
    // underground. Defaults to kEarthRadius (sea level) if earthElevCpu isn't available for
    // whatever reason. Consumed by updatePositions() in place of the bare kEarthRadius constant
    // when converting reflectorTargetsECEF to a real ECI position.
    float reflectorTargetsRadiusM[kNumReflectorTargets]{};
    float reflectorTargetWeight[kNumReflectorTargets]{}; // demand weight for findWinner (solar capacity > daylight > pin)
    int beamSiteConverged[kNumReflectorTargets]{}; // converged beams per site, last beam readback (harness `beams`)
    glm::dvec3 beamSiteDirEcef[kNumReflectorTargets]{}; // their summed ground->satellite directions (ECEF)
    // Per-site local ENU frame (2026-08-12), computed once alongside the radius above and never
    // changed after — a target site is fixed in ECEF, so its own local East/North/Up frame is too.
    // Used ONLY by the cloud-light build's direction bucketing: quantizing a beam's approach
    // direction in the SITE's frame (rather than the observer's) makes a beam's bucket a pure
    // function of its own geometry — observer-independent, so panning/flying the camera cannot
    // repartition a cluster. Purely an internal quantization frame, so it deliberately does NOT
    // have to match terrain.glsl's enuBasis() convention; unlike that one it guards the polar
    // degeneracy, since a NaN here would silently poison a bucket index.
    glm::vec3 reflectorSiteEnuX[kNumReflectorTargets]{};
    glm::vec3 reflectorSiteEnuY[kNumReflectorTargets]{};
    glm::vec3 reflectorSiteEnuZ[kNumReflectorTargets]{};
    // What each target is FOR (2026-10-02, reflector_targets.json "kind"): only Solar is drawn on the
    // terrain (a PV array, see GpuSolarSite); Agriculture and Daylight (polar towns) are plain ground.
    enum class ReflectorKind : uint8_t { None, Solar, Agriculture, Daylight };
    ReflectorKind reflectorKind[kNumReflectorTargets]{};
    double reflectorLatDeg[kNumReflectorTargets]{}, reflectorLonDeg[kNumReflectorTargets]{};
    float  reflectorSolarAreaM2[kNumReflectorTargets]{};   // panel-park area (capacity x 2.2 ha/MW, or area_km2)
    bool   reflectorSolarTracker[kNumReflectorTargets]{};  // single-axis N-S trackers, else fixed tilt
    float  reflectorTrackerAngle[kNumReflectorTargets]{};  // eased tracker angle (rad, + = toward east)
    bool   solarArraysEnabled = true;                      // settings: terrain.solar_arrays
    std::string reflectorName[kNumReflectorTargets];       // reflector_targets.json "name" (the Reflectors tab)

    // ── The reflector-site census (2026-11-24, SatelliteSimReflectorSites.cpp) ─────────────────────────────────
    // The main orbit dispatch resolves a mirror's target only for satellites above the observer's horizon, so the
    // beams the CPU reads back are the local ones. The census (sat_orbit_census.comp.spv: sat_orbit.comp compiled with
    // -DSAT_CENSUS) runs the same target choice for every live roster mirror and counts, per site, the sunlit mirrors
    // aimed at it, with their summed directions. It runs only while asked (the Missions window's Reflectors tab, the
    // harness): ~5000 mirrors x 201 targets, one small dispatch after the orbit one; read back two frames later.
    struct GpuReflectorCensus
    {
        uint32_t first, end, mirrors, lit;
        uint32_t site[kNumReflectorTargets];
        int32_t dir[3 * kNumReflectorTargets]; // ECEF site->mirror unit vectors x 1024
    };
    VkBuffer censusBuf = VK_NULL_HANDLE;
    VmaAllocation censusMem = VK_NULL_HANDLE;
    VkDescriptorSetLayout censusDescLayout = VK_NULL_HANDLE;
    VkDescriptorPool censusDescPool = VK_NULL_HANDLE;
    VkDescriptorSet censusDescSet = VK_NULL_HANDLE;
    VkPipelineLayout censusPipeLayout = VK_NULL_HANDLE;
    VkPipeline censusPipeline = VK_NULL_HANDLE;
    int rbCensus = -1;
    void *censusMapped = nullptr;
    bool censusRanS[VulkanContext::kMaxFramesInFlight] = {};    // the slot's frame ran the census (copied it back)
    double censusSimTS[VulkanContext::kMaxFramesInFlight] = {}; // ... at this sim time (J2000 s)
    uint32_t censusFirst = 0, censusEnd = 0; // the roster index range holding site-aiming types
    size_t censusRangeOf = SIZE_MAX;         // satOrbits.size() the range was found for
    uint64_t censusWantFrame = 0;            // run while frameIndex <= this
    void createReflectorCensus(VulkanContext &ctx);
    void destroyReflectorCensus(VkDevice device);
    void recordReflectorCensus(VkCommandBuffer cmd, VulkanContext &ctx, const SatOrbitPC &pc); // after the orbit dispatch
    void reflectorCensusCollect(VulkanContext &ctx);
    // The rows (busiest first) of the last census read back.
    struct ReflectorSiteRow
    {
        int site = -1;
        int mirrors = 0;
        float fromAzDeg = 0.0f, fromElDeg = 0.0f; // the mean beam's direction seen from the site (where it comes from)
        float spreadDeg = 0.0f;                   // ~ how far the beams scatter round it (acos of the mean's length)
        float sunElDeg = 0.0f;                    // the Sun at the site
    };
    std::vector<ReflectorSiteRow> rsRows;
    int rsMirrors = 0, rsLit = 0;  // live mirrors; of them sunlit with a target
    double rsSimT = -1e300;        // the census's sim time (J2000 s); -1e300 = none yet
    uint64_t rsGen = 0;            // censuses collected (the harness waits for a new one)
    bool rsHaveMirrors = true;     // the roster holds site-aiming mirrors at all
    int rsWatchPending = -1;       // a row's Watch clicked this frame (the site), applied after the layout
    void reflectorCensusWant(int frames); // keep the census running for the next `frames` frames
    bool reflectorSiteWatch(int site, std::string &msg); // the row's Watch
    nlohmann::json reflectorSitesJson();
    void buildReflectorSitesTab(const UIInput &inp, UIRenderer &ui);

    // ── Satellite light statistics panel (2026-12-07, SatelliteSimSatStats.cpp) ───────────────────────────────
    // Compiles sat_orbit.comp with -DSAT_STATS (sat_orbit_stats.comp.spv): reuses set 0 read-only and writes
    // per-constellation / elevation / half-mag histograms, angular-speed sums (for survey trail rates), and
    // integrated diffuse flux into set 1 (5 slots: slot 0 = live frame, slots 1..4 = fast GPU sweeps).
    static constexpr uint32_t kSatStatsMaxConst = 64u;
    static constexpr uint32_t kSatStatsElBands  = 5u;
    static constexpr uint32_t kSatStatsMagBins  = 32u;
    static constexpr uint32_t kSatStatsSlots    = 5u;
    struct GpuSatStatsParams
    {
        glm::vec4  moonDirECI_light; // xyz = moonDirECI, w = moonLight
        glm::vec4  skyTerms;         // x = extinctionCoeff, y = daySuppression, z = moonSuppression, w = deltaTLo
        glm::ivec4 meta;             // x = scenNowSec, y = useLightDome, z = pad0, w = pad1
        glm::vec4  lightDome[4];     // 16 azimuth sectors
    };
    struct GpuSatStatsSlot
    {
        uint32_t totalAboveHoriz[kSatStatsMaxConst];
        uint32_t totalSunlit[kSatStatsMaxConst];
        uint32_t physPeakFlare[kSatStatsMaxConst];
        uint32_t skyPeakFlare[kSatStatsMaxConst];
        uint32_t physFluxSum[kSatStatsMaxConst];
        uint32_t physFluxBand[kSatStatsElBands];
        uint32_t physFluxFaintBand[kSatStatsElBands];
        uint32_t padBand[6];
        uint32_t physHist[kSatStatsMaxConst * kSatStatsElBands * kSatStatsMagBins];
        uint32_t skyHist[kSatStatsMaxConst * kSatStatsElBands * kSatStatsMagBins];
        uint32_t physOmegaSum[kSatStatsElBands * kSatStatsMagBins];
        uint32_t skyOmegaSum[kSatStatsElBands * kSatStatsMagBins];
    };
    static_assert(sizeof(GpuSatStatsParams) == 112);
    static_assert(sizeof(GpuSatStatsSlot) == 84544);
    VkBuffer              satStatsParamsBuf  = VK_NULL_HANDLE;
    VmaAllocation         satStatsParamsMem  = VK_NULL_HANDLE;
    VkBuffer              satStatsBuf        = VK_NULL_HANDLE;
    VmaAllocation         satStatsMem        = VK_NULL_HANDLE;
    VkDescriptorSetLayout satStatsDescLayout = VK_NULL_HANDLE;
    VkDescriptorPool      satStatsDescPool   = VK_NULL_HANDLE;
    VkDescriptorSet       satStatsDescSet    = VK_NULL_HANDLE;
    VkPipelineLayout      satStatsPipeLayout = VK_NULL_HANDLE;
    VkPipeline            satStatsPipeline   = VK_NULL_HANDLE;
    int                   rbSatStats         = -1;
    void                 *satStatsMapped     = nullptr;
    uint32_t              satStatsSlotMaskS[VulkanContext::kMaxFramesInFlight] = {};
    struct SatStatsDispatchedSlot
    {
        double   simT = 0.0;
        float    sunElevDeg = 0.0f;
        float    moonElevDeg = 0.0f;
        int      sweepId = 0;      // 0 = live frame, >0 = active sweep generation
        int      sweepIndex = -1;  // sample index inside the sweep
        int      sweepSeries = 0;  // 0 = primary, 1 = winter solstice comparison
        glm::dvec3 obs{0.0};       // a phone's round: the place it is of (else that of the collecting frame)
    };
    SatStatsDispatchedSlot satStatsDispatchedS[VulkanContext::kMaxFramesInFlight][kSatStatsSlots] = {};
    uint64_t              satStatsWantFrame  = 0;
    WindowChrome          satStatsChrome;
    bool                  hovTimeSatStats    = false;
    bool                  hovSatStatsClose   = false;
    struct SatStatsState;
    std::shared_ptr<SatStatsState> satStats_;
    // ── Photo mode: a telescope / camera sensor in photoelectrons beside the eye view (SatelliteSimPhoto.cpp,
    // docs/subsystems/photo-mode.md). Everything lives in PhotoState, made by the first `sensor` command; nothing is
    // allocated and nothing runs until then.
    struct PhotoState;
    std::shared_ptr<PhotoState> photo_;
    void recordPhoto(VkCommandBuffer cmd, VulkanContext &ctx, const SatOrbitPC &livePc); // recordCompute: accumulate
    void recordPhotoView(VkCommandBuffer cmd, VulkanContext &ctx);                       // recordDraw: the viewfinder
    // The eye's picture held over a scene render (photo-mode.md, "The scene in an exposure"): the frame before the
    // render takes the camera is copied before the UI (wantsPreUiCopy / recordPreUiCopy, the image in TRANSFER_SRC) and
    // recordPhotoView draws it while the render runs with the viewfinder off.
    bool photoEyeHoldGrabWanted() const;
    void recordPhotoEyeHoldGrab(VkCommandBuffer cmd, VulkanContext &ctx, VkImage image);
    void destroyPhoto(VkDevice device);
    harness::Status harnessSensor(harness::Active &a);
    // ── BEGIN photo mode, the extended scene (SatelliteSimPhotoScene.cpp; photo-mode.md "The extended scene") ──────
    // The scene (air, clouds, terrain, sea, city lights, aurora, the sky's background, the Milky Way, the zodiacal light)
    // as LINEAR RADIANCE in u (1 u = E_sun / pi = 1.075 mag/arcsec^2 in V) in a float32 image, gnomonic about a boresight
    // of its own. For its frames it takes the frame's camera, a physical gain set (photoSceneApplyGains) and draws
    // sat_sky.frag -DSKY_SENSOR into its target; photoSceneFinish gives everything back. Nothing exists until the first use.
    struct PhotoSceneRequest
    {
        double azDeg = 0.0, altDeg = 90.0;                // the boresight in the observer's ENU frame, degrees
        double rollDeg = 0.0;                             // the image's up turned anticlockwise from the zenith's side
        double fieldWDeg = 60.0, fieldHDeg = 40.0;        // the field the render must cover (the sensor's)
        float preGain = 0.0f;                             // G for the half-float cloud targets; 0 = automatic
        uint32_t flags = 0;                               // kPhotoScene* below
        int settleFrames = 48;                            // frames rendered before the read (the clouds' history)
    };
    static constexpr uint32_t kPhotoSceneEyeGains = 1u;   // the eye's gains and constants: the eye's own HDR at the tap
    static constexpr uint32_t kPhotoSceneNoBackground = 2u;
    static constexpr uint32_t kPhotoSceneNoMilkyWay = 4u;
    static constexpr uint32_t kPhotoSceneNoZodiacal = 8u;
    // 128: the water mirrors the night sky (sat_sky.frag seaNightSky), whatever the sky's own pixels leave out (4: with the
    // counts' starlight the panorama is out of the sky, and in the lake it is the only source).
    static constexpr uint32_t kPhotoSceneMirrorSky = 128u;
    static constexpr uint32_t kPhotoSceneAirglow = 16u;   // render the airglow at half the natural zenith sky (the background gives it up)
    static constexpr double kPhotoSceneUnitMag = 1.075;   // 1 u in mag/arcsec^2 (V): e-/px/s = u x skyElectronsPerPxSec(1.075)
    struct PhotoSceneState;
    std::shared_ptr<PhotoSceneState> photoScene_;
    bool photoSceneBegin(const PhotoSceneRequest &rq, std::string *err = nullptr); // takes the view; false = busy / unsupported
    bool photoSceneBusy() const;                          // settle frames still to render
    bool photoSceneFinish(std::string *err = nullptr);    // reads the target back, restores the eye's view
    // The last render resampled onto a sensor grid of outW x outH covering fieldW x fieldH degrees about the same
    // boresight: RGBA float32, row 0 at the top; rgb in u, a = the surface's distance in m, else -(cloud transmittance).
    bool photoSceneResample(int outW, int outH, double fieldWDeg, double fieldHDeg, std::vector<float> &rgba) const;
    // The last render itself, for a caller that resamples by direction (the exposure hook-up,
    // SatelliteSimPhotoSceneHook.cpp): a pixel of an ENU direction d is c = mat3(skyView) x d, x = (c.x / -c.z /
    // (tan(fovY / 2) aspect) x 0.5 + 0.5) width, y = (-c.y / -c.z / tan(fovY / 2) x 0.5 + 0.5) height (row 0 at the top).
    struct PhotoSceneImage
    {
        uint32_t width = 0, height = 0;
        std::vector<float> rgba; // rgb in u, a = the surface's distance in m, else -(cloud transmittance)
        glm::mat4 skyView{1.0f};
        float fovYRad = 1.0f, aspect = 1.0f, preGain = 1.0f;
        uint32_t flags = 0;
        int frames = 0;
        double msPerFrame = 0.0, readMs = 0.0;
    };
    bool photoSceneImage(PhotoSceneImage &out) const;     // a copy of the last render; false = none
    int photoSceneFramesDone() const;                     // frames the running render has drawn
    void photoScenePoll(VulkanContext &ctx);              // every frame after photoPoll: the renders an exposure waits for
    void photoSceneApplyGains(GpuCloudParams &cp);                    // recordCompute: the CloudParams fill's last word
    // True while the scene render draws for an exposure that draws the city lights as points (SatelliteSimPhotoCity.cpp):
    // the render's ground then hands its glitter to them; altShare = the eye's sprite fade with its height (1 .. 0).
    bool photoCityHandOff(float &altShare) const;
    float photoSceneLutGain() const;                                  // the Sun table's pre-gain (G while a render runs, else 1)
    float photoSceneBeamGain() const;                                 // physical Reflect beam gain (0.25*G while physical render runs, else -1)
    bool photoSceneEnsurePipe(VkPipeline &outPipe);                   // ensures SKY_SENSOR pipeline (dynamic viewport/scissor) for Live View
    void photoSceneReleaseImage();                                    // photo mode closed: its target freed (pipeline kept)
    // The sky background's colour per starSkyLum term (natural, city, Moon, beams) for the sensor render: the photo state's
    // band factors over the Sun's (SatelliteSimPhotoSceneHook.cpp); (1, 1, 1) with no photo state.
    void photoSceneSkyTint(glm::vec4 out[4]) const;
    // The eye's city skyglow colour at luminance 1 (GpuCloudParams::cityGlowTint): photo::cityGlowRgb of the observer's
    // lamp mix (photo::lampMixAt), the same data and 0.25-degree cell as PhotoState::skyColourRefresh, so the eye's dome
    // and a colour frame's skyglow agree in hue. Cached per cell (SatelliteSimPhotoSceneHook.cpp).
    glm::vec3 cityGlowTint() const;
    // Direct unscattered mean lamp colour at luminance 1 (GpuCloudParams::cityLampTint): photo::cityLampMixRgb of the
    // same cell, for direct street-lamp lighting of cloud undersides and rain without Rayleigh blue-shift.
    glm::vec3 cityLampTint() const;
    // The same cell's lamp mix (photo::lampMixAt): x = the LED share, y = the cool-white share of the LEDs. The far city
    // sprites draw their lamps from it (CitySpritePC::lampMix), so their mean is the dome's mix (city_lamps.glsl).
    glm::vec2 cityLampMix() const;
    mutable glm::vec2 cityGlowCell_ = glm::vec2(1e9f);
    mutable glm::vec3 cityGlowTint_ = glm::vec3(1.0f);
    mutable glm::vec3 cityLampTint_ = glm::vec3(1.0f);
    mutable glm::vec2 cityLampMix_ = glm::vec2(0.7f, 0.3f);
    void recordPhotoScene(VkCommandBuffer cmd, VulkanContext &ctx);   // recordPrePass: the SKY_SENSOR draw
    void destroyPhotoScene(VkDevice device);
    harness::Status harnessSensorScene(harness::Active &a);
    // ── Photo mode Live View (SatelliteSimPhotoLive.cpp): GPU-resident 30-60 fps viewfinder & aperture/ISO metering ──
    bool photoLiveActive() const;                                     // live viewfinder rendering this frame (no camera hijack)
    bool photoLiveNeedsSatSnap() const;                               // true when Live View needs sat_orbit.comp to refresh liveSatSnapBuf
    void recordPhotoLiveSatSnap(VkCommandBuffer cmd, VulkanContext &ctx, const SatOrbitPC &orbitPc, bool satOrbitReuse);
    void recordPhotoLive(VkCommandBuffer cmd, VulkanContext &ctx);    // recordPrePass: SKY_SENSOR (flag 64) + stars + sats + 32x24 meter
    void photoLivePoll(VulkanContext &ctx);                           // per-frame host poll: 32x24 meter -> satphoto::meter() + live auto-exposure
    // ── END photo mode, the extended scene ───────────────────────────────────────────────────────────────────────────
    // ── Photo mode camera (SatelliteSimPhotoExport.cpp): frames, sequences, stacks, FITS ──
    void photoPoll(VulkanContext &ctx);                    // every frame after harnessTick: finish exposures, run sequences
    harness::Status harnessSensorCam(harness::Active &a);  // `sensor cam ...`
    // ── Photo mode's video export (SatelliteSimPhotoVideo.cpp; photo-mode.md "Video") ──
    bool photoVideoPoll(VulkanContext &ctx);               // first in photoPoll; true while a run has photo mode
    void photoVideoFrameBegin();                           // (from it) the eye's source: this frame's moment
    void photoVideoClock(double tJ2000);
    float photoVideoDt() const;                            // frameDt: > 0 while the eye's frames are filmed
    bool photoVideoBusy() const;
    bool photoVideoEyeWanted() const;                      // wantsPreUiCopy: this frame is one of the shutter's samples
    bool photoVideoEyeRun() const;                         // recordPhotoView draws nothing over the eye's view
    void recordPhotoVideo(VkCommandBuffer cmd, VulkanContext &ctx);                       // recordCompute, after recordPhoto
    void recordPhotoVideoEye(VkCommandBuffer cmd, VulkanContext &ctx, VkImage image);     // recordPreUiCopy (TRANSFER_SRC)
    void photoVideoDestroy(VkDevice device);
    void photoVideoFinishedToast();
    harness::Status harnessSensorVideo(harness::Active &a); // `sensor video ...`
    // ── end photo mode camera ──
    // ── Photo mode's window (SatelliteSimPhotoWindow.cpp; photo-mode.md "The photo mode window") ──
    // The HUD's photo mode button, KB_PHOTO_MODE (F) and harness `ui open photo` open it. Its state (PhotoWin) is made
    // by the first open, which is also what makes PhotoState when no `sensor` command did: until then photo mode
    // still costs nothing. photoPrefs_ is settings.json's "photo" block as loaded (null = nothing configured: the
    // first open then picks the landscape instrument on a fixed tripod); once the window has been opened the block
    // is written from the live state.
    WindowChrome photoChrome;
    bool hovPhotoClose = false;
    struct PhotoWin;
    std::shared_ptr<PhotoWin> photoWin_;
    nlohmann::json photoPrefs_;
    void photoWindowToggle();                              // the HUD button and the key
    void photoWindowTick();                                // buildUI, after photoPoll: the viewfinder's owner, the export job
    void buildPhotoWindow(const UIInput &inp, UIRenderer &ui);
    void buildPhotoFieldFrame(const UIInput &inp);         // the sensor's field as a thin frame on the eye view
    void photoPrefsLoad(const nlohmann::json &p, bool isPatch); // applySettingsJson: the "photo" block
    nlohmann::json photoPrefsJson() const;                 // buildSettingsJson: null = write no block
    // ── Photo mode's target lookup (SatelliteSimPhotoTargets.cpp; photo-mode.md "Target lookup") ──
    // The index (deep-sky objects, nebula fields, named stars) is built by the first search; photoTargets_ holds it
    // and the popup's state. photoTargetName_ = the last go-to ("" = none): the settings' photo.target.
    struct PhotoTargets;
    std::shared_ptr<PhotoTargets> photoTargets_;
    std::string photoTargetName_;
    void buildPhotoTargetLookup(const UIInput &inp, UIRenderer &ui); // the Pointing group's Target row and its popup
    harness::Status harnessPhotoTarget(harness::Active &a);         // `sensor target find|goto <text>`
    bool photoFrameShown() const;                          // the window shows a frame (panel or full screen): Esc is ours
    bool photoBackToSky();                                 // onKey's Esc: the frame put away (reopened from the window)
    // ── end photo mode's window ──
    void           createSatStats(VulkanContext &ctx);
    void           destroySatStats(VkDevice device);
    void           recordSatStats(VkCommandBuffer cmd, VulkanContext &ctx, const SatOrbitPC &pc);
    void           satStatsCollect(VulkanContext &ctx);
    void           recordSatStatsRound(VkCommandBuffer cmd, VulkanContext &ctx);
    bool           satStatsRoundStale() const;
    void           satStatsRoundDrop();
    void           satStatsWant(int frames);
    struct SatStatsConstLive
    {
        uint32_t aboveHoriz = 0;
        uint32_t sunlit = 0;
        uint32_t visMag6Above20 = 0;
        uint32_t visMag7Above20 = 0;
        uint32_t glintsAbove20 = 0;
        float    peakMag = 99.0f;
        float    medianMagAbove20 = 99.0f;
    };
    bool           satStatsLiveConst(int constIdx, SatStatsConstLive &out) const;
    void           buildSatStatsWindow(const UIInput &inp, UIRenderer &ui);
    void           satStatsStartSweep(int mode);
    void           satStatsPinBaseline(bool clear = false);
    bool           satStatsExportCsv(std::string &outPath, std::string &err);
    bool           satStatsExportJson(std::string &outPath, std::string &err);
    nlohmann::json satStatsJson();
    bool           satStatsConfigure(float magThresh, int elevIdx, int magMode, int groupMode, int instIdx, int tabIdx,
                                     int curveMetric, int xAxisMode);

    // Mirror slew rate for TargetedReflector: maximum degrees the mirror normal
    // may rotate per real second.  Prevents instant snapping when the nearest
    // valid target changes (e.g. a target crosses into daylight and a different
    // one takes over).  The mirror physically slews toward the goal direction.
    static constexpr float kMirrorRotRateDegPerSec = 1.0f;

    // Maximum body roll for KnifeEdge attitude (degrees from nadir-pointing).
    // Real Starlink solar panels counter-rotate around the along-track axis to
    // compensate body roll.  At 80° the panels still receive ~17% of peak
    // irradiance; beyond this the gimbal runs out of range and power drops
    // sharply.  Limits knife-edge effectiveness when the geometry demands >80°.
    static constexpr float kKnifeMaxRollDeg = 80.0f;

    // Per-satellite current mirror normal in ECI (TargetedReflector only).
    // satMirrorNormals (CPU-era placeholder for GPU mirror slew state) and mirrorSnapFrames/
    // requestMirrorSnap() (forced every TargetedReflector mirror to its ideal attitude for a few
    // frames after an event that invalidated persisted GPU lock/slew state) were removed
    // 2026-08-06 — the reversibility rework deleted the persisted state itself, so there is
    // nothing left to snap out of. See sat_orbit.comp's TargetedReflector block.

    // ── Satellite type catalogue (defined once in initConstellation) ──────────
    std::vector<SatelliteType> satTypes;

    // ── Orbital parameters (fixed at init, positions computed by GPU) ─────────
    std::vector<ConstellationConfig> constellations;
    SatOrbitTable satOrbits; // (the pool's entries made on read from kPool: SatOrbitTable)

    // Re-bake satOrbitBuf when the sim has advanced more than this many days from
    // the baked epoch, keeping float deltaT < 7×86400 = 604800 s (float ULP ≈ 0.07 s).
    static constexpr int64_t kOrbitRebakeDays = 7;
    // Epoch at which satOrbitBuf was last baked (two-part, matches simTime representation).
    // uploadSatOrbits() re-bakes if |simDayJ2000 - orbitEpochDay| > kOrbitRebakeDays.
    int64_t orbitEpochDay = 0;
    double orbitEpochSec = 0.0;

    // ── Gamepad state (Xbox controller support, works the same over Bluetooth or USB —
    //    Windows exposes both as an XInput device, which GLFW 3.4's joystick backend already
    //    talks to) ────────────────────────────────────────────────────────────────
    // GLFW joystick id of the active gamepad; -1 = none connected. Re-scanned in pollGamepad()
    // whenever it goes stale (disconnect), so plug-in/plug-out works without a restart.
    int gamepadId = -1;
    GLFWgamepadstate gpState{};                                     // last frame's full state (for held-button checks in recordCompute)
    unsigned char prevGpButtons[GLFW_GAMEPAD_BUTTON_LAST + 1] = {}; // previous frame's buttons, for edge detection

    // Gamepad rebind-capture anti-self-satisfy guard (see pollGamepad's rebind-capture block).
    // The "Bind Pad" click that sets some binding's listeningPad=true happens via the SAME A
    // press pollGamepad's own edge-detect loop would otherwise see as "a fresh button press" one
    // function call later in the same frame — without this, clicking "Bind Pad" with A instantly
    // self-captured A as the new binding, before the player ever got a chance to press anything
    // else. gpRebindListenIdx tracks which keybinding index the snapshot below belongs to (-1 =
    // none); gpRebindHeldAtStart snapshots which buttons were already down the moment that listen
    // session began, and each stays ineligible for capture until seen released at least once.
    int gpRebindListenIdx = -1;
    bool gpRebindHeldAtStart[GLFW_GAMEPAD_BUTTON_LAST + 1] = {};
    float gpMoveFwd = 0.0f, gpMoveRight = 0.0f;       // left stick, deadzoned, [-1,1] — combines additively with WASD
    float gpLookYawDeg = 0.0f, gpLookPitchDeg = 0.0f; // right stick, this-frame look delta in degrees (already dt-scaled)
    // Analog triggers for elevation — deliberately NOT part of the keybindings/gpButton
    // rebind system (triggers are axes, not digital buttons; same reasoning as WASD/sticks
    // not being rebindable). [0,1] pressure, combined via max() with the (still rebindable)
    // digital KB_RAISE_ELEV/KB_LOWER_ELEV state in recordCompute's elevation block, so
    // "pressure corresponds to vertical speed."
    float gpElevRaise = 0.0f, gpElevLower = 0.0f;

    // UC4: which input device produced the most recent activity — set true by pollGamepad() on
    // any stick deflection/trigger pressure/button press, set false by onKey() (any keypress) and
    // buildUI() (mouse click/drag/scroll). Not persisted (a per-session UI nicety, not a
    // preference). Read by buildViewControlsBody() to lead with whichever device the player is
    // actually holding, instead of always listing keyboard first — see RELEASE_v1_1_PLAN.md UC4.
    bool lastInputWasGamepad = false;

    // ── UC4/UC5: gamepad virtual cursor ("cheap 90%" UI navigation) ────────────
    // Explicitly toggled by KB_TOGGLE_CURSOR (default: Menu/Start), not merely "a UI window is
    // open" — the earlier automatic version hijacked the right stick the instant Settings/Controls
    // was open, which fought free-look and dropped new gamepad players straight into cursor mode
    // on first launch (see RELEASE_v1_1_PLAN.md UC5). While the toggle is off, the right stick
    // always drives camera look, UI visible or not. vCursorX/Y start at -1 as a "not yet
    // positioned" sentinel; first activation centers on screen.
    float vCursorX = -1.0f, vCursorY = -1.0f;
    bool vCursorToggled = false; // player-facing on/off state, flipped by KB_TOGGLE_CURSOR
    bool vCursorActive = false;  // this-frame effective state = vCursorToggled && uiVisible
    bool vCursorClick = false;   // A button currently held (level state, like the real lmb App.cpp
                                 // reads from GLFW) — UIRenderer::beginFrame() does its own frame-to-
                                 // frame edge detection into UIInput::lmbPressed, same as the mouse path

    // ── Mouse state / window handle ───────────────────────────────────────────
    GLFWwindow *win = nullptr;
    int windowedX = 100, windowedY = 100;  // saved windowed position (for restore)
    int windowedW = 1280, windowedH = 720; // saved windowed size (for restore)
    bool firstMouse = true;
    double prevX = 0, prevY = 0;
    float dmx = 0, dmy = 0; // accumulated delta for this frame
    // Cinematic drift mode (toggled by KB_CINEMATIC while RMB is held).
    // Mouse adds force to velocity instead of directly rotating; velocity coasts and decays.
    // Mode is cleared automatically when RMB is released.
    bool cinematicMode = false;     // toggle state
    float cinematicYawVel = 0.0f;   // mouse pixels per second driving Rodrigues yaw (x lookSens() = deg/s)
    float cinematicPitchVel = 0.0f; // mouse pixels per second driving elDeg pitch
    bool cinematicActive = false;   // true last frame — used to detect transition-out
    // Look input around a capture change (2026-10-30, issue 20261030_142354): GLFW moves the cursor when RMB capture
    // starts / ends (on release it restores the press position, i.e. a delta of minus the whole drag), and that
    // delta lands in the next frame's dmx. It is discarded for kLookSkipFrames frames after the look button's state
    // or cinematic mode changes.
    static constexpr int kLookSkipFrames = 2;
    static constexpr float kCineLookTauS = 0.12f;      // latched mode: the smoothed look rate follows the mouse rate
    static constexpr float kCineHeldMaxDegS = 360.0f;  // the look's rate while RMB is held, at most
    static constexpr float kCineCoastMaxDegS = 45.0f;  // the coast's rate after RMB is released, at most
    static constexpr float kCineCoastMinDegS = 0.5f;   // a release slower than this does not coast
    int lookSkipFrames_ = 0;
    bool lookHeldPrev_ = false;
    bool cineLatchedPrev_ = false;
    float cineCoastDegS_ = 0.0f; // the coast's rate as released (harness `state` -> camera.cinematic)
    // harness `inertial drag dx= dy= frames= [warp_x= warp_y=]`: a held look (RMB) through the real cinematic look
    // code, dx / dy pixels a frame for `frames` frames, then a release whose cursor jump (warp) is injected next frame
    int harnessDragFrames_ = 0;
    float harnessDragDx_ = 0.0f, harnessDragDy_ = 0.0f, harnessDragWarpX_ = 0.0f, harnessDragWarpY_ = 0.0f;
    bool harnessDragWarpPending_ = false;

    // ── FPS camera mode (2026-11-16, SatelliteSimFps.cpp) ───────────────────────────────────────────────────────
    // Two mouse modes. Menu mode: a free cursor, hold the right button and drag to look. FPS mode: the mouse looks
    // with no button held, the OS cursor hidden and captured (raw motion when supported), a left click picks at the
    // screen centre and the HUD stays drawn but inert. Tab (KB_TOGGLE_CURSOR on the keyboard) toggles; a right
    // press also leaves FPS mode; opening a window or a text entry (console, report bar) and losing window focus
    // force menu mode. fpsMode is the setting (camera.fps_mode, default on); the mode is LIVE outside a playing
    // cinematic (the opening included), and for a player also outside an HQ photo (menu mode meanwhile). The OS cursor is never captured under the harness (the mode is logic only there).
    bool fpsMode = true;
    bool fpsLive_ = false;       // this frame (fpsTick): the FPS mode is in effect
    bool fpsOsCaptured_ = false; // the OS cursor is captured for it (GLFW_CURSOR_DISABLED + raw motion)
    bool fpsFocusedPrev_ = false;
    bool fpsKbCapturedPrev_ = false; // a text field or the console had the keyboard last frame
    uint32_t fpsMaskPrev_ = 0;       // fpsWindowMask() last frame (a window appearing forces menu mode)
    bool fpsLookedThisFrame_ = false; // the FPS look turned the camera this frame (Go to's aim unlock)
    float mouseSensMul = 1.0f;   // controls.mouse_sensitivity: Settings > Controls "Mouse sensitivity" (camera.sensMul)
    float fpsRingT_ = 0.0f;      // the centre ring: seconds shown before its fade
    float fpsRingFade_ = 0.0f;   // seconds of fade left (kFpsRingFadeS when the hold ends)
    std::string fpsLastPick_;    // what the last centre click hit ("" = nothing)
    // The centre ring's timing: a lone FPS click shows it for kFpsRingShowS; a click while it still holds adds
    // kFpsRingAddS to the hold left, capped at kFpsRingMaxS; then a kFpsRingFadeS fade. Its size is fs(kFpsRingDiamPx), its stroke kFpsRingStroke of that.
    static constexpr float kFpsRingShowS = 0.9f;
    static constexpr float kFpsRingAddS = 1.0f;
    static constexpr float kFpsRingMaxS = 5.0f;
    static constexpr float kFpsRingFadeS = 0.3f;
    static constexpr int kFpsRingDiamPx = 12;
    static constexpr float kFpsRingStroke = 0.07f; // x the diameter (fs() floors at 8 px: too thick for a stroke)
    // The selection popup in FPS mode (2026-11-17): the screen centre is its pointer, and only its. A steady dot of
    // kFpsDotDiamPx (scaled as the ring: fs(kFpsRingDiamPx) x kFpsDotDiamPx / kFpsRingDiamPx) marks the centre while
    // the popup is drawn. fpsSelDrawn_ bits 0-3: the popup's Info / Go to / Trace / Track buttons drawn this frame
    // (buildSelActionButton, ids 4-7), kFpsSelPanelBit: the popup itself; fpsSelDrawnPrev_ is last frame's (Clay's
    // boxes are last frame's layout). fpsCentreBtn_: this frame's centre, -2 off the popup, -1 on it between buttons,
    // 0-3 the button (buildUI, before the click).
    static constexpr int kFpsDotDiamPx = 4;
    static constexpr uint32_t kFpsSelPanelBit = 1u << 4;
    uint32_t fpsSelDrawn_ = 0, fpsSelDrawnPrev_ = 0;
    int fpsCentreBtn_ = -2;
    bool fpsPadPressPending_ = false, fpsPadPressNow_ = false; // the pad's select (A / KB_SELECT_SAT) on a popup button
    std::string fpsLastPopupPress_; // what the last FPS click / select pressed on the popup ("" none, "panel", "goto" ...)
    int fpsCentreSelBtn(uint32_t drawn) const; // the centre against the popup boxes of a frame (see fpsCentreBtn_)
    bool fpsCentrePx(float &x, float &y) const; // the window centre in the mouse's coordinates
    void fpsRingFlash();
    // Sticky facts (not persisted): harness `fps state`; hintsTick reads `clicks` and `lookDeg` as running counters.
    struct FpsFacts
    {
        bool leftByTab = false;         // left FPS mode with Tab
        bool leftByRightClick = false;  // left FPS mode with a right click
        bool enteredFromMenu = false;   // entered FPS mode from menu mode (Tab)
        int clicks = 0;                 // FPS-mode left clicks
        double firstClickS = -1.0, lastClickS = -1.0; // glfwGetTime() of the first / last of them
        double lookDeg = 0.0;           // degrees of mouse look turned, either mode
        bool rightDragUsed = false;     // a right-drag look turned the camera in menu mode
    } fpsFacts_;
    enum class FpsWhy { Tab, RightClick, Window, Focus, Harness, Settings, Intro };
    FpsWhy fpsLastWhy_ = FpsWhy::Settings;
    void fpsSet(bool on, FpsWhy why); // the one place the mode changes
    bool fpsLogicLive() const;        // the mode applies this frame (before fpsTick publishes fpsLive_)
    void fpsTick(const UIInput &inp, float dt); // buildUI, before the look block: forced exits, capture, ring
    void fpsApplyCapture();           // the OS cursor follows the mode (never under the harness)
    void fpsCentreClick();            // an FPS-mode left click: the centre pick + the ring
    std::string pickAtScreenCentre(); // KB_SELECT_SAT and the FPS click: one coordinate convention (window size)
    uint32_t fpsWindowMask() const;   // the open windows, the note bar, an event window: one appearing forces menu mode
    void buildFpsRing(UIRenderer &ui);
    // ── Touch and the gyroscope (phone mode only: SatelliteSimTouch.cpp, web/MOBILE.md "Touch and the gyroscope") ──
    struct TouchCam;                       // the gestures' state (that file's own)
    std::shared_ptr<TouchCam> touchCam_;
    TouchCam &touchCam();
    void touchTick(float dt);              // buildUI, after the look block: this frame's fingers and the phone's attitude
    phone::Controls touchControls() const; // the HUD's stick, climb and boost as the movement code reads them; zero off a phone
    phone::Controls touchHeld_{};          // ... and the harness's (`touch move`)
    bool touchGyroSteers();                // the gyroscope is on and the phone's attitude is there (Track or not)
    void touchGyroHold();                  // from here on the phone's axes stay where they are on the Earth (Go to)
    bool touchGyroLive() const;            // the phone's attitude sets the camera (the auto-level keeps off)
    float touchFocalPx(double fovDeg) const;
    glm::dvec3 touchRay(const glm::vec2 &p, double focalPx) const; // a framebuffer pixel's direction, Earth-fixed
    double touchGrab(const glm::vec2 &p0, double f0, const glm::vec2 &p1, double f1, bool headingOnly);
    void touchFly(const glm::vec2 &dPx);
    void touchOrbit(const glm::vec2 &dPx);
    void touchGyroTurn(double rad);        // the heading the phone's attitude counts from, turned (+ = to the right)
    void touchTap(const glm::vec2 &p, double now);
    void touchLongPress(const glm::vec2 &p);
    void touchAsk(bool press, const glm::vec2 &p, double now);
    void touchAnswer();
    void touchTapped(const glm::vec2 &p, double now);
    void touchPressed(const glm::vec2 &p, const glm::dvec3 &ray);
    void touchGyro(float dt);
    std::string touchPick(const glm::vec2 &p);
    // A tap's reach while the pick functions run for one (their coordinates are CSS pixels then); null for a mouse.
    struct TouchPick
    {
        float radiusPx = 0.0f, toCss = 1.0f;   // a satellite's hit radius; framebuffer to CSS pixels
        const std::vector<int> *skip = nullptr; // satellites earlier taps on the spot have given
        static constexpr float kBodyPx = 14.0f; // planets and stars
    };
    const TouchPick *touchPick_ = nullptr;
    std::string placeNameAt(const glm::dvec3 &dirEcef); // the nearest place on the ground (SatelliteSimPlaces.cpp); "" none
    harness::Status harnessTouch(harness::Active &a);
    // harness `mouse move dx= dy= frames=` (deltas the FPS look consumes) / `mouse click left|right`
    int harnessMouseFrames_ = 0;
    float harnessMouseDx_ = 0.0f, harnessMouseDy_ = 0.0f;
    int harnessMouseBtn_ = 0; // 1 left, 2 right: held for one frame (mouseButtonOverride)
    harness::Status harnessFps(harness::Active &a);
    harness::Status harnessMouse(harness::Active &a);
    nlohmann::json fpsStateJson() const;

    // ── Hints (2026-11-17, SatelliteSimHints.cpp; docs/subsystems/ui.md "Hints") ─────────────────────────────────
    // The first run is over (persisted as display.tutorial_done, the key's name from the card tutorial the hints
    // replaced: existing settings files keep it): set when the first run's hint pass completes.
    bool firstRunDone = false;
    // The first run's teaching: one small hint at a time (HintPopup), chosen from what the player has and has not done.
    // The gates are sticky facts since the pass began (an opening's first frame, `hints on|reset`); hintsTick decides
    // (one function), hint_ holds the state (one struct). Every clock is frame time, as the caption clock. A pass runs
    // on a genuine first run (display.tutorial_done false) and after a Replay Intro; it completes (and saves
    // tutorial_done) when the captions have ended, a satellite is selected, the player has moved and hints 9 and 10
    // are done; after that hints 3, 4, 5 and 8 may each fire once more that session. Never under the harness unless
    // `hints on`; never over a playing cinematic, an HQ photo or a hidden HUD.
    // CONTEXTUAL hints (12..19, 2026-11-17 round 2) outlive the pass: each stays armed in every session until its gate
    // is met or it has been offered kHintMaxOffers times, both persisted (hintSaved_: display.hint_gates /
    // display.hint_offers); they take the slot only when no pass hint wants it, after the captions, with no window
    // open and no text entry. Replay Intro (and `hints reset`) clears them; display.hints (Settings > Display) turns
    // every hint off.
    static constexpr int kHintCount = 19;          // hints 1..19 (index 0 = none); 1-11 the pass, 12-19 contextual
    static constexpr int kHintFirstCtx = 12;       // 12 roll, 13 Go to, 14 coronagraph, 15 star lock, 16-19 song gaps
    static constexpr float kHintHandoffS = 1.0f;   // hint 4 (boost) follows hint 2's exit this soon (not kHintGapS)
    static constexpr float kHintSunDeg = 10.0f;    // hint 14: the Sun within this of the view centre ...
    static constexpr float kHintSunS = 4.0f;       // ... this long in total (frame time, this session)
    static constexpr double kHintGeoKm = 35786.0;  // hint 15: the eye above this altitude (GEO)
    static constexpr float kHintNoMusicS = 240.0f; // hints 16-19 with no audible music: one "gap" this often
    static constexpr float kHintGapWindowS = 30.0f; // ... lasting this long (a song gap lasts musicGapS)
    static constexpr float kHintFadeS = 0.3f;      // fade in, fade out
    static constexpr float kHintGapS = 3.0f;       // at least this long between one hint gone and the next
    static constexpr float kHintLingerS = 2.0f;    // a hint fades this long after its gate is met
    static constexpr float kHintIgnoredS = 20.0f;  // a hint ignored this long fades ...
    static constexpr float kHintRestS = 30.0f;     // ... and rests this long
    static constexpr int kHintMaxOffers = 2;       // offered at most this often (not in a never-time-out case)
    static constexpr float kHintMenuShowS = 8.0f;  // hints 9 and 10: done after this long on screen
    static constexpr double kHintLookDeg = 30.0;   // `looked`: degrees of view turned in total
    static constexpr float kHintMoveS = 1.0f;      // `moved`: seconds of movement input in total
    static constexpr float kHintClimbM = 100.0f;   // `climbed`: metres of height changed by elevation input
    static constexpr float kHintStillS = 2.0f;     // hint 5: the view nearly still this long ...
    static constexpr float kHintStillDegS = 3.0f;  // ... turning slower than this (deg/s)
    static constexpr float kHintCentrePx = 24.0f;  // hint 5: a drawn satellite within this of the centre (or its size)
    static constexpr float kHintIdleS = 6.0f;      // hint 6: no input this long
    static constexpr float kHintClickWinS = 5.0f;  // hint 6: two FPS clicks within this
    static constexpr float kHintMenuIdleS = 10.0f; // hint 8: no input this long in menu mode
    static constexpr int kHintBeat = 2;            // nothing before this caption beat begins (15.22 s)
    static constexpr int16_t kHintZ = 27;          // over the windows (10) and notices (25), under the caption (30)
    struct HintGates
    {
        bool looked = false, moved = false, climbed = false, boosted = false, zoomed = false, clicked = false;
        bool leftByTab = false, leftByRightClick = false, returned = false, dragLooked = false, selected = false;
        bool timeBarShown = false, menuBarShown = false; // hints 9 / 10 done
    };
    struct HintLogEntry
    {
        int n;
        float shownS, goneS; // hint clock
        float gateAtS;       // hint clock when its gate was met while it showed (-1 = not)
        const char *how;     // gate | timeout | condition | shown | preempted | suppressed | reset
    };
    struct HintRun
    {
        HintGates g;
        double lookDeg = 0.0; // view turned (the mouse in either mode, the pad's stick)
        float moveS = 0.0f;   // movement input held, in total
        float climbM = 0.0f;  // height changed by elevation input, in total
        float clock = 0.0f;   // since the pass began
        float movingS = 0.0f; // moving now: seconds without a break (0 = not moving)
        float sinceMoveS = 1e9f;
        float idleS = 0.0f, menuIdleS = 0.0f, stillS = 0.0f;
        bool everMenu = false; // in menu mode at some point of the pass
        float clickAt[8] = {};
        int clickN = 0;        // recent FPS clicks (ring of hint-clock times)
        // last frame's values, for edges (primed = they hold a frame)
        bool primed = false;
        int fpsClicksPrev = 0, selPrev = -1, timeIdxPrev = 0;
        double lookFactsPrev = 0.0;
        bool pausedPrev = false, reversePrev = false, padMenuPrev = false;
        bool winPrev[4] = {};
        float azPrev = 0.0f, elPrev = 0.0f;
        // the slot
        int cur = 0;           // the hint on screen (0 = none)
        float curS = 0.0f;     // seconds up
        float alpha = 0.0f;
        bool leaving = false;  // fading out
        const char *leaveHow = "";
        float gateS = -1.0f;   // seconds since its gate was met while up (-1 = not met)
        bool forced = false;   // `hints force`: pinned, full alpha, no rules
        int preempt = 0;       // shown as soon as the slot is free, no gap (hint 6 answering two clicks)
        float freeAt = -1e9f;  // hint clock when the slot last emptied
        int offers[kHintCount + 1] = {};
        float restUntil[kHintCount + 1] = {};
        bool retired[kHintCount + 1] = {}; // its gate met before it ever showed
        bool postFired[kHintCount + 1] = {};
        float upS[kHintCount + 1] = {};    // seconds on screen in total (hints 9 / 10: done at kHintMenuShowS)
        int place = 0;         // 0 bottom centre, 1 above the caption, 2 above LeftPanel, 3 above RightPanel
        std::string seen;      // the hints shown, in order: "1,6,7"
        std::vector<HintLogEntry> log;
        // contextual (12-19): this session's clocks
        float sunS = 0.0f;     // hint 14: seconds with the Sun near the view centre
        float silentS = 0.0f;  // hints 16-19: seconds without audible music (a "gap" at kHintNoMusicS)
        float fakeGapS = 0.0f; // a timer gap's (or `hints gap`'s) seconds left
        bool gapPrev = false;  // a gap open last frame (its start is an edge)
        bool gapUsed = false;  // this gap has offered its one hint
        float sunDeg = 180.0f; // last tick: the Sun's angle from the view centre (180 = down / behind the Earth)
        bool audible = false, songGap = false, gapOpen = false; // last tick: music audible, between two tracks, a gap
    } hint_;
    // Contextual hints' persisted state (display.hint_gates / display.hint_offers, by name: kHintCtxNames).
    struct HintSaved
    {
        bool met[kHintCount + 1] = {};
        int offers[kHintCount + 1] = {};
    } hintSaved_;
    bool hintsEnabled = true;     // display.hints: Settings > Display "Show hints"
    bool hintSaveDirty_ = false;  // a saved gate or count changed: saveSettings at the end of hintsTick
    bool hintsHarnessOn_ = false; // `hints on` (a harness run keeps hints off otherwise)
    int hintsPass_ = -1;          // -1 undecided (first frame), 0 none, 1 a pass running, 2 complete
    // Signals the movement block (recordCompute) and the input paths leave for hintsTick.
    bool hintMoveIn_ = false, hintBoostIn_ = false, hintZoomIn_ = false, hintInputIn_ = false;
    bool hintRollIn_ = false;     // Z / C rolled the camera (the horizon free)
    bool hintShotIn_ = false;     // a screenshot or an HQ photo was taken (requestScreenshot / requestPhoto)
    float hintClimbM_ = 0.0f;
    float harnessScrollY_ = 0.0f;   // harness `mouse scroll dy=`: wheel notches for the next frame's zoom
    bool introCaptionBuilt_ = false; // buildIntroOverlay declared CineCaption this frame
    bool hintDrawnPrev_ = false;     // HintPopup declared last frame (its Clay box is that layout's)
    int hintDrawnPrevN_ = 0;
    char hintKeyBuf_[4][24] = {};    // this frame's keycap labels (Clay reads them after buildUI)
    struct HintPart
    {
        const char *s;
        bool key;
    };
    void hintsReset(bool all = false);       // a new pass (an opening's first frame, `hints reset|on`); all: the
                                             // contextual hints' saved gates and counts too (Replay Intro)
    void hintsCtxGates();                    // the contextual gates (every frame, hints on or off)
    void hintsLoadSaved(const nlohmann::json &d); // display.hint_gates / hint_offers
    nlohmann::json hintsSavedGatesJson() const;
    nlohmann::json hintsSavedOffersJson() const;
    void hintsPrime();                       // the edges' last-frame values from now
    void hintsNoteFps(bool on, FpsWhy why);  // fpsSet: the mode's edges (left by Tab / right click, returned)
    void hintsTick(const UIInput &inp, float dt); // buildUI, after the look block: gates, signals, the scheduler
    void buildHints(const UIInput &inp, UIRenderer &ui);
    bool hintMenuMode() const;               // menu mode as the hints see it (a pad player: the virtual cursor)
    bool hintSatAtCentre() const;
    int hintParts(int n, bool pad, bool menu, HintPart *out, char (*keys)[24]) const; // keycaps and text
    std::string hintText(int n, bool pad, bool menu) const;
    nlohmann::json hintsStateJson() const;
    harness::Status harnessHints(harness::Active &a);

    // ── Event windows (2026-11-17, SatelliteSimEventWindows.cpp; docs/subsystems/sky-events.md "Event windows") ──────
    // One modal window in the centre (a banner, a title, a short text, one button) when the RUNNING clock crosses a story
    // event's moment (either way; the state events forward only), or a Watch takes the player to it. A clock that is SET
    // past an event shows nothing: eventWinAdvance tells the two apart in one place (the clock after last frame's
    // advance vs before this one's). The explode warning (the first breakup before the Sun's Fury) is the same window
    // with three buttons. The rows are kEventWinDefs (the .cpp): adding an event is a row.
    struct EvOcc
    {
        int def = -1;     // the row of kEventWinDefs, or kEvWarn (the explode warning)
        double t = 0.0;   // its moment (J2000 s)
        int flag = 0;     // lunar eclipse: 1 = total
    };
    static constexpr int kEvWarn = 1000;
    struct EvMoments
    {
        double lo = 0.0, hi = 0.0;        // the range the lunar eclipses cover
        std::vector<double> lunarT;
        std::vector<uint8_t> lunarTotal;
        double solarT = -1.0;             // the 2041-04-30 total solar eclipse (greatest eclipse)
        double cometInT = -1.0;           // the Great Comet crosses Mars's orbit inbound
        double cometEarthT = -1.0;        // its closest approach to the Earth
    };
    struct EventWinRun
    {
        bool open = false;
        EvOcc cur;
        std::vector<EvOcc> queue;    // events at the same moment as the open one, shown after it
        int warnSat = -1;            // the explode warning: the satellite and the breakup kind
        uint8_t warnKind = 0;
        bool prevPaused = false;     // the warning restores the clock it found
        int prevScale = 0;
        float prevDir = 1.0f;
        double lastT = 0.0;          // the clock after last frame's advance
        bool lastValid = false;
        // Shown with the clock before their moment (a Watch's landing, a backward crossing, the second of a queued pair,
        // a share's snap back over one): the running clock crossing one of them next is the same showing.
        std::vector<EvOcc> watched;
        // The Kessler state events: the first collision's time (a scan of the event log), the share destroyed (a sliced
        // walk of the roster's dead seconds).
        size_t colScan = 0;
        uint32_t colRev = 0xFFFFFFFFu;
        const void *colSrc = nullptr;
        double firstColT = 1e300;
        size_t walkI = 0;
        bool walkActive = false;
        int32_t walkSec = 0;
        size_t walkN0 = 0, walkDead = 0;
        bool walkPrevValid = false;  // the last finished walk, with the clock running forward since it
        double walkPrevFrac = 0.0;
        double destroyedFrac = -1.0; // the last finished walk's share (-1 none yet)
        std::vector<std::string> log; // "<id> <how> <utc>" per showing (harness)
        std::vector<EvOcc> recent;    // the last 16 shown (a share's snap back over one of them: not shown again)
        int shown = 0;
        std::string lastHow;
        int lastChoice = 0;
    } evw_;
    bool eventWinEnabled = true;      // Settings > Sky > EVENTS "Event windows" (sky_events.windows)
    bool eventWinHarnessOn_ = false;  // a harness run keeps the windows and the explode warning off until `events on`
    std::future<EvMoments> evMomentsJob_;
    EvMoments evMoments_;
    bool evMomentsValid_ = false;
    // The banner (one 960 x 320 image, re-filled from assets/events/<id>.png when a window opens).
    static constexpr int kEvBannerW = 960, kEvBannerH = 320;
    VkImage evBannerImg_ = VK_NULL_HANDLE;
    VmaAllocation evBannerMem_ = VK_NULL_HANDLE;
    VkImageView evBannerView_ = VK_NULL_HANDLE;
    VkSampler evBannerSampler_ = VK_NULL_HANDLE;
    uint32_t evBannerUiId_ = 0;
    bool evBannerFailed_ = false;
    bool evBannerHas_ = false;        // the open window's art is loaded (else the placeholder)
    std::string evBannerFor_;         // the id whose art is in the image
    UIImage evBannerEl_;
    bool eventWinLive() const;                          // on, and nothing suppresses it (opening, cinematic, video, photo)
    void eventWinAdvance(double tBefore, double tAfter); // recordCompute, after the clock moved: crossings, state events
    void eventWinOnSkyWatch(const sky::Event &e);       // skyEventWatch: the Watch landed on an event
    void eventWinTakenTo(const char *id, double tNear); // a Watch / the warning's third option landed on row `id`
    void eventWinOpen(const EvOcc &o, const char *how);
    bool eventWinBack();                                // the phone's Back
    void eventWinChoose(int choice);                    // the button (1 = acknowledge / Yes, 2 = No, 3 = the Sun)
    void eventWinMomentsOf(int def, std::vector<EvOcc> &out) const; // every known moment of a row
    void eventWinMomentsTick(double now);               // the moments' worker (lunar eclipses by range)
    void eventWinKesslerTick(double now, bool forward); // the state events
    bool explodeWarnNeeded() const;                     // this breakup would be the first one before the Sun's Fury
    void infoExplodeNow(int sat, uint8_t kind);         // the breakup itself (infoExplodeSelected after the warning)
    bool eventWinBanner(UIRenderer &ui, const char *id); // fills the banner from assets/events/<id>.png (false: placeholder)
    void eventWinDestroy(VkDevice device);
    void buildEventWindow(const UIInput &inp, UIRenderer &ui);
    nlohmann::json eventWinStateJson() const;
    harness::Status harnessEvents(harness::Active &a);

    // Fine (slow) movement mode — flipped by KB_MOVE_FINE (dispatchKeyAction). A toggle rather
    // than a held modifier (unlike KB_MOVE_BOOST): holding a stick-click down while also using
    // that same stick to move is uncomfortable, so a single press latches slow movement on/off.
    // Cleared whenever KB_MOVE_BOOST (sprint) is active — the two are contradictory intents.
    bool fineMoveToggled = false;

    // Look-axis inversion (persisted, Settings > Controls). Applied where the frame's mouse
    // dmx/dmy and the gamepad right-stick look deltas are CONSUMED, not at the input callbacks —
    // so the raw accumulators and the gamepad virtual-cursor path (which reuses the right stick)
    // stay untouched.
    bool invertMouseX = false;
    bool invertMouseY = false;
    bool invertPadX = false;
    bool invertPadY = false;

    // ── UI hover state (one-frame lag) ────────────────────────────────────────
    std::vector<bool> hovConst;           // one entry per constellation; sized in loadDefinitions()
    std::vector<bool> hovHighlightConst;  // highlight button hover state, parallel to hovConst
    // Settings > Constellations (2026-10-20): session state of the grouped list.
    std::unordered_map<std::string, bool> constGroupOpen_; // by category; absent = folded
    int constListOpen_ = -1;                                // the List entry whose members are shown
    int constListPage_ = 0;
    std::string constListFilter_;
    std::deque<std::string> constUiText_;                   // this frame's formatted strings (Clay keeps pointers)
    bool hovShowPlanets = false;          // "Show planets" global toggle hover state
    bool hovPlanetBtn[kPlanetCount] = {}; // per-planet ON/OFF toggle hover state
    bool hovTimeSlower = false;
    bool hovTimePause = false;
    bool hovTimeFaster = false;
    bool hovTimeReverse = false;
    bool hovScreenshot = false; // UC6: left HUD panel camera button
    bool hovPhoto = false;      // HQ photo button beside it
    bool hovSettings = false;
    bool hovSettingsClose = false;
    bool hovAltModeToggle = false;
    bool hovViewControlsClose = false;
    bool hovUnitMetric = false;
    bool hovUnitImperial = false;
    bool hovOpenControlsWindow = false; // Controls tab's "Open Controls Reference" button
    bool hovInvertMouseX = false, hovInvertMouseY = false; // Controls tab look-invert toggles
    bool hovInvertPadX = false, hovInvertPadY = false;
    bool hovTab[17] = {}; // one per settings-window tab (kSettingsTabNames: kSettingsTabCount)
    bool hovScaleMinus = false;
    bool hovScalePlus = false;
    bool hovRenderScaleMinus = false;
    bool hovRenderScalePlus = false;
    bool hovPhotoModeBtn = false; // the HUD's photo mode icon-button hover state (buildLeftHudPanel)
    bool hovMasterVolMinus = false;
    bool hovMasterVolPlus = false;
    bool hovMusicVolMinus = false;
    bool hovMusicVolPlus = false;
    bool hovSfxVolMinus = false;
    bool hovSfxVolPlus = false;
    bool hovAmbVolMinus = false;
    bool hovAmbVolPlus = false;
    bool hovMusicBtn[3] = {}; // Sound tab player: prev / pause-play / next
    bool hovRebind[KB_COUNT] = {};    // per keybinding row — sized to match keybindings vector
    bool hovRebindPad[KB_COUNT] = {}; // per keybinding row, gamepad-button rebind button
    bool hovFullscreen = false;
    bool hovSaveSnapshot = false;
    float snapshotMsgTimer = 0.0f; // seconds remaining to show "Saved" confirmation on the perf snapshot button
    bool hovResetDefaults = false;
    float resetDefaultsMsgTimer = 0.0f;          // seconds remaining to show the "Restart to apply" confirmation (NEW-5)
    bool hovDebugToggle[kDebugToggleSlots] = {}; // one per knockout checkbox — see kDebugToggles
                                                 // (top of SatelliteSimUI.cpp) for the row list
    bool hovBeamDebugRaysToggle = false;         // hover state for the "Show beam pointing rays" checkbox (C12 follow-up #12)
    bool hovBeamDebugRaysToggleQuick = false;    // hover state for the Display-tab quick-access copy
                                                 // of the same checkbox, next to Graphics preset
                                                 // (2026-08-06) — separate bool because it's a second,
                                                 // simultaneously-visible Clay element bound to the
                                                 // same showBeamDebugRays bool; sharing one hover bool
                                                 // between two elements would fight over it.
    // Sized 35, not 33 — the highest Photometry idx in use is 34 ("Glare near range (km)";
    // "Glare near gain" is 33, added after the [33] resize and never followed up). While it was
    // [33] an idx-33/34 write landed in the NEXT array's [0] (hovPhotoMinus[33] -> hovPhotoPlus[0],
    // hovPhotoPlus[33] -> draggingPhoto[0], draggingPhoto[33] -> hovCloudMinus[0]), i.e. the
    // near-glare rows' hover flags fought the first rows' and their drag lock could grab the wrong
    // slider — same class of silent OOB as [[feedback_cloud_slider_arrays]], found and corrected
    // 2026-09-26. Per that memory, all three arrays grow together with any new slider id.
    // idx map: 0-10 the original photometry params, 11-18 dark-sky mags + MW
    // fades, 19/20 free (the old star trails' decay / gain, removed 2026-12-12), 21 flare-mitigation tilt, 22-26 the point model, 27 zoom
    // aperture, 28-32 glare, 33/34 glare near.
    // [38] since 2026-10-07 (35-37: resolved satellites, satellite adaptation, formation merge; photoBufs too).
    // [39] since 2026-10-20 (38: glare cluster merge).
    // [45] since 2026-10-28 (39-44: the Milky Way's look; photoBufs too).
    // [56] since 2026-10-28 (45-53: the Milky Way's zoomed star clouds; photoBufs too).
    bool hovPhotoMinus[56] = {};
    bool hovPhotoPlus[56] = {};
    bool draggingPhoto[56] = {};
    // One slot count for all four per-slider arrays (and cloudBufs in buildCloudSliderRows), so they
    // cannot drift apart again. 112-151: the clouds v2 sliders (2026-09-27).
    static constexpr int kCloudSliderSlots = 635;   // 634 (2026-12-22): real streets (Terrain); 633 (2026-12-22): streamed ground colour, 632: streamed elevation (Terrain); 631 (2026-12-22): land reflections (sea); 630 (2026-11-23): lightning rate: heavy rain (Weather > Lightning); was 630; 629 (2026-11-22): cloud-to-ground share (Weather > Lightning); was 629; 628 (2026-11-22): lightning glow colour; was 628; 531 FREE (2026-11-18: "Fractus" removed, issue_20261118_210125; not renumbered); 627 (2026-11-18): Sun size (x real) (Sky tab); was 627; 626 (2026-11-16): mouse sensitivity (Controls); was 626; 625 (2026-11-14): auto-level up to (km) (Controls); was 625; 624 (2026-11-14): Starship orbital vent (Launches); was 624; 616-623 (2026-11-12 wave, reserved per cluster): 616-619 ocean reflections, 620-621 model glare, 622-623 storm shape; was 616; 608-615 (2026-11-11 wave, reserved per cluster): 608-611 hurricane look, 612-613 smalls, 614-615 hurricane perf; was 608; 560-607 (2026-11-10 wave, reserved per cluster): 560-567 flowmaps, 568-575 storms, 576-579 horizon, 580-583 grain, 584-591 optics, 592-595 smalls, 596-599 rainperf, 600-607 hurricane shape; was 560; 549-550 (2026-11-08, pucks): shallow cumulus heaps / depth; 544-548 (2026-11-08): single-storm anvils, storm complex spacing, cirrus flow window, (547 free: the retired CDO plate), storm mass; 522-524 free (the CDO plate's top sliders, retired 2026-11-08); 553-555 (2026-11-05): cumulus core, bubble warp, head width; 552 (2026-11-05, envelope): cumulus tower spread (552-559 reserved); 544-551 (2026-11-05, storm-above): reserved, none used; 536-538 (2026-11-05, light3): AgX range, white balance from cloud sunlight, auto exposure target; 528-535 (2026-11-05, vertical): cloud base LCL / cell / regional spread, fractus, mid wisps, orographic amount / wind / direction; 496-498 (2026-11-05, shape2): bubble hierarchy / size / base; 504-511 (2026-11-05, storm3): anvil fibres, storm bubbles, anvil erosion; 512-513 (2026-11-05, light2): white balance reference / hold; 520-524 (2026-11-05, cirrus-hurr): cirrus fibres / hooks, hurricane top smoothing / streaks / density; 496-527: the 2026-11-05 night wave; 494-495 (2026-11-04): cumulus bubbles;   // 440-441 (2026-11-03): turbulence cell size / speed; 450-452: anvil formation / decay time, tower growth time; 455-461: hurricane shape; was 435;   // 428-434 (2026-10-30): the second stage's jellyfish (streaks, nucleus, staging cloud); was 428;   // 400-427 (2026-10-28): the settings round-up (Sky tab, Weather fires / haboobs, ocean motion filter, plume dispersal, TAA weights); was 357;   // 355-356 (2026-10-27): Moon relief / shadows; 354 (2026-10-27): the Sun's sea glitter; 353 (2026-10-26): the ground's light under cloud; 352 (2026-10-26): the sky's multiple scattering; 349-351 (2026-10-26): the tonemap; 346-348 (2026-10-26): the sky's light on the clouds; 342-345 (2026-10-26): delta-Eddington multiple scattering; 341: terrain shadows at half res; 339-340 (2026-10-25): smooth tiles; 330-334 (2026-10-23): rain / snow motion (fall, surface wind, storm outflow,
    // gust fronts, drop persistence); 326: "Tropical cyclones (x)"; 325: "Storm complexes"; 321-324 (2026-10-23): storm
    // objects (frequency, life, cloud field, moat);
    // was 321: 313-320 (2026-10-21, merged 10-22): the exhaust sliders (Launches);
    // was 313: 312 (2026-10-22): Sun shadow volume (S3); 310-311: anvil puffiness, anvil top lift;
    // was 310: 302-309 (2026-10-22): the cloud rebuild's experiments (Weather tab)
    // was 302: 296-297 (2026-10-14): layer shadows, cirrus self-shadow; 298-301 aurora storms
    // was 296:   // 289-295 (2026-10-13): the cumulus shape
    // was 289:   // 286-288 (2026-10-12): cloud shadow rings; 270-282 (2026-10-11): small cumulus, erosion / lobe variation, mid layer x5, cirrus warp, sampler x3, far shadow range
    // (was 270:)   // 261-266 rain particles (count, shutter, fall speed, wind, storm wind, gusts)
    bool hovCloudMinus[kCloudSliderSlots] = {}; // was [88] — idx 88/89 are the zodiacal light gain/width sliders,
                                 // idx 90 the ocean Milky Way reflection gain (2026-09-08),
                                 // idx 91-96 the terrain detail sliders, 97/98 terrain erosion (2026-09-25),
                                 // idx 110/111 the satellite ocean-glint gain/floor (2026-09-26, a
                                 // reuse of the last free slots — the Sound tab's are 99-108)
    bool hovCloudPlus[kCloudSliderSlots] = {};
    bool draggingCloud[kCloudSliderSlots] = {}; // MUST stay sized to match hovCloudMinus/Plus — see
                                 // feedback_cloud_slider_arrays memory: this one was missed once
                                 // already and the out-of-bounds write corrupted the window-chrome
                                 // state declared right below, breaking the settings window.
    // Collapsible section state for the Clouds tab (see buildCloudSliderSections). Indexed by a
    // section's position in its tab's own section array, NOT by slider idx — sections are a pure
    // presentation grouping and own no slider state. Sized 24 (capacity) so adding a category
    // needs no array edit; kCloudSectionSlots is asserted against in buildCloudSliderSections.
    static constexpr int kCloudSectionSlots = 48;   // Clouds 0-11, Weather 12-23, Atmosphere 24-29, Terrain 30-35
    bool cloudSectionOpen[kCloudSectionSlots] = {}; // all collapsed on open — the point of the grouping
    bool hovCloudSection[kCloudSectionSlots] = {};

    // ── Window chrome (drag+resize; see UIRenderer::WindowChrome) ──────────────
    // x/y default to -1 (uninitialized, centers/places on first open); w/h are set
    // once by the owning builder before the first updateWindowChrome() call.
    // Only the two real windows (Settings, View Controls) have chrome — the left/right
    // HUD panels are fixed to their screen corner (see buildLeftHudPanel/buildRightHudPanel),
    // recomputed from screenW/H every frame so they track window resizes automatically.
    WindowChrome settingsChrome;
    WindowChrome viewControlsChrome;
    int settingsActiveTab = 0; // index into kSettingsTabNames (persisted; clamped on load)

    // ── Right HUD panel: altitude display mode + unit system ──────────────────
    bool altModeSeaLevel = true;                // true = MSL (sea level), false = AGL (above terrain)
    UnitSystem unitSystem = UnitSystem::Metric; // Display tab setting; affects altitude readout

    // ── Right HUD: the Movement and View popups (2026-10-29, SatelliteSimHudPopups.cpp; CLAUDE.md "HUD popups") ──
    // Two small rounded panels opened from buttons where the MSL / AGL toggle was. Unpinned: anchored over the button,
    // closed by any click in the sim; pinned: stays, draggable by its title, shown with a pin button top right.
    struct HudPopup
    {
        bool open = false, pinned = false;
        float x = -1.0f, y = -1.0f;   // pinned: top-left in px (-1 = place it at the button when pinned)
        bool dragging = false;
        float grabX = 0.0f, grabY = 0.0f;
    };
    HudPopup hudMove, hudView;
    bool hovHudMoveBtn = false, hovHudViewBtn = false, hovHudPin[2] = {false, false};
    bool hudSliderDrag_ = false;
    bool hudTargetDrag_ = false;
    float hudAutoExpSaved_ = 1.0f;
    void buildHudPopup(const UIInput &inp, UIRenderer &ui, int which); // 0 Movement, 1 View
    void hudPopupsTick(const UIInput &inp, UIRenderer &ui);            // buildUI: unpinned ones close on a click in the sim
    bool precipParticles = true;       // clouds_v2.precipitation: draw the rain / snow particles round the eye
    // Cinematic mode, latched (Movement popup / Settings > Controls): the Alt pan-drift on for good, plus gradual
    // acceleration of movement and zoom (settings controls.cinematic_mode).
    bool cinematicLatched = false;
    float cineSmFwd = 0.0f, cineSmRight = 0.0f, cineSmVert = 0.0f, cineSmZoom = 0.0f; // eased input, -1..1
    float cineScrollZoom = 0.0f; // cinematic mode: the wheel's pending zoom (ln of the FOV factor), eased out over ~0.35 s
    // The inertial lock's occulter ("Coronagraph"): the Sun's disc / glare / bloom hidden, locked or not
    // (view.coronagraph; = inertialOcculter below).
    void inertialFly(float fwd, float right, float speedRadPerS, float dt); // WASD with the eye held in ECI
    float inertialLastHeight = 0.0f;
    glm::vec3 harnessMove_{0.0f};       // harness `inertial move fwd= right= up=`: held movement input (forward, right, up), -1..1
    bool harnessMoveBoost_ = false;     // harness `inertial move boost=1`: the boost key held with it
    float harnessRoll_ = 0.0f;          // harness `inertial move roll=`: held roll input (-1 = Z, +1 = C)

    // ── NEW-7: frame limiter ────────────────────────────────────────────────
    FpsCapMode fpsCapMode = FpsCapMode::VSync;  // Display tab setting; see FpsCapMode comment
    bool fpsCapSwapchainRebuildPending = false; // set true when fpsCapMode changes; see
                                                // consumeSwapchainRebuildRequest() override
    bool hovFpsCap[5] = {};                     // one per FpsCapMode button, same order as the enum

    // ── UC1: graphics preset ─────────────────────────────────────────────────
    // Default High until init() either loads a persisted value or (first run only) seeds one from
    // VkPhysicalDeviceProperties::deviceType — see seedGraphicsPresetFromDevice() in init().
    GraphicsPreset graphicsPreset = GraphicsPreset::High;
    // Display tab "Dev mode: unbounded values" (display.dev_unbounded_values): a number typed into a settings
    // slider's value box (the Clouds-style rows and the Photometry rows) is taken as typed, outside the slider's
    // range. Dragging still stays in range. Nothing downstream is guaranteed to cope with such a value.
    bool devUnboundedValues = false;
    bool showAdvancedSettings = false; // Display tab "Show advanced settings" — reveals the
                                       // Clouds/Ocean/Terrain/Aurora tabs; off by default so a
                                       // new user's front door is Preset + the handful of
                                       // top-level controls, not 46 developer sliders.
    bool hovPreset[6] = {};            // one per clickable preset button (Custom has no button —
                                       // it's a read-only status, not a click target; Potato does)
    float fpsBadgeEma = 0.0f;          // EMA-smoothed 1/dt for the HUD fps badge, so a true low
                                       // frame rate reads as a steady number instead of flickering
                                       // between adjacent integers frame to frame
    bool hovAdvancedToggle = false;
    bool hovReplayIntro = false; // UC3 "Replay Intro" button, Display tab
    // UC3 follow-up: "Play intro on startup" checkbox, Display tab. Persisted (loadSettings/
    // saveSettings) and applied to showIntro at load time. Default true so a genuine first run
    // (no settings.json at all — loadSettings() returns before reaching this key) still opens with
    // the cinematic; an existing settings.json missing this key (i.e. upgrading from a build that
    // predates it) defaults to false at load time instead, so upgrading players don't suddenly get
    // a cinematic that didn't exist in their version — see loadSettings().
    bool playIntroOnStartup = true;
    bool hovPlayIntroStartup = false;

    // ── Startup graphics chooser (2026-10-06, SatelliteSimBootChooser.cpp) ──────────────────────
    // display.ask_graphics_mode: show the chooser on the loading screen before init() (absent = true).
    bool askGraphicsModeOnStartup = true;
    int bootChoiceMode = -1;      // the option picked this launch: 0 Full, 1 Planetarium, 2 Potato; -1 none shown
    bool bootChoiceAsk = true;    // the chooser's "ask on every startup" box (applied after loadSettings)
    // A cheap look at settings.json + the crash sentinel BEFORE init (peekBootSettings): what the chooser
    // pre-selects, and which tier init() should build pipelines for.
    bool bootPeekDone = false, bootPeekHasFile = false, bootPeekCrash = false, bootPeekAsk = true;
    int bootPeekPreset = -1;      // display.graphics_preset as saved (-1 = none)
    uint32_t bootPeekMask = 0;    // display.debug_disable_mask as saved
    // Tier pipeline deferral: on Potato (and a hand-tuned SKY_LITE mask) the three FULL sat_sky.frag
    // pipelines (the inline sky, the low-res prepass, the SKY_TAA pass) are not created at init or on a
    // resize; ensureFullSkyPipelines() creates them the first frame anything needs them.
    bool fullSkyDeferred = false;
    bool cloudsDeferred = false; // this launch starts without clouds (Planetarium, Potato): cv2FullDeferred's first value
    // The safety net: the first seconds of frames after loading, wall clock (updateBootSafetyNet).
    bool bootSafetyDone = false;
    double bootSafetyT0 = 0.0, bootSafetyPrevT = 0.0;
    int bootSafetyWarm = 0;
    std::vector<float> bootSafetyMs;
    void peekBootSettings();
    int deviceRecommendedBootMode(VulkanContext &ctx) const; // 0 Full / 1 Planetarium / 2 Potato — see the .cpp
    GraphicsPreset recommendedFullPreset(VulkanContext &ctx) const;
    void applyBootChoice(VulkanContext &ctx, bool crashDetected);
    void phoneLightModeOnly();
    bool fullSkyNeeded() const;
    void ensureFullSkyPipelines(VulkanContext &ctx);
#ifdef __EMSCRIPTEN__
    // The browser compiles every shader itself, up to 40 s for one: behind the loading screen, or behind a lighter mode.
    void webWarmStart(VulkanContext &ctx);
    bool bootWait(std::string &line, float &done) override;
    struct WebBoot { bool behind = false; double t0 = 0.0; float done = 0.0f; } webBoot;
    void webModeReady(int rounds);
    void webHoldMode(VulkanContext &ctx);
    struct WebHold
    {
        bool active = false, applying = false;
        int have = 0, want = 0;        // rounds of web/page/warm.json: compiled; those of the mode that waits
        GraphicsPreset preset = GraphicsPreset::Custom;
        std::vector<float> f;          // the settings a preset changes, as they were
        uint32_t mask = 0;
        bool follows = false;
    } webHold;
#endif
    void updateBootSafetyNet();
    bool hovRootFollowMusic = false;
    bool hovSatOcclusionChk = false, hovEnvReflChk = false, hovSharpReflChk = false;

    // ── Private helpers ───────────────────────────────────────────────────────
    // NEW-7: pushes fpsCapMode's present-mode requirement into VulkanContext and flags App to
    // rebuild the swapchain with it (see consumeSwapchainRebuildRequest() above). Called both from
    // the Settings > Display button row and once after loadSettings() if the persisted mode isn't
    // the VulkanContext default (VSync/FIFO).
    void applyFpsCapMode()
    {
        if (!ctx_)
            return;
        switch (fpsCapMode)
        {
        case FpsCapMode::VSync:
            ctx_->presentModePreference = VK_PRESENT_MODE_FIFO_KHR;
            break;
        case FpsCapMode::Off:
            ctx_->presentModePreference = VK_PRESENT_MODE_IMMEDIATE_KHR;
            break;
        default:
            ctx_->presentModePreference = VK_PRESENT_MODE_MAILBOX_KHR;
            break; // Cap30/60/120
        }
        if (ctx_->presentModePreference != ctx_->presentModeBuilt)
            fpsCapSwapchainRebuildPending = true; // (only a change: 2026-10-21)
    }
    void createBuffers(VulkanContext &ctx);
    // Frames in flight (VulkanContext "Commands & sync"): a buffer the CPU writes and the GPU reads. Returns the
    // pointer to write (the mapped memory with one frame in flight; with two, a shadow copied into the buffer —
    // then device-local — at the start of each frame's GPU work). `whole`: copied whole each frame, else only
    // what ctx.mirrorDirty marks. Destroy with destroyMirrored.
    void *createMirrored(VulkanContext &ctx, VkDeviceSize size, VkBufferUsageFlags usage, VkBuffer &buf,
                         VmaAllocation &mem, bool whole, const char *name);
    void destroyMirrored(VulkanContext &ctx, VkBuffer &buf, VmaAllocation &mem, void *&mapped);
    // The GPU -> CPU copies of the frame (readbacks, VulkanContext::readbackCreate), recorded at the end of
    // recordCompute: the buffers the GPU wrote this frame into this slot's host copies.
    void recordFrameReadbacks(VkCommandBuffer cmd, VulkanContext &ctx);
    void createSatBuffers(VulkanContext &ctx); // per-satellite/per-type buffers; after initConstellation()
    void createDescriptors(VulkanContext &ctx);
    void createOrbitDescriptors(VulkanContext &ctx);
    void createOrbitPipeline(VulkanContext &ctx);
    void createOcclusionDescriptors(VulkanContext &ctx);
    void createOcclusionPipelines(VulkanContext &ctx);
    void uploadSatOrbits(VulkanContext &ctx);
    bool orbitsBuiltOnce = false; // buildOrbits() has run: later constellations seed from their name
    // The dusk node (LTAN 18:00) of the MEAN Sun at the first build: terminator planes start from it (buildOrbits).
    // A sun-synchronous plane follows the mean Sun; anchored on the true one, its local time was off by that start
    // date's equation of time (up to 16 min, 4 deg of node) for the whole session.
    float orbitAnchorDuskRaan = 0.0f;
    double orbitGeoAnchorT_ = 0.0; // the first build's sim time: geostationary members' phases are solved there
    // Runtime roster changes (2026-10-15): every constellation loaded at startup, in load order, with its
    // random stream recorded — what rosterAdd() can put back.
    std::vector<ConstellationConfig> constellationDefs;
    // Roster sets (2026-11-30). Set files' entries are parsed at load into setDefsPending_ and join
    // constellationDefs after the first build (so the main roster's random streams, load-order indices and Kessler
    // world are exactly what they are without any set file). Their types are appended AFTER every other type
    // (firstSetType_ = the first one's index), so no main type's index moves either.
    std::vector<ConstellationConfig> setDefsPending_;
    std::vector<RosterSetInfo> rosterSets_; // [0] = the main roster
    std::string activeSet_;                 // the set `constellations` holds now
    std::string kesslerWorldSet_;           // the set the running Kessler world was built from (cache writes: main only)
    size_t firstSetType_ = (size_t)-1;
    std::string pendingRosterSet_;          // a switch asked by the UI, applied at the top of recordCompute
    bool pendingRosterSetValid_ = false;
    bool rosterSet(VulkanContext &ctx, const std::string &id, std::string *why = nullptr);
    // ── Orbit lines (2026-11-30, SatelliteSimOrbitLines.cpp) ──
    static constexpr uint32_t kMaxOrbitRings = 8192;
    static constexpr uint32_t kOrbitRingSegments = 360;
    VkPipeline orbitLinePipeline = VK_NULL_HANDLE;
    VkPipelineLayout orbitLinePipeLayout = VK_NULL_HANDLE;
    VkBuffer orbitRingBuf = VK_NULL_HANDLE; // slotted: this frame's ring instances
    VmaAllocation orbitRingMem = VK_NULL_HANDLE;
    void *orbitRingMap = nullptr;
    bool orbitShowTerminator = false; // orbit_lines.terminator: the great circle facing the Sun
    bool orbitShowEquator = false;    // orbit_lines.equator
    float orbitReferenceAltKm = 0.0f; // orbit_lines.reference_alt_km: the two reference circles' altitude (0 = the ground)
    float orbitLineWidthPx = 1.5f;    // orbit_lines.width_px at 1080 rows (devices with wide lines), or x pxScale()
    bool orbitLineRibbon_ = false;    // the pipeline draws ribbons of triangles, not lines
    float orbitLineOpacity = 0.85f;   // orbit_lines.opacity
    uint32_t orbitRingsDrawn = 0;
    void createOrbitLineResources(VulkanContext &ctx);
    // ── Satellites, stars and planets mirrored in water (2026-12-21, SatelliteSimWaterPoints.cpp; terrain.md) ──
    static constexpr uint32_t kMaxWaterPoints = 65536; // (water_points.comp takes the buffer's own length)
    static constexpr uint32_t kMaxCityMirror = 65536;  // the lights water mirrors (city_sprites.comp, likewise)
    VkBuffer cityMirrorBuf = VK_NULL_HANDLE;
    VmaAllocation cityMirrorMem = VK_NULL_HANDLE;
    bool cityMirrorWanted() const;
    bool waterPointsOn = true;                          // clouds.ocean_point_reflections
    float waterPointsS2 = 0.0f;                         // this frame's sea slope variance (0 = the pass did not run)
    double waterPointsClock_ = 0.0, waterPointsLast_ = 0.0;
    VkBuffer waterPointsBuf = VK_NULL_HANDLE;           // VkDrawIndirectCommand, count, then the images
    VmaAllocation waterPointsMem = VK_NULL_HANDLE;
    VkDescriptorSetLayout waterPointsLayout = VK_NULL_HANDLE;
    VkDescriptorPool waterPointsPool = VK_NULL_HANDLE;
    VkDescriptorSet waterPointsSet = VK_NULL_HANDLE;
    VkPipelineLayout waterPointsPipeLayout = VK_NULL_HANDLE;
    VkPipeline waterPointsComp = VK_NULL_HANDLE, waterPointsDraw = VK_NULL_HANDLE;
    void createWaterPoints(VulkanContext &ctx);
    std::string buildWaterPointsPipelines(VulkanContext &ctx);
    void writeWaterPointsLandImage(VkDevice device);
    void destroyWaterPoints(VkDevice device);
    bool recordWaterPoints(VkCommandBuffer cmd, VulkanContext &ctx);
    void recordWaterPointsDraw(VkCommandBuffer cmd, VulkanContext &ctx);
    // ── The land mirrored in water (2026-12-22, SatelliteSimWaterLand.cpp, water_land.comp; terrain.md) ──
    float waterLandRefl = 1.0f;                         // clouds.ocean_land_reflection ("Land reflections"): 0 off .. 1
    float waterLandNow_ = 0.0f;                         // this frame's strength (CloudV2Params.ciHu.z), 0 = not run
    bool waterLandFailed_ = false;
    float waterLandTop_ = 9000.0f, waterLandTopLat_ = 1e9f, waterLandTopLon_ = 1e9f, waterLandTopReach_ = 0.0f;
    VkDescriptorSetLayout waterLandLayout = VK_NULL_HANDLE;
    VkDescriptorPool waterLandPool = VK_NULL_HANDLE;
    VkDescriptorSet waterLandSet = VK_NULL_HANDLE;
    VkPipelineLayout waterLandPipeLayout = VK_NULL_HANDLE;
    VkPipeline waterLandPipeline = VK_NULL_HANDLE;
    float waterLandStrengthNow(double eyeH) const;
    float waterLandTopM();
    bool ensureWaterLand(VulkanContext &ctx);
    std::string buildWaterLandPipeline(VulkanContext &ctx);
    void recordWaterLand(VkCommandBuffer cmd, VulkanContext &ctx, const CloudMarchPC &pc, VkDescriptorSet marchSet, bool beside);
    void destroyWaterLand(VkDevice device);
    void destroyOrbitLines(VkDevice device);
    void recordOrbitLines(VkCommandBuffer cmd, VulkanContext &ctx);
    glm::vec3 orbitLineColor(const ConstellationConfig &c) const;
    double orbitSsoAdvance(double t) const;
    double orbitOffTerminatorDeg(const ConstellationConfig &c, double t) const;
    double orbitNextTerminatorTurn(const ConstellationConfig &c, double t, bool extreme, double *angleDeg = nullptr) const;
    nlohmann::json orbitLinesStateJson() const;
    void applyPendingRosterSet(VulkanContext &ctx);
    void createSatRosterBuffers(VulkanContext &ctx);   // the per-satellite GPU buffers (roster + Kessler pool)
    void destroySatRosterBuffers(VkDevice device);
    void writeSatRosterDescriptors(VulkanContext &ctx, bool noDrain = false); // every set binding one of them
    // (2026-10-27) A pool growth during a frame (kesslerEnsureCapacity) re-points the sets above at the new buffers
    // WITHOUT draining the frames in flight: the sets are copied into fresh ones (a pool of their own), the new buffers
    // written there, and the handles swapped; the old sets stay valid for the frames still using them, and their pool
    // is destroyed a few frames later. Updating the sets in place drained both frames: 24-62 ms at 1 d/s after the CME.
    bool swapSatRosterDescriptors(VulkanContext &ctx);
    VkDescriptorPool rosterSetPool = VK_NULL_HANDLE;   // the pool the current swapped sets came from
    std::vector<std::pair<VkDescriptorPool, uint64_t>> rosterSetPoolsOld;   // (pool, retire frame)
    void rebuildRoster(VulkanContext &ctx);             // after `constellations` changed (drops index-keyed state)
    void applyStarmindBusPitch(VulkanContext &ctx);                    // starmindBusPitchDeg -> the mitigated Starmind types' groups (CPU + GPU)
    void applyConstMitigation(VulkanContext &ctx);      // constMitigation -> the entries' types (a rebuild on change)
    bool rosterRemove(VulkanContext &ctx, const std::string &name);
    bool rosterAdd(VulkanContext &ctx, const std::string &name, std::string *why = nullptr);
    void createSatRebake(VulkanContext &ctx);                 // sat_rebake.comp pipeline + set (after createSatBuffers)
    void recordSatRebake(VkCommandBuffer cmd);                // moves the orbit epoch to now on the GPU
    void createCloudNoisePipeline(VulkanContext &ctx);
    void createCloudWarpNoisePipeline(VulkanContext &ctx);
    void createAuroraNoisePipeline(VulkanContext &ctx);
    void createCloudMarchResources(VulkanContext &ctx);
    void createCloudMarchDescriptors(VulkanContext &ctx);
    void createCloudMarchPipeline(VulkanContext &ctx);
    void createSceneDepthResources(VulkanContext &ctx);
    // ── Clouds v2 (SatelliteSimCloudsV2.cpp, .plans/CLOUDS_V2_PLAN.md) ──
    void createCloudsV2(VulkanContext &ctx);        // bakes + UBO + pipelines + targets (after createGlowResources)
    void createCloudsV2Targets(VulkanContext &ctx); // swapchain-sized images + their descriptor writes
    void destroyCloudsV2Targets(VkDevice device);
    void destroyCloudsV2(VkDevice device);
    void makeSmoothTilePipelines(VulkanContext &ctx);
    // harness `shaders reload [march=<spv>]`; "" = ok, stats = the driver's statistics for the march
    // Harness `shaders reload weather=<spv>` (2026-10-25): the weather cube's bake from another SPV (an empty path = the
    // shipped one); every face is re-baked. Returns an error or "".
    std::string reloadWeatherBake(VulkanContext &ctx, const std::string &spv);
    std::string reloadCloudsV2Shaders(VulkanContext &ctx, const std::string &marchSpv, std::string &stats,
                                      uint32_t wgX = 0, uint32_t wgY = 0, const std::string &resolveSpv = {},
                                      const std::string &lightningSpv = {}, const std::string &compositeSpv = {},
                                      const std::string &cdcSpv = {}, const std::string &farSpv = {});
    // harness `shaders reload sky=<spv> sky_taa=<spv>`: the full sky pass's fragment SPVs (the plain one, used at 100% with
    // the sky TAA off and by the low-res prepass, and the SKY_TAA one); "" = the shipped files. Rebuilds the full sky
    // pipelines from them (the same destroy + create as ensureFullSkyPipelines); stats = the TAA pipeline's (else the plain
    // one's) driver statistics.
    std::string skyFragSpvOverride, skyTaaFragSpvOverride;
    std::string boltFragSpvOverride;      // harness `shaders reload bolt=<spv>`: lightning.frag variant (2026-11-23)
    std::string skyLiteFragSpvOverride;   // harness `shaders reload sky_lite=<spv>`: the SKY_LITE variant (2026-11-22)
    std::string reloadSkyShaders(VulkanContext &ctx, const std::string &skySpv, const std::string &skyTaaSpv, std::string &stats);
    // The march's workgroup size (specialization constants): it bounds the driver's registers per
    // thread (65536 / the group's threads), i.e. the march's occupancy. Harness `shaders reload wg=`.
    uint32_t cv2MarchWg[2] = {16, 16};
    uint32_t cv2StormSpecBuilt = 1u;    // the march pipelines' storm_unified specialization (rebuilt when the setting changes)
    std::string cv2LastSpv[6];          // the last `shaders reload` overrides (march, resolve, lightning, composite, cdc, far)
    void writeCloudsV2ConsumerDescriptors(VulkanContext &ctx); // cloud_march / beam_self_march bindings
    void recordCloudsV2(VkCommandBuffer cmd, VulkanContext &ctx, const CloudMarchPC &cpc);
    void recordSkyAp(VkCommandBuffer cmd, const CloudMarchPC &cpc, bool beside); // the sky's aerial-perspective volume, with or without clouds
    void fillCloudsV2Params(VulkanContext &ctx, const CloudMarchPC &cpc);
    void createSceneDepthDescriptors(VulkanContext &ctx);
    void createSceneDepthPipeline(VulkanContext &ctx);
    void writeSceneDepthSeedDescriptors(VulkanContext &ctx);
    void createBeamSelfMarchDescriptors(VulkanContext &ctx);
    void createBeamSelfMarchPipeline(VulkanContext &ctx);
    void createGlowResources(VulkanContext &ctx);
    void createComputePipeline(VulkanContext &ctx);
    void createSkyBgPipeline(VulkanContext &ctx);
    // Phase 2: Stencil-masked fullscreen sky pass (SatelliteSimSkyTiles.cpp).
    bool skyTilesEnabled() const;
    void createSkyTileResources(VulkanContext &ctx);
    void writeSkyTileDepthDescriptor(VulkanContext &ctx);
    void createSkyTaaTilePipelines(VulkanContext &ctx);
    void destroySkyTaaTilePipelines(VkDevice device);
    void destroySkyTileResources(VkDevice device);
    void recordSkyTileClassify(VkCommandBuffer cmd, VulkanContext &ctx, VkExtent2D targetExt);
    void recordSkyTaaTiledDraw(VkCommandBuffer cmd, const SatDrawPC &pc);
    void createSkyLowResResources(VulkanContext &ctx); // resolution scaling (session 29)
    void destroySkyLowResResources(VkDevice device);   // called from onResize (before recreate) and cleanup
    void createDrawPipeline(VulkanContext &ctx);
    // ── Flare/corona render-to-texture pipeline (flare architecture overhaul) ─────────────────
    void createFlareResources(VulkanContext &ctx);   // images, samplers, render pass, framebuffer
    void destroyFlareResources(VkDevice device);     // called from onResize (before recreate) and cleanup
    void createFlareDescriptors(VulkanContext &ctx); // new flareBlur (2 storage images) and
                                                     // flareComposite (1 sampler) descriptor sets.
                                                     // descLayout/descSet bindings 7/8 and
                                                     // skyDescSet binding 20 are added directly in
                                                     // createDescriptors()/createGlowResources()
                                                     // themselves (descriptor set layouts are
                                                     // immutable once created, so those two can't
                                                     // be "extended" afterward from here).
    void createFlarePipelines(VulkanContext &ctx);   // flareSource (graphics), flareBlur (compute),
                                                     // flareComposite (graphics) pipelines
    void initStars(VulkanContext &ctx);
    void createStarPipeline(VulkanContext &ctx);
    // Lightning channels, glow and thunder (SatelliteSimLightning.cpp, 2026-10-05).
    struct BoltSegC : GpuBoltSeg { float arc = 0.0f, f = 0.0f; };
    // One flash's channel (2026-11-21, issue_20261121_163317: a pure function of the flash's own record, built at
    // full detail in LightningBolt.cpp; nothing about the observer enters it). `tree` is the geometry; `segs` its
    // pieces of ~30 m with their order packed (what the THUNDER reads: addThunderSource), the same from anywhere;
    // `draw` this frame's level of detail (pieces of 2-3 px at each path's distance from the eye).
    struct BoltTree
    {
        uint32_t id = 0;
        int kind = 0;
        glm::dvec3 originEcef{0.0}, up{0.0}, t1{0.0}, t2{0.0};
        glm::vec3 groundLocal{0.0f}, exitLocal{0.0f};
        float baseLocalZ = -1000.0f, topLocalZ = 3000.0f, strength = 0.5f, maxArc = 1.0f, mainArc = 1.0f;
        std::vector<BoltSegC> segs;
        bolt::Tree tree;
        std::vector<GpuBoltSeg> draw;
        std::vector<int8_t> drawLevels;
        uint64_t hashBuilt = 0;     // of the vertices as built (before the terrain fit): the same from every viewpoint
        // The terrain fit (bolt_ground.comp, recordBoltGround): 0 not asked yet, 1 asked (the answer comes two
        // frames later), 2 fitted, 3 the fitted vertices asked again (harness `lightning check`), 4 checked.
        int fit = 0;
        int fitRounds = 0;            // fits done (a ground stroke moved far by its first is asked and fitted once more)
        float fitMinClear = 0.0f;     // the least height over the ground the fit left (m)
        float checkMinClear = 0.0f;   // ... measured again on the fitted vertices (state 4)
        float checkTip = 0.0f;        // a ground stroke's last vertex over the ground (m, state 4)
        float fitTipMove = 0.0f;      // how far the fit moved a ground stroke's last vertex (m)
        uint64_t lastFrame = 0;
    };
    static constexpr uint32_t kBoltMaxFlashes = 128;
    static constexpr uint32_t kBoltMaxSegs = 1u << 17;
    void createLightningResources(VulkanContext &ctx);
    void createLightningPipeline(VulkanContext &ctx);
    void writeLightningDescriptors(VulkanContext &ctx);
    void writeLightningMeshDescriptor(VulkanContext &ctx);
    void destroyLightningResources(VkDevice device);
    void updateLightningBolts();
    void recordLightning(VkCommandBuffer cmd, VulkanContext &ctx);
    void buildBoltTree(BoltTree &t, uint32_t seed);
    void boltDrawSegs(BoltTree &t, const glm::dvec3 &eye, float pixAng);
    void addThunderSource(const BoltTree &t, double flashStartS);
    std::unordered_map<uint32_t, BoltTree> boltTrees_;
    VkBuffer boltFlashBuf = VK_NULL_HANDLE, boltSegBuf = VK_NULL_HANDLE;
    VmaAllocation boltFlashMem = VK_NULL_HANDLE, boltSegMem = VK_NULL_HANDLE;
    void *boltFlashMapped = nullptr, *boltSegMapped = nullptr;
    VkDescriptorSetLayout boltDescLayout = VK_NULL_HANDLE;
    VkDescriptorPool boltDescPool = VK_NULL_HANDLE;
    VkDescriptorSet boltDescSet = VK_NULL_HANDLE;
    VkPipelineLayout boltPipeLayout = VK_NULL_HANDLE;
    VkPipeline boltPipeline = VK_NULL_HANDLE;
    uint32_t boltFlashCount = 0, boltSegCount = 0;
    uint64_t boltFrame = 0;
    // The drawn ground under the channels (bolt_ground.comp, 2026-11-21): the host sends the vertices of the trees not
    // yet fitted (their places from the observer's sea-level point), the pass answers each with its height over the
    // ground the sky pass draws (the DEM + the procedural detail at full detail), and the answer is read two frames
    // later (a per-slot readback): bolt::fitTerrain then ends a ground stroke ON the ground, ends the branches that
    // reach it, roots the streamers and lifts a sheet over a ridge. The CPU has no such ground: its DEM copy is 18 km
    // a texel and the weather cube's (the flash list's ground point) is smoothed over ~20 km.
    static constexpr uint32_t kBoltProbeMax = 1u << 15;
    struct BoltProbeJob { uint32_t id, first, count; bool check; };
    void createBoltGround(VulkanContext &ctx);
    void destroyBoltGround(VkDevice device);
    void recordBoltGround(VkCommandBuffer cmd, VulkanContext &ctx);
    void boltGroundCollect();    // last answers -> fits
    void boltGroundAsk(const glm::dvec3 &seaPoint, const glm::dvec3 &E, const glm::dvec3 &N, const glm::dvec3 &up);
    VkBuffer boltProbeBuf = VK_NULL_HANDLE;
    VmaAllocation boltProbeMem = VK_NULL_HANDLE;
    void *boltProbeMapped = nullptr;     // the host's queries (mirrored)
    void *boltProbeRead = nullptr;       // the slot's answers (readback)
    int rbBoltProbe = -1;
    VkDescriptorSetLayout boltProbeDescLayout = VK_NULL_HANDLE;
    VkDescriptorPool boltProbeDescPool = VK_NULL_HANDLE;
    VkDescriptorSet boltProbeDescSet = VK_NULL_HANDLE;
    VkPipelineLayout boltProbePipeLayout = VK_NULL_HANDLE;
    VkPipeline boltProbePipeline = VK_NULL_HANDLE;
    std::array<uint64_t, 4> boltProbeBound_{};
    uint32_t boltProbeCount = 0;                                      // points asked this frame
    uint32_t boltProbeCopyS[VulkanContext::kMaxFramesInFlight] = {};  // points the slot's frame copied back
    std::vector<BoltProbeJob> boltProbeJobsS[VulkanContext::kMaxFramesInFlight];
    bool boltCheckAll_ = false;          // harness `lightning check`: measure every fitted tree again
    // The flashes' light on the clouds (2026-11-21; shaders/include/flash_volume.glsl): each emitter of the nearest
    // flashes holds a slot of a small 3D image, the cloud's optical depth outward from it (cloud_v2_flashvol.comp,
    // baked when the emitter is new or has moved kFvRebakeM; at most kFvJobsMax a frame, none without a flash), and
    // lightning.frag lights the cloud through it as the march lights a cloud under a reflector beam. An emitter without
    // a slot (the 17th nearest, or one not baked yet) keeps the glow by distance alone.
    static constexpr uint32_t kFvSlots = 16, kFvJobsMax = 4, kFvA = 32, kFvE = 32, kFvR = 16;   // == flash_volume.glsl
    static constexpr double kFvRebakeM = 600.0;
    struct BoltLightSlot
    {
        uint32_t flashId = 0;      // (an engine light's volume baked ahead: where along the way the light was, x 1e6)
        int emitter = -1;          // (an engine light's: -2 = baked ahead of a moving light, engineLightVolumes)
        glm::dvec3 bakedAt{0.0};   // where its volume was baked (Earth-fixed)
        bool baked = false;
        uint64_t usedFrame = 0;
        uint32_t engine = 0;       // the engine light that holds it (an EngineVolTrack's id; 0 = a flash's, or free)
        double bakedT = 0.0;       // an engine light's: the sim time of its bake (the cloud drifts on under a fixed light)
    };
    struct GpuFvJob { glm::vec4 c, t1, t2, up; };
    struct GpuBoltLight   // == BoltLight (lightning_draw.glsl), std140
    {
        glm::vec4 phase, ms, tune, tune2, elTune, drop;
        glm::vec4 elVol[kMaxEngineLights];
        glm::vec4 fvPos[kFvSlots], fvT1[kFvSlots], fvT2[kFvSlots];
    };
    BoltLightSlot boltLightSlots_[kFvSlots];
    struct BoltLightWant { uint32_t flashSlot; int emitter; uint32_t id; glm::dvec3 ecef; glm::vec3 enu; double dist; };
    std::vector<BoltLightWant> boltLightWants_;
    void boltLightAssign(GpuBoltFlash *flashes, const glm::dvec3 &eye);
    void createFlashVolumes(VulkanContext &ctx);
    void destroyFlashVolumes(VkDevice device);
    void recordFlashVolumes(VkCommandBuffer cmd, VulkanContext &ctx);
    VkImage fvImg = VK_NULL_HANDLE;
    VmaAllocation fvMem = VK_NULL_HANDLE;
    VkImageView fvView = VK_NULL_HANDLE;
    VkSampler fvSampler = VK_NULL_HANDLE;
    VkBuffer fvJobBuf = VK_NULL_HANDLE, boltLightBuf = VK_NULL_HANDLE;
    VmaAllocation fvJobMem = VK_NULL_HANDLE, boltLightMem = VK_NULL_HANDLE;
    void *fvJobMapped = nullptr, *boltLightMapped = nullptr;
    VkDescriptorSetLayout fvSetLayout = VK_NULL_HANDLE;
    VkDescriptorPool fvPool = VK_NULL_HANDLE;
    VkDescriptorSet fvSet = VK_NULL_HANDLE;
    VkPipelineLayout fvPipeLayout = VK_NULL_HANDLE;
    VkPipeline fvPipeline = VK_NULL_HANDLE;
    uint32_t fvJobCount = 0;
    uint64_t fvBakes_ = 0;
    // The ENGINE LIGHTS' share of the volumes (2026-11-22, issue_20261122_105107; launches.md "Rocket light through the
    // light volume"): a burning stage, a pad's floods, a ship's, a wildfire's glow light the cloud through the cloud
    // between as a flash does (lightning.frag engineLightAt), each from a slot of the same image. A flash comes first (it
    // takes any slot it needs, an engine light's too, lowest priority first: fvSteals_); the engine lights rank by their
    // irradiance at the nearest cloud x the share of the view their lit region fills, at most kFvEngineLightsMax of them
    // in kFvEngineSlotsMax slots. A light is followed from frame to frame by its place (EngineVolTrack: the list carries
    // no identity). A volume is read from where it was baked (the cloud's shadows stay with the cloud while the light
    // moves on). A light on the move has its next volume baked AHEAD of it in a second slot, one re-bake distance along
    // its way (kFvEngineMoveK of the distance to the cloud layer, kFvEngineMoveMinM .. kFvRebakeM), and the two are
    // mixed by how far along the light is (no step at a bake, no lag behind the rocket); a light that stands bakes
    // again where it is once the cloud map has drifted that far, and that volume fades in over kFvEngineFadeS. Then the
    // old slot is free. At most one such second bake a frame, after the flashes' jobs (a flash never waits).
    // launches.engine_light_volume 0 = the light by distance alone.
    float engineLightVolume = 1.0f;
    static constexpr uint32_t kFvEngineSlotsMax = 8, kFvEngineLightsMax = 6;
    static constexpr double kFvEngineMoveK = 0.15, kFvEngineMoveMinM = 100.0, kFvEngineFadeS = 0.3;
    struct EngineVolTrack
    {
        uint32_t id = 0;
        glm::dvec3 pos{0.0}, vel{0.0};   // Earth-fixed: m, m per sim second
        uint64_t firstFrame = 0;
        int light = -1;                  // its index in this frame's list
        int slot = -1, slotNew = -1;     // its volume, and the one fading in over it
        float fade = 0.0f;               // slotNew's weight
        float share = 0.0f;              // the volume model's share of its cloud light (0 = by distance alone)
        float farK = 0.0f;               // 1 near the cloud layer -> 0 at the volume's reach from it
        float prio = 0.0f;               // 0 = lights no cloud
        float stale = 0.0f;              // its move since the bake / the move that asks for a new one
        float dShell = 0.0f;             // m to the cloud layer (0 inside it)
        bool in = false;                 // among the kFvEngineLightsMax that may hold a volume
    };
    std::vector<EngineVolTrack> engineVolTracks_;
    uint32_t engineVolNextId_ = 1;
    double engineVolPrevT_ = -1e30;
    glm::vec4 engineVolGpu_[kMaxEngineLights] = {};                                        // this frame's BoltLight::elVol
    glm::vec4 fvSlotPos_[kFvSlots] = {}, fvSlotT1_[kFvSlots] = {}, fvSlotT2_[kFvSlots] = {};   // ... fvPos, fvT1, fvT2
    uint64_t fvEngineBakes_ = 0, fvSteals_ = 0;
    struct EngineVolBake { double simT; uint32_t id; int slot; bool again; };
    std::vector<EngineVolBake> engineVolBakeLog_;   // the last 64 bakes (harness `launch state`)
    // as boltLightTune for an engine light: x the side escape (< 0 = the cloud look's own, clouds_v2.ms_side_escape: an
    // engine light stands outside the lobes it lights, as the Sun and a beam do, and a lobe lets light out of its sides
    // before the far face; a flash is inside its cloud), y the single scattering's gain, z how far short of the lit
    // point the volume is read (m: lightning.frag engineLightAt), w the level against the light by distance alone: 1 = a
    // thick face with the light behind the eye and no cloud between reads 0.85 I / r^2 as it did (recordLightning
    // divides by the formula's own value for that face, with this frame's cloud phase and diffuse-field numbers).
    glm::vec4 engineVolTune{-1.0f, 0.2f, 200.0f, 1.0f};
    float engineVolSide() const { return engineVolTune.x < 0.0f ? cv2MsSideEscape : engineVolTune.x; }
    float engineVolSideBaked_ = -1.0f;   // the side escape the slots' N were baked with (a change bakes them again)
    glm::vec2 engineVolDebug{0.0f, 0.0f};   // harness "lightning light e_od= e_od_light=" (BoltLight::tune2.yz)
    void engineLightVolumes(const GpuDustCloud *lights, uint32_t n);
    // x the diffuse field's side escape for a flash, y the single scattering's gain, z the emitter's radius (m), w the
    // level: a thick cloud's lit face reads as the glow by distance did (harness `lightning light` changes them live).
    glm::vec4 boltLightTune{0.03f, 0.2f, 1500.0f, 1.2f};
    float boltLightNCap = 40.0f;   // the most the own-cloud factor N may be
    // The colour of a stroke (2026-11-22; lightning_draw.glsl BoltColour, weather.md "The colour of a stroke"). The
    // colours are hues (their brightest channel 1): boltColourFill gives each the luminance of the colour of 2026-11-21
    // it replaces and mixes from that one by "Lightning glow colour" (cv2LightningColour). Harness `lightning color`.
    struct GpuBoltColour { glm::vec4 core, halo, sheath, sheathK, glow, glowWet, wet, air, cloud; };   // == BoltColour, std140
    struct BoltColourTune
    {
        glm::vec3 core{0.68f, 0.62f, 1.0f};     // the channel's plasma: N II's blue-violet lines over a continuum, H-alpha
        glm::vec3 sheath{0.55f, 0.18f, 1.0f};   // the corona sheath: N2 / N2+ violet bands
        float sheathShare = 0.05f;              // its share of a main channel's light
        float sheathOrder = 2.2f;               // x this per branch order
        float sheathLeader = 0.6f;              // its share of a stepped leader's light
        float sheathM = 6.0f;                   // its radius round a main channel (m)
        float sheathTaper = 0.7f;               // x this per branch order
        glm::vec3 glow{0.30f, 0.13f, 1.0f};     // the stroke's light scattered by clear air (Rayleigh: the violet lines)
        float glowShare = 1.0f;                 // x the old halo's energy
        glm::vec3 glowWet{0.74f, 0.72f, 1.0f};  // scattered by rain and cloud drops: all of the stroke's light
        float wetShare = 2.0f;                  // x the old halo's energy
        float wetWide = 3.0f;                   // its core x this
        float wetFloor = 0.0f;                  // the wet share anywhere (haze)
        float wetGain = 1.0f;                   // + this x the share of the stroke's light the rain / cloud in front takes
        glm::vec3 air{0.58f, 0.99f, 2.0f};      // the air's optical depth per channel over boltAir's grey one
        glm::vec3 cloud{0.68f, 0.64f, 1.0f};    // the flash's light on the cloud
    } boltColourTune;
    // The flashes' light on the ground (2026-11-25, issue_20261124_192804 "what would it take for them to illuminate
    // terrain"; lightning.frag mode 1, weather.md "Lightning on the ground"): a ground stroke's trunk as a straight line
    // source from where it leaves the cloud to the strike point, an in-cloud flash as a point on the base under it; the
    // engine lights' unshadowed ground term (albedo 0.15, the local up), lifted at night as the moonlight is. Harness
    // `lightning ground`.
    struct BoltGroundTune
    {
        float level = 1.0f;          // x everything (0 = off)
        float lineI = 0.1f;          // a ground stroke's channel: suns x m^2 per metre (~7 lux at 1 km, ~full Moon at 5 km)
        float pointI = 20.0f;        // an in-cloud flash's light through the base: suns x m^2
        float rainPerKm = 0.35f;     // the rain's dimming of the diffuse light, per km x the storm's strength
    } boltGroundTune;
    VkBuffer boltColourBuf = VK_NULL_HANDLE;
    VmaAllocation boltColourMem = VK_NULL_HANDLE;
    void *boltColourMapped = nullptr;
    GpuBoltColour boltColourFill() const;
    uint64_t boltTreesBuilt_ = 0, boltDrawRebuilds_ = 0;
    // Harness `lightning stats` (2026-11-22, the lightning-rate request): every flash the list showed since
    // `lightning stats on`, counted once (by id), with the storm it belongs to and what of a ground stroke's descent
    // was on screen. Off (the default): nothing is kept, nothing is computed.
    struct BoltStat
    {
        uint32_t id = 0;
        int kind = 0, stormKind = -1;
        uint64_t stormId = 0;
        double startS = 0.0;                    // J2000 s: the leader's start
        float dur = 0.0f, strength = 0.0f, base = 0.0f, top = 0.0f;
        float towerKm = -1.0f;                  // the origin's distance from the nearest tower's axis
        float distKm = 0.0f;                    // from the eye when first seen
        glm::dvec3 originEcef{0.0}, groundEcef{0.0};
        int frames = 0, litFrames = 0;          // frames on the list / with intensity >= 0.05
        float litS = 0.0f;                      // sim seconds with intensity >= 0.05
        float peakI = 0.0f;
        float trunkPx = 0.0f;                   // a ground stroke's descent below the cloud: the most of its projected length inside the frame (px)
        float trunkPxAll = 0.0f;                // ... in front of the camera, the frame's edges ignored (px)
    };
    bool boltStatsOn_ = false;
    double boltStatsLast_ = -1.0, boltStatsSimS_ = 0.0;
    uint64_t boltStatsFrames_ = 0, boltStatsCapFrames_ = 0, boltStatsSegDropFrames_ = 0;
    uint64_t boltStatsChanFrames_ = 0;   // frames drawing a channel within 60 km (lit >= 0.05)
    uint32_t boltStatsMaxList_ = 0, boltStatsMaxSegs_ = 0, boltStatsMaxWants_ = 0, boltStatsMaxThunder_ = 0;
    std::unordered_map<uint32_t, BoltStat> boltStats_;
    void boltStatNote(const float *rec, const BoltTree &t, double now, float dtS, const glm::dvec3 &eye);
    // The strike map (2026-11-22, wave 20261122 c16): every flash the list showed, once (by id), in a ring of the last
    // kStrikeRingMax, always kept (a few hundred bytes a flash, nothing on the GPU). Drawn on the Weather window's
    // radar (the last kStrikeShowS of sim time, fading) and read by the harness `lightning map`.
    struct StrikeMark
    {
        glm::dvec3 earth{0.0, 0.0, 1.0};   // Earth-fixed unit direction at the flash's start: the strike point (to ground) or the origin
        glm::dvec3 map{0.0, 0.0, 1.0};     // ... the same point in the weather map's frame (it drifts with the storms)
        double startS = 0.0;               // J2000 s
        uint32_t id = 0;
        int kind = 0;                      // 0 in cloud, 1 to ground, 2 sprite, 3 spider
        float strength = 0.0f;
    };
    static constexpr size_t kStrikeRingMax = 4096;
    static constexpr double kStrikeShowS = 300.0;
    std::deque<StrikeMark> strikeRing_;
    std::unordered_map<uint32_t, double> strikeSeen_;   // id -> start (s): a flash's tree built twice is one mark
    double strikeSinceS_ = -1.0;                         // sim time the marks start (the first one, or `lightning map clear=1`)
    bool wxShowStrikes = true;                           // the radar's Strikes toggle
    int wxStrikeCount[2] = {0, 0};                       // on the radar now: to ground, in cloud (sprites / spiders with in cloud)
    void strikeNote(const BoltTree &t, double startS);
    nlohmann::json strikeMapJson(double minutes, double rangeKm, int rowsWanted);   // harness `lightning map`
    // Per frame slot: the observer direction the slot's frame ran the lightning pass with, and whether it ran.
    glm::dvec3 cv2LightningObsDirS[VulkanContext::kMaxFramesInFlight] = {{0.0, 0.0, 1.0}, {0.0, 0.0, 1.0}};
    bool cv2LightningObsDirValidS[VulkanContext::kMaxFramesInFlight] = {};
    // Harness `lightning spawn`: flashes placed by hand, run through the same channels, glow and thunder.
    struct InjectedFlash { uint32_t id, seed; int kind; glm::dvec3 origin, ground; float base, top, strength, dur; double startS; };
    std::vector<InjectedFlash> boltInjected_;
    uint32_t boltInjectSerial_ = 0;
    float boltGroundRain_[kBoltMaxFlashes] = {};   // per flash slot this frame: the storm's strength (the ground light's rain)
    // Rain, snow and diamond dust at the eye as particles (SatelliteSimRain.cpp, 2026-10-04).
    void createRainParticles(VulkanContext &ctx);
    void createRainPipeline(VulkanContext &ctx);
    void writeRainDescriptors(VulkanContext &ctx);
    void destroyRainParticles(VkDevice device);
    void recordRainParticles(VkCommandBuffer cmd, VulkanContext &ctx, float dt);

    // Near-field orbital micro-effects: sharp Starship vent cone + ballistic glittering collision debris (2026-12-15).
    void createOrbitalFx(VulkanContext &ctx);
    void createOrbitalFxPipeline(VulkanContext &ctx);
    void writeOrbitalFxDescriptors(VulkanContext &ctx);
    void destroyOrbitalFx(VkDevice device);
    void recordOrbitalFx(VkCommandBuffer cmd, VulkanContext &ctx);
    VkDescriptorSetLayout orbitalFxDescLayout = VK_NULL_HANDLE;
    VkDescriptorPool orbitalFxDescPool = VK_NULL_HANDLE;
    VkDescriptorSet orbitalFxDescSet = VK_NULL_HANDLE;
    VkPipelineLayout orbitalFxPipeLayout = VK_NULL_HANDLE;
    VkPipeline orbitalFxPipeline = VK_NULL_HANDLE;
    VkBuffer orbitalFxBuf = VK_NULL_HANDLE;
    VmaAllocation orbitalFxMem = VK_NULL_HANDLE;
    void *orbitalFxMapped = nullptr;
    std::vector<GpuOrbitalVent>  orbitalVents_;
    std::vector<GpuOrbitalColl>  orbitalColls_;
    std::vector<GpuOrbitalPlume> orbitalPlumes_;
    VkDescriptorSetLayout rainDescLayout = VK_NULL_HANDLE;
    VkDescriptorPool rainDescPool = VK_NULL_HANDLE;
    VkDescriptorSet rainDescSet = VK_NULL_HANDLE;
    VkPipelineLayout rainPipeLayout = VK_NULL_HANDLE;
    VkPipeline rainPipeline = VK_NULL_HANDLE;
    bool cv2LightningRanThisFrame = false;   // the rain light at the eye is this frame's (recordCloudsV2)
    glm::dvec3 rainPrevEye{0.0};
    void updateRainMotion(GpuCloudV2Params &p);   // fillCloudsV2Params: integrates the fall and the wind over sim time
    double rainPrevSimT = 0.0;
    bool rainPrevSimTValid = false;
    double rainFallPhase = 0.0;                  // integral of the reference fall speed (m)
    glm::dvec2 rainDrift{0.0}, snowDrift{0.0};   // integral of the wind (m, rain frame E/N)
    double snowFallPhase = 0.0;                 // the snow's fall phase (integral of its reference speed, m)
    glm::vec2 rainWindNow{0.0f};                 // eased wind (m/s)
    // The surface wind at the eye (2026-10-23, SatelliteSimRain.cpp surfaceWindAt): a pure function of place and sim
    // time (+ the storm towers and the rain map's last frame), shared by the rain / snow particles and the ambience.
    struct SurfaceWind
    {
        glm::vec2 v{0.0f};        // the wind now (rain frame E/N, m/s), gusts and outflow included, before easing
        glm::vec2 base{0.0f};     // the mean surface wind (m/s)
        glm::vec2 outflow{0.0f};  // the storms' and the shower's outflow (m/s)
        glm::vec2 cyclone{0.0f};  // a tropical cyclone's wind field (m/s; Weather.h CycloneState)
        float cycloneVmax = 0.0f; // that cyclone's own maximum wind (0 none within its reach)
        float gust = 0.0f;        // the gust fronts' envelope now (0 calm .. ~1.5 a strong front), for the ambience
        float storm = 0.0f;       // storm proximity (0 .. 1.5): towers within a few tens of km
        int gustsActive = 0;      // gust fronts contributing now
    };
    SurfaceWind surfaceWindAt(double simT, float rainRateN);
    SurfaceWind surfaceWindForAmbience();
    SurfaceWind surfaceWindNow_;
    double surfaceWindSimT_ = -1e300;
    float rainRateEased = 0.0f;
    float rainFallRefNow = 1.0f;
    bool rainPrevEyeValid = false;
    int rainModeLastFrame = 0;               // 0 none, 1 rain / snow, 2 diamond dust (harness state)
    uint32_t rainInstancesLastFrame = 0;
    int rainLevelsLastFrame = 0;
    void updateStars();
    // (its per-elevation table: starElTab_, with the catalogue's members above)
    void initPlanets(VulkanContext &ctx);                                       // planetBuf + planetDescSet, reusing starDescLayout
    void updatePlanets();                                                       // mirrors updateStars(); called right after it
    int pickPlanetAt(float clickX, float clickY, float screenW, float screenH); // mirrors
                                                                                // pickSatelliteAt but reads the already host-mapped
                                                                                // planetBuf directly — no device->host staging copy
    void formatSelectedPlanetInfo();                                            // mirrors formatSelectedSatInfo, fills planetInfoLine[]
    void createPlanetDiscs(VulkanContext &ctx);         // maps, UBO, set, pipeline (after initPlanets)
    void createPlanetDiscPipeline(VulkanContext &ctx);  // (viewport baked in: rebuilt on resize)
    void writePlanetDiscTargets(VulkanContext &ctx);    // the cloud composite / scene depth after they are recreated
    void destroyPlanetDiscs(VkDevice device);
    // The turbulence warp (2026-10-28, SatelliteSimTurbulence.cpp, shaders/turb_warp.frag): the composed frame
    // resampled through a seeing field before the UI.
    void createTurbWarp(VulkanContext &ctx);           // UBO, set, pipeline (init)
    void createTurbWarpFrame(VulkanContext &ctx);      // the frame copy at ctx.swapExtent (lazy on demand)
    void destroyTurbWarpFrame(VulkanContext &ctx);     // release on resize so inactive sessions pay 0 VRAM
    void writeTurbWarpTargets(VulkanContext &ctx);     // the cloud composite / scene depth after they are recreated
    void destroyTurbWarp(VkDevice device);
    void updateTurbWarp(VulkanContext &ctx);           // recordDraw: the UBO + whether the pass runs this frame
    void recordTurbWarp(VkCommandBuffer cmd, VulkanContext &ctx, VkImage image); // recordPreUiCopy
    nlohmann::json turbWarpJson() const;               // harness state
    void updatePlanetDiscs(GpuSatVisible *dst);         // from updatePlanets: the discs, the moons, the hand-off
    void recordPlanetDiscs(VkCommandBuffer cmd, const PointDrawPC &pc);
    double planetSinRingB(int planet) const;             // Saturn's rings' tilt toward the Earth (sin B); 0 for the rest
    nlohmann::json planetsJson() const;                  // harness state: the discs and the Galilean moons
    void updateLightPollutionDome(float dt);                                    // called each frame before updateStars(): fills lightDomeAz[]
    void uploadLightDome();                                                     // memcpys both dome halves into lightDomeBuf
                                                                                // + uploads to lightDomeBuf for sat_flare.comp
    void updateGpuTimingStats(VulkanContext &ctx);                              // called at top of recordCompute(): EMA-smooths
                                                                                // ctx.timestampMs into gpuMsSmoothed[]/gpuMsTotalSmoothed
    void initConstellation();                                                   // called once: loads definitions then builds orbits
    void writeResolvedSatTypes() const; // dumps resolved types (new attitude format) to the user data dir
    bool loadModelType(SatelliteType &t, SatModel &model); // Phase 3: read a geometry model file
    void bakeModelType(SatelliteType &t, const SatModel &model, int budget, size_t rosterCount,
                       std::vector<std::string> *logOut = nullptr); // bake + validate + OBJ (logOut: from a worker)
    // Max baked facet lobes per model type. GPU cost is (visible satellites of the type) × lobes,
    // so the budget depends on how many satellites fly the type: mass constellations keep it
    // tight, small rosters (stations, telescopes, depots) get enough to stay exact.
    static constexpr int kSatLobeBudget = 48;
    static constexpr int kSatLobeBudgetSmall = 256;
    static constexpr size_t kSatLobeSmallRoster = 10000;
    void loadDefinitions();                                                     // reads constellations.json; falls back to hardcoded defaults
    void loadHardcoded();                                                       // hardcoded satTypes + constellations (used as fallback)
    void buildOrbits();                                                         // populates satOrbits from satTypes + constellations
    // S1 (RELEASE_v1_1_PLAN.md): reads reflector_targets.json (real solar-farm sites, moddable
    // like constellations.json); falls back to generateReflectorTargetsRandomFallback() if
    // missing/malformed/empty. Called from buildOrbits(), same call-order constraint as the old
    // inline code it replaced (needs earthElevCpu, populated by createGlowResources() earlier in
    // init()). Sets reflectorTargetCount and reflectorObserverSpawnIdx.
    void loadReflectorTargets();
    // Fills groundBeams.solar from the solar targets nearest the observer and eases each one's tracker
    // angle toward the Sun, or at night the strongest beam landing on it (dirs: ground -> satellite,
    // observer ENU; hits: landing points relative to the observer's sea-level point; w: weights).
    struct SolarBeamHit { glm::vec3 hitQ, dirToSat; float weight; };
    void fillSolarSites(GpuGroundBeams &gb, const std::vector<SolarBeamHit> &hits, float dt);
    void fillPhonePools(GpuGroundBeams &gb, const int *target) const; // (SatelliteSimPhoneBeams.cpp)
    // Fallback used only when reflector_targets.json is absent/unusable: kNumReflectorTargets-1
    // uniformly-random lat/lon points, plus a REAL fixed entry at index 0 for the observer spawn
    // point (67S 67W) — fixes the same "index 0 left as a degenerate zero-vector" bug the JSON
    // path fixes, so both paths guarantee a real reachable target near spawn on first launch.
    void generateReflectorTargetsRandomFallback();
    // Shared by both paths above: looks up real terrain elevation at reflectorTargetsECEF[ti]
    // (3x3-max texel neighborhood, C12 follow-up #23) and writes reflectorTargetsRadiusM[ti].
    // Defaults to sea level if earthElevCpu isn't populated for whatever reason.
    void computeReflectorTargetElevationRadius(int ti);
    void loadSettings(); // reads settings.json; silently uses defaults if missing
    void saveSettings(); // writes settings.json next to exe
#ifdef __EMSCRIPTEN__
    void webAutosave(); // a browser tab closes without cleanup(): saves what changed, every few seconds
#endif
    // UC1: overwrites debugDisableMask/renderScale/advanced sliders per the named preset's table
    // (no-op data-wise for Custom — see GraphicsPreset comment). Recreates the render-scale
    // offscreen target since presets can change renderScale.
    void applyGraphicsPreset(GraphicsPreset p);
    // The tier a device should start on: Potato for MoltenVK on non-Apple GPUs (the 2015 MacBook Pro's GCN 1.0),
    // Planetarium for integrated / CPU / virtual GPUs and discrete ones with <= 2 GB of VRAM, else Medium.
    // Static and needs no SatelliteSim, so the startup graphics chooser can pre-select it before init; `why`
    // gets a one-line reason with the device's name, type and memory.
    static GraphicsPreset recommendedPresetForDevice(VkPhysicalDevice pd, std::string *why = nullptr);
    // UC1 first-run seed: recommendedPresetForDevice, logged. Only called when no persisted preset exists.
    GraphicsPreset seedGraphicsPresetFromDevice(VulkanContext &ctx) const;
    // Crash recovery steps the tier DOWN one: a full tier (Low .. Ultra, Custom) -> Planetarium -> Potato.
    static GraphicsPreset crashRecoveryPreset(GraphicsPreset current);
    void savePerfSnapshot(float cpuDt);                // appends one profiling record to perf_profiles/profile_log.jsonl
    nlohmann::json buildPerfSnapshotJson(float cpuDt); // the shared body of the above and of the sweep record
    void appendPerfRecord(const nlohmann::json &j);    // one JSONL line into perf_profiles/profile_log.jsonl
    void startKnockoutSweep();                         // Display tab "Run knockout sweep" button
    void updateKnockoutSweep(float cpuDt);             // one step of the sweep state machine; called
                                                       // once per frame from recordCompute()
    void updatePositions(double t, float dt = 0.0f);   // called each frame: fills satInputData + eci2enu
    void toggleTimeDirection() { timeDir = -timeDir; } // shared by KB_REVERSE and the left-panel Reverse button

    // ── Satellite picking (see "Satellite picking / selection tracking" members above) ────
    // Pure camera geometry mirror of sat_point.vert's projection (shaders/sat_point.vert:34,47,60-62);
    // shared by the one-shot full-buffer scan below and the per-frame tracked-selection reprojection.
    bool projectSkyDirToScreen(const glm::vec3 &skyDir, float screenW, float screenH,
                               float &outX, float &outY) const;
    // One-shot: copies satVisibleBuf back to a transient host-visible staging buffer and scans it
    // for the nearest on-screen visible satellite to (clickX, clickY). Returns -1 if none hit.
    int pickSatelliteAt(float clickX, float clickY, float screenW, float screenH);
    // The visible list read back for a pick (beside pickSatelliteAt).
    struct PickList
    {
        enum class At { None, Asked, Sent, Here } at = At::None;
        VkBuffer buf = VK_NULL_HANDLE, of = VK_NULL_HANDLE;
        VmaAllocation mem = VK_NULL_HANDLE;
        uint32_t count = 0, sats = 0;
        uint64_t frame = 0;
    } pickList_;
    bool pickListMake(VulkanContext &ctx);
    void pickListCopy(VkCommandBuffer cmd);
    void pickListRecord(VkCommandBuffer cmd, VulkanContext &ctx);
    void pickListDrop();
    bool pickListAsk();
    bool pickListHere();
    void formatSelectedSatInfo(); // fills selectedSatInfoBuf from satOrbits[selectedSatIndex]; call when selection changes
    // (2026-12-15) each frame: the followed / selected roster satellite's " (dead)" in followLabel and selInfoLine[0]
    // follows the time (a rewind past its death takes it off, playing past it puts it on: issue_20261215_200601)
    void refreshDeadLabels();

    // ── Small UI helpers shared across every UI builder method ────────────────
    // (formerly local lambdas inside the single monolithic buildUI(); now member
    // functions since buildUI is split across buildLeftHudPanel/buildSettingsWindow/etc.)
    // The automatic (window-height) factor may shrink text down to kAutoFontFloorPx, or to the player's own size where
    // that is already smaller. The floor was 16 px while the font was a baked bitmap (it broke up below that); the SDF
    // atlas (2026-10-21, UIRenderer::loadFont) stays clean at 9-12 px, so short windows now really get smaller text.
    static constexpr int kAutoFontFloorPx = 12;
    uint16_t fs(int base) const
    {
        const int eff = (int)(base * uiScale + 0.5f), user = (int)(base * uiScaleOwn + 0.5f);
        if (phone::active())
            return (uint16_t)std::max(eff, 13); // web/MOBILE.md: nothing smaller is read on a phone
        return (uint16_t)std::max(8, std::max(eff, std::min(user, kAutoFontFloorPx)));
    }
    // Defined in SatelliteSimUI.cpp — need AudioSystem's complete type (only forward-declared here).
    void sndRollover(bool nowHov, bool prevHov) const;
    void sndClick(bool nowHov, bool lmbPressed) const;

    // ── The phone's interface (SatelliteSimPhoneUI.cpp; web/MOBILE.md "The interface"). Drawn while phone::active(). ──
    struct PhoneUi;
    std::shared_ptr<PhoneUi> ph_;      // made at the first use (PhoneUi is that file's own)
    PhoneUi &phoneUi();
    void phoneBegin(const UIInput &inp, UIRenderer &ui, float dt);   // before anything is laid out: the windows, the keyboard
    void phoneBuild(const UIInput &inp, UIRenderer &ui, float dt);   // the bar, the flying controls, the sheet
    // buildSelectedSatPanel hands over what it found instead of drawing its panel.
    void phoneSelection(const char (*lines)[kSelInfoLineLen], bool satellite, bool canTrack, bool onScreen);
    void phoneSkyTap(bool picked);     // a tap on the sky, after its pick: opens the selection, or tucks things away
    bool phoneFadedBarTap(float x, float y); // (layout units) a tap where the faded time bar was: brings it back, picks nothing
    bool phoneBack();                  // the phone's Back: closes one thing; false: nothing was open
    bool phoneWindowRect(WindowChrome &chrome); // buildResizableWindow: fills the screen; false: another window is over it
    void phoneOpenPage(int page);
    void phoneHolds(UIRenderer &ui);   // which fingers are on the flying controls
    bool phoneFlying() const;          // a finger is
    bool phoneSelOpens();
    bool phoneCovered() const;         // a sheet or a window is over the picture
    bool phoneCommand(const std::string &what, std::string &msg);   // harness `ui phone ...`
    nlohmann::json phoneState();
    void phoneTarget() const;          // the open element can be pressed (phone mode): tools/harness/ui_phone.py checks its size
    float phoneTopInset() const;       // the notch, layout units (0 off a phone)
    float phoneToastUp() const;        // a toast's height above the bottom edge: clear of the bar or the sheet
    bool phoneSettingsList(int set = -1);         // Settings shows its list of tabs (else one tab); set: 0 / 1
    bool phoneSettingsDirect_ = false;            // the next opening of Settings goes to settingsActiveTab, not the list
    float phoneContentW() const;                  // the width inside the sheet, or the window, being drawn
    bool phoneNarrow(float minW = 620.0f) const { return phone::active() && phoneContentW() < minW; } // a row of controls does not fit
    static float touchMin(float v) { return phone::active() ? std::max(v, 44.0f) : v; } // a control's height under a thumb
    void phoneDeselect();
    void phoneToast(const std::string &m, bool warn);
    void phoneGyro(bool on);
    void phoneCapture(UIRenderer &ui, Clay_ElementId id);
    void phoneHeading(const char *key, int idx, const char *text);
    int  phoneGrid(const UIInput &inp, UIRenderer &ui, const char *key, const int *icons, const char *const *labels, int count, int cols,
                   float h, int on = -1, uint32_t disabled = 0);
    bool phoneRow(const UIInput &inp, UIRenderer &ui, const char *key, int idx, const char *label, const char *right, bool on = false);
    bool phoneSlider(const UIInput &inp, UIRenderer &ui, Clay_ElementId id, const char *label, float &v, float vmin, float vmax,
                     float step, const char *fmt, bool logScale = false, float fillFrom = -1e30f);
    bool phoneIconButton(const UIInput &inp, UIRenderer &ui, const char *key, int idx, int icon, const char *label, float w, float h,
                         bool on, bool enabled = true, float iconPx = 22.0f, bool bare = false);
    void phoneChips(const UIInput &inp, UIRenderer &ui);
    void phoneBar(const UIInput &inp, UIRenderer &ui, float dt);
    void phoneFlight(const UIInput &inp, UIRenderer &ui, float dt);
    void phoneSheet(const UIInput &inp, UIRenderer &ui, float dt);
    void phonePageMenu(const UIInput &inp, UIRenderer &ui);
    void phonePagePlaces(const UIInput &inp, UIRenderer &ui);
    void phonePageTime(const UIInput &inp, UIRenderer &ui);
    void phonePageView(const UIInput &inp, UIRenderer &ui);
    void phonePageWeather(const UIInput &inp, UIRenderer &ui);
    void phonePageConstellations(const UIInput &inp, UIRenderer &ui);
    void phonePageSelection(const UIInput &inp, UIRenderer &ui, bool top);

    // ── UI builders (defined in SatelliteSimUI.cpp) ────────────────────────────
    void buildLeftHudPanel(const UIInput &inp, UIRenderer &ui);
    void buildRightHudPanel(const UIInput &inp, UIRenderer &ui);
    void buildSelectedSatPanel(const UIInput &inp, UIRenderer &ui); // floating panel that tracks selectedSatIndex

    // Shared resizable+draggable+(optionally) closable window frame — title bar,
    // 8-direction edge/corner resize, bevel border — used by both the settings
    // window and the view-controls window so there is one window implementation,
    // not two. `buildBody` declares whatever content goes inside (tabs+content for
    // settings, a plain scroll list for view-controls). Returns true the frame the
    // close button was clicked (closable windows only), so callers can react (e.g.
    // save settings).
    // titleExtras (optional) adds elements to the title bar just left of the close button;
    // titleHighlight draws the title in the selection colour.
    bool buildResizableWindow(const UIInput &inp, UIRenderer &ui, WindowChrome &chrome,
                              int winId, const char *title, bool closable, bool &hovCloseFlag,
                              float defaultX, float defaultY,
                              float minW, float minH, float maxW, float maxH,
                              const std::function<void()> &buildBody,
                              const std::function<void()> &titleExtras = nullptr,
                              bool titleHighlight = false);
    std::string winTitleBuf_[32]; // buildResizableWindow's ellipsized titles, per winId (Clay keeps the pointers)
    static constexpr float kWinScreenMargin = 8.0f; // a window keeps this far inside the screen (size caps)
    // The right HUD panel's compact form (no FPS / version) when it would reach the left panel (buildRightHudPanel).
    bool hudCompact_ = false;
    bool hudCompactNoPlace_ = false; // compact, step 2: no nearest-place label either (2026-12-02)
    float hudCompactKey_ = -1.0f; // screen size + UI scale it was decided for
    int hudCompactSettle_ = 0;
    // A window's DEFAULT extent (2026-10-21, low resolutions): `px` (its 1080p size, which it keeps on any screen
    // that is big enough) but at most `frac` of the screen's extent `scr`, and never below `minPx` (unless the
    // screen itself is smaller; buildResizableWindow caps every size at the screen).
    static float winDefault(float px, float frac, float scr, float minPx = 0.0f)
    {
        return std::max(std::min(px, scr * frac), std::min(minPx, scr - 2.0f * kWinScreenMargin));
    }

    void buildSettingsWindow(const UIInput &inp, UIRenderer &ui);
    void buildSettingsTabbedBody(const UIInput &inp, UIRenderer &ui);
    void buildSettingsConstellationsTab(const UIInput &inp, UIRenderer &ui);
    void buildSettingsLaunchesTab(const UIInput &inp, UIRenderer &ui); // "Launches" (2026-10-21)
    void buildSettingsSkyTab(const UIInput &inp, UIRenderer &ui);      // "Sky" (2026-10-28): stars, planets, the Moon, comets, meteors, refraction
    void buildSettingsSoundTab(const UIInput &inp, UIRenderer &ui);
    void buildSettingsControlsTab(const UIInput &inp, UIRenderer &ui);
    void buildSettingsDisplayTab(const UIInput &inp, UIRenderer &ui);
    void buildSettingsPerformanceTab(const UIInput &inp, UIRenderer &ui);
    void buildSettingsPhotometryTab(const UIInput &inp, UIRenderer &ui);
    // part 0 = the Photometry tab's folds, 1 = the dark-sky / Milky Way / seeing folds the Sky tab shows (2026-10-30).
    void buildSettingsPhotometryRows(const UIInput &inp, UIRenderer &ui, int part);
    void buildSettingsCloudsTab(const UIInput &inp, UIRenderer &ui);
    void buildSettingsOceanTab(const UIInput &inp, UIRenderer &ui);
    void buildSettingsTerrainTab(const UIInput &inp, UIRenderer &ui);
    void buildSettingsAuroraTab(const UIInput &inp, UIRenderer &ui);   // the "Atmosphere" tab
    void buildSettingsWeatherTab(const UIInput &inp, UIRenderer &ui);
    void buildSettingsNightLightsTab(const UIInput &inp, UIRenderer &ui);
    void buildSettingsBeamsTab(const UIInput &inp, UIRenderer &ui);
    void buildSettingsAttributionsTab(const UIInput &inp, UIRenderer &ui);
    // Shared slider-row struct/renderer for the Clouds/Ocean/Terrain/Aurora tabs (split from one
    // combined "Clouds" tab, session 28 follow-up #9) — `idx` indexes the shared draggingCloud/
    // hovCloudMinus/hovCloudPlus member arrays and a function-local static text-buffer array, so
    // each tab's slider subset keeps its ORIGINAL global index (no renumbering needed) even though
    // only a slice of the full 0-32 range is passed to any one call.
    struct CloudSlider
    {
        const char *label;
        float *val;
        float vmin, vmax, step;
        const char *fmt;
        int idx;
    };
    // marksPreset: an edit sets the graphics preset to Custom (every tab but Sound). Slot idx 99-108
    // are the Sound tab's (ambience); 110/111 are the satellite ocean-glint pair added 2026-09-26 and
    // rendered from the Ocean tab.
    void buildCloudSliderRows(const UIInput &inp, UIRenderer &ui, CloudSlider *sliders, int count,
                              bool marksPreset = true);
    // Collapsible category grouping on top of buildCloudSliderRows. A section owns no slider
    // state — it only decides whether its slice of the array is rendered this frame — so a
    // slider's global `idx` (and therefore its hover/drag/text-buffer slots) is untouched by
    // which section it lands in, and sliders can be regrouped freely without renumbering.
    struct CloudSliderSection
    {
        const char *title;
        CloudSlider *sliders;
        int count;
        std::function<void()> extra = nullptr; // rows drawn under the sliders while open (switches that belong to it)
    };
    // base: this tab's first section slot (each tab owns its own range of open/hover states).
    void buildCloudSliderSections(const UIInput &inp, UIRenderer &ui, CloudSliderSection *sections, int count,
                                  int base = 0);
    void buildViewControlsWindow(const UIInput &inp, UIRenderer &ui);
    void buildViewControlsBody(const UIInput &inp, UIRenderer &ui);
    void buildIntroOverlay(const UIInput &inp, UIRenderer &ui, bool clearToolbars); // the opening's captions
    void buildCrashRecoveryNotice(float dt, const UIInput &inp, UIRenderer &ui); // NEW-3
    void buildGraphicsAutoNotice(float dt, const UIInput &inp, UIRenderer &ui);  // UC1 mechanism 3
    // ── Gamepad navigation of the selection (2026-10-03, pollGamepad) ──
    // With a satellite selected and no virtual cursor: D-pad left/right move a focus ring across its
    // buttons (Info, Go to, Trace pass, Track = SelActBtn id % 4), A presses the focused one (the
    // button's own click path: buildSelActionButton), B goes back one layer (padBack). The default pad
    // bindings moved to make room (time on D-pad up/down, pause X, reverse Y): kPadLayoutVersion.
    static constexpr int kPadLayoutVersion = 2;
    // Keyboard layout of the saved bindings (controls.key_layout). 2 (2026-10-28, issue 20261028_223530): T is Track,
    // I Info, G Go to / leave; "Select Satellite" lost its T (a saved T is dropped once), and "Leave Go To Here" was
    // renamed "Go To / Leave Here" (a saved key under the old name carries over).
    // 3 (2026-11-14): Z / C roll; Reset Elevation Z -> X, Toggle Cursor off C. 4 (2026-11-16): Tab toggles the FPS
    // mode (Toggle Cursor), Toggle UI moves to U (a saved default Tab on Toggle UI migrates; see loadSettings).
    static constexpr int kKeyLayoutVersion = 4;
    void trackToggle();          // Track (key T, the panel's button); during Go to it is the aim lock
    bool trackShownOn() const;   // the Track button lit
    bool selectionKeyAction(int bindIdx); // KB_INFO / KB_TRACK / KB_FOLLOW_STAY on the selection; false = nothing to do
    int padFocus = 0;               // 0 Info, 1 Go to, 2 Trace pass, 3 Track
    int padFocusSat = -1;           // the selection padFocus was chosen for (a new one resets it)
    bool padActivatePending = false; // A pressed: the focused button clicks in this frame's buildUI
    bool padActivateNow = false;
    char padHintBuf[64] = {};
    uint32_t selActionAvailMask() const; // which of the four buttons the selection has (bit = id % 4)
    void padFocusStep(int dir);
    bool padBack();                 // true if B did something (closed / left / released / deselected)
    bool padContextButton(int glfwPadButton, bool cursorActive); // true = used (the binding does not fire)
    bool padFocusVisible() const { return lastInputWasGamepad && !vCursorActive; }
    void buildScreenshotToast(float dt, const UIInput &inp, UIRenderer &ui);     // UC6 confirmation toast
    // UC3, the opening: on its first frame sets the scene (the moment, the cloud phase, key 0's pose, FPS mode on,
    // 1x running), then only advances introElapsed / introCaptionIndex, accumulates the UC1 benchmark and ends the
    // captions after the last key (finishIntro(false)). Called from recordCompute() ahead of the movement block,
    // which runs as in normal play.
    void updateIntro(float dt);
    void startIntroReplay(); // Display tab "Replay Intro" / harness `intro play`
    // Ends the captions (showIntro=false). cutShort=true (only the harness's `intro skip`) means no full caption
    // period was measured, so the benchmark promote/demote is skipped and the active preset stands.
    void finishIntro(bool cutShort);
    // UC1's promote / demote rule on a mean GPU frame time (finishIntro): the preset it would move `from` to.
    static GraphicsPreset introBenchDecision(float meanMs, GraphicsPreset from);
    void setLat(float newLatDeg);   // moves observer to a new latitude; used by the right panel's lat display scroll-adjust
    void adjustLon(float deltaDeg); // rotates observer around Earth's polar axis; right panel's lon display scroll-adjust
                                    // dt = simulated seconds elapsed this frame (0 when paused);
                                    // used for mirror slew rate so behaviour is consistent at all time scales
};

// Time scale options (simulated seconds per real second)
static constexpr float kTimeScales[] = {1.0f, 10.0f, 60.0f, 300.0f, 3600.0f,
                                        86400.0f, 86400.0f * 7.0f, 86400.0f * 30.0f, 86400.0f * 365.0f};
static constexpr const char *kTimeLabels[] = {"1x", "10x", "1m", "5m", "1h", "1d", "1w", "1mo", "1yr"};
static constexpr int kNumTimeScales = 9;

// ── UC3 the opening: the moment and the place (2026-11-13 "intro2"; 2026-11-16 the opening) ───────
// The opening plays the intro's captions over the player's own first minute in the scene. It starts where the user's
// saved cinematic "intro2" opened (made in the Cinematics window; the source file was <user data>/cinematics/intro2.json):
// on the ground in the Mississippi delta (Arkansas) at twilight, looking north up Starmind's train, with Reflect
// Orbital mirrors flaring and their beam on the eastern horizon (the busiest beam site, ~55 km east) and a Starship
// climbing out of Starbase, Texas over the Gulf to the south. From the first frame the player has the camera and the
// clock (1x, running); until 2026-11-16 the intro flew the cinematic's path to orbit while the HUD was locked.
//
// THE DATE was moved from the cinematic's (2036-11-21 23:19:46 UTC, a 16%-lit crescent) to the same scene four
// days later, for a quarter-to-half Moon (the user: some ambient light at night, where the clouds look best):
// 2036-11-25 23:15:46.57 UTC, the Moon 50% lit (first quarter), ~42 deg up in the south at dusk. It is the same
// launch geometry: a Starship from Starbase, Texas lifts off eastward at 23:10:16 (the cinematic's at 23:14:16),
// with the Sun ~4.5 deg up at the pad; the opening starts 330.6 s after lift-off, as the cinematic did, and the
// observer's Sun is -4.1 deg (the cinematic's -4.8). Found with `launch list` over Nov 23-27 (Nov 24's
// 41% Moon has an earlier, brighter twilight launch from a Boca Chica sea platform).
// Launches, beams and satellites are pure functions of sim time, so this moment is the same on every machine.
//
// RE-DATED 2026-12-10/11 with the story (the full Starmind constellation is 2040's, SatelliteSim.cpp's start time):
// the same place and look on 2040-11-09 at 23:26:01 UTC (the user's pick, 2026-12-11), the old twilight with a 31%
// Moon: a Starship lifted off eastward from Starbase Louisiana J-2 at 23:23:40, so the opening starts 141 s into its
// flight (330.6 s on the 2036 date). The new schedule has no eastward launch from the Gulf at that twilight on a
// half-Moon evening (`launch list` over Nov 9-14, Dec 8-13 and Jan 6-11; the other 30 deg launch near the old Sun
// was 2041-01-06 at 22%). First tried: 2040-12-10 23:58:41.6 (a 50% Moon and two Starships 7 s apart from Louisiana
// F-1 and C-1, but the observer's Sun at -12.5 deg: too dark).
static constexpr double kIntroSimStartJ2000S = 1289388361.0; // 2040-11-09T23:26:01Z
// The cloud map's phase at the opening's start (`drift phase=` in the harness). The cinematic was framed on the
// default map (2.774 at its own time); at Nov 25 that phase puts a cloud bank over the opening train and the
// horizon beam, and a sweep of 9 phases found 2.356 clear over the vantage with the beam showing. Session state,
// like a bookmark's drift: the player's drift RATE is kept.
static constexpr double kIntroCloudPhase = 2.356;
// The OLD intro's cloud layout as a rate (phase = rate x (time since J2000)); only the harness's
// `snapshot drift=intro` still reads it, to rebuild the map of a snapshot taken in a session that played that intro.
static constexpr float kIntroCloudDriftRate = 6.55e-6f;
// Where the opening puts the player (intro2's first key): the observer (metres above sea level, floored at the
// ground) and the look (az / el / vertical FOV, degrees), facing north up Starmind's train.
static constexpr double kIntroStartLatDeg = 33.56354697522229, kIntroStartLonDeg = -91.28908090163594;
// 350 m above sea level (~295 m above the delta) since 2026-12-01, issue_20261201_203017: at the ground (54.56) the
// forest birds (ambience.json, full at 30 m AGL, gone at 300 m) drowned the music and the opening felt glued down.
static constexpr float kIntroStartAltM = 350.0f;
static constexpr float kIntroStartAzDeg = 3.19f, kIntroStartElDeg = 18.25f, kIntroStartFovDeg = 46.50f;

// ── UC3 the opening's captions (RELEASE_v1_1_PLAN.md) ─────────────────────
// Shared between SatelliteSim.cpp (updateIntro / finishIntro) and SatelliteSimUI.cpp (buildIntroOverlay, the
// caption text): header-scope so both translation units see the identical table without a getter.
// `text == kIntroNoCaption` means "no new caption at this key" (introCaptionIndex holds the last non-null one).
// One key per songbeat (the cinematic's keys, which were 5 s apart, one per beat); the last key (no caption) is the
// end: the title fades over the second before it, then finishIntro(false).
struct IntroKeyframe
{
    float t;  // seconds from the opening's start (caption-clock seconds)
    Txt text; // the caption (src/text/ui_text_en.inc); kIntroNoCaption = none at this key
};
static constexpr Txt kIntroNoCaption = Txt::Count;
static constexpr float songbeat = 7.61f; // beat timings below are synced to this (music tempo)
static constexpr IntroKeyframe kIntroKeyframes[] = {
    {songbeat * 0.0f, Txt::NoteIntroYear},                // "2040" title/date card
    {songbeat * 1.0f, Txt::NoteIntroMegaconstellations},  // the first narrative line
    {songbeat * 2.0f, Txt::NoteIntroSunlightGlint},
    {songbeat * 3.0f, Txt::NoteIntroOrbitalNetwork},
    {songbeat * 4.0f, Txt::NoteIntroPromiseToMarkets},
    {songbeat * 5.0f, Txt::NoteIntroQuietSky},
    {songbeat * 6.0f, Txt::NoteSatLightSim},              // "SAT LIGHT SIM"
    {songbeat * 7.0f, kIntroNoCaption},                   // the end (53.27 s)
};
static constexpr int kIntroKeyframeCount = sizeof(kIntroKeyframes) / sizeof(kIntroKeyframes[0]);
static constexpr int kIntroYearIndex = 0;  // "2040" title/date card
static constexpr int kIntroTitleIndex = 6; // "SAT LIGHT SIM"
// The UC1 benchmark measures over the whole caption period (the player on the ground, steering).
static constexpr float kIntroBenchEndT = songbeat * 7.0f;
static constexpr const char *kGraphicsPresetNames[] = {"Planetarium", "Low", "Medium", "High", "Ultra", "Custom", "Potato"};
