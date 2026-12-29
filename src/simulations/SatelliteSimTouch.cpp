// SatelliteSimTouch.cpp — the view's fingers and the phone's attitude (docs: web/MOBILE.md "Touch and the gyroscope").
//
// phone::events() has every finger's moves; those the UI owns are left out here. What the others do:
//   one finger      looks: the sky or ground under it stays under it (touchGrab), with a short coast after a flick
//   two fingers     pinch: the field of view, about the point between them; turned: roll, where nothing levels the horizon;
//                   both moved the same way: the eye flies across the picture, the ground staying under the fingers
//   tap             selects (touchPick: the nearest bright one within a fingertip, again: the next); twice: the usual zoom
//   long press      a satellite's details, or the name of the place on the ground there
// Beside an object (Go to) one finger and two moved fingers turn the camera round it and a pinch changes the distance.
// The gyroscope (phone::controls().gyro) sets the whole orientation every frame; a drag then turns only the heading, which
// is how a wrong compass is put right. Every camera move goes through the rig's setters (SatelliteSimCamera.cpp).
// The stick, climb and boost (phone::controls()) enter the keyboard's own movement code (touchControls()).
#include "../AudioSystem.h"
#include "../Harness.h"
#include "../PhoneInput.h"
#include "SatelliteSim.h"

#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <cmath>

namespace
{
// Distances in CSS pixels (about 1/160 inch), times in seconds.
constexpr float kSlopPx = 10.0f;        // a finger that moved less has not moved
constexpr float kSlopTrackPx = 28.0f;   // ... to let go of a tracked satellite
constexpr double kTapS = 0.35, kTwiceS = 0.30, kLongS = 0.55;
constexpr float kPickPx = 24.0f;        // how far from a tap a satellite may be
constexpr float kAgainPx = 16.0f;       // a tap this near the last one asks for the next satellite there
constexpr double kAgainS = 8.0;
constexpr double kCoastTauS = 0.22;     // a flick's coast dies away in this time
constexpr float kCoastMinPx = 90.0f, kCoastMaxPx = 2600.0f;
constexpr float kPinchPx = 14.0f, kPanPx = 14.0f, kTwistDeg = 9.0f; // what decides what two fingers do
constexpr double kLevelledAglM = 20000.0; // the compass is believed below this; higher up the heading is kept
constexpr double kPiD = 3.14159265358979323846, kEarthRadius = satphot::kEarthRadiusM;

void enuOf(const glm::dvec3 &up, glm::dvec3 &E, glm::dvec3 &N)
{
    const double h = std::sqrt(up.x * up.x + up.y * up.y);
    const double c = h > 1e-9 ? up.x / h : 1.0, s = h > 1e-9 ? up.y / h : 0.0;
    E = {-s, c, 0.0};
    N = {-up.z * c, -up.z * s, h};
}
double wrapPi(double a) { return std::remainder(a, 2.0 * kPiD); }
// The heading of an attitude (its look's, near the vertical the picture's top, as SatelliteSim::camFacing), radians from north.
double headingOf(const glm::dquat &q)
{
    const glm::dvec3 l = q * glm::dvec3(0, 0, -1), u = q * glm::dvec3(0, 1, 0);
    const double flat = std::hypot(l.x, l.y);
    const glm::dvec3 g = l + (-l.z) * (1.0 - glm::smoothstep(0.1, 0.35, flat)) * u;
    return std::atan2(g.x, g.y);
}
} // namespace

struct SatelliteSim::TouchCam
{
    struct Finger { int id; glm::vec2 pos, start; double t0; };
    double held = 0;                 // how long the finger has rested, in frames seen: after a stalled frame its moves are still to come
    std::vector<Finger> f;           // the view's fingers, oldest first (more than two: the others wait)
    enum class Mode { None, Wait, Look, Two, Pinch, Fly, Held } mode = Mode::None; // Held: a long press was answered
    bool multi = false;              // since the last time no finger was down, there were two
    bool stoppedCoast = false;       // the finger came down on a moving view: it stops it and selects nothing
    glm::vec2 look{0};               // where the look finger was applied last
    glm::vec2 a{0}, b{0}, a0{0}, b0{0}; // the two fingers, as applied last and as they came down
    bool twisting = false;
    double twistSum = 0;
    std::vector<std::pair<double, glm::vec2>> trail; // the look finger's last moments, for the coast
    glm::vec2 coast{0}, coastAt{0};  // framebuffer pixels a second
    bool coastOrbit = false;
    // taps
    glm::vec2 tapAt{0};
    double tapT = -100, againT = -100;
    glm::vec2 againAt{0};
    std::vector<int> again;          // satellites this spot has already given
    struct Asked { bool press; glm::vec2 p; double now; SkyCamera cam; glm::dvec3 ray; }; // the view as it was touched
    std::vector<Asked> asked;        // taps and long presses whose list of satellites is on its way (pickListAsk)
    // the way back to the usual zoom
    bool homing = false;
    double homeFov = 0, homeDist = 0;
    // following: bring the object back to the middle
    bool centre = false;
    // gyroscope
    bool gyroAsked = false, gyroLive = false, gyroNorth = false;
    bool compass = false;            // the picture's north is the compass's (else: the heading it had when it began)
    glm::dquat att{1, 0, 0, 0};      // smoothed, before the heading offset
    double heading = 0;              // added to the sensor's (radians, clockwise seen from above)
    double headingUser = 0;          // ... of it, what drags put right: kept while the app runs
    // Go to with the gyroscope on: the axes the attitude is read in (east, north, up, on the Earth) stay those of the place
    // it began from, so the eye's journey does not turn the view; else they are the local ones under the eye.
    bool axesHeld = false, rode = false; // rode: the last frame was beside an object, or on the way
    glm::dmat3 axes{1.0};
    glm::dvec3 axesEye{0, 0, 1};     // where the eye was then (free again: the axes go along with it)
    double ease = 0;                 // seconds left of easing onto the sensor
    bool level = false;              // the gyroscope went off with the picture tilted: bring it level
    std::array<int, 6> before{};     // the selection before the last tap: the second of two quick ones puts it back
    double emptyT = -100;            // a tap on empty sky, told to the interface once no second one follows
    // what happened, for the harness
    std::string last, picked;
    glm::dvec3 grab{0};              // what the finger (or the middle of two) took hold of
    int taps = 0;
};

SatelliteSim::TouchCam &SatelliteSim::touchCam()
{
    if (!touchCam_)
        touchCam_ = std::make_shared<TouchCam>();
    return *touchCam_;
}

phone::Controls SatelliteSim::touchControls() const
{
    phone::Controls c;
    if (!phone::active() || cineActive())
        return c;
    c = phone::controls();
    c.move += touchHeld_.move; // (harness `touch move`)
    c.climb += touchHeld_.climb;
    c.boost = c.boost || touchHeld_.boost;
    const float l = glm::length(c.move);
    if (l > 1.0f)
        c.move /= l;
    c.climb = std::clamp(c.climb, -1.0f, 1.0f);
    return c;
}

bool SatelliteSim::touchGyroLive() const { return touchCam_ && touchCam_->gyroLive; }

float SatelliteSim::touchFocalPx(double fovDeg) const
{
    return ctx_ ? (float)(ctx_->swapExtent.height * 0.5 / std::tan(glm::radians(fovDeg) * 0.5)) : 1000.0f;
}

glm::dvec3 SatelliteSim::touchRay(const glm::vec2 &p, double focalPx) const
{
    const double x = (p.x - ctx_->swapExtent.width * 0.5) / focalPx, y = (ctx_->swapExtent.height * 0.5 - p.y) / focalPx;
    return glm::normalize(camFwd + x * glm::normalize(camRightEcef()) + y * camUp);
}

// Turns the camera so that what was at p0 (at focal length f0) is at p1 (at f1). In the rig's two turns: about the axis camYaw
// uses, then up or down; both are solved exactly, so the point stays under the finger at any height of the look. Close to
// the zenith and the nadir no small turn can do that (the sky would spin): there each turn stops at a few times the
// finger's own angle. headingOnly: only the turn about the axis (the gyroscope has the rest, and a hand's roll with it: both
// directions are read from the camera as it is held).
double SatelliteSim::touchGrab(const glm::vec2 &p0, double f0, const glm::vec2 &p1, double f1, bool headingOnly)
{
    const bool level = camLevelActive() || headingOnly;
    const glm::dvec3 d = touchRay(p0, f0), d1 = touchRay(p1, f1);
    const double finger = std::atan2(glm::length(glm::cross(d, d1)), glm::dot(d, d1));
    if (finger < 1e-9)
        return 0.0;
    // The axis, and the look's flat direction and right about it.
    const glm::dvec3 A = level ? camEyeDir : camUp;
    const glm::dvec3 H = level ? camFacing() : camFwd, R = glm::normalize(glm::cross(H, A));
    const double el0 = level ? glm::radians(camElDeg()) : 0.0;
    if (headingOnly)
        return std::clamp(wrapPi(std::atan2(glm::dot(d, R), glm::dot(d, H)) - std::atan2(glm::dot(d1, R), glm::dot(d1, H))), -5.0 * finger, 5.0 * finger);
    double r = (p1.x - ctx_->swapExtent.width * 0.5) / f1, u = (ctx_->swapExtent.height * 0.5 - p1.y) / f1;
    const double n = std::sqrt(r * r + u * u + 1.0), fw = 1.0 / n;
    r /= n;
    u /= n;
    // The finger's ray has the height u cos(el) + fw sin(el) above the axis's plane: that must be d's.
    const double m = std::hypot(u, fw);
    double el1 = std::asin(std::clamp(glm::dot(d, A) / m, -1.0, 1.0)) - std::atan2(u, fw);
    el1 = el0 + std::clamp(el1 - el0, -2.0 * finger, 2.0 * finger);
    if (level)
        el1 = std::clamp(el1, -std::max(glm::radians(89.0), -el0), std::max(glm::radians(89.0), el0));
    double yaw = wrapPi(std::atan2(glm::dot(d, R), glm::dot(d, H)) - std::atan2(r, fw * std::cos(el1) - u * std::sin(el1)));
    yaw = std::clamp(yaw, -5.0 * finger, 5.0 * finger); // (+ = to the right)
    camYaw(-yaw);
    camPitch(glm::degrees(el1 - el0));
    return yaw;
}

// The eye slides across the picture so that the ground (or, with none in view, what is as far away as the ground below)
// follows the fingers: by their movement in pixels.
void SatelliteSim::touchFly(const glm::vec2 &dPx)
{
    const double R = (double)kEarthRadius, h = std::max((double)obsHeightOffset, 0.0);
    const float g = (terrainFrameMapped && (debugDisableMask & 1024u) == 0 && std::isfinite(terrainFrameMapped[1])) ? terrainFrameMapped[1] : obsTerrainH;
    const double floorH = std::max(0.0, (double)g), h0 = std::max(h, floorH), agl = std::max(h0 - floorH, 2.0);
    // How far away the picture's middle is: the ground there, at most a few heights off.
    double dist = 4.0 * agl;
    const double b = glm::dot(camFwd, camEyeDir) * (R + h0), c = (R + h0) * (R + h0) - (R + floorH) * (R + floorH), disc = b * b - c;
    if (disc > 0.0 && -b - std::sqrt(disc) > 0.0)
        dist = std::min(dist, -b - std::sqrt(disc));
    dist = std::max(dist, 10.0);
    glm::dvec3 step = (-(double)dPx.x * glm::normalize(camRightEcef()) + (double)dPx.y * camUp) * (dist / touchFocalPx(camera.fovYDeg));
    // The look is carried round the Earth with the eye, which turns the ground back by h / (R + h) of the way.
    const glm::dvec3 radial = glm::dot(step, camEyeDir) * camEyeDir;
    step = radial + (step - radial) * ((R + h0) / R);
    const double inward = -glm::dot(step, camEyeDir), maxIn = 0.5 * agl;
    if (inward > maxIn)
        step += camEyeDir * (inward - maxIn);
    const glm::dvec3 np = camEyeDir * (R + h0) + step;
    const double nr = glm::length(np);
    const bool keepLook = inertialActive && inertialHold; // (held on the stars: only the eye moves, as inertialFly)
    const glm::dvec3 held = camFwd;
    camSetEyeDir(np / nr);
    if (keepLook)
        camSetLookDir(held);
    obsHeightOffset = (float)std::clamp(nr - R, floorH, (double)kMaxObsHeightM);
}

// Round the followed object, which stays in the middle: the side facing the camera follows the finger.
void SatelliteSim::touchOrbit(const glm::vec2 &dPx)
{
    const double len = glm::length(followOffset);
    if (!followActive || followFlight != 0 || len < 0.01)
        return;
    const double k = kPiD / std::max(1.0, (double)std::min(ctx_->swapExtent.width, ctx_->swapExtent.height)); // half a turn across the short side
    double az = std::atan2(followOffset.y, followOffset.x), el = std::asin(std::clamp(followOffset.z / len, -1.0, 1.0));
    // (T x R x N: seen from outside, +N is to the left of +T, so an anticlockwise turn moves the camera to its right)
    az += glm::dot(glm::cross(followBasisT, followBasisN), followBasisR) >= 0.0 ? -dPx.x * k : dPx.x * k;
    const double top = glm::radians(86.0);
    el = std::clamp(el + dPx.y * k, -std::max(top, -el), std::max(top, el));
    const auto to = [this]() { return -glm::normalize(followOffset.x * followBasisT + followOffset.y * followBasisN + followOffset.z * followBasisR); };
    const glm::dvec3 was = to();
    followOffset = len * glm::dvec3(std::cos(el) * std::cos(az), std::cos(el) * std::sin(az), std::sin(el));
    // The view turns by what the eye has gone round, in the same frame. (Left to the easing back alone it was 0.1 s late: the
    // object trailed the finger for as long as it moved.) With the aim on updateFollow points it.
    if (!followAimLock && !touchCam().gyroLive)
        camSetLookDir(glm::mat3_cast(glm::normalize(glm::dquat(was, to()))) * camFwd, 89.0);
    touchCam().centre = !touchCam().gyroLive; // (looking about with the gyroscope, the aim off: the phone points the view)
}

void SatelliteSim::touchGyroTurn(double rad)
{
    TouchCam &t = touchCam();
    t.heading = wrapPi(t.heading + rad);
    if (t.compass)
        t.headingUser += rad;
}

// A tap's selection. The scene's own pick order, with its pixels as CSS pixels and a fingertip's reach for satellites; a tap
// on the same spot again takes the next satellite there (the ones it has given are left out), then starts over.
std::string SatelliteSim::touchPick(const glm::vec2 &p)
{
    TouchCam &t = touchCam();
    const float d = phone::density(), W = ctx_->swapExtent.width / d, H = ctx_->swapExtent.height / d;
    const double now = phone::clock();
    const bool again = now - t.againT < kAgainS && glm::length(p - t.againAt) < kAgainPx * d;
    if (!again)
        t.again.clear();
    TouchPick tp;
    tp.radiusPx = kPickPx;
    tp.toCss = 1.0f / d;
    tp.skip = again ? &t.again : nullptr;
    touchPick_ = &tp;
    std::string hit;
    if (again && !t.picked.empty())
        hit = pickAndSelectAt(p.x / d, p.y / d, W, H, true);
    if (hit.empty())
    {
        t.again.clear();
        hit = pickAndSelectAt(p.x / d, p.y / d, W, H);
    }
    touchPick_ = nullptr;
    if (hit == "satellite")
        t.again.push_back(selectedSatIndex);
    t.againT = now;
    t.againAt = p;
    return t.picked = hit;
}

// now: when the finger lifted, by the event's own time (the frame that hears of it may be a tenth of a second later).
void SatelliteSim::touchTap(const glm::vec2 &p, double now)
{
    TouchCam &t = touchCam();
    const float d = phone::density();
    if (phoneFadedBarTap(p.x / d, p.y / d))
    {
        t.last = "bar";
        return;
    }
    const bool twice = now - t.tapT < kTwiceS && glm::length(p - t.tapAt) < 30.0f * d;
    t.tapT = now;
    t.tapAt = p;
    ++t.taps;
    t.emptyT = -100;
    const auto selection = [this]() { return std::array<int, 6>{selectedSatIndex, selectedPlanetIndex, selectedCometIndex, selectedStarIndex, selectedMoonBase, selectedMoon ? 1 : 0}; };
    const auto select = [this](const std::array<int, 6> &s) {
        selectedSatIndex = s[0], selectedPlanetIndex = s[1], selectedCometIndex = s[2], selectedStarIndex = s[3], selectedMoonBase = s[4], selectedMoon = s[5] != 0;
    };
    if (twice)
    {
        // Twice: the usual zoom (the followed object's usual distance too), and north from the compass again. The usual
        // zoom is the shorter side's angle, so the world has the same size on the screen whichever way it is held.
        const double side = followActive ? 50.0 : 60.0, tall = std::max(1.0, (double)ctx_->swapExtent.height / std::max(1u, ctx_->swapExtent.width));
        const double home = std::min((double)SkyCamera::kMaxFovDeg, glm::degrees(2.0 * std::atan(std::tan(glm::radians(side) * 0.5) * tall)));
        const bool dist = followActive && followFlight == 0 && followDefaultDist > 0.0 && std::abs(std::log(std::max(glm::length(followOffset), 0.01) / followDefaultDist)) > 0.05;
        const bool turned = t.gyroLive && t.headingUser != 0.0;
        if (std::abs(camera.fovYDeg - home) > 0.03 * home || dist || turned)
        {
            t.homing = true;
            t.homeFov = home;
            t.homeDist = dist ? followDefaultDist : 0.0;
            if (turned)
                t.heading -= t.headingUser, t.headingUser = 0.0, t.ease = 0.4;
            t.tapT = -100;
            if (t.asked.empty())
                select(t.before); // (the first of the two took whatever was there)
            t.asked.clear();      // (or has not yet)
            t.last = "home";
            return;
        }
    }
    t.last = "tap";
    touchAsk(false, p, now);
}

void SatelliteSim::touchLongPress(const glm::vec2 &p)
{
    TouchCam &t = touchCam();
    phone::buzz(12);
    t.last = "press";
    touchAsk(true, p, phone::clock());
}

// What a tap or a long press took is known when the list of what was drawn is here (pickListAsk), two frames on.
void SatelliteSim::touchAsk(bool press, const glm::vec2 &p, double now)
{
    TouchCam &t = touchCam();
    t.asked.push_back({press, p, now, camera, touchRay(p, touchFocalPx(camera.fovYDeg))});
    if (!pickListAsk())
        touchAnswer();
}

void SatelliteSim::touchAnswer()
{
    TouchCam &t = touchCam();
    const std::vector<TouchCam::Asked> asked = std::move(t.asked);
    t.asked.clear();
    for (const TouchCam::Asked &q : asked)
    {
        const SkyCamera now = camera;
        camera = q.cam; // (the view may have turned on since)
        if (q.press)
            touchPressed(q.p, q.ray);
        else
            touchTapped(q.p, q.now);
        camera = now;
    }
    pickListDrop();
}

void SatelliteSim::touchTapped(const glm::vec2 &p, double now)
{
    TouchCam &t = touchCam();
    t.before = {selectedSatIndex, selectedPlanetIndex, selectedCometIndex, selectedStarIndex, selectedMoonBase, selectedMoon ? 1 : 0};
    if (touchPick(p).empty())
    {
        if (followActive) // beside an object, a tap past it does not let go of it
            selectedSatIndex = t.before[0], selectedPlanetIndex = t.before[1], selectedCometIndex = t.before[2], selectedStarIndex = t.before[3], selectedMoonBase = t.before[4], selectedMoon = t.before[5] != 0;
        t.emptyT = now;
    }
    else
        phoneSkyTap(true);
}

void SatelliteSim::touchPressed(const glm::vec2 &p, const glm::dvec3 &ray)
{
    TouchCam &t = touchCam();
    t.again.clear();
    t.againT = -100;
    if (touchPick(p) == "satellite" && selectedSatIndex >= 0 && selectedSatIndex < (int)satOrbits.size() && meshRendererInit &&
        meshRenderer.typeMesh((int)satOrbits[selectedSatIndex].typeIdx))
    {
        const SatOrbit &o = satOrbits[selectedSatIndex];
        openModelViewer((int)o.typeIdx, satTypes[o.typeIdx].name.c_str(), o.altM, selectedSatIndex);
        t.last = "details";
        return;
    }
    t.last = "press";
    if (!t.picked.empty())
    {
        phoneSkyTap(true);
        return;
    }
    // The ground there (a sphere of the ground's height under the eye): the place nearest to it.
    const double R = (double)kEarthRadius + std::max(0.0, (double)obsTerrainH), r = (double)kEarthRadius + std::max({(double)obsHeightOffset, (double)obsTerrainH, 0.0}) + 2.0;
    const double b = glm::dot(ray, camEyeDir) * r, disc = b * b - (r * r - R * R);
    if (disc <= 0.0 || -b - std::sqrt(disc) <= 0.0)
        return;
    const std::string where = placeNameAt(glm::normalize(camEyeDir * r + ray * (-b - std::sqrt(disc))));
    if (where.empty())
        return;
    snprintf(screenshotToastText, sizeof(screenshotToastText), "%s", where.c_str());
    screenshotToastTimer = 4.0f;
    screenshotToastWarn = false;
    t.last = "place " + where;
}

bool SatelliteSim::touchGyroSteers()
{
    glm::quat q;
    return phone::active() && !cineActive() && phone::controls().gyro && phone::attitude(q);
}

void SatelliteSim::touchGyroHold()
{
    TouchCam &t = touchCam();
    if (t.axesHeld)
        return;
    glm::dvec3 E, N;
    enuOf(camEyeDir, E, N);
    t.axes = glm::dmat3(E, N, camEyeDir);
    t.axesEye = camEyeDir;
    t.axesHeld = true;
}

void SatelliteSim::touchGyro(float dt)
{
    TouchCam &t = touchCam();
    const bool want = phone::controls().gyro;
    if (want && !t.gyroAsked)
    {
        // Asked for while the view holds onto something: from here on it is the phone that turns it.
        if (trackActive)
            stopTrack();
        phone::requestGyro(); // (the HUD's button may have asked already, from the tap: that is fine)
        t.gyroAsked = true;
    }
    if (!want && t.gyroAsked)
    {
        phone::releaseGyro(), t.gyroAsked = false;
        t.centre = t.centre || (followActive && followFlight == 0); // beside an object: back onto it, wherever the phone pointed
    }
    if (!want)
        t.axesHeld = false;
    glm::quat raw;
    const bool have = want && phone::attitude(raw);
    // Track wins; the phone's turning counts again when it lets go. Go to moves the eye only (a flight that began without the
    // sensor lands first), and beside an object with the aim on the eye goes round it as the phone turns (updateFollow).
    const bool run = have && !trackActive && !(followActive && followFlight != 0 && !followGyro);
    if (!run)
    {
        t.level = t.level || (t.gyroLive && !have);
        t.gyroLive = false;
        return;
    }
    glm::dvec3 E, N, U = camEyeDir;
    enuOf(U, E, N);
    const auto apart = [](const glm::dvec3 &a, const glm::dvec3 &b) { return std::atan2(glm::length(glm::cross(a, b)), glm::dot(a, b)); };
    if (followActive)
    {
        touchGyroHold();
        t.axesEye = camEyeDir;
        t.rode = true;
    }
    else if (t.axesHeld)
    {
        const bool jumped = apart(t.axesEye, camEyeDir) > glm::radians(2.0);
        if (!t.rode)
            t.axes = glm::mat3_cast(glm::normalize(glm::dquat(t.axesEye, camEyeDir))) * t.axes;
        t.axesEye = camEyeDir;
        double off = apart(t.axes[2], camEyeDir);
        if (t.rode && jumped && off > 1e-4)
            t.axesHeld = t.gyroLive = false; // to another place altogether: its own axes, and the heading stays
        else if (off > 1e-4 && camEyeAltM() - std::max(0.0, (double)obsTerrainH) < kLevelledAglM)
        {
            // Left up there and flown down: near the ground the picture's horizon is the phone's again.
            const glm::dquat q = glm::slerp(glm::dquat(1, 0, 0, 0), glm::normalize(glm::dquat(t.axes[2], camEyeDir)), 1.0 - std::exp(-(double)dt / 0.5));
            t.axes = glm::mat3_cast(q) * t.axes;
        }
        if (t.axesHeld && off <= 1e-4) // home again, or level: the local axes, and what is between the two norths
        {
            const double h = std::atan2(glm::dot(t.axes[1], E), glm::dot(t.axes[1], N));
            t.heading = wrapPi(t.heading + h);
            t.compass = t.compass && std::abs(h) < 1e-3;
            t.axesHeld = false;
        }
        t.rode = false;
    }
    if (t.axesHeld)
        E = t.axes[0], N = t.axes[1], U = t.axes[2];
    const auto enu = [&](const glm::dvec3 &v) { return glm::dvec3(glm::dot(v, E), glm::dot(v, N), glm::dot(v, U)); };
    const glm::dquat s = glm::normalize(glm::dquat(raw));
    const auto turned = [](double h) { return glm::angleAxis(-h, glm::dvec3(0, 0, 1)); }; // a heading: clockwise from above
    if (!t.gyroLive || phone::attitudeToNorth() != t.gyroNorth)
    {
        // Onto the sensor from where the camera looks now, over a moment. Near the ground with a compass the sky is the one
        // outside; anywhere else the heading stays and only the phone's further turns count.
        const glm::dvec3 f = enu(camFwd), u = enu(camUp), r = glm::normalize(glm::cross(f, u));
        const glm::dquat cam = glm::normalize(glm::quat_cast(glm::dmat3(r, glm::cross(r, f), -f)));
        t.gyroNorth = phone::attitudeToNorth();
        t.compass = t.gyroNorth && camEyeAltM() - std::max(0.0, (double)obsTerrainH) < kLevelledAglM;
        t.heading = t.compass ? t.headingUser : wrapPi(headingOf(cam) - headingOf(s));
        t.att = turned(-t.heading) * cam;
        t.ease = 0.5;
        t.gyroLive = true;
        t.coast = glm::vec2(0.0f);
    }
    // Still, the sensor's noise is averaged away; turning, the filter's time shrinks with the angle it is behind, so the
    // picture is never more than about a degree late. A magnified picture shows the noise more: slower there.
    glm::dquat q = s;
    if (glm::dot(q, t.att) < 0.0)
        q = -q;
    const double behind = glm::degrees(2.0 * std::acos(std::clamp(glm::dot(q, t.att), -1.0, 1.0)));
    const double calm = std::clamp((double)camera.fovYDeg / 60.0, 0.02, 1.0);
    double tau = (0.10 + 0.20 * (1.0 - calm)) / (1.0 + behind / (0.3 * std::sqrt(calm)));
    if (t.ease > 0.0)
        tau = std::max(tau, 0.12 * t.ease / 0.5), t.ease -= dt;
    t.att = glm::normalize(glm::slerp(t.att, q, 1.0 - std::exp(-(double)dt / std::max(tau, 1e-4))));
    const glm::dquat cam = turned(t.heading) * t.att;
    const glm::dvec3 l = cam * glm::dvec3(0, 0, -1), u = cam * glm::dvec3(0, 1, 0);
    camSetRig(l.x * E + l.y * N + l.z * U, u.x * E + u.y * N + u.z * U);
    t.level = false;
}

void SatelliteSim::touchTick(float dt)
{
    using Mode = TouchCam::Mode;
    TouchCam &t = touchCam();
    if (!ctx_)
        return;
    if (phone::backPressed())
        phone::backHandled(phoneBack() || padBack()); // what is open, then Go to, Track and the selection; then the page's
    phone::setKeyboard(textEditing());
    if (cineActive())
    {
        t.f.clear();
        t.asked.clear();
        t.mode = Mode::None;
        t.coast = glm::vec2(0.0f);
        t.gyroLive = t.axesHeld = false;
        return;
    }
    if (!t.asked.empty() && pickListHere())
        touchAnswer();
    else if (t.asked.empty())
        pickListDrop(); // (a tap that was taken back)
    const float d = phone::density();
    const double now = phone::clock();
    const auto orbiting = [&]() { return followActive && followFlight == 0; };
    const auto busy = [&]() { return followActive && followFlight != 0; }; // a flight to or from an object: only taps
    const auto turn = [&](const glm::vec2 &from, const glm::vec2 &to) {
        if (busy())
            return;
        if (orbiting() && !t.gyroLive)
            touchOrbit(to - from);
        else if (orbiting() && followAimLock) // round the object by the finger, the height being the phone's (as touchOrbit)
            touchGyroTurn((to.x - from.x) * kPiD / std::max(1.0, (double)std::min(ctx_->swapExtent.width, ctx_->swapExtent.height)));
        else if (t.gyroLive)
        {
            const double f = touchFocalPx(camera.fovYDeg), y = touchGrab(from, f, to, f, true);
            t.heading += y;
            if (t.compass)
                t.headingUser += y;
        }
        else
        {
            const double f = touchFocalPx(camera.fovYDeg);
            touchGrab(from, f, to, f, false);
        }
    };
    const auto find = [&](int id) { return std::find_if(t.f.begin(), t.f.end(), [&](const TouchCam::Finger &q) { return q.id == id; }); };
    const auto pair = [&]() { // two fingers from here on
        t.mode = Mode::Two;
        t.multi = true;
        t.a = t.a0 = t.f[0].pos;
        t.b = t.b0 = t.f[1].pos;
        t.twisting = false;
        t.twistSum = 0;
    };

    for (const phone::Event &e : phone::events())
    {
        if (e.ui)
            continue;
        if (e.kind == phone::Event::Down)
        {
            t.f.push_back({e.id, e.pos, e.pos, e.t});
            t.homing = false;
            if (t.f.size() == 1)
            {
                t.stoppedCoast = glm::length(t.coast) > 150.0f * d;
                t.mode = Mode::Wait;
                t.held = 0.0;
                t.multi = false;
                t.look = e.pos;
                t.trail.assign(1, {e.t, e.pos});
            }
            else if (t.f.size() == 2)
                pair();
            t.coast = glm::vec2(0.0f);
            continue;
        }
        const auto it = find(e.id);
        if (it == t.f.end())
            continue;
        it->pos = e.pos;
        const size_t which = (size_t)(it - t.f.begin());
        if (e.kind == phone::Event::Move)
        {
            if (which == 0 && (t.mode == Mode::Wait || t.mode == Mode::Look))
            {
                t.trail.push_back({e.t, e.pos});
                if (t.trail.size() > 32)
                    t.trail.erase(t.trail.begin());
                const float slop = (trackActive ? kSlopTrackPx : kSlopPx) * d, gone = glm::length(e.pos - it->start);
                if (t.mode == Mode::Wait && gone > slop)
                {
                    t.mode = Mode::Look;
                    // From where it had gone that far: the first pixels decided, they do not turn the view with a jerk. (Not
                    // from where it is now: at 10 frames a second that can be most of the way.)
                    t.look = it->start + (e.pos - it->start) * (slop / gone);
                    if (trackActive)
                        stopTrack(); // turning the view lets go of a tracked satellite
                    t.last = "look";
                    t.grab = touchRay(t.look, touchFocalPx(camera.fovYDeg));
                }
                if (t.mode == Mode::Look)
                {
                    turn(t.look, e.pos);
                    t.look = e.pos;
                }
            }
            continue;
        }
        // Lifted, or taken by the system.
        const bool up = e.kind == phone::Event::Up;
        const TouchCam::Finger was = *it;
        t.f.erase(it);
        if (t.mode == Mode::Wait && up && !t.multi && e.t - was.t0 < kTapS && glm::length(e.pos - was.start) <= kSlopPx * d)
        {
            t.mode = Mode::None;
            if (!t.stoppedCoast)
                touchTap(was.start, e.t);
        }
        else if (t.mode == Mode::Look && up && which == 0)
        {
            // The coast: the finger's speed over its last tenth of a second; none if it had stopped.
            glm::vec2 v(0.0f);
            auto first = std::find_if(t.trail.begin(), t.trail.end(), [&](const auto &q) { return q.first >= e.t - 0.1; });
            if (first != t.trail.end() && first != t.trail.begin() && e.t - first->first < 0.02 && (first - 1)->first > e.t - 0.25)
                --first; // (a slow page hears of a finger once a frame: from the one before)
            if (first != t.trail.end() && t.trail.back().first > e.t - 0.06 && e.t - first->first > 0.008)
                v = (e.pos - first->second) / (float)(e.t - first->first);
            const float s = glm::length(v);
            if (s > kCoastMinPx * d && !t.gyroLive && !busy())
            {
                t.coast = v * std::min(1.0f, kCoastMaxPx * d / s);
                t.coastAt = e.pos;
                t.coastOrbit = orbiting();
            }
        }
        if (t.f.size() >= 2)
            pair();
        else if (t.f.size() == 1)
        {
            // One of two lifted: the other looks on from where it is (never a tap, no coast from the pinch).
            t.mode = Mode::Look;
            t.look = t.f[0].pos;
            t.trail.assign(1, {e.t, t.f[0].pos});
        }
        else
            t.mode = Mode::None;
    }

    // Two fingers: read once a frame, when both have moved.
    if (t.f.size() >= 2 && t.mode >= Mode::Two && t.mode <= Mode::Fly && !busy())
    {
        const glm::vec2 a = t.f[0].pos, b = t.f[1].pos, mid = 0.5f * (a + b);
        glm::vec2 was = 0.5f * (t.a + t.b);
        const auto apart = [&](const glm::vec2 &p, const glm::vec2 &q) { return std::max(glm::length(q - p), 24.0f * d); };
        const auto angle = [](const glm::vec2 &from, const glm::vec2 &to) { return std::atan2((double)from.x * to.y - (double)from.y * to.x, (double)glm::dot(from, to)); }; // + clockwise on the screen
        const double tw = glm::degrees(angle(t.b0 - t.a0, b - a));
        if (t.mode == Mode::Two)
        {
            const float pinch = std::abs(glm::length(b - a) - glm::length(t.b0 - t.a0)), pan = glm::length(mid - 0.5f * (t.a0 + t.b0));
            if (pinch > kPinchPx * d || std::abs(tw) > kTwistDeg)
                t.mode = Mode::Pinch, t.last = "pinch";
            else if (pan > kPanPx * d)
                t.mode = Mode::Fly, t.last = "fly";
            if (t.mode != Mode::Two)
            {
                // (from where it was decided, as the look: what the fingers did beyond that counts from this frame on)
                const float k = t.mode == Mode::Fly ? kPanPx * d / pan : 1.0f / std::max({pinch / (kPinchPx * d), (float)std::abs(tw) / kTwistDeg, 1.0f});
                t.a = glm::mix(t.a0, a, k);
                t.b = glm::mix(t.b0, b, k);
                was = 0.5f * (t.a + t.b);
                t.grab = touchRay(was, touchFocalPx(camera.fovYDeg));
            }
        }
        if (t.mode == Mode::Pinch)
        {
            const double k = (double)apart(t.a, t.b) / apart(a, b);
            if (orbiting())
            {
                const double len = std::max(glm::length(followOffset), 0.01), least = std::max(0.3 * followDefaultDist, 1.0);
                followOffset *= std::clamp(len * k, std::min(least, len), std::max(0.95 * kFollowLeaveM, len)) / len;
                t.centre = !t.gyroLive;
                touchOrbit(mid - was);
            }
            else
            {
                const double f0 = touchFocalPx(camera.fovYDeg);
                const double f1 = f0 / k;
                camera.fovYDeg = std::clamp((float)glm::degrees(2.0 * std::atan(ctx_->swapExtent.height * 0.5 / f1)), SkyCamera::kMinFovDeg, SkyCamera::kMaxFovDeg);
                hintZoomIn_ = true;
                if (!t.gyroLive && !trackActive)
                    touchGrab(was, f0, mid, touchFocalPx(camera.fovYDeg), false);
                if (!camLevelActive() && !t.gyroLive)
                {
                    // Turned fingers roll the picture with them, once they have clearly turned.
                    const double step = glm::degrees(angle(t.b - t.a, b - a));
                    if (!t.twisting && std::abs(tw) > kTwistDeg)
                        t.twisting = true;
                    else if (t.twisting)
                    {
                        camRoll(-step);
                        t.twistSum += step;
                        t.level = false;
                    }
                }
            }
            t.a = a;
            t.b = b;
        }
        else if (t.mode == Mode::Fly)
        {
            if (orbiting())
                touchOrbit(mid - was);
            else if (!followActive)
                touchFly(mid - was);
            t.a = a;
            t.b = b;
        }
    }
    if (t.mode == Mode::Wait) // (a thumb that rests on the sky while the other one flies asks for nothing)
        t.held = phoneFlying() ? 0.0 : t.held + std::min(dt, 0.1f);
    if (t.mode == Mode::Wait && !t.f.empty() && t.held > kLongS && glm::length(t.f[0].pos - t.f[0].start) <= kSlopPx * d)
    {
        t.mode = Mode::Held;
        touchLongPress(t.f[0].start);
    }

    if (now - t.emptyT > kTwiceS && t.emptyT > 0.0 && t.mode != Mode::Wait) // (Wait: a finger is down that may be the second tap)
        t.emptyT = -100, phoneSkyTap(false);

    // The coast after a flick.
    if (t.f.empty() && glm::length(t.coast) > 0.0f)
    {
        if (t.coastOrbit != orbiting() || trackActive || t.gyroLive)
            t.coast = glm::vec2(0.0f);
        else
        {
            turn(t.coastAt, t.coastAt + t.coast * dt);
            t.coast *= (float)std::exp(-(double)dt / kCoastTauS);
            if (glm::length(t.coast) < 8.0f * d)
                t.coast = glm::vec2(0.0f);
        }
    }
    // Back to the usual zoom, and distance.
    if (t.homing)
    {
        const double k = 1.0 - std::exp(-(double)dt / 0.09);
        const double lf = std::log(t.homeFov / camera.fovYDeg);
        double ld = 0.0;
        camera.fovYDeg = (float)(camera.fovYDeg * std::exp(lf * k));
        if (t.homeDist > 0.0 && orbiting())
        {
            ld = std::log(t.homeDist / std::max(glm::length(followOffset), 0.01));
            followOffset *= std::exp(ld * k);
            t.centre = !t.gyroLive;
        }
        if (std::abs(lf) < 0.004 && std::abs(ld) < 0.004)
        {
            camera.fovYDeg = (float)t.homeFov;
            t.homing = false;
        }
    }
    // Beside an object, once turned round it: the view comes back onto it, then holds it (Go to's own aim).
    if (!orbiting())
        t.centre = false;
    if (t.centre && !followAimLock)
    {
        const glm::dvec3 to = -glm::normalize(followOffset.x * followBasisT + followOffset.y * followBasisN + followOffset.z * followBasisR);
        const double off = std::acos(std::clamp(glm::dot(to, camFwd), -1.0, 1.0));
        if (off < glm::radians(0.3))
            followAimLock = true;
        else
        {
            const double k = std::max(1.0 - std::exp(-(double)dt / 0.10), std::min(1.0, glm::radians(20.0) * dt / off));
            const double s = std::sin(off);
            camSetLookDir(s > 1e-6 ? (std::sin((1.0 - k) * off) * camFwd + std::sin(k * off) * to) / s : to, 89.0);
        }
    }

    touchGyro(dt);
    if (t.level) // (below the auto-level height camLevelTick does it)
    {
        const double roll = camRollDeg();
        if (camLevelActive() || std::abs(roll) < 0.05 || std::abs(camElDeg()) > 80.0)
            t.level = false;
        else
            camRoll(roll * (std::exp(-(double)dt / 0.25) - 1.0));
    }
}

// ── Harness: touch tap | press | drag | flick | pinch | twist | pan2 | gyro on|off | tilt | check | state ──────────
// Places in CSS pixels from the top left, as web/tools/input.js has them; s = the movement's seconds (of the app's clock).
harness::Status SatelliteSim::harnessTouch(harness::Active &a)
{
    const harness::Command &c = a.cmd;
    nlohmann::json &r = a.result;
    const std::string sub = c.pos.empty() ? std::string("state") : c.pos[0];
    TouchCam &t = touchCam();
    if (!phone::active())
    {
        a.error = "touch: not in phone mode (SATLIGHTSIM_PHONE=2.75 in the environment)";
        return harness::Status::Error;
    }
    const auto where = [&](nlohmann::json &j) {
        j["camera"] = {{"az_deg", camera.azDeg}, {"el_deg", camera.elDeg}, {"roll_deg", camera.rollDeg}, {"fov_y_deg", camera.fovYDeg}};
        j["observer"] = {{"lat_deg", obsLatDeg}, {"lon_deg", obsLonDeg}, {"alt_m", obsHeightOffset}};
        j["follow_distance_m"] = followActive ? glm::length(followOffset) : 0.0;
        j["last"] = t.last;
        j["picked"] = t.picked;
        j["selected_sat"] = selectedSatIndex;
        j["track"] = trackActive;
    };
    if (sub == "check")
    {
        double worst = 0.0;
        const std::string bad = phone::checkAttitude(&worst);
        r["worst_deg"] = worst;
        if (!bad.empty())
        {
            a.error = "touch check: " + bad;
            return harness::Status::Error;
        }
        r["message"] = "attitude maths right";
        return harness::Status::Done;
    }
    if (sub == "gyro")
    {
        phone::controls().gyro = c.pos.size() < 2 || c.pos[1] != "off";
        r["message"] = std::string("gyroscope ") + (phone::controls().gyro ? "on" : "off");
        return harness::Status::Done;
    }
    if (sub == "tilt")
    {
        if (c.pos.size() > 1 && c.pos[1] == "off")
            phone::dropAttitude();
        else
            phone::feedAttitude(c.num("alpha", 0.0), c.num("beta", 90.0), c.num("gamma", 0.0), c.num("screen", 0.0), c.num("north", 1.0) > 0.5);
        return harness::Status::Done;
    }
    if (sub == "move") // what the HUD's stick and buttons ask for, held until the next `touch move`
    {
        touchHeld_ = {glm::vec2((float)c.num("x", 0.0), (float)c.num("y", 0.0)), (float)c.num("climb", 0.0), c.num("boost", 0.0) > 0.5, false};
        return harness::Status::Done;
    }
    if (sub == "state")
    {
        where(r);
        r["fingers"] = nlohmann::json::array();
        for (const phone::Touch &q : phone::touches())
            r["fingers"].push_back({{"id", q.id}, {"x", q.pos.x}, {"y", q.pos.y}, {"ui", q.ui}});
        r["gyro"] = {{"asked", phone::controls().gyro}, {"live", t.gyroLive}, {"north", t.gyroNorth}, {"heading_offset_deg", glm::degrees(t.heading)}, {"user_deg", glm::degrees(t.headingUser)}};
        // the view on the Earth (Earth-fixed axes), and how far the object Go to rides with is from the picture's middle
        r["view"] = {{"fwd", {camFwd.x, camFwd.y, camFwd.z}}, {"up", {camUp.x, camUp.y, camUp.z}}, {"axes_held", t.axesHeld}, {"flight", followActive ? followFlight : -1}};
        if (followActive)
        {
            const glm::dvec3 to = glm::normalize(followLastP - followObsEcef);
            r["view"]["object_off_deg"] = glm::degrees(std::atan2(glm::length(glm::cross(to, camFwd)), glm::dot(to, camFwd)));
        }
        r["coast_px_s"] = glm::length(t.coast);
        r["density"] = phone::density();
        return harness::Status::Done;
    }
    // Two fingers' paths over s seconds. Finger ids of their own, so that a real one cannot be confused with them.
    const float d = phone::density();
    const glm::vec2 c0((float)c.num("x", c.num("x0", 0.0)), (float)c.num("y", c.num("y0", 0.0))), c1((float)c.num("x1", c0.x), (float)c.num("y1", c0.y));
    const bool tap = sub == "tap", press = sub == "press", one = tap || press || sub == "drag" || sub == "flick";
    if (!one && sub != "pinch" && sub != "twist" && sub != "pan2")
    {
        a.error = "touch tap|press x= y= | drag|flick|pan2 x0= y0= x1= y1= | pinch x= y= d0= d1= | twist x= y= d= deg= [s=] | gyro on|off | tilt alpha= beta= gamma= [screen=] [north=0] | tilt off | move x= y= climb= boost= | check | state";
        return harness::Status::Error;
    }
    const double s = c.num("s", tap ? 0.05 : press ? 0.8 : sub == "flick" ? 0.15 : 0.4);
    const auto at = [&](double u, int i) {
        glm::vec2 p = glm::mix(c0, c1, (float)u);
        const double o = i ? 0.5 : -0.5;
        if (sub == "pinch")
            p += glm::vec2((float)(o * glm::mix(c.num("d0", 100.0), c.num("d1", 200.0), u)), 0.0f);
        else if (sub == "twist")
        {
            const double g = glm::radians(c.num("deg", 45.0) * u), w = c.num("d", 160.0);
            p += glm::vec2((float)(o * w * std::cos(g)), (float)(o * w * std::sin(g)));
        }
        else if (sub == "pan2")
            p.x += (float)(60.0 * o);
        return p * d;
    };
    const int n = one ? 1 : 2;
    const auto send = [&](phone::Event::Kind k, double u) { for (int i = 0; i < n; ++i) phone::push({k, 9000 + i, at(u, i), phone::clock()}); };
    if (a.frame == 0)
    {
        where(a.scratch);
        a.scratch["t"] = phone::clock();
        send(phone::Event::Down, 0.0);
        return harness::Status::Pending;
    }
    const double u = (phone::clock() - a.scratch["t"].get<double>()) / s;
    if (!a.scratch.contains("up"))
    {
        if (u < 1.0)
        {
            if (!tap && !press)
                send(phone::Event::Move, u);
            return harness::Status::Pending;
        }
        // (a drag rests at its end before it lets go: a flick does not)
        if (!tap && !press)
            send(phone::Event::Move, 1.0);
        if (!tap && !press && sub != "flick" && u < 1.0 + 0.15 / s)
            return harness::Status::Pending;
        const glm::dvec3 e = touchRay(c1 * d, touchFocalPx(camera.fovYDeg)); // what the finger took hold of, from where it ended
        r["slip_deg"] = glm::degrees(std::atan2(glm::length(glm::cross(t.grab, e)), glm::dot(t.grab, e)));
        send(phone::Event::Up, 1.0);
        a.scratch["up"] = a.frame;
        return harness::Status::Pending;
    }
    if (a.frame < a.scratch["up"].get<int>() + 3 || !t.asked.empty())
        return harness::Status::Pending;
    r["before"] = {{"camera", a.scratch["camera"]}, {"observer", a.scratch["observer"]}, {"follow_distance_m", a.scratch["follow_distance_m"]}};
    where(r);
    r["ui"] = phoneState();
    r["message"] = "touch " + sub + ": " + t.last + (t.picked.empty() ? "" : " (" + t.picked + ")");
    return harness::Status::Done;
}
