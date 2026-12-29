#pragma once
// ── SatModel — satellite geometry, materials, attitude and baked reflectance ──────────────────
// Lighting overhaul (.plans/SAT_LIGHTING_PLAN.md, .plans/SAT_LIGHTING_PHASE3.md).
//
// Phase 2 introduced data-driven attitude (rigid groups with two-vector laws and 1-DOF joints).
// Phase 3 adds geometry: a satellite MODEL is a kinematic tree of those groups (a root with an
// attitude law, children hinged to their parent) carrying primitive components with physical
// materials. At load the model is tessellated once and baked into a short list of facet LOBES —
// each exact for a flat face — that sat_orbit.comp evaluates per visible satellite. The same
// triangle mesh feeds the brute-force validator and the OBJ shape export, and will feed the
// Phase 4 in-sim renderer, so lighting and visuals cannot disagree about where a part is.

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <nlohmann/json_fwd.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

// ── Attitude ──────────────────────────────────────────────────────────────────────────────────
// A satellite is one or more RIGID GROUPS. A ROOT group's orientation is a two-vector law: a
// primary body axis points exactly at a target direction, and a secondary body axis points as
// close as it can to a second target (TRIAD — the align/constrain scheme STK and GMAT use). A
// CHILD group (parent >= 0) is hinged to its parent: at joint angle 0 its body frame IS the
// parent's, and its joint rotates it about the hinge axis. Any group may carry a 1-DOF joint
// (for a root it rotates the root about one of its own body axes — the legacy knife-edge roll).
// Everything is a closed-form function of the current sim time — no integrated state — so
// sat_orbit.comp's forward/reverse reproducibility is unaffected.

// Directions an attitude law or joint can aim at. Must match the ATT_T_* constants in
// sat_orbit.comp.
enum class AttTarget : uint32_t
{
    Nadir = 0,            // toward Earth's centre
    Zenith,               // away from Earth's centre
    Sun,
    AntiSun,
    Velocity,             // along-track (circular orbits)
    AntiVelocity,
    OrbitNormal,          // r × v
    AntiOrbitNormal,
    SunReflectNadir,      // the normal that reflects sunlight straight down: normalize(sun + nadir)
    SunReflectGroundSite, // the normal that reflects sunlight onto the satellite's chosen ground
                          // site (TargetedReflector's lock-window + rate-limited-ease machinery)
    Count
};

enum class AttLaw : uint32_t
{
    TwoVector = 0, // primary/secondary targets (TRIAD)
    Tumble,        // uncontrolled spin about the satellite's own random axis (GpuSatOrbit tumble*)
    Count
};

enum class JointMode : uint32_t
{
    None = 0,
    Track,               // rotate about the joint axis so body `vector` points as close to `target`
                         // as possible (a solar-array gimbal)
    EdgeOn,              // rotate so body `vector` is perpendicular to `target` (smaller solution)
    FixedAngle,          // constant rotation of `angleDeg`
    FlareMitigationTilt, // rotation by the global flareMitigationTiltDeg slider, within the joint's own
                         // angle_deg (floor) and limit_deg (cap): attFlareTiltRad
    EdgeOnContinuous,    // EdgeOn, always the SAME branch (axis x vector turned toward the target): continuous in
                         // time, the joint turning once per orbit (the ISS TRRJ radiators, 2026-10-20: EdgeOn's
                         // "smaller rotation" swapped branches twice an orbit and the radiators flipped 180 deg)
    Count
};

// Upper bound on groups per type the GPU record carries (root + children, parents first).
// Must match SatType::groups in sat_orbit.comp.
static constexpr int kMaxAttitudeGroups = 4;
// The Earth radius the attitude limb uses (= satphot::kEarthRadiusM = R_EARTH in sat_photometry_common.glsl), and the
// radius a "limit_ref": "limb" joint assumes when an AttGeometry gives none (a 560 km orbit).
static constexpr double kAttEarthRadiusM = 6371000.0;
static constexpr double kAttDefaultRadiusM = kAttEarthRadiusM + 560000.0;

struct AttitudeGroup
{
    std::string name;
    int parent = -1;                       // index of the parent group (must be lower); -1 = root
    glm::vec3 hingePos{0.0f};              // child only: hinge point in the parent's body frame (m)
    AttLaw law = AttLaw::TwoVector;        // root only
    glm::vec3 primaryAxis{0.0f, 0.0f, 1.0f}; // root only: body axis that points exactly at primaryTarget
    AttTarget primaryTarget = AttTarget::Nadir;
    glm::vec3 secondaryAxis{1.0f, 0.0f, 0.0f}; // root only: body axis pointed as close as possible at secondaryTarget
    AttTarget secondaryTarget = AttTarget::Velocity;
    JointMode jointMode = JointMode::None;
    glm::vec3 jointAxis{1.0f, 0.0f, 0.0f};   // rotation axis (body frame; a child's hinge axis)
    glm::vec3 jointVector{0.0f, 0.0f, 1.0f}; // body vector the Track/EdgeOn objective applies to
    AttTarget jointTarget = AttTarget::Sun;
    float jointLimitDeg = 180.0f; // |rotation| clamp for Track/EdgeOn
    // "limit_ref": "limb" (2026-12-07): the clamp is jointLimitDeg PLUS the Earth-limb dip at the satellite's own radius,
    // acos(R / r) (23.2 deg at 560 km, 29.6 at 960). On a nadir-locked parent whose tracked vector is zenith at rest,
    // limit_deg -1 keeps that face 1 deg inside the cone no line of sight from the ground reaches, at every altitude.
    bool jointLimitFromLimb = false;
    float jointAngleDeg = 0.0f;   // FixedAngle rotation; FlareMitigationTilt: the model's own tilt (attFlareTiltRad)
    // Root only, set at run time (never read from a model file): the whole craft turned this far about the body
    // triad's SECOND axis, after the attitude law. For a root whose primary axis is (sin p, 0, cos p) with the
    // secondary on +X, a turn of d is the same craft built with p + d (B(p + d)^T B(p) is this rotation), so the
    // baked lobes and occlusion (triad coordinates) stay valid: the live Starmind bus pitch (applyStarmindBusPitch).
    float rootTurnDeg = 0.0f;

    bool operator==(const AttitudeGroup &o) const
    {
        return parent == o.parent && hingePos == o.hingePos && law == o.law &&
               primaryAxis == o.primaryAxis && primaryTarget == o.primaryTarget &&
               secondaryAxis == o.secondaryAxis && secondaryTarget == o.secondaryTarget &&
               jointMode == o.jointMode && jointAxis == o.jointAxis && jointVector == o.jointVector &&
               jointTarget == o.jointTarget && jointLimitDeg == o.jointLimitDeg &&
               jointLimitFromLimb == o.jointLimitFromLimb &&
               jointAngleDeg == o.jointAngleDeg && rootTurnDeg == o.rootTurnDeg;
    }
};

// The angle a FlareMitigationTilt joint turns: the global slider, never less than the model's own tilt ("angle_deg"
// on the joint: a design that flies tilted, the mitigated Starminds' 15 deg) and never more than its "limit_deg".
// sat_orbit.comp groupFrame is the same expression.
inline double attFlareTiltRad(const AttitudeGroup &g, double globalTiltRad)
{
    return std::min(std::max(globalTiltRad, glm::radians((double)g.jointAngleDeg)), glm::radians((double)g.jointLimitDeg));
}

// One rigid attitude group, GPU form (64 bytes, std430). Every body-frame vector is stored in the
// ROOT group's TRIAD coordinates — (t1b·v, t2b·v, t3b·v), with t1b = primaryAxis, t2b =
// normalize(primaryAxis × secondaryAxis), t3b = t1b × t2b; identity for the Tumble law — so the
// shader only builds the root's WORLD triad and rotates it down the tree. The body-frame half of
// the TRIAD construction is per-type constant and is done once on the CPU, in double precision.
// Must match AttGroup in sat_orbit.comp exactly.
struct GpuAttGroup
{
    uint32_t law;             // AttLaw (roots only)
    uint32_t primaryTarget;   // AttTarget (roots only)
    uint32_t secondaryTarget; // AttTarget (roots only)
    uint32_t jointMode;       // JointMode

    glm::vec3 jointAxisT;     // joint axis, root triad coordinates
    uint32_t jointTarget;     // AttTarget

    glm::vec3 jointVectorT;   // joint objective vector, root triad coordinates
    float jointLimitRad;

    float jointAngleRad;
    uint32_t parent; // parent group index, 0xFFFFFFFF = root
    float jointLimitLimb; // 1 = jointLimitRad is added to the limb dip acos(R_EARTH / R_sat) (AttitudeGroup::jointLimitFromLimb)
    float rootTurnRad; // roots: the frame turned about its second axis after the law (AttitudeGroup::rootTurnDeg); was pad1
};
static_assert(sizeof(GpuAttGroup) == 64, "GpuAttGroup layout mismatch");

// Names used in JSON (constellations.json "attitude_groups", model files, and the resolved dump).
const char *attTargetName(AttTarget t);
const char *attLawName(AttLaw l);
const char *jointModeName(JointMode m);
bool parseAttTargetName(const std::string &s, AttTarget &out);
bool parseAttLawName(const std::string &s, AttLaw &out);
bool parseJointModeName(const std::string &s, JointMode &out);

// Parses one attitude group. Parent NAMES are resolved to indices by the caller once every group
// of the list has been read (see resolveGroupParents). `warn` receives human-readable problems.
AttitudeGroup parseAttitudeGroupJson(const nlohmann::json &jg, size_t idx, std::string &parentName,
                                     std::vector<std::string> &warn);
// Resolves parent names collected by parseAttitudeGroupJson; false (with `problem`) on a
// reference to an unknown or later group.
bool resolveGroupParents(std::vector<AttitudeGroup> &groups, const std::vector<std::string> &parentNames,
                         std::string &problem);
// Structural checks shared by every attitude source (constellations.json, model files, legacy
// conversion). Empty return = valid.
std::string validateAttitudeGroups(const std::vector<AttitudeGroup> &groups);
nlohmann::json attitudeGroupToJson(const AttitudeGroup &g, const std::vector<AttitudeGroup> &all);

// True when any group's law or joint aims at SunReflectGroundSite (needs a SatGroundSiteAim).
bool attUsesGroundSite(const std::vector<AttitudeGroup> &groups);
// Root group index of group `gi` (follows parents).
int attRootOf(const std::vector<AttitudeGroup> &groups, int gi);
// Body vector (of group gi's tree) → the root's TRIAD coordinates, double precision.
glm::vec3 attTriadCoords(const std::vector<AttitudeGroup> &groups, int gi, glm::vec3 v);
GpuAttGroup toGpuAttGroup(const std::vector<AttitudeGroup> &groups, int gi);

// ── CPU attitude evaluation (mirror of sat_orbit.comp's group frames) ───────────────────────
// Used for posed OBJ export now and the Phase 4 follow camera later. Hand-mirrored from GLSL:
// keep evalGroupFrames() and sat_orbit.comp's groupFrame()/type frame loop in step.
struct AttGeometry
{
    glm::dvec3 nadir{0.0, 0.0, -1.0};
    glm::dvec3 velocity{1.0, 0.0, 0.0};
    glm::dvec3 sun{0.0, 0.0, 1.0};
    glm::dvec3 siteIdeal{0.0, 0.0, -1.0}; // SunReflectGroundSite stand-in
    double tumbleAngle = 0.0;
    glm::dvec3 tumbleAxis{0.0, 0.0, 1.0};
    double flareTiltRad = 0.0;
    // Distance of the satellite from the Earth's centre (m), for a "limit_ref": "limb" joint. 0 = not given: the limb
    // of a 560 km orbit (kAttDefaultRadiusM) — the illustrative / tool poses only; every orbit-driven caller sets it.
    double radiusM = 0.0;
    bool forceTumble = false; // a dead satellite (Kessler): the root tumbles whatever its law
    // With forceTumble, a dead ROSTER satellite (2026-12-15, issue_20261215_200601): the whole craft, joints included,
    // is posed by its law at the moment it died (nadir / velocity / siteIdeal turned back along the orbit by
    // deadMeanMot * deadTau; the Sun as now) and that pose turned about tumbleAxis by deadTumbleAngle(deadTau,
    // deadRate, deadDelta): no step at death, the joints frozen where they were. sat_orbit.comp mirrors it.
    bool deadOp = false;
    double deadTau = 0.0, deadRate = 0.0, deadDelta = 0.0, deadMeanMot = 0.0;
    bool jointsRest = false;  // "open book" (a train raising, launches): every joint at its rest angle
    // With jointsRest: the share of each joint's law angle (0 = at rest; a raising satellite easing out of the open
    // book above SatModel::openBookBelowM, satRestEaseAt). sat_orbit.comp: gJointsLaw.
    double restEase = 0.0;
    // Attitude override (launches, 2026-10-20): a satellite in a payload stack, just released from it, a fairing half
    // or a rocket stage. The root group's body -> world rotation is slerp(the law's, fixR, fixW): fixW 1 = fixR alone.
    double fixW = 0.0;
    glm::dmat3 fixR{1.0};
};
// Rigid transform per group: posed = R * rest + t (rest = the model's body frame with every
// joint at 0; world = the frame AttGeometry's directions are given in).
struct GroupPose
{
    glm::dmat3 R{1.0};
    glm::dvec3 t{0.0};
};
std::vector<GroupPose> evalGroupPoses(const std::vector<AttitudeGroup> &groups, const AttGeometry &geo,
                                      bool jointsAtZero);
// A dead roster satellite's tumble angle tau seconds after the whole second it is drawn dead from (AttGeometry::deadOp;
// sat_orbit.comp DEAD_SPINUP_S): rate * tau plus the absolute phase at death (delta, [0, 2 pi)) eased in over
// kDeadSpinUpS. 0 at tau = 0 (the pose it flew), and from kDeadSpinUpS on the absolute tumble ph0 + rate (t - epoch)
// whenever it died: a satellite seen dying and one jumped to agree once it has spun up, so a hold released later
// (kesslerRosterHold) moves it by the orbit's turn over the held seconds only (< 1 deg).
constexpr double kDeadSpinUpS = 30.0;
inline double deadTumbleAngle(double tau, double rate, double delta)
{
    const double x = tau <= 0.0 ? 0.0 : tau >= kDeadSpinUpS ? 1.0 : tau / kDeadSpinUpS;
    return rate * std::max(tau, 0.0) + delta * x * x * (3.0 - 2.0 * x);
}
// Extra translation of a component of `group` whose joint turns it about its own pivot (rest offset
// from the group hinge — SatComponent::pivot): (R_parent − R_group)·pivot. Zero for a root group, a
// zero pivot, or joints at rest. Every consumer that poses a POSITION adds it (occlusion samples and
// occluders, the reference ray-casts, OBJ export, the mesh renderer; sat_orbit.comp mirrors it).
glm::dvec3 satPivotOffset(const std::vector<AttitudeGroup> &groups, const std::vector<GroupPose> &poses, int group,
                          const glm::dvec3 &pivot);

// ── Geometry + materials ──────────────────────────────────────────────────────────────────────
struct SatMaterial
{
    std::string name;
    float diffuseAlbedo = 0.1f; // Lambertian albedo ρd
    float specularF0 = 0.04f;   // Fresnel reflectance at normal incidence (Schlick)
    float roughness = 0.2f;     // microfacet α
    glm::vec3 color{1.0f};      // visual tint (sprite colour, OBJ export)
    // Microfacet distribution. GGX (default) has long power-law tails; Beckmann's are Gaussian —
    // the one to use when α comes from a Phong cos^n fit (α = sqrt(2/(n+2)) is the Beckmann
    // equivalence), since GGX at the same α is ~10x brighter 30 deg off the peak. After `color` so
    // the presets' positional initializers still fit.
    bool beckmann = false;
    // Procedural surface detail for the mesh renderer (Phase 4b; sat_mesh.frag). Visual only: every
    // pattern modulates albedo with an area-weighted MEAN of 1, so the photometry's scalar values stay
    // right. -1 = automatic (from the preset the material came from), else a SatSurfacePattern.
    int pattern = -1;
    std::string preset; // the preset it was built from ("" = none); drives the automatic pattern
    // Diffuse TRANSMISSION (Phase 4f — flexible arrays on a Kapton blanket, as on the ISS): the
    // area-mean fraction of the light falling on the OTHER side of this face that leaves this side
    // diffusely, V band. Photometry: T/π · diffArea · (−n·s)₊(n·o)₊ in every lobe evaluator; the
    // renderer tints it with transmissionColor (luminance-normalised on packing) and, with the solar
    // cell pattern, sends it through the gaps between cells (the cells themselves are opaque).
    float transmission = 0.0f;
    glm::vec3 transmissionColor{1.0f, 0.55f, 0.15f}; // Kapton: amber (blue absorbed)
    // Open lattice (a truss): the fraction of the surface that is solid members, 0..1 (JSON
    // "coverage"; 1 = a solid surface). Photometry: every facet counts coverage × its area, and a
    // closed primitive (box, cylinder, cone, sphere) adds its inner faces, seen through the gaps of
    // the near side, at coverage·(1 − coverage). A part in such a material never shadows anything
    // (its occluder is kept, so occluder i is still component i, but no lobe lists it). The
    // renderer cuts the members out of the surface (the "truss" pattern) with the same area mean.
    float coverage = 1.0f;
    float trussPitch = 1.0f; // truss bay size, metres (members along the edges of every bay + one diagonal)
    // A mirror's HAZE (2026-10-21, JSON "haze": {"fraction", "roughness"}): a share of the specular reflectance
    // scattered into a second, broader lobe of its own roughness — a silvered film's sharp core plus the wide
    // wings its surface finish puts around it (Iridium's Main Mission Antennas: one GGX lobe was 1.5-3 mag too faint
    // 2-15 deg off the mirror direction). Specular = F·((1 − f)·D_core + f·D_haze)·G/4; diffuse and transmission
    // are unchanged. bakeSatLobes emits each hazy facet group as two lobes with the same normal and area: the core
    // (specular area × (1 − f), all of the diffuse / transmission) and the haze (specular area × f, nothing else).
    float hazeFraction = 0.0f;   // 0 = no haze
    float hazeRoughness = 0.04f; // the haze lobe's α (same distribution as the core)
    // MINNAERT diffuse (2026-10-22, JSON "minnaert": k in [0.2, 1]): the diffuse radiance factor
    // ρ(k+1)/(2π)·(cos i·cos e)^(k−1) instead of Lambert's ρ/π, i.e. intensity ρ(k+1)/(2π)·A·(cos i·cos e)^k. k = 1 is
    // Lambert exactly (every material without the key). k < 1 is a rough or limb-flattened surface: brighter than
    // Lambert at grazing light and view, the same reflected power at normal incidence. Starlink's nadir face
    // (Mallama 2020a's regression on 830 V1.0 passes: k = 0.58 ± 0.08). Transmission stays Lambertian. Under the broad
    // earthshine source the effective cos i is the face's irradiance / the cap's total (SatEarthLight). GPU form:
    // GpuSatLobe::distribution bits 1-7, the mesh material's beckmann bits 1-7 (satMinnaertCode).
    float minnaertK = 1.0f;
};
// Minnaert k <-> its 7-bit code (0 = k 1, Lambert): k = 1 − code/127, k >= 0.2.
inline uint32_t satMinnaertCode(double k)
{
    const double c = std::round((1.0 - std::clamp(k, 0.2, 1.0)) * 127.0);
    return (uint32_t)std::clamp(c, 0.0, 127.0);
}
inline double satMinnaertFromCode(uint32_t code) { return 1.0 - (double)(code & 127u) / 127.0; }
enum SatSurfacePattern : int
{
    kPatternNone = 0,
    kPatternSolarCells = 1, // cell grid with lighter substrate gaps, per-cell facet jitter
    kPatternMli = 2,        // crinkled film: micro-facet normals instead of a blurred lobe
    kPatternPanelSeams = 3, // panel joints every 0.5 m
    kPatternTruss = 4,      // open lattice: members on a square bay grid + alternating diagonals
    kPatternHexTiles = 5,   // heat-shield tiles: ~0.3 m hexagons, thin lighter gaps, per-tile shade jitter
};
// The pattern a material draws with (resolving -1).
int satMaterialPattern(const SatMaterial &m);
// Built-in presets — INITIAL ESTIMATES, calibrated against reference satellites in Phase 3c.
const std::vector<SatMaterial> &satMaterialPresets();
struct SatModel;
// The model with its "boom" material painted matte black (the black_paint preset; geometry, order and every other
// material as they are): photometry.reflect_matte_booms. False, `out` untouched: the model has no such material.
bool satModelMatteBooms(const SatModel &m, SatModel &out);

enum class PrimitiveKind : uint32_t
{
    Plane,    // size [w, h] in local XY, front normal +Z
    Box,      // size [x, y, z]
    Cylinder, // radius, height along local Z (centred), optional caps
    Cone,     // radius_bottom (z = -h/2), radius_top (z = +h/2), height; optional caps
    Sphere,   // radius
    // 2026-10-19 (rocket models): a body of revolution about local Z from a meridian polyline r(z) —
    // ogive noses, domes, fairings, boattails, engine bells. JSON "profile": [[z, r], ...] (z relative to
    // `position`; recentred at load so the profile spans [-height/2, height/2], `position` moved to match;
    // `radius` / `radiusTop` = r at its bottom / top end). Occluder: the exact frustum through its end radii.
    Profile,
    // A tapered, thick fin or wing: a trapezoid planform along local +X (span) from a root chord on the
    // local Z axis (centred on z = 0, the leading edge toward +Z) to a tip chord whose leading edge sits
    // `sweep` m aft of the root's; thickness along local Y, tapering root to tip, with bevelled leading and
    // trailing edges. Occluder: its bounding box.
    Fin,
    // 2026-11-04 (Reflect Orbital's quadrant sails): a flat polygon in local XY, front normal +Z, JSON
    // "vertices": [[x, y], ...] counter-clockwise seen from +Z and star-shaped about their mean (fanned from it);
    // optional "back_material" / "single_sided" as a plane. A thin membrane: never an occluder (its occluder entry is
    // a non-blocking plane over its bounding box, satComponentOccludes() false), so the reference and the GPU agree.
    Polygon,
};
// The occluder kind of an exact cone frustum (a Profile's): half = (r at -hz, r at +hz, hz). Not a
// PrimitiveKind a component can have; sat_orbit.comp / sat_mesh.frag kind 5.
static constexpr uint32_t kOccluderFrustum = 5;
static_assert((uint32_t)PrimitiveKind::Profile == kOccluderFrustum, "a Profile's occluder kind is its own");

struct SatFinShape
{
    float rootChord = 1.0f, tipChord = 0.5f, span = 1.0f;
    float sweep = 0.0f;                         // tip leading edge aft of the root's, metres (+ = swept back)
    float thickness = 0.1f, tipThickness = -1.0f; // root / tip; tip < 0 = root x tipChord / rootChord
    float bevel = 0.15f;                        // share of the chord over which each edge thins to 30%
};

struct SatComponent
{
    std::string name;
    PrimitiveKind prim = PrimitiveKind::Plane;
    glm::vec3 size{1.0f};       // plane: (w, h, -); box: (x, y, z)
    float radius = 1.0f;        // cylinder, sphere; cone: bottom radius
    int sphereSubdiv = 2;       // sphere: icosphere levels (20 x 4^n faces; "subdivisions")
    float radiusTop = 0.0f;     // cone
    float height = 1.0f;        // cylinder, cone
    bool caps = true;           // cylinder/cone end caps
    bool singleSided = false;   // plane: omit the back face
    glm::vec3 position{0.0f};   // relative to the group's hinge (root: the body origin), metres
    glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
    int material = 0;           // index into SatModel::materials
    int backMaterial = -1;      // plane back face; -1 = same as `material`
    int group = 0;              // index into SatModel::groups
    // Per-component joint pivot (JSON "pivot", same frame as `position`: relative to the group's
    // hinge). The group's joint then turns this component about the joint axis through hinge+pivot
    // instead of through the hinge: one joint, several parallel axes — the ISS's four beta gimbals
    // in one group, all at the same angle. Normals (every lobe, every magnitude) are unaffected; a
    // posed POSITION gains satPivotOffset(). Child groups only, and only groups with no children.
    glm::vec3 pivot{0.0f};
    // Visual detail only (JSON "render_only"): drawn by the mesh renderer, absent from the photometry
    // (no facets, no lobes, never an occluder, no `sources` entry required). For greebles too small
    // to change a magnitude. loadSatModel moves these after every photometric component, so the
    // photometric components keep indices 0..n-1 and occluder i stays component i.
    bool renderOnly = false;
    // Profile (PrimitiveKind::Profile): the meridian (z, r), z ascending or not, recentred (see above).
    std::vector<glm::vec2> profile;
    float profileShift = 0.0f; // load-time only
    int profileCaps = 0;       // Profile: end discs, bit 0 = the lower-z end, bit 1 = the upper (JSON "caps": bool | "bottom" | "top")
    // Profile: a second material over an arc of azimuth (degrees from local +X toward +Y, start < end, may
    // pass 360) — a heat shield on the windward half. JSON "arc_material", "arc_deg": [start, end].
    int arcMaterial = -1;
    glm::vec2 arcDeg{0.0f, 0.0f};
    // Profile: the inside drawn too, in this material (an open engine bell; JSON "inner_material"). Render
    // mesh only: the photometry has no inner faces (an open bell's inside is mostly hidden by its rim).
    int innerMaterial = -1;
    // Profile: a partial body of revolution (JSON "sweep_deg": [start, end], degrees from local +X toward +Y): a
    // fairing half. Default the full turn. The occluder stays the full frustum (a half shell's only use so far is a
    // model of its own, where nothing else is shadowed).
    glm::vec2 sweepDeg{0.0f, 360.0f};
    SatFinShape fin; // PrimitiveKind::Fin
    std::vector<glm::vec2> polygon; // PrimitiveKind::Polygon: the outline in local XY (counter-clockwise from +Z)
    // Stowed for launch (JSON "stow", 2026-10-19): an accordion-folded array or radiator packs toward its root. With
    // the unfolding progress P (SatOrbitElems::unfoldT0/Dur; 1 = deployed) its extent along stowAxis beyond the plane
    // dot(stowAxis, x) = stowRoot (rest BODY frame) is scaled by s = mix(stowScale, 1, smoothstep(stowP0, stowP1, P)).
    // stowScale 1 = never stowed. The photometry scales the lobes it is part of by the same area (GpuSatLobe::stowPack).
    glm::vec3 stowAxis{0.0f};
    float stowRoot = 0.0f;
    float stowScale = 1.0f;
    float stowP0 = 0.0f, stowP1 = 1.0f;
    // JSON "stow": {"mode": "radial"} (2026-11-04, a sail pulled out by its booms): the part's extent PERPENDICULAR to
    // stowAxis, measured from the line through the body origin along it, is scaled by s instead (stowRoot unused):
    // a sail in the XY plane with axis Z shrinks toward the bus. Its area goes as s^2 (GpuSatLobe::stowPack's k).
    // Packed for the mesh as a stow vector of length 2 - stowScale (> 1; the plane mode's is 1 - stowScale < 1).
    bool stowRadial = false;
    // Folded for launch (JSON "fold", 2026-10-20): after the stow scaling, the part is turned about the line through
    // foldPoint along foldAxis (rest BODY frame) by foldAngle x (1 - smoothstep(foldP0, foldP1, P)) radians: an array
    // folded flat onto the bus, half of a bus folded over the other (Starmind). Mesh only (sat_mesh.vert); the
    // photometry ignores it (a satellite is folded only in its dispenser and for a minute or two after release).
    glm::vec3 foldPoint{0.0f}, foldAxis{0.0f};
    float foldAngle = 0.0f;
    float foldP0 = 0.0f, foldP1 = 1.0f;
    // Built on this date (JSON "since": "YYYY-MM-DD", 2026-10-21, stations module by module): the part exists from
    // then on (days since J2000; -1e30 = always). With the deployment era on, a part not built yet is not drawn
    // (sat_mesh.vert collapses it, its occluder casts no shadow) and its lobes carry nothing (GpuSatLobe::
    // distribution's build code, satLobeBuilt / sat_orbit.comp lobeBuilt). Lobes never merge across dates.
    double sinceDays = -1e30;
};

// Build-date codes (2026-10-21): 0 = always there; else floor(days since J2000) + kSatSinceBias (dates from 1918 on,
// exact in a float). Carried in GpuSatLobe::distribution bits 8-31 and the mesh component buffer.
constexpr double kSatSinceBias = 30001.0;
inline uint32_t satSinceCode(double sinceDays)
{
    if (!(sinceDays > -kSatSinceBias + 1.0))
        return 0u;
    const double c = std::floor(sinceDays) + kSatSinceBias;
    return (uint32_t)(c < 1.0 ? 1.0 : c > 16777215.0 ? 16777215.0 : c);
}
// Is a part / lobe with this code there on day `nowDays` (days since J2000; +huge = everything)?
inline bool satSinceBuilt(uint32_t code, double nowDays) { return code == 0u || (double)code - kSatSinceBias <= nowDays; }
// "YYYY-MM-DD" -> days since J2000 (2000-01-01 12:00 UTC); NaN if malformed.
double satDateToDays(const std::string &s);

// Fin geometry helpers (SatModel.cpp): the 12 corners of a fin's hexagonal-section prism, local frame —
// [0..5] the root section, [6..11] the tip, each going LE, upper-front, upper-back, TE, lower-back, lower-front.
void satFinCorners(const SatFinShape &f, glm::dvec3 out[12]);
// A profile's tessellation azimuths: n uniform steps plus the arc material's boundaries, ascending in [0, 2pi].
std::vector<double> satProfileAzimuths(const SatComponent &c, int n);
// Whether azimuth `phi` (radians) lies in the arc material's range.
bool satProfileInArc(const SatComponent &c, double phi);

// Provenance of one part of a model (benchmarking M4): every group, component and model-local
// material should be covered by a `sources` entry naming where its numbers come from.
//   status "sourced"  — taken from a cited publication
//          "derived"  — computed from sourced values plus a stated constraint
//          "estimate" — no source; the reason and the plausible range belong in `value`/`note`
//          "calibrated" — fitted to a benchmark (name it, the metric and the commit in `source`);
//                         that benchmark then checks the fit, not the model — say which ones stay
//                         held out
struct SatModelSource
{
    std::string subject; // group, component or material name ("attitude" for the pointing law)
    std::string status;
    std::string value;   // the number(s) as used
    std::string source;  // citation / URL / derivation
};

struct SatModel
{
    std::string id;   // file stem
    std::string name; // display name
    std::vector<AttitudeGroup> groups;
    std::vector<SatMaterial> materials;
    std::vector<SatComponent> components;
    std::vector<SatModelSource> sources;
    std::vector<std::string> localMaterials; // materials defined in the model file (need sources)
    // Deployment after release from a launch vehicle (JSON "deployment", 2026-10-19): the stowable components unfold
    // over unfoldDurS, starting unfoldDelayS after the satellite leaves its dispenser. 0 = arrives deployed.
    double unfoldDelayS = 0.0, unfoldDurS = 0.0;
    // (JSON "deployment": "open_book_below_km", 2026-12-10) A train member raising flies "open book" (every joint at
    // rest: the low-drag pose) only below this height above the Earth's radius (m), and its on-station law above it,
    // eased in over kOpenBookEaseS (SatelliteSimLaunches.cpp memberRecord). 0 = open book the whole raise.
    double openBookBelowM = 0.0;
    // Docking ports (JSON "docking_ports", 2026-10-20, crew rotations): where a visiting spacecraft docks, in the
    // ROOT group's body frame (the station's), the contact point and the port's outward axis. Render/mission data
    // only (no photometry).
    struct DockPort
    {
        std::string name;
        glm::dvec3 pos{0.0};
        glm::dvec3 axis{1.0, 0.0, 0.0};
        std::string use = "crew"; // (2026-10-21) the visiting vehicles that take it: "crew" / "cargo" (JSON "use")
        double sinceDays = -1e30; // the port's module is there from this date ("since"; stations module by module)
    };
    std::vector<DockPort> dockPorts;
};

// Does component `ci` block light in the photometry and the renderer's shadows? Not when it is
// render-only or made of an open lattice (SatMaterial::coverage < 1).
bool satComponentOccludes(const SatModel &m, int ci);

// Subjects of a model that no `sources` entry covers (groups, components, model-local materials).
// Empty = every part is explained, though some may be explained as estimates.
std::vector<std::string> unexplainedModelParts(const SatModel &m);

// Loads data/satellite_models/<id>.json. Returns false with `err` on any structural problem;
// non-fatal issues go to `warn`.
bool loadSatModel(const std::string &path, const std::string &id, SatModel &out, std::string &err,
                  std::vector<std::string> &warn);

// ── Tessellation ──────────────────────────────────────────────────────────────────────────────
// One triangle of the model in REST pose (every joint at 0), body frame of its tree, metres.
struct SatTri
{
    glm::dvec3 p[3];
    glm::dvec3 n; // unit face normal (outward)
    double area;
    // Intrinsic normal spread (GGX α² units) of the SMOOTH surface this flat facet stands in for:
    // 0 for planes/boxes, (Δφ)²/12 for a revolved side facet spanning Δφ, Ω/2π for a sphere facet
    // of solid angle Ω. Without it a faceted cylinder would glint as N tiny flat mirrors instead of
    // one continuous band. Isotropic — slightly over-blurs a cylinder along its axis.
    double spread2 = 0.0;
    int group;
    int material;
    int component;
};
std::vector<SatTri> tessellateSatModel(const SatModel &m);

// ── Baked reflectance: facet lobes ────────────────────────────────────────────────────────────
// Radiant intensity per unit solar irradiance (m²/sr-ish; I/r² is the flux ratio to the sun's):
//   I = Σ_k  ρd/π·diffArea·(n·s)₊(n·o)₊  +  area·D_GGX(n·h; α_eff)·F(s·h)·G/4
// GPU form, 48 bytes std430. Must match SatLobe in sat_orbit.comp.
struct GpuSatLobe
{
    glm::vec3 normalT; // lobe normal, root triad coordinates of its group's tree
    uint32_t group;

    float area;     // m² — specular term
    float diffArea; // m² — diffuse term (area × mean resultant length of the merged normals)
    float albedoD;  // ρd
    float f0;       // Schlick F0

    float alpha2Mat; // α_material² + α_spread² (sun / Earth source size added in the shader)
    // Phase 3b occlusion (GPU form, filled by packSatOcclusionGpu; the CPU evaluators ignore them).
    uint32_t sampleFirst;  // first GpuSatLobeSample — relative to the type until upload rebases it
    uint32_t sampleCount;  // 0 = never occluded
    uint32_t occluderMask; // bit i: the type's occluder i can block this lobe (occluders 0-31)

    uint32_t distribution; // bit 0: 0 = GGX, 1 = Beckmann (the majority by area of the merged faces); bits 1-7: the
                           // Minnaert code (satMinnaertCode, 0 = Lambert); bits 8-31: the lobe's build-date code
                           // (satSinceCode; 0 = always: stations built module by module)
    float transmission;    // Phase 4f: diffuse transmission, V band (SatMaterial::transmission), 0 = opaque
    uint32_t occluderMaskHi; // occluders 32-63 (kMaxOccluders = 64 since the ISS model)
    // Stowed parts in this lobe (2026-10-19): bits 0-15 k = the area share lost when fully stowed (Σ share x (1 -
    // stowScale)), 16-23 / 24-31 the unfolding window p0 / p1 (x 255). Unfolding progress P: the lobe's area x
    // (1 - k (1 - smoothstep(p0, p1, P))). 0 = nothing stowable. satLobeStowFactor(); sat_orbit.comp lobeStow().
    uint32_t stowPack;
};
static_assert(sizeof(GpuSatLobe) == 64, "GpuSatLobe layout mismatch");

// The Sun's disc as a source (2026-10-21; satLobeIntensitySun, sat_orbit.comp / sat_mesh.frag sunA2). A fixed disc
// maps onto half vectors h = (s + o)/|s + o| as an ELLIPSE: semi-axis R/2 in the plane of incidence and R/(2 cos θd)
// across it (θd = the angle between s and h; dω_o = 4 (o·h) dω_h), so the disc is folded into each lobe as an
// anisotropic α² pair in the frame (p, q, h) — p in the plane of s and o, q = s × o across it:
//   α_p² = α_m² + S·w(α_m²/S),   α_q² = α_m² + (S/c²)·w(α_m² c²/S),   c = s·h,   S = kSunAlpha²,
//   w(x) = v + (1 − v)/(1 + k x): S·w is the disc's share of the convolution's peak — the disc's centre (S,
//   kSunAlpha = (R/2)·sqrt(1 − u/3), limb darkening u = 0.6) for a material sharper than the disc, its variance (v)
//   for a broad one (GGX's peak curvature is twice Beckmann's at one α: v 1.125 / 0.5625).
// Measured against the material lobe convolved with a limb-darkened disc (brute force over the disc,
// scratchpad photometry_fixes/scripts/sunref*.py): peak within 0.05 mag up to 75 deg of incidence for α 0..0.3, both
// distributions; a circular reflected beam for a flat mirror. Until 2026-10-21 it was one isotropic α 0.0023 (the
// uniform disc's peak at normal incidence): 1/cos θ too bright at oblique incidence (-0.26 mag at 50 deg, -0.95 at
// 70) and cos θ too narrow across the plane of incidence (the Iridium flare validation).
static constexpr float kSunAlpha = 0.00208f;
static constexpr float kSunW_GGX = 1.125f, kSunK_GGX = 4.0f;   // w(x) for GGX lobes
static constexpr float kSunW_Beck = 0.5625f, kSunK_Beck = 3.0f; // and Beckmann lobes
// Exact limb-darkened solar disc convolved with narrow Beckmann mirror roughness (2026-12-07):
// for ultra-sharp Beckmann mirrors (α < 0.00158, α² < kMirrorSunDiscMaxA2), folding the Sun's 0.2666 deg disc
// into a Gaussian (or worse, GGX's 1/θ⁴ tail) smears the beam kilometers past the real solar limb. Keep in step
// with sat_photometry_common.glsl / sat_mesh.frag.
static constexpr float kSunAngularRadiusRad = 0.004654f; // Sun angular radius (rad, 0.2666 deg)
static constexpr float kMirrorSunDiscMaxA2  = 2.5e-6f;   // α ≈ 0.00158 threshold for sharp Beckmann solar-disc path

struct SatLobeBakeStats
{
    int triangles = 0;
    int exactLobes = 0;      // lobes after merging identical (group, material, normal) faces
    int lobes = 0;           // final count after the budget merge
    // Validator |Δmag| over configurations within 5 mag of the model's TYPICAL brightness (median
    // over random sun/observer pairs) — dimmer, grazing configurations are where a merged lobe's
    // cosine clipping dominates, and they are far below anything visible.
    double maxErrMag = 0.0;
    double p95ErrMag = 0.0;
};

// Merges triangles into ≤ budget lobes (exact merge first, then angular agglomeration within the
// same group + material), expressed in root triad coordinates. `lobeTris`, when given, receives the
// triangle indices each emitted lobe was built from (for the occlusion bake).
std::vector<GpuSatLobe> bakeSatLobes(const SatModel &m, const std::vector<SatTri> &tris, int budget,
                                     SatLobeBakeStats &stats, std::vector<std::vector<int>> *lobeTris = nullptr);

// ── Phase 3b: occlusion between parts (benchmarking M7) ───────────────────────────────────────
// The shadowing study showed the shadowing that matters is BETWEEN parts that move relative to each
// other (wings over a bus, a visor under antennas), so it is evaluated at runtime against the
// model's own primitives posed at the live joint angles. Each lobe keeps a few area-weighted sample
// points on its own surface; a sample counts only if its rays toward the light source and toward the
// observer both leave the satellite unblocked. Primitives stand in for their tessellation exactly
// (planes, boxes, spheres) or as a smooth surface (a capped cylinder for a cylinder's facets; a cone
// is bounded by the cylinder of its larger radius — conservative).
// Storage bound. The count used is a bake parameter PER COMPONENT: a lobe merging several components
// gets that many for each of them, up to this bound (buildSatOcclusion).
static constexpr int kMaxLobeSamples = 64;
static constexpr int kDefaultLobeSamples = 16; // per component. Self-test p95: VisorSat 0.14, ISS 0.17
static constexpr int kMaxOccluders = 64; // per model (a 64-bit mask per lobe selects the candidates)

struct SatOccluder
{
    PrimitiveKind kind = PrimitiveKind::Plane;
    bool blocks = true; // false: an open-lattice part (satComponentOccludes) — never in a lobe's mask
    int group = 0;
    glm::dvec3 pivot{0.0}; // the component's joint pivot (SatComponent::pivot)
    glm::dvec3 center{0.0};  // rest pose, root body frame
    glm::dmat3 axes{1.0};    // columns: the component's local X, Y, Z in the rest frame
    glm::dvec3 half{0.0};    // plane (w/2, h/2, 0); box half extents; cylinder/cone (r, r, h/2); sphere (r, r, r);
                             // frustum (kind kOccluderFrustum, a Profile): (r at -hz, r at +hz, hz)
};

struct SatLobeSamples
{
    int count = 0;
    glm::dvec3 p[kMaxLobeSamples];      // rest pose, root body frame, on the lobe's surface
    glm::dvec3 n[kMaxLobeSamples];      // that surface's outward normal
    double w[kMaxLobeSamples] = {};     // area fractions (sum 1)
    int comp[kMaxLobeSamples] = {};     // component the sample lies on (never occludes itself)
    uint64_t occluderMask = 0;          // occluders that can ever block this lobe
};

struct SatOcclusion
{
    std::vector<SatOccluder> occluders;
    std::vector<AttitudeGroup> groups;    // the model's groups (parents, for satPivotOffset)
    std::vector<glm::dvec3> compPivot;    // SatComponent::pivot per component (sample points)
    std::vector<SatLobeSamples> lobes; // parallel to the baked lobes
    int droppedOccluders = 0;          // components beyond kMaxOccluders (reported, not modelled)
};

// Builds occluders from the model's components and `samplesPerLobe` sample points per component of
// each baked lobe (a lobe merging several components gets that many for each, up to
// kMaxLobeSamples in all, clustered within each component). A translucent lobe's candidate
// occluders include same-group ones on BOTH sides of it (it is lit from behind). A primitive never occludes its own surface: every primitive
// here is convex or flat, so that is exact — and it keeps a faceted cylinder's samples, which sit
// just inside the smooth cylinder standing in for it, from shadowing themselves.
SatOcclusion buildSatOcclusion(const SatModel &m, const std::vector<SatTri> &tris,
                               const std::vector<GpuSatLobe> &lobes, const std::vector<std::vector<int>> &lobeTris,
                               int samplesPerLobe = kDefaultLobeSamples);

// Barycentric centroids of the m² equal sub-triangles of a triangle split m ways per edge — evenly
// spread, equal-area sample points (the occlusion bake and its self-test reference use them).
std::vector<glm::dvec3> satSubTriangleCentroids(int m);

// Fraction of lobe `li` (weighted by its samples) whose rays toward `src` (if `testSource`) and
// toward `obs` are both unblocked, with every group posed by `poses`. World directions, unit.
double satLobeVisibility(const SatOcclusion &occ, int li, int lobeGroup, const std::vector<GroupPose> &poses,
                         glm::dvec3 src, bool testSource, glm::dvec3 obs);

// satLobeVisibility for MANY observer directions at one pose and one source (2026-12-01, the lobe explorer's map):
// the samples and occluders are posed once, and each sample's source ray is tested once. Same samples, masks,
// pivots and ray tests, so it returns what satLobeVisibility does (the explorer's `lobex` checks it).
struct SatOcclusionPosed
{
    struct Occluder
    {
        glm::dmat3 toLocal{1.0}; // world -> the occluder's local frame
        glm::dvec3 origin{0.0};  // the occluder group's posed translation (with its pivot offset)
        glm::dvec3 centerLocal{0.0};
        int index = 0;           // into SatOcclusion::occluders
    };
    struct Sample
    {
        glm::dvec3 pw{0.0}; // world position, nudged off its surface
        double w = 0.0;
        int comp = -1;
        bool srcClear = true;
    };
    std::vector<Occluder> occluders;
    std::vector<Sample> samples;
    std::vector<int> first, count; // per lobe, into samples
    std::vector<uint64_t> mask;    // per lobe
};
SatOcclusionPosed satPoseOcclusion(const SatOcclusion &occ, const std::vector<GpuSatLobe> &lobes,
                                   const std::vector<GroupPose> &poses, glm::dvec3 src);
// Lobe li toward world direction obs: x = the share with both rays clear (satLobeVisibility with testSource), y =
// the share with the observer ray clear (testSource false: earthshine). (1, 1) for a lobe that is never occluded.
glm::dvec2 satLobeVisibilityPosed(const SatOcclusionPosed &p, const SatOcclusion &occ, int li, glm::dvec3 obs);

// GPU form of SatOcclusion (sat_orbit.comp's SatOccluder / SatLobeSample; std430). Every position
// and axis is in the ROOT TRIAD coordinates of its group's tree — the same convention as
// GpuSatLobe::normalT — so the shader maps it to world with the group frame it already builds:
// world = F_group · pT + t_group.
struct GpuSatOccluder
{
    glm::vec3 centerT;
    uint32_t kind;  // PrimitiveKind
    glm::vec3 half; // as SatOccluder::half
    uint32_t group;
    glm::vec3 axisXT; // the component's local axes
    float pivotXT;    // the component's joint pivot (SatComponent::pivot), root triad coordinates —
    glm::vec3 axisYT; // spread over the three pad slots; 0 = turns about the group hinge
    float pivotYT;
    glm::vec3 axisZT;
    float pivotZT;
};
static_assert(sizeof(GpuSatOccluder) == 80, "GpuSatOccluder layout mismatch");

struct GpuSatLobeSample
{
    glm::vec3 pT;  // sample point, already nudged 1e-4 m off its own surface
    float weight;  // area fraction of the lobe
    uint32_t comp; // occluder index of the component it lies on (skipped — never self-occludes)
    uint32_t pad0, pad1, pad2;
};
static_assert(sizeof(GpuSatLobeSample) == 32, "GpuSatLobeSample layout mismatch");

// Tier 3 per-lobe occlusion metadata (16 bytes std430, packed in satOccMaskBuf before maskWords[]).
// Rigid-cluster occluders (same group + Fixed/None child joints) bake into a 32x32 or 64x64 uint16
// octahedral bitmask over the lobe's <=16 samples; only crossMaskLo/Hi remain live ray tests.
static constexpr uint32_t kOccMaskUnbaked = 0xFFFFFFFFu;    // use full L.occluderMask live
static constexpr uint32_t kOccMaskRigidClear = 0xFFFFFFFEu; // rigid cluster never blocks any sample

struct GpuSatLobeOccMeta
{
    uint32_t crossMaskLo = 0;               // articulating cross-group occluders (bits 0..31)
    uint32_t crossMaskHi = 0;               // articulating cross-group occluders (bits 32..63)
    uint32_t maskWordOffset = kOccMaskUnbaked; // uint32 word offset into maskWords[] (2 uint16s/word)
    uint32_t maskPack = 0;                  // bits 0..7: res (32/64), 8..15: sampleCount, 16: fullSphere
};
static_assert(sizeof(GpuSatLobeOccMeta) == 16, "GpuSatLobeOccMeta layout mismatch");

struct GpuSatOcclusionPack
{
    std::vector<GpuSatOccluder> occluders;
    std::vector<GpuSatLobeSample> samples;
    std::vector<GpuSatLobeOccMeta> lobeMeta; // parallel to lobes[]
    std::vector<uint32_t> maskWords;         // packed uint16 octahedral bitmasks (2 per uint32)
    glm::vec4 originT[kMaxAttitudeGroups] = {}; // each group's rest hinge point (root: 0), triad coords
};

// Rigid-cluster ancestor (walks None/Fixed edges). Two groups sharing a root never move relative
// to each other when restJoints == false (e.g., VisorSat's bus + 24-deg fixed array).
int satRigidClusterRoot(const std::vector<AttitudeGroup> &groups, int g);

// Deterministic tangent basis & octahedral codecs (mirrored verbatim in sat_photometry_common.glsl).
void satLobeBasis(glm::vec3 n, glm::vec3 &t, glm::vec3 &b);
glm::vec2 satHemiOctEncode(glm::vec3 v);
glm::vec3 satHemiOctDecode(glm::vec2 uv);
glm::vec2 satFullOctEncode(glm::vec3 v);
glm::vec3 satFullOctDecode(glm::vec2 uv);

// Converts `occ` to GPU form, orders samples progressively (farthest-point), bakes Tier 3 rigid-cluster
// octahedral bitmasks (adaptive 32x32 -> 64x64 on tight gaps), and writes each lobe's sample range
// and occluder mask into `lobes` (sampleFirst relative to pack.samples).
GpuSatOcclusionPack packSatOcclusionGpu(const std::vector<AttitudeGroup> &groups, const SatOcclusion &occ,
                                        std::vector<GpuSatLobe> &lobes, bool bakeOctMasks = true);

// Brute-force check of the baked lobes against per-triangle evaluation over random (sun,
// observer) body-frame direction pairs. Fills stats.maxErrMag / p95ErrMag.
void validateSatLobes(const SatModel &m, const std::vector<SatTri> &tris,
                      const std::vector<GpuSatLobe> &lobes, SatLobeBakeStats &stats);

// Radiant intensity (per unit irradiance) of the lobes, with the model in its REST pose: `s` (toward
// the light) and `o` (toward the observer) are rest-body-frame unit vectors. The light is the Sun's disc
// (satLobeIntensitySun). Used by the validator and, in 3c, the standard-magnitude report.
double evalSatLobes(const std::vector<GpuSatLobe> &lobes, const std::vector<AttitudeGroup> &groups,
                    glm::dvec3 s, glm::dvec3 o);

// Same, with every group POSED (evalGroupPoses): `s` and `o` are in the poses' world frame. This is
// the lobe loop of sat_orbit.comp's modelIntensity() — lobe normal = R_group · B_root · normalT. When
// `dominant` is given it receives the index of the brightest lobe (-1 if none is lit).
// Lobe `li`'s normal in the world frame the poses are in.
glm::dvec3 satLobeNormalPosed(const std::vector<GpuSatLobe> &lobes, const std::vector<AttitudeGroup> &groups,
                              const std::vector<GroupPose> &poses, int li);
// The area factor of a lobe at unfolding progress P (GpuSatLobe::stowPack): 1 deployed.
double satLobeStowFactor(uint32_t stowPack, double P);
// A lobe's share at unfolding progress P on day buildDays (days since J2000; 1e30 = every part built): the stow
// factor, or 0 before the lobe's build date (GpuSatLobe::distribution bits 8-31).
inline double satLobePresence(const GpuSatLobe &L, double P, double buildDays)
{
    return satSinceBuilt(L.distribution >> 8, buildDays) ? satLobeStowFactor(L.stowPack, P) : 0.0;
}
inline bool satLobeBeckmann(const GpuSatLobe &L) { return (L.distribution & 1u) != 0u; }
inline double satLobeMinnaert(const GpuSatLobe &L) { return satMinnaertFromCode((L.distribution >> 1) & 127u); }
// A component's fold angle (radians) at unfolding progress P (SatComponent::fold*): 0 deployed.
double satComponentFoldAngle(const SatComponent &c, double P);
// A component's stow scale at unfolding progress P (SatComponent::stow*): 1 deployed.
double satComponentStowScale(const SatComponent &c, double P);
double evalSatLobesPosed(const std::vector<GpuSatLobe> &lobes, const std::vector<AttitudeGroup> &groups,
                         const std::vector<GroupPose> &poses, glm::dvec3 s, glm::dvec3 o,
                         int *dominant = nullptr, const SatOcclusion *occ = nullptr, bool occludeSource = true,
                         double unfold = 1.0, double buildDays = 1e30);

// Intensity of one flat facet or lobe per unit irradiance — the formula every evaluator above (and
// sat_orbit.comp's lobeIntensity()) uses, lit by a source whose size is folded into `a2` ISOTROPICALLY (the
// Earth's cap; a point source with a2 = the material's α²).
double satLobeIntensity(glm::dvec3 n, double area, double diffArea, double albedo, double f0, double a2, bool beckmann,
                        glm::dvec3 s, glm::dvec3 o, double transmission = 0.0, double minnaertK = 1.0);
// The same lit by the SUN's disc (kSunAlpha above): `a2Mat` is the lobe's own α² (alpha2Mat), without the Sun.
double satLobeIntensitySun(glm::dvec3 n, double area, double diffArea, double albedo, double f0, double a2Mat,
                           bool beckmann, glm::dvec3 s, glm::dvec3 o, double transmission = 0.0,
                           double minnaertK = 1.0);
// One facet of a material (the brute-force references): `area` serves as both the specular and the diffuse area,
// a hazy material evaluates its core and haze lobes (SatMaterial::hazeFraction). spread2 = SatTri::spread2.
double satMaterialIntensitySun(const SatMaterial &mat, glm::dvec3 n, double area, double spread2, glm::dvec3 s,
                               glm::dvec3 o);


// ── Earthshine as a light source (2026-09-24) ─────────────────────────────────────────────────
// The lit cap of the Earth is a broad source: a face turned sideways to it still sees a large part
// of the disk. Until 2026-09-24 every consumer treated it as ONE direction (the vector irradiance
// E·dir), which is exact for a face that sees the whole cap but gives zero to a face edge-on to that
// direction — the black sides of a satellite lit only by the Earth. Now:
//   * DIFFUSE and transmitted light use the irradiance of the whole cap on the face's plane, stored
//     as an order-4 spherical-harmonic fit of the lit cap's irradiance function (11 non-zero terms:
//     symmetric about the Sun-nadir plane, and the cosine kernel has no l = 3), never below the exact
//     vector value where the plane sees the whole cap: E(n) = max(SH(n), E·(n·dir)₊). Worst case 3%
//     of E in LEO, 4% at GEO (order 2 was 6-8%: a twilight crescent on the limb is a sharp source).
//   * SPECULAR stays the tilted single source with the Earth's angular size folded into α.
// Local frame: ez = nadir, ex = the Sun's direction perpendicular to nadir, ey = ez × ex.
static constexpr int kEarthShTerms = 11;
struct SatEarthLight
{
    double E = 0.0;          // vector irradiance magnitude, fraction of sunlight
    glm::dvec3 dir{0.0};     // its direction (from the satellite toward the Earth, tilted sunward)
    glm::dvec3 ez{0.0, 0.0, -1.0}, ex{1.0, 0.0, 0.0}; // world frame of the SH coefficients
    // E(n) ≈ Σ sh[k]·P_k(n), n in the local frame (earthShBasis): 1, z, x, 3z²−1, xz, x²−y², then the
    // l = 4 terms 35z⁴−30z²+3, xz(7z²−3), (x²−y²)(7z²−1), xz(x²−3y²), x⁴−6x²y²+y⁴.
    double sh[kEarthShTerms] = {};
    double a2 = 0.0;         // the Earth's angular size as a GGX α² (tan²(ρ/2)), for the specular lobe

    // Irradiance on a plane with unit normal n (world), fraction of sunlight.
    double diffuse(const glm::dvec3 &n) const
    {
        if (E <= 0.0)
            return 0.0;
        const glm::dvec3 ey = glm::cross(ez, ex);
        const double x = glm::dot(n, ex), y = glm::dot(n, ey), z = glm::dot(n, ez);
        const double x2 = x * x, y2 = y * y, z2 = z * z;
        const double s = sh[0] + sh[1] * z + sh[2] * x + sh[3] * (3.0 * z2 - 1.0) + sh[4] * x * z +
                         sh[5] * (x2 - y2) + sh[6] * (35.0 * z2 * z2 - 30.0 * z2 + 3.0) +
                         sh[7] * x * z * (7.0 * z2 - 3.0) + sh[8] * (x2 - y2) * (7.0 * z2 - 1.0) +
                         sh[9] * x * z * (x2 - 3.0 * y2) + sh[10] * (x2 * x2 - 6.0 * x2 * y2 + y2 * y2);
        return std::max(std::max(s, 0.0), E * std::max(glm::dot(n, dir), 0.0));
    }
};
// Intensity of one facet/lobe lit by the Earth (already × irradiance: an absolute intensity per unit
// solar irradiance). `a2` is the material's (without the Earth's size, which `earth.a2` adds).
double satLobeEarthIntensity(glm::dvec3 n, double area, double diffArea, double albedo, double f0, double a2,
                             bool beckmann, const SatEarthLight &earth, glm::dvec3 o, double transmission = 0.0,
                             double minnaertK = 1.0);
// satMaterialIntensitySun's earthshine twin (core + haze).
double satMaterialEarthIntensity(const SatMaterial &mat, glm::dvec3 n, double area, double spread2,
                                 const SatEarthLight &earth, glm::dvec3 o);
// Σ over the posed lobes of satLobeEarthIntensity (occlusion: the observer ray only).
double evalSatLobesEarthPosed(const std::vector<GpuSatLobe> &lobes, const std::vector<AttitudeGroup> &groups,
                              const std::vector<GroupPose> &poses, const SatEarthLight &earth, glm::dvec3 o,
                              const SatOcclusion *occ = nullptr, double unfold = 1.0, double buildDays = 1e30);

// How much does self-shadowing (all groups, posed) change the model's brightness? Poses the model
// at `samples` random geometries — sun anywhere that lights the satellite, observer within the
// Earth-facing cap as seen from the ground — and compares the brute-force intensity with and
// without ray-cast occlusion toward the sun and the observer. Decision data for Phase 3b's scope.
struct SatShadowStudy
{
    int samples = 0;
    double medianDmag = 0.0, p90Dmag = 0.0, p99Dmag = 0.0, maxDmag = 0.0; // dimming from shadowing, mag
    double fracOver01 = 0.0;  // fraction of lit configurations dimmed by > 0.1 mag
    double fracOver05 = 0.0;  // ... by > 0.5 mag
    // Same, restricted to the BRIGHTER half of configurations (unshadowed intensity above the
    // median) — relative dimming of an already-faint configuration matters less than of a bright one.
    double brightP90Dmag = 0.0;
    double brightFracOver01 = 0.0, brightFracOver05 = 0.0;
};
SatShadowStudy studySatShadowing(const SatModel &m, const std::vector<SatTri> &tris, int samples);

// Writes <dir>/<id>_rest.obj and <id>_sunlit.obj (+ one shared .mtl), components as OBJ groups,
// coloured by material. The sunlit pose uses a fixed illustrative geometry (see the .cpp).
bool writeSatModelObj(const SatModel &m, const std::vector<SatTri> &tris, const std::string &dir);
