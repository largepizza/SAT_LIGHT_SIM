// SatModel — see SatModel.h for the overview.
#include "SatModel.h"

#include <glm/gtc/matrix_transform.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <random>

namespace
{
constexpr double kPi = 3.14159265358979323846;

const char *const kAttTargetNames[] = {
    "nadir", "zenith", "sun", "anti_sun", "velocity", "anti_velocity",
    "orbit_normal", "anti_orbit_normal", "sun_reflect_nadir", "sun_reflect_ground_site"};
const char *const kJointModeNames[] = {"none", "track", "edge_on", "fixed", "flare_mitigation_tilt",
                                       "edge_on_continuous"};
const char *const kAttLawNames[] = {"two_vector", "tumble"};
static_assert(sizeof(kAttTargetNames) / sizeof(kAttTargetNames[0]) == (size_t)AttTarget::Count);
static_assert(sizeof(kJointModeNames) / sizeof(kJointModeNames[0]) == (size_t)JointMode::Count);
static_assert(sizeof(kAttLawNames) / sizeof(kAttLawNames[0]) == (size_t)AttLaw::Count);

template <size_t N>
int lookupName(const char *const (&names)[N], const std::string &s)
{
    for (size_t i = 0; i < N; ++i)
        if (s == names[i])
            return (int)i;
    return -1;
}

glm::vec3 jsonVec3(const nlohmann::json &j, const char *key, glm::vec3 def)
{
    if (!j.contains(key) || !j[key].is_array() || j[key].size() != 3)
        return def;
    return {j[key][0].get<float>(), j[key][1].get<float>(), j[key][2].get<float>()};
}

nlohmann::json vecJson(glm::vec3 v) { return nlohmann::json::array({v.x, v.y, v.z}); }

AttTarget jsonTarget(const nlohmann::json &j, const char *key, AttTarget def, const std::string &where,
                     std::vector<std::string> &warn)
{
    if (!j.contains(key))
        return def;
    AttTarget t;
    if (!parseAttTargetName(j[key].get<std::string>(), t))
    {
        warn.push_back(where + ": unknown target '" + j[key].get<std::string>() + "'");
        return def;
    }
    return t;
}

// Rotation matrix about unit axis k by theta (Rodrigues), double precision.
glm::dmat3 axisAngle(glm::dvec3 k, double theta)
{
    return glm::dmat3(glm::rotate(glm::dmat4(1.0), theta, k));
}

// Body-frame triad of a root group (columns t1b, t2b, t3b); identity for the tumble law.
glm::dmat3 bodyTriad(const AttitudeGroup &root)
{
    if (root.law == AttLaw::Tumble)
        return glm::dmat3(1.0);
    glm::dvec3 t1 = glm::normalize(glm::dvec3(root.primaryAxis));
    glm::dvec3 t2 = glm::normalize(glm::cross(t1, glm::dvec3(root.secondaryAxis)));
    glm::dvec3 t3 = glm::cross(t1, t2);
    return glm::dmat3(t1, t2, t3);
}

// Random numbers that are the same on every standard library. std::mt19937's raw output is fixed by the
// standard, but std::normal_distribution / uniform_real_distribution are not: libstdc++ and MSVC draw
// different values from the same engine. The occlusion bake picks each mask's resolution from an error
// estimate over random directions, so those distributions made Linux bake different tables than Windows
// (and fail the accuracy gate's oct-mask check). Anything that decides baked data draws through these.
double portableUnit(std::mt19937 &rng)
{
    return ((double)rng() + 0.5) * (1.0 / 4294967296.0); // (0, 1)
}

glm::vec3 portableUnitDir(std::mt19937 &rng)
{
    const double z = 2.0 * portableUnit(rng) - 1.0;
    const double phi = 2.0 * glm::pi<double>() * portableUnit(rng);
    const double s = std::sqrt(std::max(0.0, 1.0 - z * z));
    return glm::vec3((float)(s * std::cos(phi)), (float)(s * std::sin(phi)), (float)z);
}
} // namespace

// ── Names ─────────────────────────────────────────────────────────────────────────────────────
const char *attTargetName(AttTarget t) { return kAttTargetNames[(int)t]; }
const char *attLawName(AttLaw l) { return kAttLawNames[(int)l]; }
const char *jointModeName(JointMode m) { return kJointModeNames[(int)m]; }
bool parseAttTargetName(const std::string &s, AttTarget &out)
{
    int i = lookupName(kAttTargetNames, s);
    if (i >= 0)
        out = (AttTarget)i;
    return i >= 0;
}
bool parseAttLawName(const std::string &s, AttLaw &out)
{
    int i = lookupName(kAttLawNames, s);
    if (i >= 0)
        out = (AttLaw)i;
    return i >= 0;
}
bool parseJointModeName(const std::string &s, JointMode &out)
{
    int i = lookupName(kJointModeNames, s);
    if (i >= 0)
        out = (JointMode)i;
    return i >= 0;
}

// ── Attitude group JSON ───────────────────────────────────────────────────────────────────────
AttitudeGroup parseAttitudeGroupJson(const nlohmann::json &jg, size_t idx, std::string &parentName,
                                     std::vector<std::string> &warn)
{
    AttitudeGroup g;
    g.name = jg.value("name", "group" + std::to_string(idx));
    const std::string where = "group '" + g.name + "'";
    parentName = jg.value("parent", std::string());

    const std::string law = jg.value("law", std::string("two_vector"));
    if (!parseAttLawName(law, g.law))
        warn.push_back(where + ": unknown law '" + law + "', using two_vector");
    if (jg.contains("primary"))
    {
        g.primaryAxis = jsonVec3(jg["primary"], "axis", g.primaryAxis);
        g.primaryTarget = jsonTarget(jg["primary"], "target", g.primaryTarget, where, warn);
    }
    if (jg.contains("secondary"))
    {
        g.secondaryAxis = jsonVec3(jg["secondary"], "axis", g.secondaryAxis);
        g.secondaryTarget = jsonTarget(jg["secondary"], "target", g.secondaryTarget, where, warn);
    }
    if (jg.contains("joint"))
    {
        const nlohmann::json &jj = jg["joint"];
        const std::string mode = jj.value("mode", std::string("none"));
        if (!parseJointModeName(mode, g.jointMode))
            warn.push_back(where + ": unknown joint mode '" + mode + "'");
        g.jointAxis = jsonVec3(jj, "axis", g.jointAxis);
        g.jointVector = jsonVec3(jj, "vector", g.jointVector);
        g.jointTarget = jsonTarget(jj, "target", g.jointTarget, where, warn);
        g.jointLimitDeg = jj.value("limit_deg", g.jointLimitDeg);
        const std::string ref = jj.value("limit_ref", std::string("rest"));
        if (ref == "limb")
            g.jointLimitFromLimb = true;
        else if (ref != "rest")
            warn.push_back(where + ": unknown joint limit_ref '" + ref + "' (rest | limb)");
        g.jointAngleDeg = jj.value("angle_deg", g.jointAngleDeg);
    }
    // A child's hinge axis IS its joint axis — the hinge block wins over joint.axis.
    if (jg.contains("hinge"))
    {
        g.hingePos = jsonVec3(jg["hinge"], "position", g.hingePos);
        if (jg["hinge"].contains("axis"))
            g.jointAxis = jsonVec3(jg["hinge"], "axis", g.jointAxis);
    }
    return g;
}

bool resolveGroupParents(std::vector<AttitudeGroup> &groups, const std::vector<std::string> &parentNames,
                         std::string &problem)
{
    for (size_t i = 0; i < groups.size(); ++i)
    {
        groups[i].parent = -1;
        if (i >= parentNames.size() || parentNames[i].empty())
            continue;
        for (size_t p = 0; p < i; ++p)
            if (groups[p].name == parentNames[i])
                groups[i].parent = (int)p;
        if (groups[i].parent < 0)
        {
            problem = "group '" + groups[i].name + "': parent '" + parentNames[i] +
                      "' must name an EARLIER group";
            return false;
        }
    }
    return true;
}

std::string validateAttitudeGroups(const std::vector<AttitudeGroup> &groups)
{
    if (groups.empty() || (int)groups.size() > kMaxAttitudeGroups)
        return std::to_string(groups.size()) + " attitude groups (1-" + std::to_string(kMaxAttitudeGroups) +
               " supported)";
    for (size_t i = 0; i < groups.size(); ++i)
    {
        const AttitudeGroup &g = groups[i];
        if (g.parent >= (int)i)
            return "group '" + g.name + "' has a parent that is not an earlier group";
        if (g.parent < 0 && g.law == AttLaw::TwoVector &&
            glm::length(glm::cross(glm::normalize(g.primaryAxis), glm::normalize(g.secondaryAxis))) < 1e-3f)
            return "group '" + g.name + "' has parallel primary/secondary axes";
        if (g.jointMode != JointMode::None && glm::length(g.jointAxis) < 1e-6f)
            return "group '" + g.name + "' has a zero joint axis";
        if ((g.jointMode == JointMode::Track || g.jointMode == JointMode::EdgeOn || g.jointMode == JointMode::EdgeOnContinuous) &&
            glm::length(glm::cross(glm::normalize(g.jointAxis), glm::normalize(g.jointVector))) < 1e-3f)
            return "group '" + g.name + "' has its joint vector parallel to the joint axis";
    }
    return {};
}

nlohmann::json attitudeGroupToJson(const AttitudeGroup &g, const std::vector<AttitudeGroup> &all)
{
    nlohmann::json jg = {{"name", g.name}};
    if (g.parent >= 0)
    {
        jg["parent"] = all[g.parent].name;
        jg["hinge"] = {{"position", vecJson(g.hingePos)}, {"axis", vecJson(g.jointAxis)}};
    }
    else
    {
        jg["law"] = attLawName(g.law);
        if (g.law == AttLaw::TwoVector)
        {
            jg["primary"] = {{"axis", vecJson(g.primaryAxis)}, {"target", attTargetName(g.primaryTarget)}};
            jg["secondary"] = {{"axis", vecJson(g.secondaryAxis)}, {"target", attTargetName(g.secondaryTarget)}};
        }
    }
    if (g.jointMode != JointMode::None)
    {
        nlohmann::json jj = {{"mode", jointModeName(g.jointMode)}};
        if (g.parent < 0)
            jj["axis"] = vecJson(g.jointAxis);
        if (g.jointMode == JointMode::Track || g.jointMode == JointMode::EdgeOn || g.jointMode == JointMode::EdgeOnContinuous)
        {
            jj["vector"] = vecJson(g.jointVector);
            jj["target"] = attTargetName(g.jointTarget);
            jj["limit_deg"] = g.jointLimitDeg;
            if (g.jointLimitFromLimb)
                jj["limit_ref"] = "limb";
        }
        if (g.jointMode == JointMode::FlareMitigationTilt && g.jointLimitDeg < 180.0f)
            jj["limit_deg"] = g.jointLimitDeg;
        if (g.jointMode == JointMode::FixedAngle || (g.jointMode == JointMode::FlareMitigationTilt && g.jointAngleDeg != 0.0f))
            jj["angle_deg"] = g.jointAngleDeg;
        jg["joint"] = jj;
    }
    return jg;
}

// ── Triad coordinates / GPU form ──────────────────────────────────────────────────────────────
bool attUsesGroundSite(const std::vector<AttitudeGroup> &groups)
{
    for (const AttitudeGroup &g : groups)
        if (g.primaryTarget == AttTarget::SunReflectGroundSite || g.secondaryTarget == AttTarget::SunReflectGroundSite ||
            (g.jointMode != JointMode::None && g.jointTarget == AttTarget::SunReflectGroundSite))
            return true;
    return false;
}

int attRootOf(const std::vector<AttitudeGroup> &groups, int gi)
{
    int r = gi;
    for (int guard = 0; guard < kMaxAttitudeGroups + 1 && r >= 0 && groups[r].parent >= 0; ++guard)
        r = groups[r].parent;
    return r;
}

glm::vec3 attTriadCoords(const std::vector<AttitudeGroup> &groups, int gi, glm::vec3 v)
{
    // Coordinates in the ROOT's body triad: c = Bᵀ v (B's columns are orthonormal).
    return glm::vec3(glm::transpose(bodyTriad(groups[attRootOf(groups, gi)])) * glm::dvec3(v));
}

GpuAttGroup toGpuAttGroup(const std::vector<AttitudeGroup> &groups, int gi)
{
    const AttitudeGroup &g = groups[gi];
    GpuAttGroup o{};
    o.law = (uint32_t)g.law;
    o.primaryTarget = (uint32_t)g.primaryTarget;
    o.secondaryTarget = (uint32_t)g.secondaryTarget;
    o.jointMode = (uint32_t)g.jointMode;
    glm::vec3 axis = glm::normalize(g.jointAxis);
    // Track/EdgeOn's closed form assumes the objective vector is perpendicular to the joint axis
    // (true for every legacy mapping) — project it so a slightly-off authored vector still works.
    glm::vec3 vec = g.jointVector - glm::dot(g.jointVector, axis) * axis;
    vec = glm::length(vec) > 1e-6f ? glm::normalize(vec) : glm::vec3(0.0f, 0.0f, 1.0f);
    o.jointAxisT = attTriadCoords(groups, gi, axis);
    o.jointTarget = (uint32_t)g.jointTarget;
    o.jointVectorT = attTriadCoords(groups, gi, vec);
    o.jointLimitRad = glm::radians(g.jointLimitDeg);
    o.jointLimitLimb = g.jointLimitFromLimb ? 1.0f : 0.0f;
    o.jointAngleRad = glm::radians(g.jointAngleDeg);
    o.parent = g.parent >= 0 ? (uint32_t)g.parent : 0xFFFFFFFFu;
    o.rootTurnRad = g.parent < 0 ? glm::radians(g.rootTurnDeg) : 0.0f;
    return o;
}

// ── CPU attitude evaluation (mirror of sat_orbit.comp) ────────────────────────────────────────
static glm::dvec3 cpuTarget(AttTarget t, const AttGeometry &geo)
{
    switch (t)
    {
    case AttTarget::Nadir: return geo.nadir;
    case AttTarget::Zenith: return -geo.nadir;
    case AttTarget::Sun: return geo.sun;
    case AttTarget::AntiSun: return -geo.sun;
    case AttTarget::Velocity: return geo.velocity;
    case AttTarget::AntiVelocity: return -geo.velocity;
    case AttTarget::OrbitNormal: return glm::normalize(glm::cross(-geo.nadir, geo.velocity));
    case AttTarget::AntiOrbitNormal: return -glm::normalize(glm::cross(-geo.nadir, geo.velocity));
    case AttTarget::SunReflectNadir:
    {
        glm::dvec3 n = geo.sun + geo.nadir;
        double len = glm::length(n);
        return len > 1e-5 ? n / len : geo.nadir;
    }
    case AttTarget::SunReflectGroundSite: return geo.siteIdeal;
    default: return geo.nadir;
    }
}

std::vector<GroupPose> evalGroupPoses(const std::vector<AttitudeGroup> &groups, const AttGeometry &geo,
                                      bool jointsAtZero)
{
    if (geo.forceTumble && geo.deadOp)
    {
        // A dead roster satellite (AttGeometry::deadOp; sat_orbit.comp processSatellite's deadOp): the pose its law
        // gave it when it died, joints and all, turned about its tumble axis. Was: the root's frame replaced by an
        // unrelated tumble frame the instant it died, a 60-180 deg jump (issue_20261215_200601).
        AttGeometry op = geo;
        op.forceTumble = false;
        op.deadOp = false;
        glm::dvec3 h = glm::cross(-geo.nadir, geo.velocity);
        if (glm::length(h) > 1e-9)
        {
            const glm::dmat3 Rb = axisAngle(glm::normalize(h), -std::fmod(geo.deadMeanMot * geo.deadTau, 2.0 * kPi));
            op.nadir = Rb * geo.nadir;
            op.velocity = Rb * geo.velocity;
            op.siteIdeal = Rb * geo.siteIdeal;
        }
        std::vector<GroupPose> poses = evalGroupPoses(groups, op, jointsAtZero);
        const glm::dmat3 Rt =
            axisAngle(glm::normalize(geo.tumbleAxis), deadTumbleAngle(geo.deadTau, geo.deadRate, geo.deadDelta));
        for (GroupPose &p : poses)
        {
            p.R = Rt * p.R;
            p.t = Rt * p.t;
        }
        return poses;
    }
    std::vector<GroupPose> poses(groups.size());
    std::vector<glm::dvec3> origin(groups.size(), glm::dvec3(0.0)); // hinge point, rest coordinates
    for (size_t gi = 0; gi < groups.size(); ++gi)
    {
        const AttitudeGroup &g = groups[gi];
        GroupPose pre;
        if (g.parent < 0)
        {
            glm::dmat3 W;
            if (g.law == AttLaw::Tumble || geo.forceTumble)
            {
                glm::dvec3 ax = glm::normalize(geo.tumbleAxis);
                glm::dvec3 ref = std::abs(ax.z) < 0.9 ? glm::dvec3(0, 0, 1) : glm::dvec3(1, 0, 0);
                glm::dvec3 axA = glm::normalize(glm::cross(ax, ref));
                glm::dvec3 axB = glm::cross(ax, axA);
                glm::dvec3 t1 = std::cos(geo.tumbleAngle) * axA + std::sin(geo.tumbleAngle) * axB;
                W = glm::dmat3(t1, glm::cross(ax, t1), ax);
            }
            else
            {
                glm::dvec3 t1 = cpuTarget(g.primaryTarget, geo);
                glm::dvec3 c = glm::cross(t1, cpuTarget(g.secondaryTarget, geo));
                if (glm::length(c) < 1e-5)
                    c = glm::cross(t1, std::abs(t1.z) < 0.9 ? glm::dvec3(0, 0, 1) : glm::dvec3(1, 0, 0));
                glm::dvec3 t2 = glm::normalize(c);
                W = glm::dmat3(t1, t2, glm::cross(t1, t2));
            }
            if (g.rootTurnDeg != 0.0f)
            {
                // AttitudeGroup::rootTurnDeg: W's columns 0 and 2 turned about column 1 (sat_orbit.comp groupFrame).
                const double c = std::cos(glm::radians((double)g.rootTurnDeg)), s = std::sin(glm::radians((double)g.rootTurnDeg));
                W = glm::dmat3(c * W[0] + s * W[2], W[1], -s * W[0] + c * W[2]);
            }
            pre.R = W * glm::transpose(bodyTriad(g)); // body → world
            if (geo.fixW > 0.0)
            {
                // Attitude override (launches: a stowed satellite in its dispenser, a fairing half, a rocket).
                const glm::dquat qL = glm::quat_cast(pre.R), qF = glm::quat_cast(geo.fixR);
                pre.R = geo.fixW >= 1.0 ? geo.fixR : glm::mat3_cast(glm::slerp(qL, qF, std::clamp(geo.fixW, 0.0, 1.0)));
            }
        }
        else
        {
            pre = poses[g.parent];
            origin[gi] = origin[g.parent] + glm::dvec3(g.hingePos);
        }

        GroupPose pose = pre;
        if (!jointsAtZero && !(geo.jointsRest && geo.restEase <= 0.0) && g.jointMode != JointMode::None)
        {
            glm::dvec3 k = glm::normalize(pre.R * glm::dvec3(g.jointAxis));
            double theta = 0.0;
            if (g.jointMode == JointMode::FixedAngle)
                theta = glm::radians((double)g.jointAngleDeg);
            else if (g.jointMode == JointMode::FlareMitigationTilt)
                theta = attFlareTiltRad(g, geo.flareTiltRad); // within the joint's "angle_deg" and "limit_deg"
            else
            {
                glm::dvec3 axisB = glm::normalize(glm::dvec3(g.jointAxis));
                glm::dvec3 vB = glm::dvec3(g.jointVector) - glm::dot(glm::dvec3(g.jointVector), axisB) * axisB;
                glm::dvec3 jv = pre.R * glm::normalize(vB);
                glm::dvec3 tgt = cpuTarget(g.jointTarget, geo);
                double a = glm::dot(tgt, jv), b = glm::dot(tgt, glm::cross(k, jv));
                if (g.jointMode == JointMode::Track)
                    theta = std::atan2(b, a);
                else if (g.jointMode == JointMode::EdgeOnContinuous)
                    theta = std::atan2(-a, b); // one branch: (axis x vector) toward the target (+-pi the same pose)
                else
                {
                    double th1 = std::atan2(-a, b);
                    double th2 = th1 + (th1 < 0.0 ? kPi : -kPi);
                    theta = std::abs(th1) <= std::abs(th2) ? th1 : th2;
                }
                double lim = glm::radians((double)g.jointLimitDeg);
                if (g.jointLimitFromLimb)
                {
                    const double r = geo.radiusM > kAttEarthRadiusM ? geo.radiusM : kAttDefaultRadiusM;
                    lim += std::acos(kAttEarthRadiusM / r);
                }
                theta = std::clamp(theta, -lim, lim);
            }
            if (geo.jointsRest)
                theta *= std::min(geo.restEase, 1.0); // easing out of the open book (sat_orbit.comp: gJointsLaw)
            glm::dmat3 Rj = axisAngle(k, theta);
            glm::dvec3 pivot = pre.R * origin[gi] + pre.t; // hinge point (root: body origin)
            pose.R = Rj * pre.R;
            pose.t = Rj * (pre.t - pivot) + pivot;
        }
        poses[gi] = pose;
    }
    return poses;
}

glm::dvec3 satPivotOffset(const std::vector<AttitudeGroup> &groups, const std::vector<GroupPose> &poses, int group,
                          const glm::dvec3 &pivot)
{
    if (group < 0 || group >= (int)groups.size() || groups[group].parent < 0 ||
        (pivot.x == 0.0 && pivot.y == 0.0 && pivot.z == 0.0))
        return glm::dvec3(0.0);
    // The group's pose turns about its hinge; turning about hinge + pivot instead differs by
    // (I − Rj)·R_parent·pivot = (R_parent − R_group)·pivot (see evalGroupPoses' child branch).
    return (poses[groups[group].parent].R - poses[group].R) * pivot;
}

// ── Materials ─────────────────────────────────────────────────────────────────────────────────
const std::vector<SatMaterial> &satMaterialPresetsBase();

int satMaterialPattern(const SatMaterial &m)
{
    if (m.pattern >= 0)
        return m.pattern;
    const std::string &p = m.preset.empty() ? m.name : m.preset;
    if (p == "solar_cell" || p == "solar_cell_flex" || p == "solar_array_flex_back")
        return kPatternSolarCells;
    if (p == "mli_foil")
        return kPatternMli;
    if (p == "truss")
        return kPatternTruss;
    return kPatternNone;
}

const std::vector<SatMaterial> &satMaterialPresets()
{
    static const std::vector<SatMaterial> withTransmission = [] {
        std::vector<SatMaterial> v = satMaterialPresetsBase();
        for (SatMaterial &m : v)
        {
            if (m.name == "solar_cell_flex" || m.name == "solar_array_flex_back")
                m.transmission = 0.05f;
            if (m.name == "truss")
                m.coverage = 0.3f;
        }
        return v;
    }();
    return withTransmission;
}

bool satModelMatteBooms(const SatModel &m, SatModel &out)
{
    const auto isBoom = [](const SatMaterial &x) { return x.name == "boom"; };
    if (std::none_of(m.materials.begin(), m.materials.end(), isBoom))
        return false;
    const std::vector<SatMaterial> &presets = satMaterialPresets();
    const auto black = std::find_if(presets.begin(), presets.end(), [](const SatMaterial &x) { return x.name == "black_paint"; });
    if (black == presets.end())
        return false;
    out = m;
    for (SatMaterial &x : out.materials)
        if (isBoom(x))
        {
            x = *black;
            x.preset = black->name; // (as the loader fills it: the automatic pattern)
            x.name = "boom";
        }
    return true;
}

bool satComponentOccludes(const SatModel &m, int ci)
{
    if (ci < 0 || ci >= (int)m.components.size())
        return false;
    const SatComponent &c = m.components[ci];
    // A polygon is a thin membrane sail (2026-11-04): never an occluder (PrimitiveKind::Polygon).
    return !c.renderOnly && c.prim != PrimitiveKind::Polygon && m.materials[c.material].coverage >= 1.0f;
}

const std::vector<SatMaterial> &satMaterialPresetsBase()
{
    // INITIAL ESTIMATES — calibrated against reference satellites in Phase 3c. Roughness is GGX α.
    static const std::vector<SatMaterial> presets = {
        // Solar cells under cover glass: dark cells, dielectric glass specular, panel-scale waviness.
        // Diffuse albedo CALIBRATED 2026-09-23 (M8): 0.06 -> 0.02 from Mallama 2021's low-phase bins
        // (40-60 deg, where the VisorSat array face dominates) — consistent with AR-coated cells,
        // whose few-percent reflectance is mostly the cover glass's specular (F0 below).
        {"solar_cell", 0.02f, 0.04f, 0.05f, {0.20f, 0.25f, 0.55f}},
        // Back of a solar array (white/Kapton substrate).
        {"solar_array_back", 0.50f, 0.04f, 0.30f, {0.85f, 0.82f, 0.70f}},
        // Multi-layer insulation: crinkled metallised film — high F0, very rough.
        {"mli_foil", 0.20f, 0.60f, 0.35f, {0.95f, 0.78f, 0.40f}},
        {"white_paint", 0.80f, 0.04f, 0.50f, {0.95f, 0.95f, 0.95f}},
        {"black_paint", 0.05f, 0.04f, 0.40f, {0.08f, 0.08f, 0.08f}},
        {"aluminum", 0.10f, 0.90f, 0.20f, {0.80f, 0.80f, 0.82f}},
        // Phased-array antenna face (Starlink-style dielectric panel).
        {"antenna_panel", 0.05f, 0.04f, 0.10f, {0.25f, 0.25f, 0.28f}},
        // Optical solar reflector: silvered quartz tiles — nearly a mirror.
        {"osr_radiator", 0.05f, 0.90f, 0.01f, {0.85f, 0.88f, 0.92f}},
        // Large flat mirror (Reflect Orbital-class): near-perfect specular (~90% flight vapor-deposited Al).
        // Beckmann (sharp solar-disc path in lobeIntensity for α² < kMirrorSunDiscMaxA2): a flat mirror has no
        // GGX 1/θ⁴ power-law tail (which kept a 55 m reflector at mag −5 fifty km outside its spot).
        {"mirror", 0.00f, 0.90f, 0.0005f, {0.90f, 0.92f, 0.95f}, true},
        // Bare 304L stainless (Starship-class tanks): a metal - the specular is steel-tinted, F0 ~0.55
        // across V - with a broad lobe from the ring welds and the wavy, dented tank walls, and a little
        // diffuse from the brushed/oxidised finish. INITIAL ESTIMATE.
        {"stainless_steel", 0.05f, 0.55f, 0.12f, {0.76f, 0.76f, 0.75f}},
        // SpaceX's RF-transparent dielectric (Bragg) mirror film on Starlink nadir faces ("Brightness
        // Mitigation Best Practices", SpaceX 2022): it "specularly scatters the vast majority of sunlight
        // away from the Earth". Gen 2 (V2 Mini) is "10x better at reducing observed brightness than the
        // first-generation film" by SpaceX's BRDF metric - here a 10x smaller diffuse floor. INITIAL
        // ESTIMATES: specular reflectance ~0.9, a flat-panel-scale waviness.
        // Beckmann (Gaussian tails): a smooth dielectric stack has no long power-law tail. With GGX's tail
        // the film forward-scattered the grazing terminator sunlight and the V2 Mini benchmark read 7.43
        // vs 7.87; Beckmann gives 7.90 (chosen with that benchmark in view - KNOWN_RESIDUALS.md).
        {"dielectric_mirror_gen1", 0.030f, 0.90f, 0.03f, {0.70f, 0.72f, 0.78f}, true},
        {"dielectric_mirror_gen2", 0.003f, 0.90f, 0.03f, {0.70f, 0.72f, 0.78f}, true},
        // The nadir face AS MEASURED on Starlink V3 (Mallama et al. 2026, arXiv:2612.15623: 118 magnitudes of the
        // first Starship-launched batch at 345 km, in mitigation mode). Replayed at each observation's geometry
        // (tools/benchmarks/v3_replay.py) the gen-2 preset reads 1.9 mag too faint: its Gaussian lobe sends nothing
        // 30-70 deg off the mirror direction, where every observer stood. GGX alpha 0.10 FITTED to those rows: one
        // parameter, residual rms 0.48 mag against a stated single-measurement accuracy of 0.4 (cross-validated
        // 0.49); a diffuse floor, the bus paint and an array-leak term fitted alongside it return to their defaults.
        // An EFFECTIVE value for the whole nadir face of a Starship-class bus (film, seams, apertures, uncovered
        // hardware), not a film measurement: on the V2 Mini it reads 6.40 where 7.35 is measured, so the V2 family
        // keeps gen 2 (docs/subsystems/satellites.md, "Starlink V3 calibration").
        {"dielectric_mirror_v3", 0.003f, 0.90f, 0.10f, {0.70f, 0.72f, 0.78f}},
        // An opaque dark-pigmented array backsheet (V2 Mini: "an opaque pigment for the solar backsheet").
        {"array_backsheet_dark", 0.08f, 0.04f, 0.30f, {0.20f, 0.18f, 0.17f}},
        // Phase 4f — flexible arrays on a translucent Kapton blanket (ISS-style): the cell face and the
        // blanket's back. Light on either side leaks through the gaps between the cells as an amber
        // glow on the other side (transmission). INITIAL ESTIMATES: ~9% open area x ~0.6 Kapton
        // transmittance in V.
        {"solar_cell_flex", 0.02f, 0.04f, 0.05f, {0.20f, 0.25f, 0.55f}},
        {"solar_array_flex_back", 0.30f, 0.04f, 0.35f, {0.80f, 0.62f, 0.32f}},
        // Open lattice truss of anodised / bare aluminium members (coverage 0.3: set in
        // satMaterialPresets). INITIAL ESTIMATE; members read as a lightly brushed metal.
        {"truss", 0.30f, 0.60f, 0.30f, {0.72f, 0.72f, 0.74f}},
    };
    return presets;
}


// ── Profile and fin geometry (2026-10-19, rocket models) ──────────────────────────────────────
void satFinCorners(const SatFinShape &f, glm::dvec3 out[12])
{
    const double t0 = f.thickness, t1 = f.tipThickness >= 0.0f ? f.tipThickness : f.thickness * f.tipChord / f.rootChord;
    for (int end = 0; end < 2; ++end)
    {
        const double x = end ? f.span : 0.0;
        const double c = end ? f.tipChord : f.rootChord;
        const double zLE = end ? 0.5 * f.rootChord - f.sweep : 0.5 * f.rootChord;
        const double zTE = zLE - c, b = f.bevel * c, t = 0.5 * (end ? t1 : t0);
        glm::dvec3 *o = out + 6 * end;
        o[0] = {x, 0.0, zLE};
        o[1] = {x, t, zLE - b};
        o[2] = {x, t, zTE + b};
        o[3] = {x, 0.0, zTE};
        o[4] = {x, -t, zTE + b};
        o[5] = {x, -t, zLE - b};
    }
}

bool satProfileInArc(const SatComponent &c, double phi)
{
    if (c.arcMaterial < 0)
        return false;
    const double w = c.arcDeg.y - c.arcDeg.x;
    if (w >= 360.0)
        return true;
    const double d = std::fmod(glm::degrees(phi) - c.arcDeg.x + 3600.0, 360.0);
    return d < w;
}

std::vector<double> satProfileAzimuths(const SatComponent &c, int n)
{
    std::vector<double> a;
    const double w = (double)c.sweepDeg.y - (double)c.sweepDeg.x;
    if (w < 359.999)
    {
        // A partial sweep (a fairing half): [start, end] in n x its share of a turn steps (at least 4), absolute
        // angles (not wrapped: the strip runs start -> end); the arc material's edges inside it.
        const double a0 = glm::radians((double)c.sweepDeg.x), a1 = glm::radians((double)c.sweepDeg.y);
        const int m = std::max(4, (int)std::ceil(n * w / 360.0));
        for (int i = 0; i <= m; ++i)
            a.push_back(a0 + (a1 - a0) * i / m);
        if (c.arcMaterial >= 0 && c.arcDeg.y - c.arcDeg.x < 360.0)
            for (float e : {c.arcDeg.x, c.arcDeg.y})
                for (int k = -2; k <= 2; ++k)
                {
                    const double v = glm::radians((double)e) + 2.0 * kPi * k;
                    if (v > a0 && v < a1)
                        a.push_back(v);
                }
        std::sort(a.begin(), a.end());
        std::vector<double> u;
        for (double v : a)
            if (u.empty() || v - u.back() > 1e-6)
                u.push_back(v);
        return u;
    }
    for (int i = 0; i <= n; ++i)
        a.push_back(2.0 * kPi * i / n);
    if (c.arcMaterial >= 0 && c.arcDeg.y - c.arcDeg.x < 360.0)
        for (float e : {c.arcDeg.x, c.arcDeg.y})
            a.push_back(std::fmod(glm::radians((double)e) + 20.0 * kPi, 2.0 * kPi));
    std::sort(a.begin(), a.end());
    std::vector<double> u;
    for (double v : a)
        if (u.empty() || v - u.back() > 1e-6)
            u.push_back(v);
    return u;
}

// ── Model loader ──────────────────────────────────────────────────────────────────────────────
bool loadSatModel(const std::string &path, const std::string &id, SatModel &out, std::string &err,
                  std::vector<std::string> &warn)
{
    std::ifstream f(path);
    if (!f.is_open())
    {
        err = "cannot open " + path;
        return false;
    }
    nlohmann::json j;
    try
    {
        f >> j;
    }
    catch (const nlohmann::json::exception &e)
    {
        err = std::string("parse error: ") + e.what();
        return false;
    }

    out = SatModel{};
    out.id = id;
    out.name = j.value("name", id);

    try
    {
        // Materials: presets, then model-local definitions (which may extend a preset).
        std::map<std::string, SatMaterial> matLib;
        for (const SatMaterial &p : satMaterialPresets())
            matLib[p.name] = p;
        for (const auto &jm : j.value("materials", nlohmann::json::array()))
        {
            SatMaterial m;
            const std::string base = jm.value("preset", std::string());
            if (!base.empty())
            {
                if (matLib.count(base))
                {
                    m = matLib[base];
                    m.preset = m.preset.empty() ? base : m.preset;
                }
                else
                    warn.push_back("material preset '" + base + "' not found");
            }
            m.name = jm.at("name").get<std::string>();
            m.diffuseAlbedo = jm.value("diffuse_albedo", m.diffuseAlbedo);
            m.specularF0 = jm.value("specular_f0", m.specularF0);
            m.roughness = jm.value("roughness", m.roughness);
            if (jm.contains("distribution"))
            {
                const std::string d = jm.value("distribution", std::string());
                if (d == "beckmann" || d == "ggx")
                    m.beckmann = d == "beckmann";
                else
                    warn.push_back("material '" + m.name + "': unknown distribution '" + d + "' (ggx|beckmann)");
            }
            m.color = jsonVec3(jm, "color", m.color);
            m.transmission = jm.value("transmission", m.transmission);
            m.transmissionColor = jsonVec3(jm, "transmission_color", m.transmissionColor);
            m.coverage = jm.value("coverage", m.coverage);
            if (!(m.coverage > 0.0f && m.coverage <= 1.0f))
            {
                warn.push_back("material '" + m.name + "': coverage must be in (0, 1]; using 1");
                m.coverage = 1.0f;
            }
            m.trussPitch = std::max(0.05f, jm.value("truss_pitch", m.trussPitch));
            if (jm.contains("minnaert"))
            {
                m.minnaertK = jm.value("minnaert", m.minnaertK);
                if (!(m.minnaertK >= 0.2f && m.minnaertK <= 1.0f))
                {
                    warn.push_back("material '" + m.name + "': minnaert k must be in [0.2, 1]; using 1");
                    m.minnaertK = 1.0f;
                }
                // Snapped to the 7-bit code the lobes and the mesh carry, so the baked lobes and the brute-force
                // references (which read the material) use the same k.
                m.minnaertK = (float)satMinnaertFromCode(satMinnaertCode(m.minnaertK));
            }
            if (jm.contains("haze"))
            {
                const auto &jh = jm.at("haze");
                m.hazeFraction = jh.value("fraction", m.hazeFraction);
                m.hazeRoughness = jh.value("roughness", m.hazeRoughness);
                if (!(m.hazeFraction >= 0.0f && m.hazeFraction <= 1.0f))
                {
                    warn.push_back("material '" + m.name + "': haze fraction must be in [0, 1]; using 0");
                    m.hazeFraction = 0.0f;
                }
                if (!(m.hazeRoughness > 0.0f && m.hazeRoughness <= 1.0f))
                {
                    warn.push_back("material '" + m.name + "': haze roughness must be in (0, 1]; using 0.04");
                    m.hazeRoughness = 0.04f;
                }
            }
            if (jm.contains("pattern"))
            {
                const std::string pat = jm.value("pattern", std::string());
                if (pat == "none")
                    m.pattern = kPatternNone;
                else if (pat == "solar_cells")
                    m.pattern = kPatternSolarCells;
                else if (pat == "mli")
                    m.pattern = kPatternMli;
                else if (pat == "panel_seams")
                    m.pattern = kPatternPanelSeams;
                else if (pat == "truss")
                    m.pattern = kPatternTruss;
                else if (pat == "hex_tiles")
                    m.pattern = kPatternHexTiles;
                else
                    warn.push_back("material '" + m.name + "': unknown pattern '" + pat +
                                   "' (none|solar_cells|mli|panel_seams|truss|hex_tiles)");
            }
            matLib[m.name] = m;
            out.localMaterials.push_back(m.name);
        }
        for (const auto &jp : j.value("docking_ports", nlohmann::json::array()))
        {
            SatModel::DockPort dp;
            dp.name = jp.value("name", std::string("port"));
            dp.pos = glm::dvec3(jsonVec3(jp, "position", glm::vec3(0.0f)));
            const glm::dvec3 ax = glm::dvec3(jsonVec3(jp, "axis", glm::vec3(1.0f, 0.0f, 0.0f)));
            dp.axis = glm::length(ax) > 1e-9 ? glm::normalize(ax) : glm::dvec3(1.0, 0.0, 0.0);
            dp.use = jp.value("use", std::string("crew"));
            if (jp.contains("since"))
            {
                dp.sinceDays = satDateToDays(jp["since"].get<std::string>());
                if (std::isnan(dp.sinceDays))
                    dp.sinceDays = -1e30;
            }
            out.dockPorts.push_back(dp);
        }
        if (j.contains("deployment"))
        {
            out.unfoldDelayS = std::max(0.0, j["deployment"].value("unfold_delay_s", 0.0));
            out.unfoldDurS = std::max(0.0, j["deployment"].value("unfold_s", 0.0));
            out.openBookBelowM = std::max(0.0, j["deployment"].value("open_book_below_km", 0.0)) * 1000.0;
        }
        // Provenance (benchmarking M4) — informational; SatModelTool reports coverage.
        // An entry names one `subject` or several `subjects` sharing the same provenance.
        for (const auto &js : j.value("sources", nlohmann::json::array()))
        {
            SatModelSource s;
            s.status = js.value("status", std::string());
            s.value = js.value("value", std::string());
            s.source = js.value("source", std::string());
            std::vector<std::string> subjects;
            if (js.contains("subjects"))
                subjects = js["subjects"].get<std::vector<std::string>>();
            else
                subjects.push_back(js.value("subject", std::string()));
            if (s.status != "sourced" && s.status != "derived" && s.status != "estimate" && s.status != "calibrated")
                warn.push_back("source for '" + subjects.front() + "': status must be sourced/derived/estimate/calibrated");
            for (const std::string &sub : subjects)
            {
                s.subject = sub;
                out.sources.push_back(s);
            }
        }
        std::map<std::string, int> matIndex;
        auto materialRef = [&](const std::string &name) -> int {
            auto it = matIndex.find(name);
            if (it != matIndex.end())
                return it->second;
            if (!matLib.count(name))
                throw std::runtime_error("unknown material '" + name + "'");
            out.materials.push_back(matLib[name]);
            return matIndex[name] = (int)out.materials.size() - 1;
        };

        // Attitude groups (kinematic tree).
        std::vector<std::string> parentNames;
        for (const auto &jg : j.at("attitude_groups"))
        {
            std::string pn;
            out.groups.push_back(parseAttitudeGroupJson(jg, out.groups.size(), pn, warn));
            parentNames.push_back(pn);
        }
        if (!resolveGroupParents(out.groups, parentNames, err))
            return false;
        err = validateAttitudeGroups(out.groups);
        if (!err.empty())
            return false;
        auto groupRef = [&](const nlohmann::json &jc) -> int {
            if (!jc.contains("group"))
                return 0;
            if (jc["group"].is_number_integer())
            {
                int gi = jc["group"].get<int>();
                if (gi < 0 || gi >= (int)out.groups.size())
                    throw std::runtime_error("group index " + std::to_string(gi) + " out of range");
                return gi;
            }
            const std::string name = jc["group"].get<std::string>();
            for (size_t gi = 0; gi < out.groups.size(); ++gi)
                if (out.groups[gi].name == name)
                    return (int)gi;
            throw std::runtime_error("unknown group '" + name + "'");
        };

        // Components.
        for (const auto &jc : j.at("components"))
        {
            SatComponent c;
            c.name = jc.value("name", "component" + std::to_string(out.components.size()));
            const std::string type = jc.at("type").get<std::string>();
            if (type == "plane")
            {
                c.prim = PrimitiveKind::Plane;
                const auto &s = jc.at("size");
                c.size = {s.at(0).get<float>(), s.at(1).get<float>(), 0.0f};
                c.singleSided = jc.value("single_sided", false);
            }
            else if (type == "box")
            {
                c.prim = PrimitiveKind::Box;
                c.size = jsonVec3(jc, "size", c.size);
            }
            else if (type == "cylinder")
            {
                c.prim = PrimitiveKind::Cylinder;
                c.radius = jc.at("radius").get<float>();
                c.height = jc.at("height").get<float>();
                c.caps = jc.value("caps", true);
            }
            else if (type == "cone")
            {
                c.prim = PrimitiveKind::Cone;
                c.radius = jc.at("radius_bottom").get<float>();
                c.radiusTop = jc.value("radius_top", 0.0f);
                c.height = jc.at("height").get<float>();
                c.caps = jc.value("caps", true);
            }
            else if (type == "sphere")
            {
                c.prim = PrimitiveKind::Sphere;
                c.radius = jc.at("radius").get<float>();
                // "subdivisions" (2026-11-30): icosphere levels, 20 x 4^n faces (2 = 320, the default; 3 = 1280).
                // A demonstrator sphere checked against the closed-form phase curve needs 3: flat facets read a
                // thin crescent too bright (0.7 mag at 150 deg of phase with 320, see satellites.md).
                c.sphereSubdiv = std::clamp(jc.value("subdivisions", 2), 0, 3);
            }
            else if (type == "profile")
            {
                c.prim = PrimitiveKind::Profile;
                for (const auto &jp : jc.at("profile"))
                    c.profile.push_back({jp.at(0).get<float>(), std::max(0.0f, jp.at(1).get<float>())});
                if (c.profile.size() < 2)
                    throw std::runtime_error("component '" + c.name + "': a profile needs two or more [z, r] points");
                float zLo = 1e30f, zHi = -1e30f;
                for (const glm::vec2 &q : c.profile)
                {
                    zLo = std::min(zLo, q.x);
                    zHi = std::max(zHi, q.x);
                }
                if (!(zHi - zLo > 1e-4f))
                    throw std::runtime_error("component '" + c.name + "': a profile must span some height");
                const float zMid = 0.5f * (zLo + zHi);
                for (glm::vec2 &q : c.profile)
                    q.x -= zMid;
                c.profileShift = zMid; // added to `position` along the local Z once the rotation is known
                c.height = zHi - zLo;
                c.radius = c.profile.front().y;
                c.radiusTop = c.profile.back().y;
                if (c.profile.front().x > c.profile.back().x)
                    std::swap(c.radius, c.radiusTop);
                c.caps = false;
                if (jc.contains("caps"))
                {
                    const auto &jcap = jc["caps"];
                    if (jcap.is_boolean())
                        c.profileCaps = jcap.get<bool>() ? 3 : 0;
                    else
                    {
                        const std::string cs = jcap.get<std::string>();
                        c.profileCaps = cs == "bottom" ? 1 : cs == "top" ? 2 : cs == "both" ? 3 : 0;
                    }
                }
                c.caps = c.profileCaps != 0;
            }
            else if (type == "fin")
            {
                c.prim = PrimitiveKind::Fin;
                SatFinShape &f = c.fin;
                f.rootChord = jc.at("root_chord").get<float>();
                f.tipChord = jc.value("tip_chord", f.rootChord);
                f.span = jc.at("span").get<float>();
                f.sweep = jc.value("sweep", 0.0f);
                f.thickness = jc.value("thickness", 0.05f * f.rootChord);
                f.tipThickness = jc.value("tip_thickness", -1.0f);
                f.bevel = std::clamp(jc.value("bevel", f.bevel), 0.0f, 0.45f);
                if (!(f.rootChord > 0.0f && f.tipChord >= 0.0f && f.span > 0.0f && f.thickness > 0.0f))
                    throw std::runtime_error("component '" + c.name + "': a fin needs root_chord, span, thickness > 0");
            }
            else if (type == "polygon")
            {
                // A flat membrane outline (2026-11-04): fanned from the vertex mean, so it must be star-shaped about
                // it and counter-clockwise seen from +Z (every fan triangle then has positive area).
                c.prim = PrimitiveKind::Polygon;
                for (const auto &jp : jc.at("vertices"))
                    c.polygon.push_back({jp.at(0).get<float>(), jp.at(1).get<float>()});
                c.singleSided = jc.value("single_sided", false);
                if (c.polygon.size() < 3)
                    throw std::runtime_error("component '" + c.name + "': a polygon needs three or more vertices");
                glm::vec2 mid(0.0f);
                for (const glm::vec2 &v : c.polygon)
                    mid += v / (float)c.polygon.size();
                for (size_t i = 0; i < c.polygon.size(); ++i)
                {
                    const glm::vec2 a = c.polygon[i] - mid, b = c.polygon[(i + 1) % c.polygon.size()] - mid;
                    if (a.x * b.y - a.y * b.x <= 0.0f)
                        throw std::runtime_error("component '" + c.name +
                                                 "': polygon vertices must run counter-clockwise (seen from +Z) and "
                                                 "be star-shaped about their mean");
                }
            }
            else
                throw std::runtime_error("component '" + c.name + "': unknown type '" + type + "'");

            c.position = jsonVec3(jc, "position", c.position);
            c.pivot = jsonVec3(jc, "pivot", c.pivot);
            if (jc.contains("rotation_quat"))
            {
                const auto &q = jc["rotation_quat"];
                c.rotation = glm::normalize(glm::quat(q.at(0).get<float>(), q.at(1).get<float>(),
                                                      q.at(2).get<float>(), q.at(3).get<float>()));
            }
            else if (jc.contains("rotation_deg"))
            {
                // Intrinsic X, then Y, then Z: R = Rx · Ry · Rz.
                glm::vec3 e = glm::radians(jsonVec3(jc, "rotation_deg", glm::vec3(0.0f)));
                c.rotation = glm::angleAxis(e.x, glm::vec3(1, 0, 0)) * glm::angleAxis(e.y, glm::vec3(0, 1, 0)) *
                             glm::angleAxis(e.z, glm::vec3(0, 0, 1));
            }
            if (c.prim == PrimitiveKind::Profile)
            {
                c.position += glm::mat3_cast(c.rotation) * glm::vec3(0.0f, 0.0f, c.profileShift);
                c.profileShift = 0.0f;
                if (jc.contains("arc_material"))
                {
                    c.arcMaterial = materialRef(jc["arc_material"].get<std::string>());
                    const auto &ja = jc.at("arc_deg");
                    c.arcDeg = {ja.at(0).get<float>(), ja.at(1).get<float>()};
                    if (!(c.arcDeg.y > c.arcDeg.x))
                        throw std::runtime_error("component '" + c.name + "': arc_deg must be [start, end], end > start");
                }
                if (jc.contains("inner_material"))
                    c.innerMaterial = materialRef(jc["inner_material"].get<std::string>());
                if (jc.contains("sweep_deg"))
                {
                    const auto &jw = jc["sweep_deg"];
                    c.sweepDeg = {jw.at(0).get<float>(), jw.at(1).get<float>()};
                    if (!(c.sweepDeg.y > c.sweepDeg.x) || c.sweepDeg.y - c.sweepDeg.x > 360.0f)
                        throw std::runtime_error("component '" + c.name + "': sweep_deg must be [start, end], 0 < end - start <= 360");
                    if (c.profileCaps)
                        throw std::runtime_error("component '" + c.name + "': a partial sweep has no caps");
                }
            }
            c.material = materialRef(jc.at("material").get<std::string>());
            c.backMaterial = jc.contains("back_material") ? materialRef(jc["back_material"].get<std::string>()) : -1;
            c.group = groupRef(jc);
            c.renderOnly = jc.value("render_only", false);
            if (jc.contains("since"))
            {
                // Built on a date (2026-10-21, stations module by module).
                c.sinceDays = satDateToDays(jc["since"].get<std::string>());
                if (std::isnan(c.sinceDays))
                    throw std::runtime_error("component '" + c.name + "': since must be \"YYYY-MM-DD\"");
            }
            if (jc.contains("stow"))
            {
                // Stowed for launch (2026-10-19): packs toward stowRoot along stowAxis (rest body frame).
                const nlohmann::json &js = jc["stow"];
                glm::vec3 ax = jsonVec3(js, "axis", glm::vec3(0.0f));
                if (glm::length(ax) < 1e-6f)
                    throw std::runtime_error("component '" + c.name + "': stow needs an axis");
                c.stowAxis = glm::normalize(ax);
                c.stowRoot = js.value("root", 0.0f);
                c.stowScale = std::clamp(js.value("scale", 0.05f), 0.0f, 1.0f);
                const std::string mode = js.value("mode", std::string("plane"));
                if (mode == "radial")
                {
                    c.stowRadial = true;
                    c.stowScale = std::clamp(c.stowScale, 0.01f, 1.0f); // the mesh packs 2 - s: keep it > 1
                }
                else if (mode != "plane")
                    throw std::runtime_error("component '" + c.name + "': stow mode is \"plane\" or \"radial\"");
                if (js.contains("phase"))
                {
                    c.stowP0 = std::clamp(js["phase"].at(0).get<float>(), 0.0f, 1.0f);
                    c.stowP1 = std::clamp(js["phase"].at(1).get<float>(), c.stowP0 + 1.0f / 255.0f, 1.0f);
                }
                // As the GPU sees them (GpuSatLobe::stowPack, the mesh's component buffer): whole 1/255 steps.
                c.stowP0 = std::round(c.stowP0 * 255.0f) / 255.0f;
                c.stowP1 = std::max(std::round(c.stowP1 * 255.0f) / 255.0f, c.stowP0 + 1.0f / 255.0f);
            }
            if (jc.contains("fold"))
            {
                // Folded for launch (2026-10-20): turned about a hinge line after the stow scaling (rest body frame).
                const nlohmann::json &jf = jc["fold"];
                glm::vec3 ax = jsonVec3(jf, "axis", glm::vec3(0.0f));
                if (glm::length(ax) < 1e-6f)
                    throw std::runtime_error("component '" + c.name + "': fold needs an axis");
                c.foldAxis = glm::normalize(ax);
                c.foldPoint = jsonVec3(jf, "point", glm::vec3(0.0f));
                c.foldAngle = glm::radians(jf.value("angle_deg", 0.0f));
                if (jf.contains("phase"))
                {
                    c.foldP0 = std::clamp(jf["phase"].at(0).get<float>(), 0.0f, 1.0f);
                    c.foldP1 = std::clamp(jf["phase"].at(1).get<float>(), c.foldP0 + 1e-3f, 1.0f);
                }
            }
            out.components.push_back(std::move(c));
        }
        // Render-only detail goes last (stable): the photometric components keep indices 0..n-1, so
        // occluder i is component i for every consumer (sat_orbit.comp, sat_mesh.frag, the tool).
        std::stable_partition(out.components.begin(), out.components.end(),
                              [](const SatComponent &c) { return !c.renderOnly; });
        if (std::all_of(out.components.begin(), out.components.end(),
                        [](const SatComponent &c) { return c.renderOnly; }) &&
            !out.components.empty())
            throw std::runtime_error("every component is render_only: the model has nothing to light");
    }
    catch (const std::exception &e)
    {
        err = e.what();
        return false;
    }
    if (out.components.empty())
    {
        err = "model has no components";
        return false;
    }
    for (const SatComponent &c : out.components)
    {
        if (c.pivot == glm::vec3(0.0f))
            continue;
        if (out.groups[c.group].parent < 0)
        {
            err = "component '" + c.name + "': a pivot needs a child group (a root has no joint to turn it)";
            return false;
        }
    }
    return true;
}

std::vector<std::string> unexplainedModelParts(const SatModel &m)
{
    auto covered = [&](const std::string &name) {
        for (const SatModelSource &s : m.sources)
            if (s.subject == name)
                return true;
        return false;
    };
    std::vector<std::string> missing;
    for (const AttitudeGroup &g : m.groups)
        if (!covered(g.name))
            missing.push_back("group " + g.name);
    for (const SatComponent &c : m.components)
        if (!c.renderOnly && !covered(c.name)) // render-only detail has no photometric numbers to source
            missing.push_back("component " + c.name);
    for (const std::string &mat : m.localMaterials)
        if (!covered(mat))
            missing.push_back("material " + mat);
    return missing;
}

// ── Tessellation ──────────────────────────────────────────────────────────────────────────────
namespace
{
struct TriSink
{
    std::vector<SatTri> &out;
    glm::dmat3 R;
    glm::dvec3 offset;
    int group, component;
    double spread2 = 0.0; // applied to every triangle added until changed

    // Adds a triangle given in component-local coordinates, oriented so its normal agrees with
    // `outward` (also local). Degenerate triangles (cone apex quads) are dropped.
    void tri(glm::dvec3 a, glm::dvec3 b, glm::dvec3 c, glm::dvec3 outward, int material)
    {
        glm::dvec3 n = glm::cross(b - a, c - a);
        double len = glm::length(n);
        if (len < 1e-12)
            return;
        if (glm::dot(n, outward) < 0.0)
        {
            std::swap(b, c);
            n = -n;
        }
        SatTri t;
        t.p[0] = R * a + offset;
        t.p[1] = R * b + offset;
        t.p[2] = R * c + offset;
        t.n = glm::normalize(R * (n / len));
        t.area = 0.5 * len;
        t.spread2 = spread2;
        t.group = group;
        t.material = material;
        t.component = component;
        out.push_back(t);
    }
    void quad(glm::dvec3 a, glm::dvec3 b, glm::dvec3 c, glm::dvec3 d, glm::dvec3 outward, int material)
    {
        tri(a, b, c, outward, material);
        tri(a, c, d, outward, material);
    }
};

void tessRevolved(TriSink &s, double r0, double r1, double h, bool caps, int mat)
{
    // Frustum along Z: radius r0 at z = -h/2, r1 at z = +h/2. Flat-faceted, 32 segments.
    constexpr int N = 32;
    const double z0 = -0.5 * h, z1 = 0.5 * h;
    const double dphi = 2.0 * kPi / N;
    const double slope = (r0 - r1) / h; // outward normal tilts toward +Z when the top is narrower
    for (int i = 0; i < N; ++i)
    {
        double a0 = 2.0 * kPi * i / N, a1 = 2.0 * kPi * (i + 1) / N, am = 0.5 * (a0 + a1);
        glm::dvec3 d0(std::cos(a0), std::sin(a0), 0), d1(std::cos(a1), std::sin(a1), 0);
        glm::dvec3 out = glm::dvec3(std::cos(am), std::sin(am), slope);
        s.spread2 = dphi * dphi / 12.0; // smooth side: normals span Δφ within this facet
        s.quad(d0 * r0 + glm::dvec3(0, 0, z0), d1 * r0 + glm::dvec3(0, 0, z0), d1 * r1 + glm::dvec3(0, 0, z1),
               d0 * r1 + glm::dvec3(0, 0, z1), out, mat);
        s.spread2 = 0.0; // caps are flat
        if (caps && r1 > 0.0)
            s.tri(glm::dvec3(0, 0, z1), d0 * r1 + glm::dvec3(0, 0, z1), d1 * r1 + glm::dvec3(0, 0, z1),
                  glm::dvec3(0, 0, 1), mat);
        if (caps && r0 > 0.0)
            s.tri(glm::dvec3(0, 0, z0), d1 * r0 + glm::dvec3(0, 0, z0), d0 * r0 + glm::dvec3(0, 0, z0),
                  glm::dvec3(0, 0, -1), mat);
    }
}

void tessSphere(TriSink &s, double r, int mat, int levels = 2)
{
    // Icosphere, `levels` subdivisions (2 = 320 faces).
    const double t = (1.0 + std::sqrt(5.0)) / 2.0;
    std::vector<glm::dvec3> v = {{-1, t, 0}, {1, t, 0}, {-1, -t, 0}, {1, -t, 0}, {0, -1, t}, {0, 1, t},
                                 {0, -1, -t}, {0, 1, -t}, {t, 0, -1}, {t, 0, 1}, {-t, 0, -1}, {-t, 0, 1}};
    for (auto &p : v)
        p = glm::normalize(p);
    std::vector<glm::ivec3> f = {{0, 11, 5}, {0, 5, 1}, {0, 1, 7}, {0, 7, 10}, {0, 10, 11}, {1, 5, 9}, {5, 11, 4},
                                 {11, 10, 2}, {10, 7, 6}, {7, 1, 8}, {3, 9, 4}, {3, 4, 2}, {3, 2, 6}, {3, 6, 8},
                                 {3, 8, 9}, {4, 9, 5}, {2, 4, 11}, {6, 2, 10}, {8, 6, 7}, {9, 8, 1}};
    for (int level = 0; level < levels; ++level)
    {
        std::vector<glm::ivec3> nf;
        std::map<std::pair<int, int>, int> mid;
        auto midpoint = [&](int a, int b) {
            auto key = std::minmax(a, b);
            auto it = mid.find(key);
            if (it != mid.end())
                return it->second;
            v.push_back(glm::normalize(v[a] + v[b]));
            return mid[key] = (int)v.size() - 1;
        };
        for (auto &tri : f)
        {
            int ab = midpoint(tri.x, tri.y), bc = midpoint(tri.y, tri.z), ca = midpoint(tri.z, tri.x);
            nf.push_back({tri.x, ab, ca});
            nf.push_back({tri.y, bc, ab});
            nf.push_back({tri.z, ca, bc});
            nf.push_back({ab, bc, ca});
        }
        f.swap(nf);
    }
    s.spread2 = 2.0 / (double)f.size(); // Ω/2π with Ω = 4π/faces
    for (auto &tri : f)
    {
        glm::dvec3 a = v[tri.x] * r, b = v[tri.y] * r, c = v[tri.z] * r;
        s.tri(a, b, c, a + b + c, mat);
    }
    s.spread2 = 0.0;
}
// Body of revolution from the meridian (z, r): one frustum band per polyline segment, the azimuths
// of satProfileAzimuths (32 steps + the arc material's edges). Optional flat end caps.
void tessProfile(TriSink &s, const SatComponent &c)
{
    const std::vector<double> az = satProfileAzimuths(c, 32);
    const auto &P = c.profile;
    for (size_t i = 0; i + 1 < P.size(); ++i)
    {
        const double z0 = P[i].x, r0 = P[i].y, z1 = P[i + 1].x, r1 = P[i + 1].y;
        if (r0 < 1e-9 && r1 < 1e-9)
            continue;
        const double dz = z1 - z0, dr = r1 - r0;
        for (size_t k = 0; k + 1 < az.size(); ++k)
        {
            const double a0 = az[k], a1 = az[k + 1], am = 0.5 * (a0 + a1), dphi = a1 - a0;
            const int mat = satProfileInArc(c, am) ? c.arcMaterial : c.material;
            glm::dvec3 d0(std::cos(a0), std::sin(a0), 0), d1(std::cos(a1), std::sin(a1), 0);
            glm::dvec3 out(dz * std::cos(am), dz * std::sin(am), -dr);
            s.spread2 = dphi * dphi / 12.0;
            s.quad(d0 * r0 + glm::dvec3(0, 0, z0), d1 * r0 + glm::dvec3(0, 0, z0), d1 * r1 + glm::dvec3(0, 0, z1),
                   d0 * r1 + glm::dvec3(0, 0, z1), out, mat);
        }
    }
    s.spread2 = 0.0;
    if (!c.profileCaps)
        return;
    const double dir = P.back().x > P.front().x ? 1.0 : -1.0;
    for (int end = 0; end < 2; ++end)
    {
        const glm::vec2 q = end ? P.back() : P.front();
        const bool upper = (end == 1) == (dir > 0.0); // this end is the higher-z one
        if (q.y <= 1e-6f || !(c.profileCaps & (upper ? 2 : 1)))
            continue;
        const glm::dvec3 n(0, 0, end ? dir : -dir);
        for (size_t k = 0; k + 1 < az.size(); ++k)
        {
            glm::dvec3 d0(std::cos(az[k]), std::sin(az[k]), 0), d1(std::cos(az[k + 1]), std::sin(az[k + 1]), 0);
            const glm::dvec3 zc(0, 0, q.x);
            s.tri(zc, d0 * (double)q.y + zc, d1 * (double)q.y + zc, n, c.material);
        }
    }
}

// The fin's prism: six side bands root to tip (each split in two triangles: a tapering bevel band is not
// planar), and the two hexagonal end faces.
void tessFin(TriSink &s, const SatFinShape &f, int mat, int backMat)
{
    glm::dvec3 p[12];
    satFinCorners(f, p);
    for (int k = 0; k < 6; ++k)
    {
        const int k1 = (k + 1) % 6;
        // Outward in the section plane: the hexagon runs LE -> upper -> TE -> lower; rotate the edge
        // (dz, dy) to (y = -dz, z = dy).
        const glm::dvec3 e = (p[k1] - p[k]) + (p[6 + k1] - p[6 + k]);
        const glm::dvec3 out(0.0, -e.z, e.y);
        const int m = out.y < 0.0 ? backMat : mat; // the -Y side may be another material (a flap's tiled face)
        s.tri(p[k], p[k1], p[6 + k1], out, m);
        s.tri(p[k], p[6 + k1], p[6 + k], out, m);
    }
    for (int end = 0; end < 2; ++end)
        for (int k = 1; k + 1 < 6; ++k)
            s.tri(p[6 * end], p[6 * end + k], p[6 * end + k + 1], glm::dvec3(end ? 1.0 : -1.0, 0, 0), mat);
}
} // namespace

std::vector<SatTri> tessellateSatModel(const SatModel &m)
{
    // Group origins in REST coordinates: a child's hinge point accumulates down the tree.
    std::vector<glm::dvec3> origin(m.groups.size(), glm::dvec3(0.0));
    for (size_t gi = 0; gi < m.groups.size(); ++gi)
        if (m.groups[gi].parent >= 0)
            origin[gi] = origin[m.groups[gi].parent] + glm::dvec3(m.groups[gi].hingePos);

    std::vector<SatTri> tris;
    for (size_t ci = 0; ci < m.components.size(); ++ci)
    {
        const SatComponent &c = m.components[ci];
        if (c.renderOnly)
            continue; // visual detail: the render mesh draws it, the photometry never sees it
        const size_t firstTri = tris.size();
        TriSink s{tris, glm::dmat3(glm::mat3_cast(c.rotation)), origin[c.group] + glm::dvec3(c.position),
                  c.group, (int)ci};
        switch (c.prim)
        {
        case PrimitiveKind::Plane:
        {
            double w = 0.5 * c.size.x, h = 0.5 * c.size.y;
            glm::dvec3 a(-w, -h, 0), b(w, -h, 0), cc(w, h, 0), d(-w, h, 0);
            s.quad(a, b, cc, d, glm::dvec3(0, 0, 1), c.material);
            if (!c.singleSided)
                s.quad(a, b, cc, d, glm::dvec3(0, 0, -1), c.backMaterial >= 0 ? c.backMaterial : c.material);
            break;
        }
        case PrimitiveKind::Box:
        {
            glm::dvec3 e = 0.5 * glm::dvec3(c.size);
            for (int axis = 0; axis < 3; ++axis)
                for (int sign = -1; sign <= 1; sign += 2)
                {
                    glm::dvec3 n(0.0);
                    n[axis] = sign;
                    int u = (axis + 1) % 3, v = (axis + 2) % 3;
                    glm::dvec3 p[4];
                    const double su[4] = {-1, 1, 1, -1}, sv[4] = {-1, -1, 1, 1};
                    for (int k = 0; k < 4; ++k)
                    {
                        p[k][axis] = sign * e[axis];
                        p[k][u] = su[k] * e[u];
                        p[k][v] = sv[k] * e[v];
                    }
                    s.quad(p[0], p[1], p[2], p[3], n, c.material);
                }
            break;
        }
        case PrimitiveKind::Cylinder:
            tessRevolved(s, c.radius, c.radius, c.height, c.caps, c.material);
            break;
        case PrimitiveKind::Cone:
            tessRevolved(s, c.radius, c.radiusTop, c.height, c.caps, c.material);
            break;
        case PrimitiveKind::Sphere:
            tessSphere(s, c.radius, c.material, c.sphereSubdiv);
            break;
        case PrimitiveKind::Profile:
            tessProfile(s, c);
            break;
        case PrimitiveKind::Fin:
            tessFin(s, c.fin, c.material, c.backMaterial >= 0 ? c.backMaterial : c.material);
            break;
        case PrimitiveKind::Polygon:
        {
            // Fanned from the vertex mean (validated star-shaped at load); front +Z, back -Z.
            glm::dvec3 mid(0.0);
            for (const glm::vec2 &v : c.polygon)
                mid += glm::dvec3(v.x, v.y, 0.0) / (double)c.polygon.size();
            const int back = c.backMaterial >= 0 ? c.backMaterial : c.material;
            for (size_t i = 0; i < c.polygon.size(); ++i)
            {
                const glm::vec2 a = c.polygon[i], b = c.polygon[(i + 1) % c.polygon.size()];
                const glm::dvec3 pa(a.x, a.y, 0.0), pb(b.x, b.y, 0.0);
                s.tri(mid, pa, pb, glm::dvec3(0, 0, 1), c.material);
                if (!c.singleSided)
                    s.tri(mid, pb, pa, glm::dvec3(0, 0, -1), back);
            }
            break;
        }
        }
        // Open lattice (SatMaterial::coverage < 1): each facet counts `coverage` of its area; a closed
        // primitive's far side shows through the near side's gaps, as inner faces at
        // coverage·(1 − coverage).
        const bool closed = c.prim != PrimitiveKind::Plane && c.prim != PrimitiveKind::Polygon;
        const size_t endTri = tris.size();
        for (size_t i = firstTri; i < endTri; ++i)
        {
            const double cov = m.materials[tris[i].material].coverage;
            if (cov >= 1.0)
                continue;
            const double full = tris[i].area;
            tris[i].area = full * cov;
            if (!closed)
                continue;
            SatTri in = tris[i];
            std::swap(in.p[1], in.p[2]);
            in.n = -in.n;
            in.area = full * cov * (1.0 - cov);
            tris.push_back(in);
        }
    }
    return tris;
}

// ── Lobe bake ─────────────────────────────────────────────────────────────────────────────────
namespace
{
struct LobeAcc
{
    glm::dvec3 sumAN{0.0}; // Σ area · normal
    double sumA = 0.0;
    double sumAlb = 0.0, sumF0 = 0.0, sumA2 = 0.0; // area-weighted material parameters
    double sumT = 0.0;                              // area-weighted transmission (Phase 4f)
    double sumMinK = 0.0, sumMinW = 0.0;            // Minnaert k weighted by diffuse power (albedo x area)
    double sumBeck = 0.0;                          // area of Beckmann faces
    // Specular weights (2026-10-21, SatMaterial haze): the core lobe's specular area Σ A·(1 − f), and the haze
    // lobe's Σ A·f with its own F0 / α² sums. sumF0 / sumA2 are weighted by the core's A·(1 − f), which is exactly A
    // for a material without haze — the sums (and so every lobe of every haze-free model) are bit-for-bit the same.
    double sumSpecA = 0.0;
    double sumHazeA = 0.0, sumHazeF0 = 0.0, sumHazeA2 = 0.0, sumHazeBeck = 0.0;
    int group = 0;
    uint32_t since = 0; // build-date code (satSinceCode): lobes never merge across dates
    int material = -1; // -1 once lobes of different materials have been merged
    bool alive = true;
    std::vector<int> tris; // source triangles (occlusion sample points)

    glm::dvec3 dir() const
    {
        double l = glm::length(sumAN);
        return l > 1e-12 ? sumAN / l : glm::dvec3(0, 0, 1);
    }
    void absorb(const LobeAcc &o)
    {
        sumAN += o.sumAN;
        sumA += o.sumA;
        sumAlb += o.sumAlb;
        sumT += o.sumT;
        sumMinK += o.sumMinK;
        sumMinW += o.sumMinW;
        sumF0 += o.sumF0;
        sumA2 += o.sumA2;
        sumBeck += o.sumBeck;
        sumSpecA += o.sumSpecA;
        sumHazeA += o.sumHazeA;
        sumHazeF0 += o.sumHazeF0;
        sumHazeA2 += o.sumHazeA2;
        sumHazeBeck += o.sumHazeBeck;
        if (material != o.material)
            material = -1;
        tris.insert(tris.end(), o.tris.begin(), o.tris.end());
    }
};

// Merge preference between two lobes: same group only; same material strongly preferred; then the
// closest normals.
double mergeScore(const LobeAcc &a, const LobeAcc &b)
{
    if (a.group != b.group || a.since != b.since)
        return -1e9;
    return glm::dot(a.dir(), b.dir()) - (a.material != b.material || a.material < 0 ? 2.5 : 0.0);
}

// The Sun's disc folded into a lobe of material α² a2Mat at c = s·h (kSunAlpha, SatModel.h): the α² pair in the
// plane of incidence (a2p) and across it (a2q). Mirrors sat_orbit.comp / sat_mesh.frag sunA2().
void sunDiscA2(double a2Mat, bool beckmann, double c, double &a2p, double &a2q)
{
    const double S = (double)kSunAlpha * kSunAlpha;
    const double v = beckmann ? kSunW_Beck : kSunW_GGX, k = beckmann ? kSunK_Beck : kSunK_GGX;
    const double Sq = S / std::max(c * c, 0.0025);
    a2p = a2Mat + S * (v + (1.0 - v) / (1.0 + k * a2Mat / S));
    a2q = a2Mat + Sq * (v + (1.0 - v) / (1.0 + k * a2Mat / Sq));
}

// Intensity of one lobe (per unit irradiance) — the exact formula sat_orbit.comp evaluates. `a2` is the lobe's
// α² with an isotropic source folded in; with sunDisc it is the material's alone and the Sun's disc is folded in
// here (anisotropically: sunDiscA2), D then being the anisotropic GGX / Beckmann of (a2p, a2q) in the frame
// (p, q = s × o, h). Its masking term keeps the in-plane a2p.
// The diffuse term per unit albedo and area: Lambert ns·no/π, or Minnaert (k+1)/(2π)·(ns·no)^k (SatMaterial::minnaertK).
inline double minnaertDiffuse(double ns, double no, double k)
{
    return k >= 0.9999 ? ns * no / kPi : (k + 1.0) / (2.0 * kPi) * std::pow(ns * no, k);
}

double lobeIntensity(glm::dvec3 n, double area, double diffArea, double albedo, double f0, double a2,
                     glm::dvec3 s, glm::dvec3 o, bool beckmann, double transmission = 0.0, bool sunDisc = false,
                     double minnaertK = 1.0)
{
    double ns = glm::dot(n, s), no = glm::dot(n, o);
    if (no <= 0.0)
        return 0.0;
    // Phase 4f: light from BEHIND the face, transmitted diffusely through it.
    if (ns <= 0.0)
        return transmission > 0.0 ? transmission / kPi * diffArea * (-ns) * no : 0.0;
    double diffuse = minnaertK >= 0.9999 ? albedo / kPi * diffArea * ns * no
                                         : albedo * diffArea * minnaertDiffuse(ns, no, minnaertK);
    glm::dvec3 hv = s + o;
    double hl = glm::length(hv);
    if (hl < 1e-12)
        return diffuse;
    glm::dvec3 h = hv / hl;
    double nh = glm::dot(n, h);
    double sin2 = glm::dot(glm::cross(n, h), glm::cross(n, h));
    double sh = std::max(0.0, glm::dot(s, h));
    // F0 = 0 is no interface at all (index-matched): no specular at any angle. Schlick's form would still rise to 1
    // at grazing incidence and give a "Lambert" surface a forward-scatter sheen (2026-11-30: the demonstrator
    // sphere read 0.7 mag over the closed-form Lambert sphere at 150 deg of phase). No shipped material has F0 = 0.
    double F = f0 > 0.0 ? f0 + (1.0 - f0) * std::pow(1.0 - sh, 5.0) : 0.0;
    // Ultra-sharp Beckmann mirrors lit by the Sun (2026-12-07): evaluate the limb-darkened solar disc convolved
    // with the mirror's narrow Gaussian slope spread (w = 2 α) instead of approximating the hard-edged Sun as a
    // microfacet NDF. Mirrors sat_photometry_common.glsl lobeSpecular() and sat_mesh.frag specCos().
    if (sunDisc && beckmann && a2 < (double)kMirrorSunDiscMaxA2)
    {
        if (F <= 0.0)
            return diffuse;
        const glm::dvec3 r = 2.0 * ns * n - s;
        const double theta = std::atan2(glm::length(glm::cross(r, o)), std::clamp(glm::dot(r, o), -1.0, 1.0));
        const double w = std::max(2.0 * std::sqrt(std::max(a2, 0.0)), 1e-5);
        const double R = (double)kSunAngularRadiusRad;
        const double x = (theta - R) / w;
        if (x > 8.5)
            return diffuse;
        const double ax = std::abs(x);
        const double t = 1.0 / (1.0 + 0.3275911 * ax);
        const double poly = t * (0.254829592 +
                                 t * (-0.284496736 + t * (1.421413741 + t * (-1.453152027 + t * 1.061405429))));
        const double erfcAx = poly * std::exp(-std::min(ax * ax, 80.0));
        const double gate = 0.5 * (x >= 0.0 ? erfcAx : 2.0 - erfcAx);
        const double wr2 = (w / R) * (w / R);
        const double u2 = std::min((theta / R) * (theta / R), 1.0);
        const double mu = std::sqrt((1.0 - u2) + 0.5 * wr2) / std::sqrt(1.0 + 0.5 * wr2);
        const double ld = 1.0 - 0.6 * (1.0 - mu);
        const double pSun = ld * gate / (0.8 * kPi * R * R * (1.0 + 0.32 * wr2));
        return diffuse + area * std::min(ns, no) * F * pSun;
    }
    // The share of sin²θh across the plane of incidence (n·q̂)², for the Sun's anisotropic disc.
    double a2q = a2, nq2 = 0.0;
    if (sunDisc)
    {
        sunDiscA2(a2, beckmann, sh, a2, a2q);
        const glm::dvec3 q = glm::cross(s, o);
        const double ql2 = glm::dot(q, q);
        if (ql2 > 1e-12)
            nq2 = std::min(sin2, glm::dot(n, q) * glm::dot(n, q) / ql2);
    }
    // ε = sin²θh / α² in the anisotropic form: (n·p)²/a2p + (n·q)²/a2q = sin2/a2p − nq2·(1/a2p − 1/a2q).
    const double eps = sin2 / a2 - nq2 * (a2q - a2) / (a2 * a2q);
    const double aa = sunDisc ? std::sqrt(a2 * a2q) : a2; // α_p α_q
    if (beckmann)
    {
        // Beckmann D and Walter et al. 2007's rational fit to its Smith G1.
        if (nh <= 0.0)
            return diffuse;
        double nh2 = nh * nh;
        double D = sunDisc ? std::exp(-eps / nh2) / (kPi * aa * nh2 * nh2)
                           : std::exp(-sin2 / (nh2 * a2)) / (kPi * a2 * nh2 * nh2);
        double alpha = std::sqrt(a2);
        auto G1 = [alpha](double x) {
            double c = x / (alpha * std::sqrt(std::max(1e-30, 1.0 - x * x)));
            return c >= 1.6 ? 1.0 : (3.535 * c + 2.181 * c * c) / (1.0 + 2.276 * c + 2.577 * c * c);
        };
        return diffuse + area * D * F * G1(ns) * G1(no) / 4.0;
    }
    double D;
    if (!sunDisc)
    {
        double den = nh * nh * a2 + sin2;
        D = a2 / (kPi * den * den);
    }
    else
    {
        const double kap = eps + nh * nh;
        D = 1.0 / (kPi * aa * kap * kap);
    }
    auto G1 = [a2](double x) { return 2.0 * x / (x + std::sqrt(a2 + (1.0 - a2) * x * x)); };
    return diffuse + area * D * F * G1(ns) * G1(no) / 4.0;
}
} // namespace

std::vector<GpuSatLobe> bakeSatLobes(const SatModel &m, const std::vector<SatTri> &tris, int budget,
                                     SatLobeBakeStats &stats, std::vector<std::vector<int>> *lobeTris)
{
    stats.triangles = (int)tris.size();

    // 1) Exact merge: identical (group, material, normal to within ~0.5°) — every flat face.
    std::vector<LobeAcc> acc;
    for (size_t ti = 0; ti < tris.size(); ++ti)
    {
        const SatTri &t = tris[ti];
        const SatMaterial &mat = m.materials[t.material];
        LobeAcc *hit = nullptr;
        const uint32_t since = t.component >= 0 && t.component < (int)m.components.size()
                                   ? satSinceCode(m.components[t.component].sinceDays) : 0u;
        for (LobeAcc &a : acc)
            if (a.group == t.group && a.since == since && a.material == t.material && glm::dot(a.dir(), t.n) > 0.99996)
            {
                hit = &a;
                break;
            }
        LobeAcc one;
        const double hazeF = (double)mat.hazeFraction;
        const double specA = t.area * (1.0 - hazeF), hazeA = t.area * hazeF;
        one.sumAN = t.n * t.area;
        one.sumA = t.area;
        one.sumAlb = mat.diffuseAlbedo * t.area;
        one.sumT = mat.transmission * t.area;
        one.sumMinW = std::max(1e-6, (double)mat.diffuseAlbedo) * t.area;
        one.sumMinK = mat.minnaertK * one.sumMinW;
        one.sumF0 = mat.specularF0 * specA;
        one.sumA2 = ((double)mat.roughness * mat.roughness + t.spread2) * specA;
        one.sumBeck = mat.beckmann ? t.area : 0.0;
        one.sumSpecA = specA;
        one.sumHazeA = hazeA;
        one.sumHazeF0 = mat.specularF0 * hazeA;
        one.sumHazeA2 = ((double)mat.hazeRoughness * mat.hazeRoughness + t.spread2) * hazeA;
        one.sumHazeBeck = mat.beckmann ? hazeA : 0.0;
        one.group = t.group;
        one.since = since;
        one.material = t.material;
        one.tris.push_back((int)ti);
        if (hit)
            hit->absorb(one);
        else
            acc.push_back(one);
    }
    stats.exactLobes = (int)acc.size();

    // 2) Budget merge: repeatedly fuse the best-scoring pair, with a cached best partner per lobe. A hazy lobe is
    // emitted as two (core + haze), so it counts twice against the budget.
    const int n = (int)acc.size();
    int hazy = 0;
    for (const LobeAcc &a : acc)
        hazy += a.sumHazeA > 0.0 ? 1 : 0;
    std::vector<int> best(n, -1);
    std::vector<double> bestScore(n, -1e18);
    auto refresh = [&](int i) {
        best[i] = -1;
        bestScore[i] = -1e18;
        for (int j = 0; j < n; ++j)
            if (j != i && acc[j].alive)
            {
                double sc = mergeScore(acc[i], acc[j]);
                if (sc > bestScore[i])
                {
                    bestScore[i] = sc;
                    best[i] = j;
                }
            }
    };
    int alive = n;
    if (alive + hazy > budget)
        for (int i = 0; i < n; ++i)
            refresh(i);
    while (alive + hazy > budget)
    {
        int bi = -1;
        for (int i = 0; i < n; ++i)
            if (acc[i].alive && best[i] >= 0 && (bi < 0 || bestScore[i] > bestScore[bi]))
                bi = i;
        if (bi < 0 || bestScore[bi] < -1e8)
            break; // only cross-group (or cross-date) pairs left — cannot merge further
        int bj = best[bi];
        if (acc[bi].sumHazeA > 0.0 && acc[bj].sumHazeA > 0.0)
            --hazy; // two hazy lobes become one (one hazy + one clear stays one)
        acc[bi].absorb(acc[bj]);
        acc[bj].alive = false;
        --alive;
        for (int i = 0; i < n; ++i)
            if (acc[i].alive && (i == bi || best[i] == bi || best[i] == bj))
                refresh(i);
    }

    // 3) Emit, in root triad coordinates.
    std::vector<GpuSatLobe> lobes;
    if (lobeTris)
        lobeTris->clear();
    for (const LobeAcc &a : acc)
    {
        if (!a.alive || a.sumA <= 0.0)
            continue;
        double rbar = glm::length(a.sumAN) / a.sumA; // mean resultant length: 1 = flat, → 0 = spread
        GpuSatLobe L{};
        L.normalT = attTriadCoords(m.groups, a.group, glm::vec3(a.dir()));
        L.group = (uint32_t)a.group;
        L.diffArea = (float)(a.sumA * rbar);
        L.albedoD = (float)(a.sumAlb / a.sumA);
        const double spreadA2 = std::max(0.0, 2.0 * (1.0 - rbar));
        if (a.sumSpecA > 0.0)
        {
            L.area = (float)a.sumSpecA;
            L.f0 = (float)(a.sumF0 / a.sumSpecA);
            L.alpha2Mat = (float)(a.sumA2 / a.sumSpecA + spreadA2);
        }
        else // all haze (f = 1): the core lobe keeps only the diffuse / transmitted light
        {
            L.area = 0.0f;
            L.f0 = 0.0f;
            L.alpha2Mat = 1.0f;
        }
        L.sampleFirst = 0;
        L.sampleCount = 0;
        L.occluderMask = 0;
        const uint32_t minCode = satMinnaertCode(a.sumMinW > 0.0 ? a.sumMinK / a.sumMinW : 1.0);
        L.distribution = (2.0 * a.sumBeck > a.sumA ? 1u : 0u) | (minCode << 1) | (a.since << 8);
        L.transmission = (float)(a.sumT / a.sumA);
        {
            // Stowed parts (2026-10-19): the area lost when fully stowed, and the window of the largest of them.
            double lost = 0.0, bestA = 0.0;
            const SatComponent *dom = nullptr;
            std::map<int, double> byComp;
            for (int ti : a.tris)
                byComp[tris[ti].component] += tris[ti].area;
            for (const auto &kv : byComp)
            {
                const SatComponent &c = m.components[kv.first];
                if (c.stowScale >= 1.0f)
                    continue;
                // A radial stow (a sail) shrinks both in-plane extents: its area goes as s^2.
                lost += kv.second * (1.0 - (c.stowRadial ? (double)c.stowScale * c.stowScale : (double)c.stowScale));
                if (kv.second > bestA)
                {
                    bestA = kv.second;
                    dom = &c;
                }
            }
            if (dom && lost > 0.0)
            {
                const uint32_t k = (uint32_t)std::lround(std::clamp(lost / a.sumA, 0.0, 1.0) * 65535.0);
                const uint32_t p0 = (uint32_t)std::lround(dom->stowP0 * 255.0f);
                const uint32_t p1 = (uint32_t)std::lround(dom->stowP1 * 255.0f);
                L.stowPack = std::max(k, 1u) | (p0 << 16) | (p1 << 24);
            }
        }
        lobes.push_back(L);
        if (lobeTris)
            lobeTris->push_back(a.tris);
        if (a.sumHazeA > 0.0)
        {
            // The haze lobe: the same surface (normal, group, date, stowing, occlusion samples), its specular share
            // only. Splitting the specular AREA (not F0) keeps Schlick exact: F·(1 − f)·D_core + F·f·D_haze.
            GpuSatLobe H = L;
            H.area = (float)a.sumHazeA;
            H.diffArea = 0.0f;
            H.albedoD = 0.0f;
            H.transmission = 0.0f;
            H.f0 = (float)(a.sumHazeF0 / a.sumHazeA);
            H.alpha2Mat = (float)(a.sumHazeA2 / a.sumHazeA + spreadA2);
            H.distribution = (2.0 * a.sumHazeBeck > a.sumHazeA ? 1u : 0u) | (a.since << 8);
            lobes.push_back(H);
            if (lobeTris)
                lobeTris->push_back(a.tris);
        }
    }
    stats.lobes = (int)lobes.size();
    return lobes;
}

double evalSatLobes(const std::vector<GpuSatLobe> &lobes, const std::vector<AttitudeGroup> &groups,
                    glm::dvec3 s, glm::dvec3 o)
{
    // s, o in the REST body frame. Lobe normals are root-triad coordinates: n_body = B_root · nT.
    double sum = 0.0;
    for (const GpuSatLobe &L : lobes)
    {
        glm::dvec3 n = bodyTriad(groups[attRootOf(groups, (int)L.group)]) * glm::dvec3(L.normalT);
        sum += lobeIntensity(glm::normalize(n), L.area, L.diffArea, L.albedoD, L.f0, L.alpha2Mat, s, o,
                              satLobeBeckmann(L), L.transmission, true, satLobeMinnaert(L));
    }
    return sum;
}

glm::dvec3 satLobeNormalPosed(const std::vector<GpuSatLobe> &lobes, const std::vector<AttitudeGroup> &groups,
                              const std::vector<GroupPose> &poses, int li)
{
    const GpuSatLobe &L = lobes[li];
    const glm::dvec3 nBody = bodyTriad(groups[attRootOf(groups, (int)L.group)]) * glm::dvec3(L.normalT);
    return glm::normalize(poses[L.group].R * nBody);
}

static double stowSmooth(double p0, double p1, double P)
{
    const double x = std::clamp((P - p0) / std::max(p1 - p0, 1e-6), 0.0, 1.0);
    return x * x * (3.0 - 2.0 * x);
}

double satDateToDays(const std::string &s)
{
    int y = 0, mo = 0, d = 0;
    if (std::sscanf(s.c_str(), "%d-%d-%d", &y, &mo, &d) != 3 || mo < 1 || mo > 12 || d < 1 || d > 31)
        return std::nan("");
    // Days from the civil date (Howard Hinnant's days_from_civil), relative to 2000-01-01 12:00.
    y -= mo <= 2;
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);
    const unsigned doy = (153u * (unsigned)(mo + (mo > 2 ? -3 : 9)) + 2u) / 5u + (unsigned)d - 1u;
    const unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    const long days1970 = (long)era * 146097L + (long)doe - 719468L;
    return (double)(days1970 - 10957L) - 0.5;
}

double satLobeStowFactor(uint32_t stowPack, double P)
{
    if (stowPack == 0u || P >= 1.0)
        return 1.0;
    const double k = (double)(stowPack & 0xFFFFu) / 65535.0;
    const double p0 = (double)((stowPack >> 16) & 0xFFu) / 255.0, p1 = (double)(stowPack >> 24) / 255.0;
    return 1.0 - k * (1.0 - stowSmooth(p0, p1, P));
}

double satComponentFoldAngle(const SatComponent &c, double P)
{
    if (c.foldAngle == 0.0f || P >= 1.0)
        return 0.0;
    return (double)c.foldAngle * (1.0 - stowSmooth(c.foldP0, c.foldP1, P));
}

double satComponentStowScale(const SatComponent &c, double P)
{
    if (c.stowScale >= 1.0f || P >= 1.0)
        return 1.0;
    return c.stowScale + (1.0 - c.stowScale) * stowSmooth(c.stowP0, c.stowP1, P);
}

double evalSatLobesPosed(const std::vector<GpuSatLobe> &lobes, const std::vector<AttitudeGroup> &groups,
                         const std::vector<GroupPose> &poses, glm::dvec3 s, glm::dvec3 o,
                         int *dominant, const SatOcclusion *occ, bool occludeSource, double unfold, double buildDays)
{
    double sum = 0.0, best = 0.0;
    int bestIdx = -1;
    for (size_t li = 0; li < lobes.size(); ++li)
    {
        const GpuSatLobe &L = lobes[li];
        glm::dvec3 nBody = bodyTriad(groups[attRootOf(groups, (int)L.group)]) * glm::dvec3(L.normalT);
        glm::dvec3 n = glm::normalize(poses[L.group].R * nBody);
        const double pres = satLobePresence(L, unfold, buildDays);
        if (pres <= 0.0)
            continue;
        double I = lobeIntensity(n, L.area, L.diffArea, L.albedoD, L.f0, L.alpha2Mat, s, o,
                              satLobeBeckmann(L), L.transmission, true, satLobeMinnaert(L));
        if (I > 0.0 && occ && li < occ->lobes.size())
            I *= satLobeVisibility(*occ, (int)li, (int)L.group, poses, s, occludeSource, o);
        I *= pres;
        sum += I;
        if (I > best)
        {
            best = I;
            bestIdx = (int)li;
        }
    }
    if (dominant)
        *dominant = bestIdx;
    return sum;
}

double satLobeEarthIntensity(glm::dvec3 n, double area, double diffArea, double albedo, double f0, double a2,
                             bool beckmann, const SatEarthLight &earth, glm::dvec3 o, double transmission,
                             double minnaertK)
{
    const double no = glm::dot(n, o);
    if (no <= 0.0 || earth.E <= 0.0)
        return 0.0;
    // Diffuse (and transmitted, from the far side) under the whole cap; the specular glint of the
    // tilted source with the Earth's size folded into α — lobeIntensity() with no diffuse part.
    double I;
    if (minnaertK >= 0.9999)
        I = (albedo * earth.diffuse(n) + transmission * earth.diffuse(-n)) / kPi * diffArea * no;
    else
    {
        // Minnaert under a broad source: the face's irradiance En as one source at the effective cos i = En / E,
        // En·(k+1)/(2π)·(ci·no)^(k−1)·no (Lambert at k = 1). sat_orbit.comp lobeEarthIntensity mirrors it.
        const double En = earth.diffuse(n);
        const double ci = std::clamp(En / earth.E, 1e-4, 1.0);
        const double dif = En > 0.0 ? En * (minnaertK + 1.0) / (2.0 * kPi) * std::pow(ci * no, minnaertK - 1.0) : 0.0;
        I = (albedo * dif + transmission * earth.diffuse(-n) / kPi) * diffArea * no;
    }
    if (glm::dot(n, earth.dir) > 0.0)
        I += earth.E * lobeIntensity(n, area, diffArea, 0.0, f0, a2 + earth.a2, earth.dir, o, beckmann, 0.0);
    return I;
}

double evalSatLobesEarthPosed(const std::vector<GpuSatLobe> &lobes, const std::vector<AttitudeGroup> &groups,
                              const std::vector<GroupPose> &poses, const SatEarthLight &earth, glm::dvec3 o,
                              const SatOcclusion *occ, double unfold, double buildDays)
{
    double sum = 0.0;
    for (size_t li = 0; li < lobes.size(); ++li)
    {
        const GpuSatLobe &L = lobes[li];
        glm::dvec3 nBody = bodyTriad(groups[attRootOf(groups, (int)L.group)]) * glm::dvec3(L.normalT);
        glm::dvec3 n = glm::normalize(poses[L.group].R * nBody);
        const double pres = satLobePresence(L, unfold, buildDays);
        if (pres <= 0.0)
            continue;
        double I = satLobeEarthIntensity(n, L.area, L.diffArea, L.albedoD, L.f0, L.alpha2Mat, satLobeBeckmann(L),
                                         earth, o, L.transmission, satLobeMinnaert(L));
        if (I > 0.0 && occ && li < occ->lobes.size())
            I *= satLobeVisibility(*occ, (int)li, (int)L.group, poses, earth.dir, false, o);
        sum += I * pres;
    }
    return sum;
}

double satLobeIntensity(glm::dvec3 n, double area, double diffArea, double albedo, double f0, double a2, bool beckmann,
                        glm::dvec3 s, glm::dvec3 o, double transmission, double minnaertK)
{
    return lobeIntensity(n, area, diffArea, albedo, f0, a2, s, o, beckmann, transmission, false, minnaertK);
}

double satLobeIntensitySun(glm::dvec3 n, double area, double diffArea, double albedo, double f0, double a2Mat,
                           bool beckmann, glm::dvec3 s, glm::dvec3 o, double transmission, double minnaertK)
{
    return lobeIntensity(n, area, diffArea, albedo, f0, a2Mat, s, o, beckmann, transmission, true, minnaertK);
}

double satMaterialIntensitySun(const SatMaterial &mat, glm::dvec3 n, double area, double spread2, glm::dvec3 s,
                               glm::dvec3 o)
{
    const double f = mat.hazeFraction;
    const double a2 = (double)mat.roughness * mat.roughness + spread2;
    double I = lobeIntensity(n, area * (1.0 - f), area, mat.diffuseAlbedo, mat.specularF0, a2, s, o, mat.beckmann,
                             mat.transmission, true, mat.minnaertK);
    if (f > 0.0)
        I += lobeIntensity(n, area * f, 0.0, 0.0, mat.specularF0,
                           (double)mat.hazeRoughness * mat.hazeRoughness + spread2, s, o, mat.beckmann, 0.0, true);
    return I;
}

double satMaterialEarthIntensity(const SatMaterial &mat, glm::dvec3 n, double area, double spread2,
                                 const SatEarthLight &earth, glm::dvec3 o)
{
    const double f = mat.hazeFraction;
    const double a2 = (double)mat.roughness * mat.roughness + spread2;
    double I = satLobeEarthIntensity(n, area * (1.0 - f), area, mat.diffuseAlbedo, mat.specularF0, a2, mat.beckmann,
                                     earth, o, mat.transmission, mat.minnaertK);
    if (f > 0.0)
        I += satLobeEarthIntensity(n, area * f, 0.0, 0.0, mat.specularF0,
                                   (double)mat.hazeRoughness * mat.hazeRoughness + spread2, mat.beckmann, earth, o, 0.0);
    return I;
}

// ── Phase 3b: occlusion between parts ─────────────────────────────────────────────────────────
namespace
{
// Corner / bounding points of an occluder in the rest frame (for the bake-time candidate test).
std::vector<glm::dvec3> occluderPoints(const SatOccluder &o)
{
    std::vector<glm::dvec3> pts;
    const double hz = o.kind == PrimitiveKind::Plane ? 0.0 : o.half.z;
    double hx = o.half.x, hy = o.half.y;
    if (o.kind == PrimitiveKind::Profile) // a frustum: (r0, r1, hz) — its bounding box takes the larger radius
        hx = hy = std::max(o.half.x, o.half.y);
    for (int sx = -1; sx <= 1; sx += 2)
        for (int sy = -1; sy <= 1; sy += 2)
            for (int sz = -1; sz <= 1; sz += 2)
                pts.push_back(o.center + o.axes * glm::dvec3(sx * hx, sy * hy, sz * hz));
    return pts;
}

// True if the ray org + t·dir (t > tMin) hits the occluder. Both in the occluder's LOCAL frame.
bool rayHitsOccluder(const SatOccluder &o, glm::dvec3 org, glm::dvec3 dir)
{
    constexpr double tMin = 1e-6;
    switch (o.kind)
    {
    case PrimitiveKind::Plane:
    {
        if (std::abs(dir.z) < 1e-12)
            return false;
        double t = -org.z / dir.z;
        if (t <= tMin)
            return false;
        glm::dvec3 p = org + t * dir;
        return std::abs(p.x) <= o.half.x && std::abs(p.y) <= o.half.y;
    }
    case PrimitiveKind::Box:
    {
        double tNear = -1e300, tFar = 1e300;
        for (int a = 0; a < 3; ++a)
        {
            if (std::abs(dir[a]) < 1e-15)
            {
                if (std::abs(org[a]) > o.half[a])
                    return false;
                continue;
            }
            double t0 = (-o.half[a] - org[a]) / dir[a], t1 = (o.half[a] - org[a]) / dir[a];
            if (t0 > t1)
                std::swap(t0, t1);
            tNear = std::max(tNear, t0);
            tFar = std::min(tFar, t1);
            if (tNear > tFar)
                return false;
        }
        return tFar > tMin;
    }
    case PrimitiveKind::Cylinder:
    case PrimitiveKind::Cone: // bounded by the cylinder of its larger radius (conservative)
    {
        const double r = o.half.x, hh = o.half.z;
        // Side: |xy(org + t dir)| = r with |z| <= hh.
        double a = dir.x * dir.x + dir.y * dir.y;
        double b = 2.0 * (org.x * dir.x + org.y * dir.y);
        double c = org.x * org.x + org.y * org.y - r * r;
        if (a > 1e-15)
        {
            double disc = b * b - 4.0 * a * c;
            if (disc >= 0.0)
            {
                double sq = std::sqrt(disc);
                for (double t : {(-b - sq) / (2.0 * a), (-b + sq) / (2.0 * a)})
                    if (t > tMin && std::abs(org.z + t * dir.z) <= hh)
                        return true;
            }
        }
        // Caps.
        if (std::abs(dir.z) > 1e-15)
            for (double zc : {-hh, hh})
            {
                double t = (zc - org.z) / dir.z;
                if (t > tMin)
                {
                    glm::dvec3 p = org + t * dir;
                    if (p.x * p.x + p.y * p.y <= r * r)
                        return true;
                }
            }
        return false;
    }
    case PrimitiveKind::Profile: // exact frustum: radius r0 at z = -hz, r1 at +hz
    {
        const double r0 = o.half.x, r1 = o.half.y, hh = o.half.z;
        const double rm = 0.5 * (r0 + r1), k = (r1 - r0) / (2.0 * std::max(hh, 1e-12));
        const double q = rm + k * org.z, kd = k * dir.z;
        const double a = dir.x * dir.x + dir.y * dir.y - kd * kd;
        const double b = 2.0 * (org.x * dir.x + org.y * dir.y - q * kd);
        const double c = org.x * org.x + org.y * org.y - q * q;
        auto sideOk = [&](double t) {
            const double z = org.z + t * dir.z;
            return t > tMin && std::abs(z) <= hh && rm + k * z >= 0.0;
        };
        if (std::abs(a) > 1e-15)
        {
            const double disc = b * b - 4.0 * a * c;
            if (disc >= 0.0)
            {
                const double sq = std::sqrt(disc);
                if (sideOk((-b - sq) / (2.0 * a)) || sideOk((-b + sq) / (2.0 * a)))
                    return true;
            }
        }
        else if (std::abs(b) > 1e-15 && sideOk(-c / b))
            return true;
        if (std::abs(dir.z) > 1e-15)
            for (int e = 0; e < 2; ++e)
            {
                const double zc = e ? hh : -hh, rc = e ? r1 : r0;
                const double t = (zc - org.z) / dir.z;
                if (t > tMin)
                {
                    const glm::dvec3 p = org + t * dir;
                    if (p.x * p.x + p.y * p.y <= rc * rc)
                        return true;
                }
            }
        return false;
    }
    case PrimitiveKind::Fin: // never an occluder kind (its occluder is a Box)
    case PrimitiveKind::Polygon: // never an occluder kind (a non-blocking Plane)
        return false;
    case PrimitiveKind::Sphere:
    {
        const double r = o.half.x;
        double b = glm::dot(org, dir), c = glm::dot(org, org) - r * r;
        double disc = b * b - c;
        if (disc < 0.0)
            return false;
        double sq = std::sqrt(disc);
        return (-b - sq) > tMin || (-b + sq) > tMin;
    }
    }
    return false;
}
} // namespace

std::vector<glm::dvec3> satSubTriangleCentroids(int m)
{
    std::vector<glm::dvec3> out;
    m = std::max(1, m);
    for (int i = 0; i < m; ++i)
        for (int j = 0; j < m - i; ++j)
        {
            // The "up" sub-triangle with corner (i, j), and the "down" one beside it when it exists.
            double a = (i + 1.0 / 3.0) / m, b = (j + 1.0 / 3.0) / m;
            out.push_back({a, b, 1.0 - a - b});
            if (i + j < m - 1)
            {
                a = (i + 2.0 / 3.0) / m;
                b = (j + 2.0 / 3.0) / m;
                out.push_back({a, b, 1.0 - a - b});
            }
        }
    return out;
}

SatOcclusion buildSatOcclusion(const SatModel &m, const std::vector<SatTri> &tris,
                               const std::vector<GpuSatLobe> &lobes, const std::vector<std::vector<int>> &lobeTris,
                               int samplesPerLobe)
{
    samplesPerLobe = std::clamp(samplesPerLobe, 1, kMaxLobeSamples);
    SatOcclusion occ;
    occ.groups = m.groups;
    for (const SatComponent &c : m.components)
        occ.compPivot.push_back(glm::dvec3(c.pivot));
    // Occluders: one per component, in the rest frame (same transform the tessellator uses).
    std::vector<glm::dvec3> origin(m.groups.size(), glm::dvec3(0.0));
    for (size_t gi = 0; gi < m.groups.size(); ++gi)
        if (m.groups[gi].parent >= 0)
            origin[gi] = origin[m.groups[gi].parent] + glm::dvec3(m.groups[gi].hingePos);
    for (size_t ci = 0; ci < m.components.size(); ++ci)
    {
        const SatComponent &c = m.components[ci];
        if (c.renderOnly)
            break; // render-only detail sits after every photometric component (loadSatModel)
        if ((int)occ.occluders.size() >= kMaxOccluders)
        {
            ++occ.droppedOccluders;
            continue;
        }
        SatOccluder o;
        o.kind = c.prim;
        o.blocks = satComponentOccludes(m, (int)ci);
        o.group = c.group;
        o.pivot = glm::dvec3(c.pivot);
        o.center = origin[c.group] + glm::dvec3(c.position);
        o.axes = glm::dmat3(glm::mat3_cast(c.rotation));
        switch (c.prim)
        {
        case PrimitiveKind::Plane: o.half = {0.5 * c.size.x, 0.5 * c.size.y, 0.0}; break;
        case PrimitiveKind::Box: o.half = 0.5 * glm::dvec3(c.size); break;
        case PrimitiveKind::Cylinder: o.half = {c.radius, c.radius, 0.5 * c.height}; break;
        case PrimitiveKind::Cone:
        {
            double r = std::max(c.radius, c.radiusTop);
            o.half = {r, r, 0.5 * c.height};
            break;
        }
        case PrimitiveKind::Sphere: o.half = glm::dvec3(c.radius); break;
        case PrimitiveKind::Profile: // the exact frustum through its end radii (kOccluderFrustum)
            o.half = {c.radius, c.radiusTop, 0.5 * c.height};
            break;
        case PrimitiveKind::Fin: // its bounding box
        {
            glm::dvec3 p[12];
            satFinCorners(c.fin, p);
            glm::dvec3 lo(1e30), hi(-1e30);
            for (const glm::dvec3 &q : p)
            {
                lo = glm::min(lo, q);
                hi = glm::max(hi, q);
            }
            o.kind = PrimitiveKind::Box;
            o.half = 0.5 * (hi - lo);
            o.center += o.axes * (0.5 * (hi + lo));
            break;
        }
        case PrimitiveKind::Polygon: // a membrane: a NON-blocking plane over its bounding box (keeps occluder i = comp i)
        {
            glm::dvec2 lo(1e30), hi(-1e30);
            for (const glm::vec2 &v : c.polygon)
            {
                lo = glm::min(lo, glm::dvec2(v));
                hi = glm::max(hi, glm::dvec2(v));
            }
            o.kind = PrimitiveKind::Plane;
            o.blocks = false;
            o.half = {0.5 * (hi.x - lo.x), 0.5 * (hi.y - lo.y), 0.0};
            o.center += o.axes * glm::dvec3(0.5 * (hi.x + lo.x), 0.5 * (hi.y + lo.y), 0.0);
            break;
        }
        }
        occ.occluders.push_back(o);
    }

    // Per lobe: candidate points (16 evenly spread sub-triangle centroids per source triangle, equal
    // area shares — enough for 16 representatives per component even on one that is a single
    // rectangle; more on a triangle over 32 m², ~one per 2 m², so the representatives of a large
    // array blanket are not picked from a coarse grid), clustered into area-weighted representatives by a few rounds of weighted k-means
    // (seeded by farthest-point selection — deterministic). Each representative is an actual
    // candidate, so it lies on the lobe's surface and keeps that triangle's normal.
    std::vector<std::vector<glm::dvec3>> barySets(13);
    auto baryFor = [&](double area) -> const std::vector<glm::dvec3> & {
        const int k = std::clamp((int)std::ceil(std::sqrt(area / 2.0)), 4, 12);
        if (barySets[k].empty())
            barySets[k] = satSubTriangleCentroids(k);
        return barySets[k];
    };
    occ.lobes.resize(lobes.size());
    for (size_t li = 0; li < lobes.size() && li < lobeTris.size(); ++li)
    {
        struct Cand
        {
            glm::dvec3 p, n;
            double w;
            int comp;
        };
        std::vector<Cand> cand;
        double wTot = 0.0;
        for (int ti : lobeTris[li])
        {
            const SatTri &t = tris[ti];
            const std::vector<glm::dvec3> &bary = baryFor(t.area);
            for (const glm::dvec3 &w : bary)
                cand.push_back({w.x * t.p[0] + w.y * t.p[1] + w.z * t.p[2], t.n, t.area / bary.size(), t.component});
            wTot += t.area;
        }
        SatLobeSamples &S = occ.lobes[li];
        if (cand.empty() || wTot <= 0.0)
            continue;
        // Weighted k-means over a subset of the candidates, appending k representatives to S.
        auto cluster = [&](const std::vector<int> &idx, int k) {
            k = std::min<int>(k, (int)idx.size());
            if (k <= 0)
                return;
            double wSub = 0.0;
            glm::dvec3 cen(0.0);
            for (int i : idx)
            {
                cen += cand[i].w * cand[i].p;
                wSub += cand[i].w;
            }
            cen /= wSub;
            // Seeds: the candidate nearest the weighted centroid, then farthest-point.
            std::vector<glm::dvec3> centers;
            size_t first = 0;
            for (size_t i = 1; i < idx.size(); ++i)
                if (glm::length(cand[idx[i]].p - cen) < glm::length(cand[idx[first]].p - cen))
                    first = i;
            centers.push_back(cand[idx[first]].p);
            while ((int)centers.size() < k)
            {
                size_t far = 0;
                double farD = -1.0;
                for (size_t i = 0; i < idx.size(); ++i)
                {
                    double d = 1e300;
                    for (const glm::dvec3 &c : centers)
                        d = std::min(d, glm::length(cand[idx[i]].p - c));
                    if (d > farD)
                    {
                        farD = d;
                        far = i;
                    }
                }
                centers.push_back(cand[idx[far]].p);
            }
            std::vector<int> assign(idx.size(), 0);
            for (int iter = 0; iter < 8; ++iter)
            {
                for (size_t i = 0; i < idx.size(); ++i)
                {
                    int bestC = 0;
                    for (int c = 1; c < k; ++c)
                        if (glm::length(cand[idx[i]].p - centers[c]) < glm::length(cand[idx[i]].p - centers[bestC]))
                            bestC = c;
                    assign[i] = bestC;
                }
                for (int c = 0; c < k; ++c)
                {
                    glm::dvec3 sum(0.0);
                    double ws = 0.0;
                    for (size_t i = 0; i < idx.size(); ++i)
                        if (assign[i] == c)
                        {
                            sum += cand[idx[i]].w * cand[idx[i]].p;
                            ws += cand[idx[i]].w;
                        }
                    if (ws > 0.0)
                        centers[c] = sum / ws;
                }
            }
            for (int c = 0; c < k && S.count < kMaxLobeSamples; ++c)
            {
                double ws = 0.0;
                size_t rep = idx.size();
                for (size_t i = 0; i < idx.size(); ++i)
                    if (assign[i] == c)
                    {
                        ws += cand[idx[i]].w;
                        if (rep == idx.size() ||
                            glm::length(cand[idx[i]].p - centers[c]) < glm::length(cand[idx[rep]].p - centers[c]))
                            rep = i;
                    }
                if (ws <= 0.0 || rep == idx.size())
                    continue;
                const Cand &r = cand[idx[rep]];
                S.p[S.count] = r.p;
                S.n[S.count] = r.n;
                S.w[S.count] = ws / wTot;
                S.comp[S.count] = r.comp;
                ++S.count;
            }
        };
        // A lobe that merges several components (the ISS's 16 array blankets share one normal and
        // material) gets `samplesPerLobe` per component, up to kMaxLobeSamples, shared out by area and
        // clustered within each component: one pooled k-means left ~1 sample per blanket, so a shadow
        // across part of a blanket (an iROSA's, the truss's) was all or nothing. A single-component
        // lobe takes exactly the path it always did.
        std::vector<int> compOrder;
        std::vector<std::vector<int>> compIdx;
        std::vector<double> compW;
        for (int i = 0; i < (int)cand.size(); ++i)
        {
            size_t ci = 0;
            while (ci < compOrder.size() && compOrder[ci] != cand[i].comp)
                ++ci;
            if (ci == compOrder.size())
            {
                compOrder.push_back(cand[i].comp);
                compIdx.emplace_back();
                compW.push_back(0.0);
            }
            compIdx[ci].push_back(i);
            compW[ci] += cand[i].w;
        }
        const int nComp = (int)compOrder.size();
        const int kTot = std::min(kMaxLobeSamples, samplesPerLobe * nComp);
        std::vector<int> all(cand.size());
        for (int i = 0; i < (int)cand.size(); ++i)
            all[i] = i;
        if (nComp == 1 || nComp > kTot)
            cluster(all, nComp == 1 ? samplesPerLobe : kTot);
        else
        {
            // Largest-remainder share of kTot by area, at least one sample per component.
            std::vector<int> kc(nComp, 1);
            int left = kTot - nComp;
            std::vector<double> want(nComp);
            for (int c = 0; c < nComp; ++c)
                want[c] = std::max(0.0, kTot * compW[c] / wTot - 1.0);
            for (int c = 0; c < nComp && left > 0; ++c)
            {
                const int add = std::min(left, (int)std::floor(want[c]));
                kc[c] += add;
                want[c] -= add;
                left -= add;
            }
            while (left > 0)
            {
                int best = 0;
                for (int c = 1; c < nComp; ++c)
                    if (want[c] > want[best])
                        best = c;
                ++kc[best];
                want[best] -= 1.0;
                --left;
            }
            for (int c = 0; c < nComp; ++c)
                cluster(compIdx[c], kc[c]);
        }

        // Candidate occluders: one in ANOTHER group may move in front at some joint angle, so it
        // always counts; one in the SAME group is rigidly placed and counts only if some part of it
        // lies in front of some sample's surface.
        // A translucent lobe (Phase 4f transmission) is lit from BEHIND as well, so a same-group
        // occluder on either side of it can shade it: the ISS's iROSAs sit in front of the legacy
        // blankets and shadow the light those blankets pass to their backs. Front-only masks made
        // that the model's largest occlusion error (self-test p95 0.26 mag; 0.10 with opaque arrays).
        const int lobeGroup = (int)lobes[li].group;
        const bool bothSides = lobes[li].transmission > 0.0f;
        for (size_t oi = 0; oi < occ.occluders.size(); ++oi)
        {
            const SatOccluder &o = occ.occluders[oi];
            if (!o.blocks)
                continue; // an open lattice: light passes (its facets' coverage already counts it)
            bool candidate = o.group != lobeGroup;
            if (!candidate)
                for (const glm::dvec3 &q : occluderPoints(o))
                    for (int s = 0; s < S.count && !candidate; ++s)
                    {
                        const double h = glm::dot(q - S.p[s], S.n[s]);
                        if (h > 1e-6 || (bothSides && h < -1e-6))
                            candidate = true;
                    }
            if (candidate)
                S.occluderMask |= uint64_t(1) << oi;
        }
    }
    return occ;
}

double satLobeVisibility(const SatOcclusion &occ, int li, int lobeGroup, const std::vector<GroupPose> &poses,
                         glm::dvec3 src, bool testSource, glm::dvec3 obs)
{
    if ((size_t)li >= occ.lobes.size()) // (a phone keeps no sample points: nothing is hidden)
        return 1.0;
    const SatLobeSamples &S = occ.lobes[li];
    if (S.count == 0 || S.occluderMask == 0)
        return 1.0;
    const GroupPose &P = poses[lobeGroup];
    double vis = 0.0;
    for (int s = 0; s < S.count; ++s)
    {
        // World position of the sample, nudged off its own surface.
        const glm::dvec3 nw = P.R * S.n[s];
        const int sc = S.comp[s];
        const glm::dvec3 pw = P.R * S.p[s] + P.t + 1e-4 * nw +
                              (sc >= 0 && sc < (int)occ.compPivot.size()
                                   ? satPivotOffset(occ.groups, poses, lobeGroup, occ.compPivot[sc])
                                   : glm::dvec3(0.0));
        bool blocked = false;
        for (size_t oi = 0; oi < occ.occluders.size() && !blocked; ++oi)
        {
            if (!(S.occluderMask & (uint64_t(1) << oi)) || (int)oi == S.comp[s])
                continue;
            const SatOccluder &o = occ.occluders[oi];
            const GroupPose &Q = poses[o.group];
            const glm::dvec3 Qt = Q.t + satPivotOffset(occ.groups, poses, o.group, o.pivot);
            // World → occluder group rest frame → occluder local frame.
            const glm::dmat3 toLocal = glm::transpose(o.axes) * glm::transpose(Q.R);
            const glm::dvec3 org = glm::transpose(o.axes) * (glm::transpose(Q.R) * (pw - Qt) - o.center);
            if (rayHitsOccluder(o, org, toLocal * obs) || (testSource && rayHitsOccluder(o, org, toLocal * src)))
                blocked = true;
        }
        if (!blocked)
            vis += S.w[s];
    }
    return vis;
}

SatOcclusionPosed satPoseOcclusion(const SatOcclusion &occ, const std::vector<GpuSatLobe> &lobes,
                                   const std::vector<GroupPose> &poses, glm::dvec3 src)
{
    SatOcclusionPosed p;
    p.occluders.resize(occ.occluders.size());
    for (size_t oi = 0; oi < occ.occluders.size(); ++oi)
    {
        // As satLobeVisibility: world -> occluder group rest frame -> occluder local frame.
        const SatOccluder &o = occ.occluders[oi];
        const GroupPose &Q = poses[o.group];
        SatOcclusionPosed::Occluder &po = p.occluders[oi];
        po.toLocal = glm::transpose(o.axes) * glm::transpose(Q.R);
        po.origin = Q.t + satPivotOffset(occ.groups, poses, o.group, o.pivot);
        po.centerLocal = glm::transpose(o.axes) * o.center;
        po.index = (int)oi;
    }
    const size_t n = std::min(lobes.size(), occ.lobes.size());
    p.first.assign(lobes.size(), 0);
    p.count.assign(lobes.size(), 0);
    p.mask.assign(lobes.size(), 0ull);
    for (size_t li = 0; li < n; ++li)
    {
        const SatLobeSamples &S = occ.lobes[li];
        p.first[li] = (int)p.samples.size();
        p.mask[li] = S.occluderMask;
        if (S.count == 0 || S.occluderMask == 0)
            continue;
        p.count[li] = S.count;
        const int lobeGroup = (int)lobes[li].group;
        const GroupPose &P = poses[lobeGroup];
        for (int s = 0; s < S.count; ++s)
        {
            SatOcclusionPosed::Sample smp;
            const glm::dvec3 nw = P.R * S.n[s];
            const int sc = S.comp[s];
            smp.pw = P.R * S.p[s] + P.t + 1e-4 * nw +
                     (sc >= 0 && sc < (int)occ.compPivot.size() ? satPivotOffset(occ.groups, poses, lobeGroup, occ.compPivot[sc])
                                                                : glm::dvec3(0.0));
            smp.w = S.w[s];
            smp.comp = sc;
            for (size_t oi = 0; oi < occ.occluders.size() && smp.srcClear; ++oi)
            {
                if (!(S.occluderMask & (uint64_t(1) << oi)) || (int)oi == sc)
                    continue;
                const SatOcclusionPosed::Occluder &po = p.occluders[oi];
                const glm::dvec3 org = po.toLocal * (smp.pw - po.origin) - po.centerLocal;
                if (rayHitsOccluder(occ.occluders[oi], org, po.toLocal * src))
                    smp.srcClear = false;
            }
            p.samples.push_back(smp);
        }
    }
    return p;
}

glm::dvec2 satLobeVisibilityPosed(const SatOcclusionPosed &p, const SatOcclusion &occ, int li, glm::dvec3 obs)
{
    if (li < 0 || li >= (int)p.count.size() || p.count[li] == 0)
        return glm::dvec2(1.0);
    const uint64_t mask = p.mask[li];
    double both = 0.0, obsOnly = 0.0;
    for (int k = 0; k < p.count[li]; ++k)
    {
        const SatOcclusionPosed::Sample &smp = p.samples[(size_t)(p.first[li] + k)];
        bool blocked = false;
        for (size_t oi = 0; oi < p.occluders.size() && !blocked; ++oi)
        {
            if (!(mask & (uint64_t(1) << oi)) || (int)oi == smp.comp)
                continue;
            const SatOcclusionPosed::Occluder &po = p.occluders[oi];
            const glm::dvec3 org = po.toLocal * (smp.pw - po.origin) - po.centerLocal;
            blocked = rayHitsOccluder(occ.occluders[oi], org, po.toLocal * obs);
        }
        if (!blocked)
        {
            obsOnly += smp.w;
            if (smp.srcClear)
                both += smp.w;
        }
    }
    return glm::dvec2(both, obsOnly);
}

int satRigidClusterRoot(const std::vector<AttitudeGroup> &groups, int g)
{
    int cur = g;
    for (int depth = 0; depth < kMaxAttitudeGroups && cur >= 0 && cur < (int)groups.size(); ++depth)
    {
        const AttitudeGroup &ag = groups[cur];
        if (ag.parent < 0 || (ag.jointMode != JointMode::None && ag.jointMode != JointMode::FixedAngle))
            break;
        cur = ag.parent;
    }
    return cur;
}

void satLobeBasis(glm::vec3 n, glm::vec3 &t, glm::vec3 &b)
{
    const float s = (n.z >= 0.0f) ? 1.0f : -1.0f;
    const float a = -1.0f / (s + n.z);
    const float c = n.x * n.y * a;
    t = glm::vec3(1.0f + s * n.x * n.x * a, s * c, -s * n.x);
    b = glm::vec3(c, s + n.y * n.y * a, -n.y);
}

glm::vec2 satHemiOctEncode(glm::vec3 v)
{
    v.z = std::max(v.z, 0.0f);
    const float l1 = std::abs(v.x) + std::abs(v.y) + v.z;
    const glm::vec2 p = glm::vec2(v.x, v.y) / std::max(l1, 1e-8f);
    return glm::vec2(p.x + p.y, p.x - p.y) * 0.5f + 0.5f;
}

glm::vec3 satHemiOctDecode(glm::vec2 uv)
{
    const glm::vec2 e = uv * 2.0f - 1.0f;
    const glm::vec2 p = glm::vec2(e.x + e.y, e.x - e.y) * 0.5f;
    const float z = std::max(0.0f, 1.0f - std::abs(p.x) - std::abs(p.y));
    return glm::normalize(glm::vec3(p.x, p.y, z));
}

glm::vec2 satFullOctEncode(glm::vec3 v)
{
    const float l1 = std::abs(v.x) + std::abs(v.y) + std::abs(v.z);
    glm::vec2 p = glm::vec2(v.x, v.y) / std::max(l1, 1e-8f);
    if (v.z < 0.0f)
        p = glm::vec2((1.0f - std::abs(p.y)) * (p.x >= 0.0f ? 1.0f : -1.0f),
                      (1.0f - std::abs(p.x)) * (p.y >= 0.0f ? 1.0f : -1.0f));
    return p * 0.5f + 0.5f;
}

glm::vec3 satFullOctDecode(glm::vec2 uv)
{
    const glm::vec2 e = uv * 2.0f - 1.0f;
    glm::vec3 v(e.x, e.y, 1.0f - std::abs(e.x) - std::abs(e.y));
    if (v.z < 0.0f)
    {
        const float ox = v.x, oy = v.y;
        v.x = (1.0f - std::abs(oy)) * (ox >= 0.0f ? 1.0f : -1.0f);
        v.y = (1.0f - std::abs(ox)) * (oy >= 0.0f ? 1.0f : -1.0f);
    }
    return glm::normalize(v);
}

GpuSatOcclusionPack packSatOcclusionGpu(const std::vector<AttitudeGroup> &groups, const SatOcclusion &occ,
                                        std::vector<GpuSatLobe> &lobes, bool bakeOctMasks)
{
    GpuSatOcclusionPack pack;
    // Rest → root triad coordinates of a group's tree: c = Bᵀ v (as attTriadCoords, for points too).
    auto toTriad = [&](int gi, glm::dvec3 v) {
        return glm::vec3(glm::transpose(bodyTriad(groups[attRootOf(groups, gi)])) * v);
    };
    std::vector<glm::dvec3> origin(groups.size(), glm::dvec3(0.0));
    for (size_t gi = 0; gi < groups.size() && gi < (size_t)kMaxAttitudeGroups; ++gi)
    {
        if (groups[gi].parent >= 0)
            origin[gi] = origin[groups[gi].parent] + glm::dvec3(groups[gi].hingePos);
        pack.originT[gi] = glm::vec4(toTriad((int)gi, origin[gi]), 0.0f);
    }
    for (const SatOccluder &o : occ.occluders)
    {
        GpuSatOccluder g{};
        g.centerT = toTriad(o.group, o.center);
        g.kind = (uint32_t)o.kind;
        g.half = glm::vec3(o.half);
        g.group = (uint32_t)o.group;
        g.axisXT = toTriad(o.group, o.axes[0]);
        g.axisYT = toTriad(o.group, o.axes[1]);
        g.axisZT = toTriad(o.group, o.axes[2]);
        const glm::vec3 pv = toTriad(o.group, o.pivot); // a vector: toTriad is linear
        g.pivotXT = pv.x;
        g.pivotYT = pv.y;
        g.pivotZT = pv.z;
        pack.occluders.push_back(g);
    }

    // Reference pose for Tier 3 rigid-cluster octahedral bitmask baking (Fixed/None child joints
    // sit at their exact fixed relative transforms, invariant to root orientation and articulating joints).
    std::vector<GroupPose> poses0;
    std::vector<int> clusterRoot(groups.size(), 0);
    if (bakeOctMasks && !groups.empty() && !occ.occluders.empty())
    {
        AttGeometry geo0;
        geo0.nadir = {0.0, 0.0, -1.0};
        geo0.velocity = {1.0, 0.0, 0.0};
        geo0.sun = {0.0, 1.0, 0.0};
        geo0.siteIdeal = {0.0, 0.0, -1.0};
        poses0 = evalGroupPoses(groups, geo0, false);
        for (size_t gi = 0; gi < groups.size(); ++gi)
            clusterRoot[gi] = satRigidClusterRoot(groups, (int)gi);
    }

    // Precompute rigid-cluster occluder transforms at poses0.
    struct BakeOcc
    {
        glm::dmat3 toLocal{1.0};
        glm::dvec3 tQ{0.0};
        glm::dvec3 cLocal{0.0};
    };
    std::vector<BakeOcc> bakeOcc(occ.occluders.size());
    if (!poses0.empty())
    {
        for (size_t oi = 0; oi < occ.occluders.size(); ++oi)
        {
            const SatOccluder &o = occ.occluders[oi];
            const glm::dmat3 At = glm::transpose(o.axes);
            bakeOcc[oi].toLocal = At * glm::transpose(poses0[o.group].R);
            bakeOcc[oi].tQ = poses0[o.group].t + satPivotOffset(groups, poses0, o.group, o.pivot);
            bakeOcc[oi].cLocal = At * o.center;
        }
    }

    pack.lobeMeta.resize(lobes.size());
    for (size_t li = 0; li < lobes.size(); ++li)
    {
        GpuSatLobe &L = lobes[li];
        GpuSatLobeOccMeta &meta = pack.lobeMeta[li];
        L.sampleFirst = (uint32_t)pack.samples.size();
        L.sampleCount = 0;
        L.occluderMask = 0;
        L.occluderMaskHi = 0;
        meta.crossMaskLo = 0;
        meta.crossMaskHi = 0;
        meta.maskWordOffset = kOccMaskUnbaked;
        meta.maskPack = 0;
        if (li >= occ.lobes.size() || occ.lobes[li].count == 0 || occ.lobes[li].occluderMask == 0)
            continue;
        const SatLobeSamples &S = occ.lobes[li];

        // Tier 2: order samples progressively (farthest-point starting from the heaviest sample) so
        // the first 4 samples span the lobe evenly for brightness-based LOD / 2-stage early-out.
        std::vector<int> order;
        order.reserve((size_t)S.count);
        std::vector<uint8_t> used((size_t)S.count, 0u);
        int firstS = 0;
        for (int s = 1; s < S.count; ++s)
            if (S.w[s] > S.w[firstS])
                firstS = s;
        order.push_back(firstS);
        used[(size_t)firstS] = 1u;
        while ((int)order.size() < S.count)
        {
            int bestS = -1;
            double bestD2 = -1.0;
            for (int s = 0; s < S.count; ++s)
            {
                if (used[(size_t)s])
                    continue;
                double d2 = 1e300;
                for (int picked : order)
                {
                    const glm::dvec3 dp = S.p[s] - S.p[picked];
                    d2 = std::min(d2, glm::dot(dp, dp));
                }
                if (d2 > bestD2)
                {
                    bestD2 = d2;
                    bestS = s;
                }
            }
            if (bestS < 0)
                break;
            order.push_back(bestS);
            used[(size_t)bestS] = 1u;
        }

        for (int idx : order)
        {
            GpuSatLobeSample g{};
            // The nudge satLobeVisibility applies after posing; rigid, so it can be baked in.
            g.pT = toTriad((int)L.group, S.p[idx] + 1e-4 * S.n[idx]);
            g.weight = (float)S.w[idx];
            g.comp = (uint32_t)S.comp[idx];
            pack.samples.push_back(g);
        }
        L.sampleCount = (uint32_t)S.count;
        L.occluderMask = (uint32_t)(S.occluderMask & 0xFFFFFFFFu);
        L.occluderMaskHi = (uint32_t)(S.occluderMask >> 32);

        // Tier 3: split mask into rigid-cluster (baked into 16/32/64-bit octahedral bitmask) vs articulating
        // cross-group (kept live). Covers 100% of rigid-cluster lobes on every model (up to 64 samples).
        if (!poses0.empty() && S.count >= 1 && S.count <= kMaxLobeSamples && (int)L.group < (int)groups.size())
        {
            const int lg = (int)L.group;
            const int lgCluster = clusterRoot[(size_t)lg];
            const bool lgArtic = groups[(size_t)lg].parent >= 0 &&
                                 groups[(size_t)lg].jointMode != JointMode::None &&
                                 groups[(size_t)lg].jointMode != JointMode::FixedAngle;
            auto hasFixedRelPose = [&](int og, const glm::dvec3 &oPiv) -> bool {
                if (og < 0 || og >= (int)clusterRoot.size() || clusterRoot[(size_t)og] != lgCluster)
                    return false;
                const bool ogArtic = groups[(size_t)og].parent >= 0 &&
                                     groups[(size_t)og].jointMode != JointMode::None &&
                                     groups[(size_t)og].jointMode != JointMode::FixedAngle;
                if (!lgArtic && !ogArtic)
                    return true;
                // Articulating group with per-component pivots (e.g., ISS beta gimbals): parts with
                // different pivots translate relative to each other as the joint turns -> keep live.
                for (int k = 0; k < S.count; ++k)
                {
                    const int sc = S.comp[k];
                    const glm::dvec3 sPiv =
                        (sc >= 0 && sc < (int)occ.compPivot.size()) ? occ.compPivot[(size_t)sc] : glm::dvec3(0.0);
                    if (glm::length(sPiv - oPiv) > 1e-6)
                        return false;
                }
                return true;
            };
            uint64_t rigidMask = 0, crossMask = 0;
            for (size_t oi = 0; oi < occ.occluders.size(); ++oi)
            {
                if (!((S.occluderMask >> oi) & 1ull))
                    continue;
                if (hasFixedRelPose(occ.occluders[oi].group, occ.occluders[oi].pivot))
                    rigidMask |= uint64_t(1) << oi;
                else
                    crossMask |= uint64_t(1) << oi;
            }
            meta.crossMaskLo = (uint32_t)(crossMask & 0xFFFFFFFFu);
            meta.crossMaskHi = (uint32_t)(crossMask >> 32);

            // Tier 3.5: 1-DOF sliced octahedral bitmask prebake (Starmind AI1, Starlink Gen2, Amazon Leo,
            // OneWeb, Guowang, etc.). When all crossMask occluders belong to a single articulating group
            // separated from lg by a single fixed hinge+axis (and no FixedAngle/per-component pivots),
            // bake combined (rigid + articulating) visibility over 16 or 32 uniform theta slices in [-pi, pi)
            // -> ZERO live rays on the GPU!
            bool baked1Dof = false;
            if (crossMask != 0ull && S.count >= 1 && S.count <= kMaxLobeSamples && lg >= 0 && lg < kMaxAttitudeGroups)
            {
                int og = -1;
                bool ok1Dof = true;
                for (int k = 0; k < S.count && ok1Dof; ++k)
                {
                    const int sc = S.comp[k];
                    if (sc >= 0 && sc < (int)occ.compPivot.size() && glm::length(occ.compPivot[(size_t)sc]) > 1e-6)
                        ok1Dof = false;
                }
                for (size_t oi = 0; oi < occ.occluders.size() && ok1Dof; ++oi)
                {
                    if (!((crossMask >> oi) & 1ull))
                        continue;
                    if (glm::length(occ.occluders[oi].pivot) > 1e-6)
                        ok1Dof = false;
                    if (og < 0)
                        og = occ.occluders[oi].group;
                    else if (occ.occluders[oi].group != og)
                        ok1Dof = false;
                }
                if (ok1Dof && og >= 0 && og < kMaxAttitudeGroups && og != lg &&
                    attRootOf(groups, lg) == attRootOf(groups, og))
                {
                    // Find lowest common ancestor of lg and og and verify all articulating joints on both
                    // branches share a single hinge point and parallel axis (and no FixedAngle twist).
                    int lca = -1;
                    for (int a = lg; a >= 0 && lca < 0; a = groups[(size_t)a].parent)
                        for (int b = og; b >= 0; b = groups[(size_t)b].parent)
                            if (a == b)
                            {
                                lca = a;
                                break;
                            }
                    bool hasAxis = false;
                    glm::dvec3 hingeRest(0.0), axisRest(0.0);
                    auto checkBranch = [&](int startG) {
                        for (int g = startG; g != lca && g >= 0 && ok1Dof; g = groups[(size_t)g].parent)
                        {
                            const JointMode jm = groups[(size_t)g].jointMode;
                            if (jm == JointMode::FixedAngle)
                                ok1Dof = false;
                            else if (jm != JointMode::None)
                            {
                                const glm::dvec3 ax = glm::normalize(glm::dvec3(groups[(size_t)g].jointAxis));
                                if (!hasAxis)
                                {
                                    hingeRest = origin[(size_t)g];
                                    axisRest = ax;
                                    hasAxis = true;
                                }
                                else if (glm::length(origin[(size_t)g] - hingeRest) > 1e-5 ||
                                         std::abs(glm::dot(ax, axisRest)) < 1.0 - 1e-5)
                                {
                                    ok1Dof = false;
                                }
                            }
                        }
                    };
                    checkBranch(lg);
                    checkBranch(og);
                    if (ok1Dof && hasAxis)
                    {
                        const int nS = S.count;
                        const bool fullSphere = L.transmission > 0.0f;
                        const glm::dmat3 B_root = bodyTriad(groups[attRootOf(groups, lg)]);
                        glm::vec3 tF, bF;
                        satLobeBasis(L.normalT, tF, bF);
                        const glm::dvec3 tB = B_root * glm::dvec3(tF);
                        const glm::dvec3 bB = B_root * glm::dvec3(bF);
                        const glm::dvec3 nB = B_root * glm::dvec3(L.normalT);
                        const glm::vec3 axisT = glm::normalize(toTriad(lg, axisRest));

                        glm::dvec3 pBody[kMaxLobeSamples];
                        int sComp[kMaxLobeSamples];
                        for (int k = 0; k < nS; ++k)
                        {
                            const int orig = order[(size_t)k];
                            sComp[k] = S.comp[orig];
                            pBody[k] = S.p[orig] + 1e-4 * S.n[orig];
                        }

                        // Precompute rigid occluders in lg's rest body frame (R_lg = I, t_lg = 0).
                        std::vector<int> rigidList, crossList;
                        for (size_t oi = 0; oi < occ.occluders.size(); ++oi)
                        {
                            if ((rigidMask >> oi) & 1ull)
                                rigidList.push_back((int)oi);
                            else if ((crossMask >> oi) & 1ull)
                                crossList.push_back((int)oi);
                        }
                        struct LocalOcc
                        {
                            int oi = 0;
                            glm::dmat3 toLocal{1.0};
                            glm::dvec3 org[kMaxLobeSamples]{};
                        };
                        std::vector<LocalOcc> rigLoc(rigidList.size());
                        const glm::dmat3 RlgT = glm::transpose(poses0[(size_t)lg].R);
                        for (size_t ri = 0; ri < rigidList.size(); ++ri)
                        {
                            const int oi = rigidList[ri];
                            const SatOccluder &o = occ.occluders[(size_t)oi];
                            const glm::dmat3 Rr = RlgT * poses0[(size_t)o.group].R;
                            const glm::dvec3 tr = RlgT * (poses0[(size_t)o.group].t - poses0[(size_t)lg].t);
                            const glm::dmat3 At = glm::transpose(o.axes);
                            rigLoc[ri].oi = oi;
                            rigLoc[ri].toLocal = At * glm::transpose(Rr);
                            const glm::dvec3 cLoc = At * o.center;
                            for (int k = 0; k < nS; ++k)
                                rigLoc[ri].org[k] = rigLoc[ri].toLocal * (pBody[k] - tr) - cLoc;
                        }

                        const uint64_t fullBits64 = (nS == 64) ? ~uint64_t(0) : ((uint64_t(1) << nS) - 1ull);
                        auto evalExactAt = [&](const glm::dvec3 &dBody, double theta) -> uint64_t {
                            uint64_t m = fullBits64;
                            for (const LocalOcc &lo : rigLoc)
                            {
                                if (m == 0ull)
                                    break;
                                const SatOccluder &o = occ.occluders[(size_t)lo.oi];
                                const glm::dvec3 dLoc = lo.toLocal * dBody;
                                for (int k = 0; k < nS; ++k)
                                    if (((m >> k) & 1ull) && sComp[k] != lo.oi && rayHitsOccluder(o, lo.org[k], dLoc))
                                        m &= ~(uint64_t(1) << k);
                            }
                            if (m != 0ull)
                            {
                                const glm::dmat3 Rog = glm::dmat3(glm::rotate(glm::dmat4(1.0), theta, axisRest));
                                const glm::dvec3 tog = hingeRest - Rog * hingeRest;
                                const glm::dmat3 RogT = glm::transpose(Rog);
                                for (int oi : crossList)
                                {
                                    if (m == 0ull)
                                        break;
                                    const SatOccluder &o = occ.occluders[(size_t)oi];
                                    const glm::dmat3 At = glm::transpose(o.axes);
                                    const glm::dmat3 toLoc = At * RogT;
                                    const glm::dvec3 cLoc = At * o.center;
                                    const glm::dvec3 dLoc = toLoc * dBody;
                                    for (int k = 0; k < nS; ++k)
                                    {
                                        if (!((m >> k) & 1ull) || sComp[k] == oi)
                                            continue;
                                        const glm::dvec3 org = toLoc * (pBody[k] - tog) - cLoc;
                                        if (rayHitsOccluder(o, org, dLoc))
                                            m &= ~(uint64_t(1) << k);
                                    }
                                }
                            }
                            return m;
                        };

                        constexpr int kRes = 32;
                        auto bakeSlices = [&](int nSlices, std::vector<uint64_t> &outTbl, bool &allClear) {
                            outTbl.resize((size_t)(nSlices * kRes * kRes));
                            allClear = true;
                            const float inv = 1.0f / (float)(kRes - 1);
                            const double twoPi = 2.0 * glm::pi<double>();
                            // Precompute rigid base mask per (ix, iy) once across all slices!
                            uint64_t rigidBase[kRes * kRes];
                            glm::dvec3 dirBody[kRes * kRes];
                            for (int iy = 0; iy < kRes; ++iy)
                            {
                                for (int ix = 0; ix < kRes; ++ix)
                                {
                                    const glm::vec2 uv(ix * inv, iy * inv);
                                    const glm::vec3 v = fullSphere ? satFullOctDecode(uv) : satHemiOctDecode(uv);
                                    const glm::dvec3 dBody = glm::normalize(tB * (double)v.x + bB * (double)v.y + nB * (double)v.z);
                                    dirBody[iy * kRes + ix] = dBody;
                                    uint64_t m = fullBits64;
                                    for (const LocalOcc &lo : rigLoc)
                                    {
                                        if (m == 0ull)
                                            break;
                                        const SatOccluder &o = occ.occluders[(size_t)lo.oi];
                                        const glm::dvec3 dLoc = lo.toLocal * dBody;
                                        for (int k = 0; k < nS; ++k)
                                            if (((m >> k) & 1ull) && sComp[k] != lo.oi && rayHitsOccluder(o, lo.org[k], dLoc))
                                                m &= ~(uint64_t(1) << k);
                                    }
                                    rigidBase[iy * kRes + ix] = m;
                                }
                            }
                            std::vector<LocalOcc> crLoc(crossList.size());
                            for (int sl = 0; sl < nSlices; ++sl)
                            {
                                const double theta = -glm::pi<double>() + twoPi * (double)sl / (double)nSlices;
                                const glm::dmat3 Rog = glm::dmat3(glm::rotate(glm::dmat4(1.0), theta, axisRest));
                                const glm::dvec3 tog = hingeRest - Rog * hingeRest;
                                const glm::dmat3 RogT = glm::transpose(Rog);
                                for (size_t ci = 0; ci < crossList.size(); ++ci)
                                {
                                    const int oi = crossList[ci];
                                    const SatOccluder &o = occ.occluders[(size_t)oi];
                                    const glm::dmat3 At = glm::transpose(o.axes);
                                    crLoc[ci].oi = oi;
                                    crLoc[ci].toLocal = At * RogT;
                                    const glm::dvec3 cLoc = At * o.center;
                                    for (int k = 0; k < nS; ++k)
                                        crLoc[ci].org[k] = crLoc[ci].toLocal * (pBody[k] - tog) - cLoc;
                                }
                                uint64_t *dstSl = outTbl.data() + (size_t)sl * (size_t)(kRes * kRes);
                                for (int idx = 0; idx < kRes * kRes; ++idx)
                                {
                                    uint64_t m = rigidBase[idx];
                                    if (m != 0ull)
                                    {
                                        const glm::dvec3 &dBody = dirBody[idx];
                                        for (const LocalOcc &lo : crLoc)
                                        {
                                            if (m == 0ull)
                                                break;
                                            const SatOccluder &o = occ.occluders[(size_t)lo.oi];
                                            const glm::dvec3 dLoc = lo.toLocal * dBody;
                                            for (int k = 0; k < nS; ++k)
                                                if (((m >> k) & 1ull) && sComp[k] != lo.oi && rayHitsOccluder(o, lo.org[k], dLoc))
                                                    m &= ~(uint64_t(1) << k);
                                        }
                                    }
                                    dstSl[idx] = m;
                                    if (m != fullBits64)
                                        allClear = false;
                                }
                            }
                        };

                        auto evalSlicedErrP95 = [&](const std::vector<uint64_t> &tbl, int nSlices) -> double {
                            std::mt19937 rng((uint32_t)(li * 2654435761u + 131u));
                            std::vector<double> errs;
                            errs.reserve(128);
                            const double twoPi = 2.0 * glm::pi<double>();
                            for (int t = 0; t < 128; ++t)
                            {
                                glm::vec3 v = portableUnitDir(rng);
                                if (!fullSphere && v.z < 0.0f)
                                    v.z = -v.z;
                                const double theta = glm::pi<double>() * (2.0 * portableUnit(rng) - 1.0);
                                const glm::dvec3 dBody = glm::normalize(tB * (double)v.x + bB * (double)v.y + nB * (double)v.z);
                                const uint64_t exactM = evalExactAt(dBody, theta);
                                double exactVis = 0.0;
                                for (int k = 0; k < nS; ++k)
                                    if ((exactM >> k) & 1ull)
                                        exactVis += S.w[order[(size_t)k]];

                                const glm::vec2 uv = fullSphere ? satFullOctEncode(v) : satHemiOctEncode(v);
                                const glm::vec2 g = glm::clamp(uv, glm::vec2(0.0f), glm::vec2(1.0f)) * (float)(kRes - 1);
                                const int x0 = std::min((int)g.x, kRes - 2), y0 = std::min((int)g.y, kRes - 2);
                                const double fx = (double)(g.x - (float)x0), fy = (double)(g.y - (float)y0);
                                const double w00 = (1.0 - fx) * (1.0 - fy), w10 = fx * (1.0 - fy),
                                             w01 = (1.0 - fx) * fy, w11 = fx * fy;
                                const double uTh = (theta + glm::pi<double>()) * ((double)nSlices / twoPi);
                                const int fl = (int)std::floor(uTh);
                                const double ft = uTh - (double)fl;
                                const int s0 = fl & (nSlices - 1);
                                const int s1 = (s0 + 1) & (nSlices - 1);
                                const uint64_t *t0 = tbl.data() + (size_t)s0 * (size_t)(kRes * kRes);
                                const uint64_t *t1 = tbl.data() + (size_t)s1 * (size_t)(kRes * kRes);
                                const uint64_t a00 = t0[y0 * kRes + x0], a10 = t0[y0 * kRes + x0 + 1],
                                               a01 = t0[(y0 + 1) * kRes + x0], a11 = t0[(y0 + 1) * kRes + x0 + 1];
                                const uint64_t b00 = t1[y0 * kRes + x0], b10 = t1[y0 * kRes + x0 + 1],
                                               b01 = t1[(y0 + 1) * kRes + x0], b11 = t1[(y0 + 1) * kRes + x0 + 1];
                                double lutVis = 0.0;
                                for (int k = 0; k < nS; ++k)
                                {
                                    const uint64_t bit = uint64_t(1) << k;
                                    const double p0 = ((a00 & bit) ? w00 : 0.0) + ((a10 & bit) ? w10 : 0.0) +
                                                      ((a01 & bit) ? w01 : 0.0) + ((a11 & bit) ? w11 : 0.0);
                                    const double p1 = ((b00 & bit) ? w00 : 0.0) + ((b10 & bit) ? w10 : 0.0) +
                                                      ((b01 & bit) ? w01 : 0.0) + ((b11 & bit) ? w11 : 0.0);
                                    lutVis += S.w[order[(size_t)k]] * (p0 + ft * (p1 - p0));
                                }
                                errs.push_back(std::abs(lutVis - exactVis));
                            }
                            std::sort(errs.begin(), errs.end());
                            return errs[121];
                        };

                        std::vector<uint64_t> sTbl;
                        bool allClear = true;
                        int nSlices = 16;
                        bakeSlices(nSlices, sTbl, allClear);
                        double errP95 = allClear ? 0.0 : evalSlicedErrP95(sTbl, nSlices);
                        if (!allClear && errP95 > 0.03)
                        {
                            nSlices = 32;
                            bakeSlices(nSlices, sTbl, allClear);
                            errP95 = allClear ? 0.0 : evalSlicedErrP95(sTbl, nSlices);
                        }
                        if (allClear || errP95 <= 0.035)
                        {
                            baked1Dof = true;
                            meta.crossMaskLo = 0u;
                            meta.crossMaskHi = 0u;
                            if (allClear)
                            {
                                meta.maskWordOffset = kOccMaskRigidClear;
                                meta.maskPack = ((uint32_t)nS << 8) | (fullSphere ? (1u << 16) : 0u);
                            }
                            else
                            {
                                const uint32_t fmt = (nS <= 16) ? 0u : (nS <= 32) ? 1u : 2u;
                                const uint32_t sliceCode = (nSlices == 16) ? 1u : 2u;
                                meta.maskWordOffset = (uint32_t)pack.maskWords.size();
                                meta.maskPack = (uint32_t)kRes | ((uint32_t)nS << 8) | (fullSphere ? (1u << 16) : 0u) |
                                                (fmt << 17) | ((uint32_t)og << 19) | (sliceCode << 21);
                                uint32_t axW[3];
                                memcpy(axW, &axisT.x, 12);
                                const size_t sliceTex = (size_t)(kRes * kRes);
                                const size_t wordsPerSlice = (fmt == 0u) ? ((sliceTex + 1) / 2)
                                                                         : (fmt == 1u ? sliceTex : 2 * sliceTex);
                                pack.maskWords.reserve(pack.maskWords.size() + 3 + (size_t)nSlices * wordsPerSlice);
                                pack.maskWords.push_back(axW[0]);
                                pack.maskWords.push_back(axW[1]);
                                pack.maskWords.push_back(axW[2]);
                                for (int sl = 0; sl < nSlices; ++sl)
                                {
                                    const uint64_t *src = sTbl.data() + (size_t)sl * sliceTex;
                                    if (fmt == 0u)
                                    {
                                        for (size_t i = 0; i < sliceTex; i += 2)
                                        {
                                            const uint32_t lo = (uint32_t)(src[i] & 0xFFFFu);
                                            const uint32_t hi = (i + 1 < sliceTex) ? (uint32_t)(src[i + 1] & 0xFFFFu) : 0u;
                                            pack.maskWords.push_back(lo | (hi << 16));
                                        }
                                    }
                                    else if (fmt == 1u)
                                    {
                                        for (size_t i = 0; i < sliceTex; ++i)
                                            pack.maskWords.push_back((uint32_t)(src[i] & 0xFFFFFFFFu));
                                    }
                                    else
                                    {
                                        for (size_t i = 0; i < sliceTex; ++i)
                                        {
                                            pack.maskWords.push_back((uint32_t)(src[i] & 0xFFFFFFFFu));
                                            pack.maskWords.push_back((uint32_t)(src[i] >> 32));
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }

            if (baked1Dof)
                continue;

            if (rigidMask == 0ull)
            {
                meta.maskWordOffset = kOccMaskRigidClear;
                meta.maskPack = ((uint32_t)S.count << 8);
            }
            else
            {
                const bool fullSphere = L.transmission > 0.0f;
                const glm::dmat3 B_root = bodyTriad(groups[attRootOf(groups, lg)]);
                const glm::dmat3 F_lg = poses0[(size_t)lg].R * B_root;
                glm::vec3 tF, bF;
                satLobeBasis(L.normalT, tF, bF);
                const glm::dvec3 tW = F_lg * glm::dvec3(tF);
                const glm::dvec3 bW = F_lg * glm::dvec3(bF);
                const glm::dvec3 nW = F_lg * glm::dvec3(L.normalT);

                std::vector<int> rigidList;
                for (size_t oi = 0; oi < occ.occluders.size(); ++oi)
                    if ((rigidMask >> oi) & 1ull)
                        rigidList.push_back((int)oi);

                const int nS = S.count;
                const int nR = (int)rigidList.size();
                glm::dvec3 pw[kMaxLobeSamples];
                int sComp[kMaxLobeSamples];
                for (int k = 0; k < nS; ++k)
                {
                    const int orig = order[(size_t)k];
                    sComp[k] = S.comp[orig];
                    glm::dvec3 piv(0.0);
                    if (sComp[k] >= 0 && sComp[k] < (int)occ.compPivot.size())
                        piv = satPivotOffset(groups, poses0, lg, occ.compPivot[(size_t)sComp[k]]);
                    pw[k] = poses0[(size_t)lg].R * (S.p[orig] + 1e-4 * S.n[orig]) + poses0[(size_t)lg].t + piv;
                }
                std::vector<glm::dvec3> orgLocal((size_t)(nS * nR));
                for (int ri = 0; ri < nR; ++ri)
                {
                    const BakeOcc &bo = bakeOcc[(size_t)rigidList[(size_t)ri]];
                    for (int k = 0; k < nS; ++k)
                        orgLocal[(size_t)(ri * nS + k)] = bo.toLocal * (pw[k] - bo.tQ) - bo.cLocal;
                }

                const uint64_t fullBits = (nS == 64) ? ~uint64_t(0) : ((uint64_t(1) << nS) - 1ull);
                auto evalDirMask = [&](const glm::dvec3 &dW) -> uint64_t {
                    uint64_t m = fullBits;
                    for (int ri = 0; ri < nR && m != 0ull; ++ri)
                    {
                        const int oi = rigidList[(size_t)ri];
                        const SatOccluder &o = occ.occluders[(size_t)oi];
                        const glm::dvec3 dLoc = bakeOcc[(size_t)oi].toLocal * dW;
                        for (int k = 0; k < nS; ++k)
                        {
                            if (!((m >> k) & 1ull) || sComp[k] == oi)
                                continue;
                            if (rayHitsOccluder(o, orgLocal[(size_t)(ri * nS + k)], dLoc))
                                m &= ~(uint64_t(1) << k);
                        }
                    }
                    return m;
                };

                auto bakeTable = [&](int res, std::vector<uint64_t> &outTable, bool &allClear) {
                    outTable.resize((size_t)(res * res));
                    allClear = true;
                    const float inv = 1.0f / (float)(res - 1);
                    for (int iy = 0; iy < res; ++iy)
                    {
                        for (int ix = 0; ix < res; ++ix)
                        {
                            const glm::vec2 uv(ix * inv, iy * inv);
                            const glm::vec3 v = fullSphere ? satFullOctDecode(uv) : satHemiOctDecode(uv);
                            const glm::dvec3 dW = glm::normalize(tW * (double)v.x + bW * (double)v.y + nW * (double)v.z);
                            const uint64_t m = evalDirMask(dW);
                            outTable[(size_t)(iy * res + ix)] = m;
                            if (m != fullBits)
                                allClear = false;
                        }
                    }
                };

                auto evalErrP95 = [&](const std::vector<uint64_t> &tbl, int res) -> double {
                    std::mt19937 rng((uint32_t)(li * 2654435761u + 97u));
                    std::vector<double> errs;
                    errs.reserve(128);
                    for (int t = 0; t < 128; ++t)
                    {
                        glm::vec3 v = portableUnitDir(rng);
                        if (!fullSphere && v.z < 0.0f)
                            v.z = -v.z;
                        const glm::dvec3 dW = glm::normalize(tW * (double)v.x + bW * (double)v.y + nW * (double)v.z);
                        const uint64_t exactM = evalDirMask(dW);
                        double exactVis = 0.0;
                        for (int k = 0; k < nS; ++k)
                            if ((exactM >> k) & 1ull)
                                exactVis += S.w[order[(size_t)k]];

                        const glm::vec2 uv = fullSphere ? satFullOctEncode(v) : satHemiOctEncode(v);
                        const glm::vec2 g = glm::clamp(uv, glm::vec2(0.0f), glm::vec2(1.0f)) * (float)(res - 1);
                        const int x0 = std::min((int)g.x, res - 2), y0 = std::min((int)g.y, res - 2);
                        const float fx = g.x - (float)x0, fy = g.y - (float)y0;
                        const uint64_t m00 = tbl[(size_t)(y0 * res + x0)];
                        const uint64_t m10 = tbl[(size_t)(y0 * res + x0 + 1)];
                        const uint64_t m01 = tbl[(size_t)((y0 + 1) * res + x0)];
                        const uint64_t m11 = tbl[(size_t)((y0 + 1) * res + x0 + 1)];
                        const double w00 = (1.0 - fx) * (1.0 - fy), w10 = fx * (1.0 - fy),
                                     w01 = (1.0 - fx) * fy, w11 = fx * fy;
                        double lutVis = 0.0;
                        for (int k = 0; k < nS; ++k)
                        {
                            const uint64_t bit = uint64_t(1) << k;
                            const double p = ((m00 & bit) ? w00 : 0.0) + ((m10 & bit) ? w10 : 0.0) +
                                             ((m01 & bit) ? w01 : 0.0) + ((m11 & bit) ? w11 : 0.0);
                            lutVis += S.w[order[(size_t)k]] * p;
                        }
                        errs.push_back(std::abs(lutVis - exactVis));
                    }
                    std::sort(errs.begin(), errs.end());
                    return errs[121]; // ~p95 of 128
                };

                std::vector<uint64_t> tbl;
                bool allClear = true;
                int res = 32;
                bakeTable(res, tbl, allClear);

                if (allClear)
                {
                    meta.maskWordOffset = kOccMaskRigidClear;
                    meta.maskPack = ((uint32_t)nS << 8) | (fullSphere ? (1u << 16) : 0u);
                }
                else
                {
                    if (evalErrP95(tbl, res) > 0.03)
                    {
                        res = 64;
                        bakeTable(res, tbl, allClear);
                        if (nS <= 16 && evalErrP95(tbl, res) > 0.035)
                        {
                            res = 128;
                            bakeTable(res, tbl, allClear);
                        }
                    }

                    const uint32_t fmt = (nS <= 16) ? 0u : (nS <= 32) ? 1u : 2u;
                    meta.maskWordOffset = (uint32_t)pack.maskWords.size();
                    meta.maskPack = (uint32_t)res | ((uint32_t)nS << 8) | (fullSphere ? (1u << 16) : 0u) | (fmt << 17);
                    const size_t nTex = tbl.size();
                    if (fmt == 0u)
                    {
                        pack.maskWords.reserve(pack.maskWords.size() + (nTex + 1) / 2);
                        for (size_t i = 0; i < nTex; i += 2)
                        {
                            const uint32_t lo = (uint32_t)(tbl[i] & 0xFFFFu);
                            const uint32_t hi = (i + 1 < nTex) ? (uint32_t)(tbl[i + 1] & 0xFFFFu) : 0u;
                            pack.maskWords.push_back(lo | (hi << 16));
                        }
                    }
                    else if (fmt == 1u)
                    {
                        pack.maskWords.reserve(pack.maskWords.size() + nTex);
                        for (size_t i = 0; i < nTex; ++i)
                            pack.maskWords.push_back((uint32_t)(tbl[i] & 0xFFFFFFFFu));
                    }
                    else
                    {
                        pack.maskWords.reserve(pack.maskWords.size() + 2 * nTex);
                        for (size_t i = 0; i < nTex; ++i)
                        {
                            pack.maskWords.push_back((uint32_t)(tbl[i] & 0xFFFFFFFFu));
                            pack.maskWords.push_back((uint32_t)(tbl[i] >> 32));
                        }
                    }
                }
            }
        }
    }
    return pack;
}

void validateSatLobes(const SatModel &m, const std::vector<SatTri> &tris, const std::vector<GpuSatLobe> &lobes,
                      SatLobeBakeStats &stats)
{
    std::mt19937 rng(12345);
    std::normal_distribution<double> nd;
    auto randDir = [&]() { return glm::normalize(glm::dvec3(nd(rng), nd(rng), nd(rng))); };

    auto brute = [&](glm::dvec3 s, glm::dvec3 o) {
        double sum = 0.0;
        for (const SatTri &t : tris)
        {
            const SatMaterial &mat = m.materials[t.material];
            sum += satMaterialIntensitySun(mat, t.n, t.area, t.spread2, s, o);
        }
        return sum;
    };

    // Random pairs, plus exact specular configurations for every lobe (random pairs almost never
    // land on a narrow glint, which is where a bad merge would show).
    std::vector<std::pair<glm::dvec3, glm::dvec3>> pairs;
    const size_t nRandom = 1500;
    for (size_t i = 0; i < nRandom; ++i)
        pairs.emplace_back(randDir(), randDir());
    for (const GpuSatLobe &L : lobes)
    {
        glm::dvec3 n = glm::normalize(bodyTriad(m.groups[attRootOf(m.groups, (int)L.group)]) * glm::dvec3(L.normalT));
        for (int i = 0; i < 40; ++i)
        {
            glm::dvec3 s = randDir();
            if (glm::dot(s, n) < 0.0)
                s = -s;
            pairs.emplace_back(s, glm::reflect(-s, n));
        }
    }

    std::vector<double> ref(pairs.size()), got(pairs.size());
    for (size_t i = 0; i < pairs.size(); ++i)
    {
        ref[i] = brute(pairs[i].first, pairs[i].second);
        got[i] = evalSatLobes(lobes, m.groups, pairs[i].first, pairs[i].second);
    }
    // Significance floor: 5 magnitudes below the median brightness of the random (non-glint)
    // configurations that see any light at all.
    std::vector<double> lit;
    for (size_t i = 0; i < nRandom; ++i)
        if (ref[i] > 0.0)
            lit.push_back(ref[i]);
    std::sort(lit.begin(), lit.end());
    const double floorI = lit.empty() ? 0.0 : 0.01 * lit[lit.size() / 2];
    std::vector<double> err;
    for (size_t i = 0; i < pairs.size(); ++i)
        if (ref[i] > floorI && ref[i] > 0.0)
            err.push_back(std::abs(2.5 * std::log10(std::max(got[i], 1e-30) / ref[i])));
    std::sort(err.begin(), err.end());
    stats.maxErrMag = err.empty() ? 0.0 : err.back();
    stats.p95ErrMag = err.empty() ? 0.0 : err[(size_t)(0.95 * (err.size() - 1))];
}

// ── Shadowing study ───────────────────────────────────────────────────────────────────────────
namespace
{
// Möller–Trumbore; true if the ray origin + t·dir (t > tMin) hits the triangle.
bool rayHitsTri(glm::dvec3 org, glm::dvec3 dir, const glm::dvec3 &a, const glm::dvec3 &b, const glm::dvec3 &c)
{
    glm::dvec3 e1 = b - a, e2 = c - a;
    glm::dvec3 pv = glm::cross(dir, e2);
    double det = glm::dot(e1, pv);
    if (std::abs(det) < 1e-14)
        return false;
    double inv = 1.0 / det;
    glm::dvec3 tv = org - a;
    double u = glm::dot(tv, pv) * inv;
    if (u < 0.0 || u > 1.0)
        return false;
    glm::dvec3 qv = glm::cross(tv, e1);
    double v = glm::dot(dir, qv) * inv;
    if (v < 0.0 || u + v > 1.0)
        return false;
    return glm::dot(e2, qv) * inv > 1e-6;
}
} // namespace

SatShadowStudy studySatShadowing(const SatModel &m, const std::vector<SatTri> &tris, int samples)
{
    std::mt19937 rng(777);
    std::normal_distribution<double> nd;
    std::uniform_real_distribution<double> ud(0.0, 1.0);
    auto randDir = [&]() { return glm::normalize(glm::dvec3(nd(rng), nd(rng), nd(rng))); };
    // Stratified sample points (barycentric) per triangle for the visible-fraction estimate.
    const glm::dvec3 bary[4] = {{1.0 / 3, 1.0 / 3, 1.0 / 3}, {2.0 / 3, 1.0 / 6, 1.0 / 6},
                                {1.0 / 6, 2.0 / 3, 1.0 / 6}, {1.0 / 6, 1.0 / 6, 2.0 / 3}};

    std::vector<double> dmag, openI; // per lit configuration: dimming (mag) and unshadowed intensity
    int over01 = 0, over05 = 0;
    std::vector<SatTri> posed(tris.size());
    for (int iter = 0; iter < samples * 20 && (int)dmag.size() < samples; ++iter)
    {
        AttGeometry geo; // nadir -Z, velocity +X (zenith-up local frame)
        geo.sun = randDir();
        if (glm::dot(geo.sun, -geo.nadir) < -0.4)
            continue; // deep behind Earth from this satellite — unlit, irrelevant
        geo.siteIdeal = glm::normalize(geo.sun + geo.nadir);
        geo.tumbleAngle = ud(rng) * 2.0 * kPi;
        geo.tumbleAxis = randDir();
        // Observer on the ground: within ~60° of nadir as seen from LEO.
        glm::dvec3 o = randDir();
        if (glm::dot(o, geo.nadir) < 0.5)
            continue;

        std::vector<GroupPose> gp = evalGroupPoses(m.groups, geo, false);
        for (size_t i = 0; i < tris.size(); ++i)
        {
            const GroupPose &P = gp[tris[i].group];
            posed[i] = tris[i];
            const glm::dvec3 dp = satPivotOffset(m.groups, gp, tris[i].group,
                                                 glm::dvec3(m.components[tris[i].component].pivot));
            for (int k = 0; k < 3; ++k)
                posed[i].p[k] = P.R * tris[i].p[k] + P.t + dp;
            posed[i].n = P.R * tris[i].n;
        }

        double open = 0.0, shadowed = 0.0;
        for (size_t i = 0; i < posed.size(); ++i)
        {
            const SatTri &t = posed[i];
            const SatMaterial &mat = m.materials[t.material];
            double I = satMaterialIntensitySun(mat, t.n, t.area, t.spread2, geo.sun, o);
            if (I <= 0.0)
                continue;
            // Visible fraction: sample points that see BOTH the sun and the observer.
            int both = 0;
            for (const glm::dvec3 &w : bary)
            {
                glm::dvec3 pt = w.x * t.p[0] + w.y * t.p[1] + w.z * t.p[2] + t.n * 1e-6;
                bool blocked = false;
                for (size_t j = 0; j < posed.size() && !blocked; ++j)
                    if (j != i && satComponentOccludes(m, posed[j].component) && (rayHitsTri(pt, geo.sun, posed[j].p[0], posed[j].p[1], posed[j].p[2]) ||
                                   rayHitsTri(pt, o, posed[j].p[0], posed[j].p[1], posed[j].p[2])))
                        blocked = true;
                both += blocked ? 0 : 1;
            }
            open += I;
            shadowed += I * both / 4.0;
        }
        if (open <= 0.0)
            continue;
        double d = shadowed > 0.0 ? 2.5 * std::log10(open / shadowed) : 10.0;
        dmag.push_back(d);
        openI.push_back(open);
        over01 += d > 0.1;
        over05 += d > 0.5;
    }

    SatShadowStudy s;
    s.samples = (int)dmag.size();
    if (dmag.empty())
        return s;
    {
        std::vector<double> sortedI = openI;
        std::sort(sortedI.begin(), sortedI.end());
        const double medI = sortedI[sortedI.size() / 2];
        std::vector<double> bright;
        for (size_t i = 0; i < dmag.size(); ++i)
            if (openI[i] >= medI)
                bright.push_back(dmag[i]);
        std::sort(bright.begin(), bright.end());
        s.brightP90Dmag = bright[(size_t)(0.9 * (bright.size() - 1))];
        for (double d : bright)
        {
            s.brightFracOver01 += d > 0.1;
            s.brightFracOver05 += d > 0.5;
        }
        s.brightFracOver01 /= bright.size();
        s.brightFracOver05 /= bright.size();
    }
    std::sort(dmag.begin(), dmag.end());
    auto pct = [&](double q) { return dmag[(size_t)(q * (dmag.size() - 1))]; };
    s.medianDmag = pct(0.5);
    s.p90Dmag = pct(0.9);
    s.p99Dmag = pct(0.99);
    s.maxDmag = dmag.back();
    s.fracOver01 = (double)over01 / dmag.size();
    s.fracOver05 = (double)over05 / dmag.size();
    return s;
}

// ── OBJ export ────────────────────────────────────────────────────────────────────────────────
bool writeSatModelObj(const SatModel &m, const std::vector<SatTri> &tris, const std::string &dir)
{
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    const std::filesystem::path base = std::filesystem::path(dir) / m.id;

    {
        std::ofstream mtl(base.string() + ".mtl");
        if (!mtl.is_open())
            return false;
        for (const SatMaterial &mat : m.materials)
        {
            // Visual approximation only: Kd from the tint, Ks from F0, shininess from roughness.
            mtl << "newmtl " << mat.name << "\n"
                << "Kd " << mat.color.r << " " << mat.color.g << " " << mat.color.b << "\n"
                << "Ks " << mat.specularF0 << " " << mat.specularF0 << " " << mat.specularF0 << "\n"
                << "Ns " << std::clamp(2.0f / std::max(mat.roughness * mat.roughness, 1e-4f) - 2.0f, 1.0f, 1000.0f)
                << "\n\n";
        }
    }

    // Illustrative sunlit geometry, expressed in a local frame with +Z = zenith: satellite over
    // the observer, flying +X, sun 30° above the local horizontal and off the orbit plane so
    // out-of-plane gimbals visibly work. SunReflectGroundSite aims straight down for the export.
    AttGeometry sunlit;
    sunlit.sun = glm::normalize(glm::dvec3(0.75, 0.35, 0.5));
    sunlit.siteIdeal = glm::normalize(sunlit.sun + sunlit.nadir);
    struct Pose
    {
        const char *suffix;
        bool jointsAtZero;
    };
    // _rest: the model's own BODY frame (OBJ axes = body axes, every joint at 0) — for checking
    // dimensions and hinge placement independent of any attitude law.
    // _sunlit: the real attitude and joint solutions under the illustrative geometry above, in a
    // zenith-up local frame (converted to OBJ Y-up).
    for (const Pose &pose : {Pose{"_rest", true}, Pose{"_sunlit", false}})
    {
        const bool bodyFrame = pose.jointsAtZero;
        std::vector<GroupPose> gp = bodyFrame ? std::vector<GroupPose>(m.groups.size())
                                              : evalGroupPoses(m.groups, sunlit, false);
        std::ofstream obj(base.string() + pose.suffix + ".obj");
        if (!obj.is_open())
            return false;
        if (bodyFrame)
            obj << "# " << m.name << " (" << m.id << ") — rest pose: BODY frame, joints at 0\n"
                << "# OBJ axes = body axes (x, y, z) — no attitude applied.\n";
        else
            obj << "# " << m.name << " (" << m.id << ") — sunlit pose: real attitude + joint solutions\n"
                << "# Local frame (OBJ Y-up): +Y = zenith (Earth below), satellite flying +X.\n"
                << "# Sun direction (OBJ Y-up): " << sunlit.sun.x << " " << sunlit.sun.z << " " << -sunlit.sun.y << "\n";
        obj << "mtllib " << m.id << ".mtl\n";
        // Zenith-up local → OBJ Y-up is (x, y, z) → (x, z, −y); the body frame is written as-is.
        auto out = [bodyFrame](glm::dvec3 w) {
            return bodyFrame ? w : glm::dvec3(w.x, w.z, -w.y);
        };
        int vcount = 0, lastComponent = -1, lastMaterial = -1;
        for (const SatTri &t : tris)
        {
            if (t.component != lastComponent)
            {
                obj << "g " << m.components[t.component].name << "\n";
                lastComponent = t.component;
                lastMaterial = -1;
            }
            if (t.material != lastMaterial)
            {
                obj << "usemtl " << m.materials[t.material].name << "\n";
                lastMaterial = t.material;
            }
            const GroupPose &P = gp[t.group];
            const glm::dvec3 dp = satPivotOffset(m.groups, gp, t.group, glm::dvec3(m.components[t.component].pivot));
            for (int k = 0; k < 3; ++k)
            {
                glm::dvec3 w = out(P.R * t.p[k] + P.t + dp);
                obj << "v " << w.x << " " << w.y << " " << w.z << "\n";
            }
            glm::dvec3 nw = out(P.R * t.n);
            obj << "vn " << nw.x << " " << nw.y << " " << nw.z << "\n";
            int ni = vcount / 3 + 1;
            obj << "f " << vcount + 1 << "//" << ni << " " << vcount + 2 << "//" << ni << " " << vcount + 3 << "//"
                << ni << "\n";
            vcount += 3;
        }
    }
    return true;
}
