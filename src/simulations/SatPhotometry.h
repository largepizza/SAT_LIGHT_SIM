#pragma once
// ── SatPhotometry — CPU double-precision photometric evaluator ────────────────────────────────
// Benchmarking milestone M1 (design page: "Satellite Brightness Benchmarking"). One satellite at one
// instant: orbit → attitude → lobes → physical magnitude. It is the CPU mirror of sat_orbit.comp's
// per-satellite chain for geometry-model types (processSatellite() → modelFlux()), and the single
// source of truth for everything that must be MEASURED rather than rendered: SatBench, the in-app
// photometry readout and exports. The GPU-parity readout (M2) checks the two agree.
//
// Hand-mirrored from GLSL, like evalGroupPoses(): keep satOrbitStateAt() in step with satEciAt()/
// processSatellite()'s orbit block, and evalSatPhotometry() with modelFlux() and the shadow /
// earthshine terms above it.
//
// Scope: geometry-model types, plus — for the GPU-parity check (M2) only — a mirror of the legacy
// two-surface model's raw flux (legacyFlux()), whose output is in tuned display units, not a
// physical magnitude. Types whose attitude aims at a ground site (TargetedReflector) need the
// lock-window search's siteIdeal, which the caller must supply.

#include "SatModel.h"

#include <glm/glm.hpp>
#include <array>
#include <limits>
#include <vector>

namespace satphot
{
// Must equal the constants SatelliteSim.cpp and sat_orbit.comp use (SatelliteSim.cpp static_asserts
// its own copies against these).
constexpr double kPi = 3.14159265358979323846;
constexpr double kEarthRadiusM = 6371000.0;
constexpr double kGM = 3.986004418e14;          // m³/s²
constexpr double kOmegaEarth = 7.29211585531e-5; // rad/s: GMST's 360.98564736629 deg per day
constexpr double kGmstJ2000Rad = 280.46061837 * kPi / 180.0; // GMST at J2000.0 (2000-01-01 12:00 UT)
constexpr double kYearSec = 365.25 * 86400.0;
constexpr double kSSOPrecRate = 2.0 * kPi / kYearSec; // rad/s
constexpr double kSunRadiusM = 6.96e8;
constexpr double kAuM = 1.496e11;
constexpr double kEarthAlbedo = 0.3;
constexpr double kSunMagV = -26.74;             // apparent V magnitude of the Sun at 1 AU
// effectFlare per unit (I/r²): the display anchor effectFlare 0.008 ↔ mag 6 (K_FLUX in sat_orbit.comp).
constexpr double kFluxToFlare = 9.979e10;

// Earthshine table axes — must equal EARTH_LUT_* in sat_orbit.comp. Rows: the visible cap's
// half-angle λ0 = acos(R/r) (10° ≈ 70 km … 85° ≈ 67,000 km; clamped outside); columns: cos of the
// Sun's zenith angle at the sub-satellite point, -1..1.
constexpr int kEarthLutLambda = 64;
constexpr int kEarthLutCos = 128;
constexpr double kEarthLutLambdaMinDeg = 10.0;
constexpr double kEarthLutLambdaMaxDeg = 85.0;
constexpr float kEarthLutLnFloor = -60.0f; // ln irradiance stored where no lit ground is visible
} // namespace satphot

// ── Earthshine ────────────────────────────────────────────────────────────────────────────────
// Sunlight reflected by the visible cap of a Lambertian Earth (albedo kEarthAlbedo), as seen from a
// satellite at r = R/rOverD: the vector irradiance Σ L·dΩ·(direction), per unit solar irradiance.
// Each ground point's radiance carries its own Sun cosine, so near the terminator — where every
// twilight observation is made — the lit crescent is dim and off to the Sun's side. `irradiance` is
// what a plate facing `tiltRad` from nadir toward the Sun receives. The integral around each ring of
// the cap is closed-form; the one over the cap's radius is numerical (n steps).
// `sh`, when given (kEarthShTerms values), receives the order-4 spherical-harmonic fit of the cap's
// IRRADIANCE function (SatEarthLight::sh: the plane irradiance for any normal, local frame nadir /
// Sun side), from the same ring integrals (∫μ0·cos kφ dφ, k = 0..4, closed-form).
void earthshineExact(double rOverD, double cosSunZenith, double &irradiance, double &tiltRad, int n = 512,
                     double *sh = nullptr);
// The table sat_orbit.comp reads (float, [λ row * kEarthLutCos + cos column] = (ln irradiance, tilt)),
// and its bilinear lookup exactly as the shader does it.
const std::vector<glm::vec2> &earthshineLut();
// Its companion (earthShA/B/C in sat_orbit.comp): the SH coefficients per entry as RATIOS to the
// vector irradiance, so they interpolate across the table's many decades like the ln column does.
const std::vector<std::array<float, kEarthShTerms>> &earthshineShLut();
void earthshineLookup(double rOverD, double cosSunZenith, double &irradiance, double &tiltRad, double *sh = nullptr);
// Effective source direction: nadir turned `tiltRad` toward the Sun (nadir if the Sun is on the axis).
glm::dvec3 earthshineDirection(glm::dvec3 nadir, glm::dvec3 sun, double tiltRad);
// Everything a lit surface needs from the Earth at a satellite (table lookup): vector irradiance,
// direction, the SH irradiance fit and its frame, and the Earth's angular size as α². rOverD = R/r.
SatEarthLight earthshineLight(glm::dvec3 nadir, glm::dvec3 sun, double rOverD);

// ── Atmospheric extinction along a line of sight ──────────────────────────────────────────────
// Mirror of shaders/include/atmosphere.glsl (see it for the model): molecular (8 km) + aerosol
// (1.2 km) exponential columns via the Chapman function, sharing the sea-level zenith extinction k.
// p: Earth-centred position (m), d: unit direction, L: distance to the target (<= 0: infinity).
double atmColumn(glm::dvec3 p, glm::dvec3 d, double L, double scaleHeightM);
double atmExtinctionMag(glm::dvec3 p, glm::dvec3 d, double L, double k);

// ── Time and frame helpers (shared with SatelliteSim::updatePositions) ────────────────────────
// Time is seconds since J2000 (the sim's simDayJ2000·86400 + simSecInDay).
//
// The Earth rotation angle is Greenwich mean sidereal time: kGmstJ2000Rad + kOmegaEarth·t (IAU 1982,
// linear part), so sim time is UTC (UT1, within the ~1 s this ignores). Until 2026-10-03 it was
// kOmegaEarth·t alone: self-consistent, but every place on Earth saw the sky ~5.3 h off its real UTC
// (the Jan 31 / Jul 13 2037 eclipses over Australia happened over the Atlantic / southern Africa).
double earthRotationAngle(double tJ2000);
// The Moon's geocentric position in ECI (m): Meeus ch. 47's main periodic terms (14 in longitude, 7 in
// latitude, 10 in distance; ~0.05 deg, a few minutes in eclipse timing), mean ecliptic and equinox of date
// like sunDirEciAt. It was a two-body ellipse (no evection or variation: up to ~2 deg and hours off).
glm::dvec3 moonGeoEciAt(double tJ2000);
// Low-accuracy almanac Sun direction in ECI (the formula updatePositions() has always used).
glm::dvec3 sunDirEciAt(double tJ2000);
// The Sun's distance (AU), the same almanac's series.
double sunDistAuAt(double tJ2000);
// Observer position in ECI (m) for an Earth-fixed unit direction and distance from Earth's centre.
glm::dvec3 observerEciAt(glm::dvec3 obsDirEcef, double radiusM, double tJ2000);

// ── Orbit ─────────────────────────────────────────────────────────────────────────────────────
// A circular orbit in the sim's convention, all angles at t = 0 (J2000). Built from the sim's own
// SatOrbit record (floats promoted, so the numbers are the app's) or directly for a benchmark.
struct SatOrbitElems
{
    double raan = 0.0;       // rad; for SSO (alignTerminator) the value at raanAnchorT
    double incl = 0.0;       // rad
    double u0 = 0.0;         // argument of latitude at t = 0, rad
    double rSatM = satphot::kEarthRadiusM + 550000.0;
    double meanMot = 0.0;    // rad/s; 0 = derive from rSatM
    bool sso = false;        // RAAN precesses at kSSOPrecRate from raanAnchorT
    double raanAnchorT = 0.0;
    double tumbleRate = 0.0; // rad/s
    double tumblePhase = 0.0;
    glm::dvec3 tumbleAxis{0.0, 0.0, 1.0};
    // Formation ring member: the elements above are the CLUSTER CENTRE's; the member adds the
    // Clohessy-Wiltshire offset x = P cos u - Q sin u (radial), y = -2 (P sin u + Q cos u)
    // (along-track), z = K x (cross-track). See SatOrbit::formP (SatelliteSim.h).
    bool formation = false;
    double formP = 0.0, formQ = 0.0, formK = 0.0;
    // A Keplerian pool record (Kessler: a dead satellite or a fragment, 2026-10-16): eccentric, with
    // secular rates. u0 is then the MEAN ANOMALY, raan / argp the values at t = 0 (J2000) extrapolated
    // backwards, meanMot the mean anomaly rate and rSatM the semi-major axis. Mirrors sat_orbit.comp's
    // keplerState(); the rates and angles are the record's floats, promoted, as the GPU sees them.
    bool kepler = false;
    double ecc = 0.0;
    double argp = 0.0;
    double argpDot = 0.0, raanDot = 0.0;
    bool forceTumble = false; // a dead satellite: the root group tumbles whatever its law
    // A dead ROSTER satellite (2026-12-15, SatelliteSim::orbitElemsOf): its tumble starts from the pose it flew at
    // deadT0 (J2000 s, the whole second it is drawn dead from), deadDelta the absolute tumble phase then
    // (AttGeometry::deadOp, satDeadAttitude). false = a pool record's forced tumble (the old free tumble frame).
    bool deadOp = false;
    double deadT0 = 0.0, deadDelta = 0.0;
    bool restJoints = false;  // a train raising in the "open book" configuration (launches): joints at rest
    // ... leaving it (2026-12-10, SatModel::openBookBelowM): from restEaseT0 the joints go from rest to their law's
    // angle over restEaseDur, a smoothstep of the progress (satRestEaseAt). restEaseDur 0 = at rest. sat_orbit.comp
    // reads the same from a launch record's tumble words (flag bit 27).
    double restEaseT0 = 0.0, restEaseDur = 0.0;
    // A satellite unfolding after its release (launches, 2026-10-19): its stowable parts (SatComponent::stow) go from
    // stowed to deployed as the progress clamp((t - unfoldT0) / unfoldDur, 0, 1) goes 0 -> 1 (satUnfoldAt).
    // unfoldDur 0 = deployed. sat_orbit.comp reads the same from a launch record's tumble words (flag bit 26).
    double unfoldT0 = 0.0, unfoldDur = 0.0;
    // The deployment era (2026-10-21): a station's parts exist from their build dates (SatComponent::sinceDays);
    // false = every part (the era off, or no dated parts). sat_orbit.comp reads the header's buildDays.
    bool buildByDate = false;
    double areaScale = 1.0;   // flux multiplier (a fragment against its type's model)
    // A transient object picked on screen (a rocket stage, a re-entry fireball: SatelliteSim's selTransient):
    // position, velocity and acceleration at fixT0, extrapolated quadratically. Rewritten every frame.
    bool fixedState = false;
    glm::dvec3 fixPos{0.0}, fixVel{0.0}, fixAcc{0.0};
    glm::dvec3 fixAxis{0.0}; // nonzero: the body axis the attitude's "velocity" target takes (a rocket's thrust axis)
    float engineGlow = 0.0f; // a rocket stage's engines burning (0..1): the mesh draws its nozzles' insides lit
    double fixT0 = 0.0;
    // Attitude override (launches, 2026-10-20; satAttOverride): the root group's body -> ECI rotation is attQ at attT0,
    // turning at attOmega (ECI, rad/s) — a satellite stowed in its dispenser, then free after its release with a
    // little tip-off rate — and, from attSlewT0 over attSlewDur, eased into its attitude law (the satellite's own
    // control acquiring nadir). attSlewDur 0 = held for good (a rocket stage, a fairing half). CPU only: the GPU's
    // point of a just-released satellite keeps the law's attitude.
    bool attFix = false;
    glm::dquat attQ{1.0, 0.0, 0.0, 0.0};
    glm::dvec3 attOmega{0.0};
    double attT0 = 0.0, attSlewT0 = 0.0, attSlewDur = 0.0;
};

// The attitude override at t (SatOrbitElems::attFix): the weight of the fixed rotation (0 = the law alone) and that
// rotation, body -> ECI. The callers put it in AttGeometry::fixW / fixR in their own world frame.
// A dead roster satellite's attitude inputs at t (SatOrbitElems::deadOp -> AttGeometry::deadOp; evalGroupPoses).
inline void satDeadAttitude(const SatOrbitElems &e, double tJ2000, AttGeometry &geo)
{
    geo.deadOp = e.forceTumble && e.deadOp;
    if (!geo.deadOp)
        return;
    geo.deadTau = std::max(0.0, tJ2000 - e.deadT0);
    geo.deadRate = e.tumbleRate;
    geo.deadDelta = e.deadDelta;
    geo.deadMeanMot = e.meanMot > 0.0 ? e.meanMot : std::sqrt(satphot::kGM / (e.rSatM * e.rSatM * e.rSatM));
}

inline double satAttOverride(const SatOrbitElems &e, double tJ2000, glm::dmat3 &R)
{
    if (!e.attFix)
        return 0.0;
    double w = 1.0;
    if (e.attSlewDur > 0.0)
    {
        const double x = (tJ2000 - e.attSlewT0) / e.attSlewDur;
        const double c = x < 0.0 ? 0.0 : x > 1.0 ? 1.0 : x;
        w = 1.0 - c * c * (3.0 - 2.0 * c);
        if (w <= 0.0)
            return 0.0;
    }
    const glm::dvec3 rv = e.attOmega * (tJ2000 - e.attT0);
    const double ang = glm::length(rv);
    glm::dquat q = e.attQ;
    if (ang > 1e-12)
        q = glm::angleAxis(ang, rv / ang) * q;
    R = glm::mat3_cast(glm::normalize(q));
    return w;
}

struct SatOrbitState
{
    glm::dvec3 posEci{0.0};  // m
    glm::dvec3 nadir{0.0, 0.0, -1.0};
    glm::dvec3 velocity{1.0, 0.0, 0.0}; // unit along-track
    double tumbleAngle = 0.0;
    glm::dvec3 velEci{0.0};  // m/s, the full velocity (Kessler: collisions, breakups)
};
SatOrbitState satOrbitStateAt(const SatOrbitElems &e, double tJ2000);
// The unfolding progress (0 stowed .. 1 deployed) of a satellite at t (SatOrbitElems::unfoldT0 / unfoldDur).
inline double satUnfoldAt(const SatOrbitElems &e, double tJ2000)
{
    if (e.unfoldDur <= 0.0)
        return 1.0;
    const double p = (tJ2000 - e.unfoldT0) / e.unfoldDur;
    return p < 0.0 ? 0.0 : p > 1.0 ? 1.0 : p;
}
// The share of the joints' law angle of a satellite in the open book at t (AttGeometry::restEase): 0 at rest, easing
// to 1 (SatOrbitElems::restEaseT0 / restEaseDur; sat_orbit.comp gJointsLaw). Without restJoints the law (1).
inline double satRestEaseAt(const SatOrbitElems &e, double tJ2000)
{
    if (!e.restJoints)
        return 1.0;
    if (e.restEaseDur <= 0.0)
        return 0.0;
    double p = (tJ2000 - e.restEaseT0) / e.restEaseDur;
    p = p < 0.0 ? 0.0 : p > 1.0 ? 1.0 : p;
    return p * p * (3.0 - 2.0 * p);
}

// ── Ground-site mirror aim (TargetedReflector / SunReflectGroundSite) ─────────────────────────
// The CPU mirror of sat_orbit.comp's ground-site block, in double: each satellite picks a target
// per fixed sim-time lock window (offset per satellite by a hash of its index), the argmax of an
// integer hash over the night-side sites it sees above minElevSin at that window's START; the mirror
// eases from the previous window's aim to the live ideal at maxRateDegPerSec. A pure function of
// (sim time, satellite index), like the GPU. Keep it in step with that block, findWinner(),
// nearFallbackIdeal() and idealTowards().
struct SatGroundSiteAim
{
    std::vector<glm::dvec4> targetsEcef; // xyz = unit ECEF direction, w = ground radius (m)
    std::vector<double> targetWeight;    // per-target demand weight (solar capacity > daylight > pin; 1.0 if empty)
    double lockWindowS = 45.0;           // reflectorLockWindowS
    double maxRateDegPerSec = 0.75;      // mirrorMaxRateDegPerSec
    double minElevSin = 0.0;             // sin(reflectorMinElevDeg)
};
struct SatGroundSiteResult
{
    glm::dvec3 ideal{0.0, 0.0, -1.0}; // mirror normal, ECI (unit)
    int target = -1;                  // this window's site, -1 = none beam-worthy (fallback aim)
    // The lock window holding tJ2000 (the trace refines a turn from these, satGroundSiteIdealInWindow):
    int prevTarget = -1;              // the previous window's site (-1: it was stowed)
    double windowStartT = 0.0;        // sim time the window began
    double slewS = 0.0;               // the turn from prevTarget's aim to target's, at maxRateDegPerSec
    glm::dvec3 startAim{0.0, 0.0, -1.0}; // the aim the turn starts from (at windowStartT)
};
SatGroundSiteResult satGroundSiteIdeal(const SatGroundSiteAim &aim, const SatOrbitElems &orbit, uint32_t satIndex,
                                       double tJ2000, const glm::dvec3 &sunDirEci);
// The same aim at another time t inside the window `w` describes (w from satGroundSiteIdeal), without the
// two target searches: cheap enough to scan a turn finely. Equal to satGroundSiteIdeal(t).ideal to rounding.
glm::dvec3 satGroundSiteIdealInWindow(const SatGroundSiteAim &aim, const SatOrbitElems &orbit,
                                      const SatGroundSiteResult &w, double tJ2000, const glm::dvec3 &sunDirEci);

// ── Photometry ────────────────────────────────────────────────────────────────────────────────
struct SatPhotInputs
{
    glm::dvec3 sunDirEci{1.0, 0.0, 0.0};
    glm::dvec3 obsEci{satphot::kEarthRadiusM, 0.0, 0.0};
    double flareTiltRad = 0.0;          // global flare-mitigation tilt (FlareMitigationTilt joints)
    bool hasSiteIdeal = false;          // SunReflectGroundSite aim, if the caller computed it
    glm::dvec3 siteIdeal{0.0};
    double mirrorBoost = 300.0;         // legacy model only (the Photometry slider)
};

// The legacy two-surface model's per-type parameters (SatelliteType's primary/secondary surfaces,
// diffuse floor, mirror fraction and cross-section). Normals are in their group's body frame.
struct LegacyReflectance
{
    int surfGroup0 = 0, surfGroup1 = 0;
    glm::dvec3 surfNormal0{0.0, 0.0, 1.0}, surfNormal1{0.0, 0.0, 1.0};
    double specExp0 = 0.0, specExp1 = 0.0, w1 = 0.0, diffuse = 0.0, mirrorFrac = 0.0;
    double crossSection = 1.0; // sqrt(area_m² / 10)
};

struct SatPhotResult
{
    bool supported = true;      // false: the type aims at a ground site and no siteIdeal was given
    SatOrbitState orbit;
    double rangeM = 0.0;
    double sinElevation = 0.0;  // above the observer's geocentric horizon (up = obsEci direction)
    double phaseAngleRad = 0.0; // angle at the satellite between Sun and observer (0 = fully lit)
    double offSpecularRad = 0.0; // angle between the observer and the Sun's mirror image in a nadir-
                                 // facing plate — provisional flare-curve definition (design page)
    double litFactor = 0.0;     // Earth-shadow factor, 1 = full sunlight
    double earthIrradiance = 0.0; // earthshine (vector) irradiance as a fraction of sunlight (earthshineLookup)
    glm::dvec3 earthDir{0.0};     // its effective source direction (earthshineDirection)
    SatEarthLight earth;          // the whole earthshine light (SH diffuse + specular source)
    double intensitySun = 0.0;  // I from the Sun per unit irradiance, before litFactor (m² sr⁻¹)
    double intensityEarth = 0.0; // I from the lit Earth, per unit SOLAR irradiance (already × earthshine)
    double intensity = 0.0;     // intensitySun·litFactor + intensityEarth
    int dominantLobe = -1;      // brightest lobe under sunlight (-1: none lit)
    // Above-atmosphere apparent magnitude at the actual range, and reduced to 1000 km. +inf when dark.
    double magnitude = std::numeric_limits<double>::infinity();
    double magnitude1000 = std::numeric_limits<double>::infinity();
    // sat_orbit.comp's raw flux before brightnessScale: K_FLUX·I/r² for a model, or the legacy
    // model's value in its own tuned units (magnitudes then stay +inf — they are not physical).
    double flareUnits = 0.0;
    bool legacy = false;
};

// The geometry half of evalSatPhotometry (2026-12-01, split out for the lobe explorer's map, SatLobeMap): the orbit,
// the viewing geometry, the Earth's shadow, the earthshine light and the posed attitude groups. `r` carries orbit,
// rangeM, sinElevation, phaseAngleRad, offSpecularRad, litFactor, earth*, and supported (false: a ground-site type
// without its aim, and then `poses` is empty). Every consumer that needs these takes them from here.
struct SatPhotGeometry
{
    SatPhotResult r;
    glm::dvec3 sun{1.0, 0.0, 0.0}; // unit, toward the Sun (the inputs' frame, ECI)
    glm::dvec3 o{0.0, 0.0, 1.0};   // unit, satellite -> observer
    std::vector<GroupPose> poses;  // every attitude group, posed (empty when !r.supported)
    double rOverD = 0.0;           // sin of the Earth's angular radius from the satellite
    double unfold = 1.0;           // satUnfoldAt
    double buildDays = 1e30;       // a station built module by module: days since J2000, else 1e30
};
SatPhotGeometry satPhotGeometry(const std::vector<AttitudeGroup> &groups, const SatOrbitElems &orbit, double tJ2000,
                                const SatPhotInputs &in);

// Solar-array power (2026-12-07): the share of a Sun-facing array's power a model's Sun-tracking array makes now. The
// array is the first group whose joint tracks the Sun; its tracked vector, carried through every joint of the chain below
// it (a "limit_deg" clamp, the flare-mitigation tilt), is dotted with the Sun and scaled by the Earth-shadow factor.
// -1 when the type has no Sun-tracking joint (or `g` has no poses).
double satArrayPowerFrac(const std::vector<AttitudeGroup> &groups, const SatPhotGeometry &g);

// Evaluates one satellite. Geometry model: `lobes` non-empty (SatelliteType::lobes, or a SatModel's
// bakeSatLobes()). Otherwise `legacy` must be given and the legacy two-surface flux is mirrored.
// `occ` (Phase 3b, buildSatOcclusion) adds occlusion between parts: sunlight needs both rays clear,
// earthshine only the observer ray (Earth is too broad a source for one shadow ray).
SatPhotResult evalSatPhotometry(const std::vector<AttitudeGroup> &groups, const std::vector<GpuSatLobe> &lobes,
                                const SatOrbitElems &orbit, double tJ2000, const SatPhotInputs &in,
                                const LegacyReflectance *legacy = nullptr, const SatOcclusion *occ = nullptr);

// Magnitude conversions (design page, "Photometric conventions").
double satMagnitudeFromIntensity(double intensity, double rangeM); // +inf when intensity <= 0
double satMagnitudeTo1000km(double mag, double rangeM);
