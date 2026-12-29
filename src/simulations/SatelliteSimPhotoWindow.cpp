// Photo mode's window (docs/subsystems/photo-mode.md, "The photo mode window"): the in-app controls of the sensor
// (SatelliteSimPhoto.h, "Seam 4: control") and of its camera (SatelliteSimPhotoExport.h, satphoto::camera()).
//
// The window owns no simulation state: every control calls a PhotoState / Camera control method, and what it shows
// is read back from them each frame, so the harness commands `sensor` / `sensor cam` and the window stay one thing.
// PhotoWin holds only what those two do not: the sequence's length and gap, the focuser offset and mask as last set,
// which groups are folded, the export's message, the field frame's segments.
//
// Nothing here runs until the window is first opened (photoWin_ is null): opening it is what makes PhotoState when no
// `sensor` command did. No GPU object is made before the first Start (PhotoState::ensureGpu).
//
// Ids for the harness (`ui click <Id>:<index>`): PhotoGrp:<g> the group headers (0 instrument, 1 target and pointing,
// 2 capture, 3 optics, 4 sensor, 5 view, 6 export, 7 sky content, 8 this frame), PhotoInstDetails:0 the Instrument
// group's read-outs, PhotoNebMore:0 the rest of This frame's nebulae; PhotoInstList:0 (the window's top line)
// unfolds the instruments and
// PhotoInst:<i> picks one (which folds them again; the first open with nothing configured starts unfolded);
// PhotoFilterPick:0 unfolds the filters of a mono instrument and PhotoFilter:<i> picks one (0 = as built, i = the
// (i-1)th of photo::filterNames()); PhotoArea / PhotoTrack / PhotoShots / PhotoClock / PhotoMask / PhotoCombine /
// PhotoAlign / PhotoView :<option>; the switches <Key>:0 (PhotoFrameOn, PhotoStars, PhotoDeep, PhotoFill, PhotoDso,
// PhotoNebulae, PhotoUnderlay, PhotoPlanets, PhotoSats, PhotoSkyOn, PhotoScene, PhotoMilkyWay, PhotoZodiacal,
// PhotoOcclude, PhotoExt, PhotoShot, PhotoRead, PhotoHot, PhotoFinder, PhotoAuto, PhotoSaveSubs, PhotoLiveStack; a
// switch whose source needs another one is drawn greyed and ignores clicks); the buttons PhotoPointHere /
// PhotoFollowSat (PhotoPointSel in its place while the Moon / a planet / comet / star is selected) / PhotoStart / PhotoStop / PhotoRecombine / PhotoExport :0, PhotoReset:0 (twice: the first click
// arms it for 3 s); a number is PhotoNumV:<n> with PhotoMinus / PhotoPlus:<n> (kNum below). The camera bar (PhotoBar,
// under the field frame while the window is open, 2026-12-13): the shutter PhotoStart:0 (PhotoStop:0 in its place
// while a run goes), the exposure (5, shutter speeds), a lens's stop (15), ISO (14), PhotoShots:<0 one, 1 sequence>,
// subs (6), the frame lock PhotoLock:0, the meter PhotoBarMeter (a click meters), auto exposure PhotoAutoExp:0,
// PhotoShowFrame:0 while a frame is put away; in two rows PhotoBarRow:<0, 1>. The Capture group: PhotoClock,
// PhotoMeterMode:<0 average, 1 centre, 2 highlight>, compensation (16), gap (7), PhotoLiveStack. (PhotoBackSky
// and PhotoFrameMode are gone: the panel's X / Esc and its Full screen do the same.) The frame's panel: PhotoPipFull,
// PhotoPipClose :0; full screen: PhotoFullBack, PhotoFullPanel :0; the View group's PhotoFramePanel:0.
// The panel's
// save buttons PhotoPipSave:<0 PNG, 1 JPG> and its strip's renderings PhotoDisp:<0 as shot, 1 auto, 2 manual> (the
// histogram PhotoHist takes a press as a handle drag); full screen: PhotoFullSave / PhotoFullDisp the same.

#include "SatelliteSimPhoto.h"
#include "SatelliteSimPhotoExport.h"
#include "SatelliteSimPhotoVideo.h"
#include "SatelliteSimPhotoMeter.h"

#include "../UIRenderer.h"
#include "UIKitTypes.h"
#include "UIPalette.h"
#include "clay.h"

#include <GLFW/glfw3.h>

using namespace satphoto;

namespace
{
Clay_String pcs(const char *s) { return Clay_String{false, (int32_t)std::strlen(s), s}; }
glm::vec4 palV(const Clay_Color &c, float a) { return glm::vec4(c.r / 255.0f, c.g / 255.0f, c.b / 255.0f, a); }

const char *const kTrackKey[5] = {"fixed", "altaz", "equatorial", "sat", "sun"}; // PhotoState::stateJson's names
const char *const kCombineKey[3] = {"mean", "sigclip", "live"};           // `sensor cam state`'s names
const char *const kViewKey[5] = {"electrons", "raw", "stack", "rejected", "live"};
constexpr int kIconCamera = 17; // the UI icon atlas' camera (SatelliteSimUI.cpp kIconPhoto), on the shutter button
constexpr int kIconPin = 43;    // ... its pin (kIconPin): the camera bar's frame lock
constexpr int kIconEye = 8;     // ... its eye (kIconEye): the camera bar's "Show the last frame"
constexpr int kIconMaximize = 15; // (SatelliteSimUI.cpp kIconMaximize) the frame panel's Full screen
const double kNaNw = std::numeric_limits<double>::quiet_NaN(); // (Camera::setLevels: keep)
constexpr int kIconSave = 55;     // pixel--save.png (tools/make_icons.py "save"): the frame panel's Save PNG / JPG

// The numbers' ids (PhotoNumV:<n>, PhotoMinus:<n>, PhotoPlus:<n>).
enum
{
    kNumAz = 0,
    kNumAlt = 1,
    kNumRa = 2,
    kNumDec = 3,
    kNumRoll = 4,
    kNumExposure = 5,
    kNumSubs = 6,
    kNumGap = 7,
    kNumSeeing = 8,
    kNumFocus = 9,
    kNumKappa = 10,
    kNumBlack = 11,
    kNumWhite = 12,
    kNumBeta = 13,
    kNumIso = 14, // (a camera body's ISO, on the camera bar with the exposure and the subs)
    kNumFStop = 15,  // a camera lens's stop (the camera bar; Instrument::hasStop)
    kNumEvComp = 16, // the meter's exposure compensation (the Capture group)
    kNumVideo = 20,  // the Video group's (20 ..)
};
// The groups' ids (PhotoGrp:<g>), in the order the body draws them.
enum
{
    kGrpInstrument = 0,
    kGrpPointing = 1,
    kGrpCapture = 2, // what of the capture is not on the camera bar: the shutter's clock, a sequence's gap (2026-12-13)
    kGrpOptics = 3,
    kGrpSensor = 4,
    kGrpView = 5,
    kGrpExport = 6,
    kGrpSky = 7,
    kGrpFrame = 8,
    kGrpVideo = 9,
    kGrpCount = 10,
};

// The hot pixels the Sensor group's switch turns on: the instrument's (hot_pixel_fraction, hot_pixel_e_per_s in
// data/instruments.json; representative values when the table gives none).
void setHotPixels(CameraSettings &S, const photo::Instrument &I, bool on)
{
    S.hotFraction = on ? I.hotPixelFraction : 0.0;
    S.hotEPerS = on ? I.hotPixelEPerS : 0.0;
}

int indexOf(const char *const *keys, int n, const std::string &v)
{
    for (int i = 0; i < n; ++i)
        if (v == keys[i]) return i;
    return -1;
}
} // namespace

struct SatelliteSim::PhotoWin
{
    bool adopted = false;  // the state below has been made (from the settings' block, or from a `sensor` session)
    bool wasOpen = false;
    // Which groups are open (`groups_open` in the block). A new window: Instrument and Capture only, so every header
    // shows without scrolling at 1920 x 1009, UI scale 1.5 (issue_20261213_014255).
    bool open[kGrpCount] = {true, false, true, false, false, false, false, false, false, false};
    bool instDetails = false; // the Instrument group's read-outs (aperture ... image size) unfolded under its summary
    bool nebAll = false;      // "This frame" lists every nebula in the field (else the 5 brightest and "+ N more")
    // The camera bar: the meter reading's boresight (stale when the camera has turned from it), and two rows when one
    // does not fit beside the window (barWideW: the one-row width last measured).
    uint64_t meterSerial = 0;
    glm::dvec3 meterDir{0.0, 0.0, 1.0};
    bool barTwoRows = false;
    float barWideW = 0.0f;
    std::string meterTip, startTip; // (tooltips longer than uiKitStr's 160 characters: held here for the frame)
    bool instList = false;   // the instruments are listed (else only the chosen one's name, with "Change")
    bool filterList = false; // a mono instrument's filters are listed
    double resetArmT = -1e300; // "Reset photo mode" was clicked once at this time (a second click within 3 s resets)
    // The window's own choices (everything else is PhotoState's and the camera's).
    bool sequence = false;
    int subs = 10;
    double gapS = 0.0;
    bool live = false;
    bool liveStack = false; // a sequence started here shows the running stack
    double focusUm = 0.0;
    int mask = 0;          // 0 none (the instrument's own pupil), 1 Bahtinov
    int view = 0;          // kViewKey
    int viewAfter = -1;    // the view to go back to once this target has a picture of its own (retarget)
    bool viewfinder = true;
    bool viewPanel = true;    // the frame in its own panel over the live sky (picture-in-picture); false = full screen
    bool frameHidden = false; // "Back to the sky" / Esc: the frame put away until Start or "Show the frame"
    double iso = 100.0;       // a camera body's ISO (an instrument with base_iso); CameraSettings::gainScale = iso / base
    WindowChrome pip;         // the frame panel's place and size (UI pixels)
    float pipBox[4] = {0.0f, 0.0f, 0.0f, 0.0f}; // its image area last frame (PhotoState::viewBox)
    float pipScreen[2] = {0.0f, 0.0f};
    bool fieldFrame = true;
    // The frame lock (issue_20261212_223639): unlocked, the camera points where the eye looks, every frame, while the
    // window is open and nothing runs (a run holds the frame, and following resumes when it ends); locked, the
    // pointing holds as set (tripod / tracking). Satellite-rate tracking and a coordinate typed or set from elsewhere
    // lock it. `mark*`: what following last wrote, so a pointing set by anything else (`sensor point`) is seen.
    bool locked = false;
    bool marked = false, markRaDec = false;
    double markA = 0.0, markB = 0.0;
    int markTracking = 0;
    // The run and the export.
    bool runOwned = false; // a run started here is still going: the viewfinder stays this window's while it is closed
    uint64_t exportJob = 0;
    bool exportOk = true;
    std::string exportMsg, note;
    // The star image's readout (PhotoState::psfJson, a few times a second while its group is open).
    double psfWall = -1e300;
    std::string psfText;
    // "This frame": the read-outs as text, rebuilt a few times a second while the group is open (refreshFrame).
    double frameWall = -1e300;
    bool framePreview = true;
    std::vector<std::pair<std::string, std::string>> frameRows; // label, value
    std::vector<std::pair<std::string, std::string>> nebRows;   // the line shown, the manifest's caveat (its tooltip)
    // The field frame: segments in screen pixels, rebuilt every frame it is drawn (fieldGeometry, from the window's
    // build: the camera bar is placed under it the same frame). frameFits: the whole rectangle is on screen, its box
    // (x0, y0, x1, y1) in frameBox.
    std::vector<UILineSeg> segs;
    UILines lines;
    bool frameFits = false;
    float frameBox[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    void fieldGeometry(SatelliteSim &sim, const UIInput &inp);
    // The frame panel's strip (photo-mode.md "Display"): the histogram's curves (R G B or mono, the handles), the handle
    // being dragged (-1 none, 0 black, 1 mid, 2 white), a picture asked for (retried until the Ideal copy is read back).
    std::vector<UILineSeg> histSegs[4];
    UILines histLines[4];
    int histDrag = -1;
    std::string savePending;
    int saveTries = 0;
    uint64_t saveJob = 0;
    std::string saveMsg;

    void adopt(SatelliteSim &sim);
    void applyPrefs(SatelliteSim &sim, const nlohmann::json &p, bool patch = false);
    nlohmann::json prefs(const SatelliteSim &sim) const;
    bool busy(const SatelliteSim &sim) const;
    void retarget(SatelliteSim &sim);
    void setInstrument(SatelliteSim &sim, int idx);
    void setTracking(SatelliteSim &sim, int mode);
    void lookHere(SatelliteSim &sim);
    void pointAtView(SatelliteSim &sim);
    void mark(const PhotoState &P);
    bool movedElsewhere(const PhotoState &P) const;
    void followTick(SatelliteSim &sim);
    bool followSelected(SatelliteSim &sim);
    void setView(int v);
    void reset(SatelliteSim &sim);
    void refreshFrame(SatelliteSim &sim);
    // The ISO's gain factor for the current instrument (1 for one without an ISO, an astronomy camera).
    double gainScale(const PhotoState &P) const
    {
        const int b = P.cur().baseIso;
        return b > 0 ? std::clamp(iso, b / 2.0, b * 256.0) / (double)b : 1.0;
    }
    // The tracked satellite across sessions: its constellation's name and its place in it (a roster index alone
    // means nothing once the roster changes). satFromKey: -1 when no such satellite is in orbit now.
    static nlohmann::json satKey(const SatelliteSim &sim, int idx);
    static int satFromKey(const SatelliteSim &sim, const nlohmann::json &k);
};

nlohmann::json SatelliteSim::PhotoWin::satKey(const SatelliteSim &sim, int idx)
{
    if (idx < 0 || (uint32_t)idx >= sim.activeSatCount || (size_t)idx >= sim.satOrbits.size()) return nullptr;
    const uint32_t ci = sim.satOrbits[(size_t)idx].constIdx;
    if (ci >= sim.constellations.size()) return nullptr;
    const auto &c = sim.constellations[ci];
    return {{"constellation", c.name}, {"member", idx - (int)c.orbitStart}};
}

int SatelliteSim::PhotoWin::satFromKey(const SatelliteSim &sim, const nlohmann::json &k)
{
    if (!k.is_object() || !k.contains("constellation") || !k["constellation"].is_string()) return -1;
    const std::string name = k["constellation"].get<std::string>();
    const int m = k.contains("member") && k["member"].is_number_integer() ? k["member"].get<int>() : -1;
    const double t = (double)sim.simDayJ2000 * 86400.0 + sim.simSecInDay;
    for (const auto &c : sim.constellations)
    {
        if (c.name != name) continue;
        if (m < 0 || (uint32_t)m >= c.orbitCount) return -1;
        const uint32_t i = c.orbitStart + (uint32_t)m;
        if (i >= sim.activeSatCount || sim.rosterFateAt(i, t) >= 2) return -1; // (2+: destroyed or re-entered)
        return (int)i;
    }
    return -1;
}

// An exposure or a sequence is running: what defines the frame (instrument, pointing, tracking, exposure) is locked.
bool SatelliteSim::PhotoWin::busy(const SatelliteSim &sim) const
{
    return sim.photo_->exposing || satphoto::camera().status().sequenceActive || satphoto::photoVideo().busy();
}

// The target follows the instrument and the sensor area. Before the first exposure there is no GPU target and only
// its size is worked out; once there is one it is remade at the new size and cleared (the old image is another field).
void SatelliteSim::PhotoWin::retarget(SatelliteSim &sim)
{
    PhotoState &P = *sim.photo_;
    if (P.img != VK_NULL_HANDLE && sim.ctx_)
    {
        P.applyTarget(sim, *sim.ctx_);
        P.clearExposure(sim, *sim.ctx_);
    }
    else
        P.sizeTarget();
    // The camera's raw frame and stacks are another field's now: the viewfinder shows the sensor's own image until
    // a run from here has finished, then goes back to the view that was chosen.
    if (view != 0)
    {
        if (viewAfter < 0) viewAfter = view;
        setView(0);
    }
}

void SatelliteSim::PhotoWin::setInstrument(SatelliteSim &sim, int idx)
{
    PhotoState &P = *sim.photo_;
    if (idx < 0 || idx >= (int)P.instruments.size() || idx == P.inst) return;
    const PhotoState::PointingNow now = P.pointingNow(sim);
    const int mode = P.mode;
    P.useInstrument(idx); // its sub-exposure and its mount's tracking
    P.setMode(mode);
    CameraSettings &S = satphoto::camera().settings;
    if (S.hotFraction > 0.0) setHotPixels(S, P.cur(), true); // the new camera's hot pixels
    // The boresight stays where it was, held in the new mount's frame.
    if (P.tracking == 0) P.pointAtAzAlt(now.az, now.alt);
    else P.pointAtRaDec(now.ra, now.dec);
    retarget(sim);
    mark(P); // (the same direction in the new mount's frame: not a pointing from elsewhere)
}

// Another tracking mode keeps the boresight where it is now: a tripod holds an azimuth and an altitude, a tracking
// mount a place on the sky. Satellite-rate takes the selected satellite when it has none.
void SatelliteSim::PhotoWin::setTracking(SatelliteSim &sim, int mode)
{
    PhotoState &P = *sim.photo_;
    note.clear();
    if (mode == 3)
    {
        if (!(P.trackSat >= 0 && (uint32_t)P.trackSat < sim.activeSatCount) && !followSelected(sim))
            note = tx(Txt::NotePhotoNoSat);
        else
            P.setTracking(3);
        return;
    }
    const PhotoState::PointingNow now = P.pointingNow(sim);
    P.setTracking(mode);
    if (mode == 0) P.pointAtAzAlt(now.az, now.alt);
    else P.pointAtRaDec(now.ra, now.dec);
    mark(P); // (the same direction in the new mode's frame)
}

// "Point where I am looking": the centre of the eye view, through the view matrix (ENU -> camera, -Z forward).
void SatelliteSim::PhotoWin::lookHere(SatelliteSim &sim)
{
    PhotoState &P = *sim.photo_;
    if (P.tracking >= 3) P.setTracking(P.cur().mount == photo::Mount::Fixed ? 0 : (P.cur().mount == photo::Mount::AltAz ? 1 : 2));
    pointAtView(sim);
    mark(P);
    note.clear();
}

// The frame lock's bookkeeping: what following (or a window control that re-expresses the same direction) last wrote.
void SatelliteSim::PhotoWin::mark(const PhotoState &P)
{
    marked = true;
    markRaDec = P.pointRaDec;
    markA = P.pointRaDec ? P.ra : P.az;
    markB = P.pointRaDec ? P.dec : P.alt;
    markTracking = P.tracking;
}

bool SatelliteSim::PhotoWin::movedElsewhere(const PhotoState &P) const
{
    if (!marked) return false;
    return P.pointRaDec != markRaDec || P.tracking != markTracking || (P.pointRaDec ? P.ra : P.az) != markA ||
           (P.pointRaDec ? P.dec : P.alt) != markB;
}

// Every frame (photoWindowTick): unlocked, the open window's camera points where the eye looks, in its tracking's own
// frame (a tripod an azimuth and an altitude, a tracking mount a place on the sky, as lookHere). Costs a matrix and two
// angles: the pointing is plain numbers (PhotoState::pointAtAzAlt / pointAtRaDec), no target, PSF or star list follows
// it. Not while a run goes (its pointing is what the subs are registered on) nor while a scene render holds the eye's
// camera; a pointing written by anything else since (`sensor point`, `set photo.pointing`) locks the frame.
void SatelliteSim::PhotoWin::followTick(SatelliteSim &sim)
{
    PhotoState &P = *sim.photo_;
    if (P.tracking >= 3) locked = true; // (satellite-rate and solar tracking are their own pointing)
    const bool idle = !busy(sim) && P.holdState == 0 && !(P.exposing && P.scenePending());
    if (locked || !idle)
    {
        marked = false; // (on resuming, the first frame follows without comparing)
        return;
    }
    if (movedElsewhere(P))
    {
        locked = true;
        marked = false;
        return;
    }
    pointAtView(sim);
    mark(P);
}

// The centre of the eye view, in the frame the tracking holds.
void SatelliteSim::PhotoWin::pointAtView(SatelliteSim &sim)
{
    PhotoState &P = *sim.photo_;
    const glm::mat3 v(sim.camera.viewMatrix());
    const glm::vec3 f = glm::normalize(glm::transpose(v) * glm::vec3(0.0f, 0.0f, -1.0f));
    if (P.tracking == 0)
        P.pointAtAzAlt(std::fmod(std::atan2((double)f.x, (double)f.y) / kRadP + 360.0, 360.0),
                       std::asin(std::clamp((double)f.z, -1.0, 1.0)) / kRadP);
    else
    {
        const glm::dvec3 e = glm::normalize(glm::dvec3(sim.eci2enuX) * (double)f.x + glm::dvec3(sim.eci2enuY) * (double)f.y +
                                            glm::dvec3(sim.eci2enuZ) * (double)f.z);
        P.pointAtRaDec(std::fmod(std::atan2(e.y, e.x) / kRadP + 360.0, 360.0), std::asin(std::clamp(e.z, -1.0, 1.0)) / kRadP);
    }
}

// "Follow the selected satellite": satellite-rate tracking on it, the pointing where it is now (what the tracking
// falls back on, and what a later change of mode starts from). False: nothing is selected.
bool SatelliteSim::PhotoWin::followSelected(SatelliteSim &sim)
{
    PhotoState &P = *sim.photo_;
    if (sim.selectedSatIndex < 0 || (uint32_t)sim.selectedSatIndex >= sim.activeSatCount) return false;
    P.setTrackSat(sim.selectedSatIndex);
    P.setTracking(3);
    P.pointAtSat(sim, sim.selectedSatIndex, 0.0);
    locked = true; // (the satellite is the pointing now)
    note.clear();
    return true;
}

void SatelliteSim::PhotoWin::setView(int v)
{
    view = std::clamp(v, 0, 4);
    if ((int)satphoto::camera().view() != view) satphoto::camera().setView((CameraView)view);
}

// "Reset photo mode": what the window and the settings' `photo` block hold, back to a first opening's defaults (the
// landscape lens, the whole sensor, a tripod pointed where the player looks, every source on, the instruments' own
// filters, the camera's defaults with nothing saved until Export). Not while a run is going.
void SatelliteSim::PhotoWin::reset(SatelliteSim &sim)
{
    if (busy(sim)) return;
    PhotoState &P = *sim.photo_;
    Camera &C = satphoto::camera();
    for (photo::Instrument &I : P.instruments)
    {
        if (!I.baseBands.empty()) I.setFilter("");
        I.setFNumber(0.0); // wide open
        I.solarNd = 0.0;
    }
    P.starRateInst = -1;
    P.wantStars = P.wantPlanets = P.wantSats = P.wantSky = P.extinction = true;
    P.wantDeepStars = P.wantFill = P.wantDso = true;
    P.wantNebulae = P.nebulaUnderlay = true;
    P.wantScene = P.sceneMilkyWay = P.sceneZodiacal = P.sceneOcclude = true;
    P.setSeeing(2.0);
    P.setPsfFocusOffset(0.0);
    P.setPsfMask(-1);
    P.setRoll(0.0);
    P.autoStretch = true;
    P.stretchLinked = false;
    neutralSkyLevels() = false;
    P.setBeta(50.0);
    C.displayDefault(); // (the instrument's own rendering: as shot for a camera body, auto for an astronomy camera)
    C.setManualLevels(DisplayLevels{});
    C.settings = CameraSettings{};
    C.settings.saveSubs = false;
    sequence = false, subs = 10, gapS = 0.0, live = false, liveStack = false;
    focusUm = 0.0, mask = 0;
    viewfinder = true, fieldFrame = true;
    viewPanel = true, frameHidden = false;
    iso = 100.0;
    filterList = false;
    note.clear();
    exportMsg.clear();
    viewAfter = -1;
    setView(0);
    const int li = P.findInstrument("landscape");
    if (li >= 0) P.useInstrument(li);
    P.setMode(1);
    P.setTrackSat(-1);
    P.setTracking(0);
    locked = false; // (the camera follows the view again)
    lookHere(sim);
    retarget(sim);
    P.refreshPsf();
    instList = true;
    open[kGrpInstrument] = true; // (the list is in the Instrument group)
    satphoto::meter().setAuto(true); // (auto exposure, average metering, no compensation: a new window's)
    satphoto::meter().setMode(satphoto::MeterMode::Average);
    satphoto::meter().setCompensation(0.0);
    frameWall = -1e300;
}

// "This frame": the read-outs of the last exposure, or before one (or after the target changed) what an exposure
// started now would have (PhotoState::limitPreview: the provider's own noise calculation on the flat sky model at the
// boresight; the star list's cut and counts, the scene's and the nebulae's numbers come with an exposure).
void SatelliteSim::PhotoWin::refreshFrame(SatelliteSim &sim)
{
    PhotoState &P = *sim.photo_;
    const photo::Instrument &I = P.cur();
    const int nb = std::min(P.bands(), 3);
    const int bs = nb >= 3 ? 1 : 0; // the band single numbers are given in (G of a colour sensor)
    frameRows.clear();
    nebRows.clear();
    auto add = [&](Txt l, const std::string &v) { frameRows.push_back({tx(l), v}); };
    auto fmt = [](const char *f, auto... a) {
        char b[256];
        std::snprintf(b, sizeof(b), f, a...);
        return std::string(b);
    };
    const nlohmann::json sky = P.skyJson();
    const bool have = (P.exposing || P.done) && sky.contains("limit") && sky["limit"].is_object();
    framePreview = !have;
    double mag5[3] = {99, 99, 99}, skyRate = 0.0, skyMag = 99.0, trans = 1.0;
    if (have)
    {
        const nlohmann::json &L = sky["limit"];
        for (int b = 0; b < nb; ++b)
            if (L["mag_5sigma"].is_array() && b < (int)L["mag_5sigma"].size()) mag5[b] = L["mag_5sigma"][(size_t)b].get<double>();
        trans = L.value("transmission", 1.0);
        if (L["sky_e_px_s"].is_array() && bs < (int)L["sky_e_px_s"].size()) skyRate = L["sky_e_px_s"][(size_t)bs].get<double>();
        skyMag = P.wantSky ? P.skyMagCenter : 99.0;
    }
    else
    {
        const PhotoState::SkyNoise N = P.limitPreview(sim);
        for (int b = 0; b < nb; ++b) mag5[b] = N.mag5Sigma[b];
        trans = N.transmission;
        skyRate = N.skyRate[bs];
        skyMag = N.skyLum > 0.0 ? -2.5 * std::log10(N.skyLum) : 99.0;
    }
    add(Txt::LblPhotoFrom, tx(have ? Txt::ValPhotoFromLast : Txt::ValPhotoFromPreview));
    {
        std::string v;
        for (int b = 0; b < nb; ++b)
            v += fmt(b ? "  %s %.1f" : "%s %.1f", I.bands[(size_t)b].name.c_str(), mag5[b]);
        add(Txt::LblPhotoLimit, v);
    }
    if (have)
    {
        const nlohmann::json &L = sky["limit"];
        const std::string by = L.value("cut_by", std::string("off"));
        if (by != "off")
            add(Txt::LblPhotoCut, fmt(tx(Txt::FmtPhotoCut), L.value("g_cut", 0.0),
                                      tx(by == "catalogue" ? Txt::ValPhotoCutCatalogue : by == "count" ? Txt::ValPhotoCutCount : Txt::ValPhotoCutNoise)));
        if (sky.contains("exposure") && sky["exposure"].is_object())
        {
            const nlohmann::json &E = sky["exposure"];
            if (P.wantStars)
                add(Txt::LblPhotoStarsDrawn, P.deepOwnsStars ? fmt(tx(Txt::FmtPhotoStarsDrawn), E.value("real", 0.0), E.value("fill", 0.0))
                                                             : std::string(tx(Txt::ValPhotoStarsHyg)));
            if (P.wantStars && P.wantDso) add(Txt::LblPhotoObjectsDrawn, fmt(tx(Txt::FmtPhotoCount), E.value("objects", 0.0)));
        }
    }
    // The sky: the scene's when it is this exposure's background, else the flat model's at the boresight.
    const nlohmann::json scene = have && P.sceneOwnsSky() ? P.sceneJson() : nlohmann::json();
    if (scene.is_object() && scene.contains("centre_mag_arcsec2"))
    {
        skyMag = scene.value("centre_mag_arcsec2", 99.0);
        if (scene["centre_e_per_px_s"].is_array()) skyRate = scene["centre_e_per_px_s"][(size_t)bs].get<double>();
    }
    add(Txt::LblPhotoBgFrom, tx(!P.wantSky ? Txt::ValPhotoBgNone
                               : P.exposing && P.scenePending() ? Txt::NotePhotoRenderingScene
                               : scene.is_object() ? Txt::ValPhotoBgScene
                               : (!have && P.sceneWanted()) ? Txt::ValPhotoBgSceneNext
                                                             : Txt::ValPhotoBgModel));
    add(Txt::LblPhotoSkyMag, skyMag < 90.0 ? fmt(tx(Txt::FmtPhotoSkyMag), skyMag) : std::string(tx(Txt::ValPhotoNone)));
    add(Txt::LblPhotoSkyRate, fmt(tx(Txt::FmtPhotoSkyRate), skyRate, skyRate * P.exposureS));
    add(Txt::LblPhotoAirExt, fmt(tx(Txt::FmtPhotoAirExt), trans > 0.0 ? -2.5 * std::log10(trans) : 99.0, 100.0 * trans));
    if (scene.is_object() && scene.contains("extinction"))
    {
        add(Txt::LblPhotoHaze, fmt(tx(Txt::FmtPhotoHaze), scene["extinction"].value("clear_sky_mag", 0.0)));
        add(Txt::LblPhotoHidden, fmt(tx(Txt::FmtPhotoHidden), scene.value("sources_behind_terrain", 0.0), scene.value("sources_behind_cloud", 0.0)));
    }
    // The star image: the width at half maximum and the light inside 1, 2 and 4 of it (the pupil PSF's own curve).
    {
        const nlohmann::json psf = P.psfJson();
        if (psf.value("ready", true) && psf.contains("bands") && psf["bands"].is_array() && bs < (int)psf["bands"].size())
        {
            const nlohmann::json &B = psf["bands"][(size_t)bs];
            const double fa = B.value("fwhm_arcsec", 0.0), fp = B.value("fwhm_px", 0.0);
            if (fa > 0.0 && fp > 0.0)
            {
                add(Txt::LblPhotoFwhm, fmt(tx(Txt::FmtPhotoFwhm), fa, fp));
                add(Txt::LblPhotoEe, fmt(tx(Txt::FmtPhotoEe), 100.0 * P.psfEncircled(fp, bs), 100.0 * P.psfEncircled(2.0 * fp, bs),
                                         100.0 * P.psfEncircled(4.0 * fp, bs)));
            }
        }
    }
    // The nebulae in the field, with what their data cannot claim; the brightest first (electrons per second over the
    // bands: the window shows the first five).
    if (have && P.wantNebulae)
    {
        const nlohmann::json neb = P.nebulaJson();
        if (neb.contains("exposure") && neb["exposure"].value("current", false) && neb["exposure"].contains("in_field"))
        {
            std::vector<std::pair<double, std::pair<std::string, std::string>>> rows;
            for (const nlohmann::json &o : neb["exposure"]["in_field"])
            {
                const std::string caveat = o.value("caveat", std::string());
                const bool clips = o.contains("clips") && o["clips"].is_array() && !o["clips"].empty();
                const char *plain = clips ? tx(Txt::ValPhotoNebulaClips) : !caveat.empty() ? tx(Txt::ValPhotoNebulaNote) : tx(Txt::ValPhotoNebulaOk);
                double e = 0.0;
                if (o.contains("e_per_s") && o["e_per_s"].is_array())
                    for (const nlohmann::json &v : o["e_per_s"])
                        if (v.is_number()) e += v.get<double>();
                rows.push_back({e, {o.value("name", o.value("id", std::string("?"))) + ": " + plain, caveat}});
            }
            std::stable_sort(rows.begin(), rows.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
            for (auto &r : rows) nebRows.push_back(std::move(r.second));
        }
    }
}

// The window's state, once. With nothing configured (no `sensor` command this session, no "photo" block in the
// settings) it is the landscape instrument on a fixed tripod, pointed where the player looks; the block is applied
// over that. A session a `sensor` command already configured is shown as it is.
void SatelliteSim::PhotoWin::adopt(SatelliteSim &sim)
{
    if (adopted) return;
    adopted = true;
    const bool fresh = !sim.photo_;
    PhotoState &P = PhotoState::ensure(sim);
    Camera &C = satphoto::camera();
    if (fresh)
    {
        const int li = P.findInstrument("landscape");
        if (li >= 0) P.useInstrument(li);
        P.setMode(1);     // the whole sensor: a photograph's field, binned to fit the image
        P.setTracking(0); // a tripod
        lookHere(sim);
        C.settings.saveSubs = false; // nothing is written until Export
        // Auto exposure on unless the block says otherwise: the shutter's first press meters, so a camera body's frame
        // "as shot" is usable (issue_20261213_014255: "an auto exposure mode ... should select ISO and exposure").
        satphoto::meter().setAuto(true);
        if (sim.photoPrefs_.is_object()) applyPrefs(sim, sim.photoPrefs_);
        else instList = true; // nothing chosen yet: the instruments are shown
        P.sizeTarget();
    }
    else
    {
        const nlohmann::json psf = P.psfJson();
        if (psf.contains("settings"))
        {
            focusUm = psf["settings"].value("focus_um", 0.0);
            mask = psf["settings"].value("mask", std::string()) == "bahtinov" ? 1 : 0;
        }
        view = std::clamp((int)C.view(), 0, 4);
        viewfinder = P.viewOn || !(P.done || P.exposing);
    }
}

// settings.json's "photo" block (or a harness `set photo.<key>` patch) onto the live state. Only the keys present
// are applied; what defines the frame waits when an exposure runs.
void SatelliteSim::PhotoWin::applyPrefs(SatelliteSim &sim, const nlohmann::json &p, bool patch)
{
    if (!p.is_object() || !sim.photo_) return;
    PhotoState &P = *sim.photo_;
    Camera &C = satphoto::camera();
    auto str = [&](const char *k) { return p.contains(k) && p[k].is_string() ? lowerP(p[k].get<std::string>()) : std::string(); };
    auto has = [&](const char *k) { return p.contains(k) && p[k].is_number(); };
    auto flag = [&](const char *k, bool &v) {
        if (p.contains(k) && p[k].is_boolean()) v = p[k].get<bool>();
    };
    if (!busy(sim))
    {
        bool target = false;
        if (const std::string id = str("instrument"); !id.empty())
            if (const int i = P.findInstrument(id); i >= 0 && i != P.inst)
            {
                P.useInstrument(i);
                P.setMode(P.mode);
                target = true;
            }
        if (const std::string m = str("mode"); m == "window" || m == "binned")
            if (const int mm = m == "binned" ? 1 : 0; mm != P.mode)
            {
                P.setMode(mm);
                target = true;
            }
        // The filter of a mono instrument ("" = as built; refused on a colour sensor, which keeps its own).
        if (p.contains("filter") && p["filter"].is_string() && P.cur().bands.size() == 1 && !P.cur().bayer)
            P.setFilter(p["filter"].get<std::string>());
        if (p.contains("solar_nd") && p["solar_nd"].is_number()) P.setSolar(p["solar_nd"].get<double>());
        if (target) retarget(sim);
        // Satellite-rate tracking comes back on the same satellite when it is in orbit now; else on the stars, said
        // in the status line.
        if (p.contains("track_sat")) P.setTrackSat(satFromKey(sim, p["track_sat"])); // (-1: not in orbit now)
        if (const int t = indexOf(kTrackKey, 5, str("tracking")); t >= 0)
        {
            const bool satOk = P.trackSat >= 0 && (uint32_t)P.trackSat < sim.activeSatCount;
            P.setTracking(t == 3 && !satOk ? 2 : t);
            if (t == 3 && !satOk) note = tx(Txt::NotePhotoSatGone);
        }
        if (p.contains("pointing") && p["pointing"].is_object())
        {
            const nlohmann::json &q = p["pointing"];
            const std::string frame = q.value("frame", std::string(P.pointRaDec ? "radec" : "azalt"));
            if (frame == "radec") P.pointAtRaDec(q.value("ra", P.ra), q.value("dec", P.dec));
            else P.pointAtAzAlt(q.value("az", P.az), q.value("alt", P.alt));
            P.setRoll(q.value("roll", P.roll));
            if (patch) locked = true; // (a pointing set by a patch, `set photo.pointing`, holds the frame)
        }
        if (has("exposure_s")) P.setExposure(p["exposure_s"].get<double>());
    }
    flag("sequence", sequence);
    if (has("subs")) subs = std::clamp((int)std::lround(p["subs"].get<double>()), 1, 10000);
    if (has("gap_s")) gapS = std::clamp(p["gap_s"].get<double>(), 0.0, 86400.0);
    flag("live", live);
    flag("live_stack", liveStack);
    if (has("seeing_arcsec"))
    {
        P.setSeeing(p["seeing_arcsec"].get<double>());
        P.refreshPsf();
    }
    if (has("focus_offset_um"))
    {
        focusUm = std::clamp(p["focus_offset_um"].get<double>(), -1e5, 1e5);
        P.setPsfFocusOffset(focusUm);
    }
    if (const std::string m = str("mask"); m == "none" || m == "bahtinov")
    {
        mask = m == "bahtinov" ? 1 : 0;
        P.setPsfMask(mask == 1 ? 1 : -1);
    }
    flag("shot_noise", C.settings.shotNoise);
    flag("read_noise", C.settings.readNoise);
    if (p.contains("hot_pixels") && p["hot_pixels"].is_boolean()) setHotPixels(C.settings, P.cur(), p["hot_pixels"].get<bool>());
    if (const int c = indexOf(kCombineKey, 3, str("combine")); c >= 0) C.settings.combine = (CameraCombine)c;
    if (has("kappa")) C.settings.kappa = std::clamp(p["kappa"].get<double>(), 0.5, 20.0);
    if (const std::string a = str("align"); a == "sky" || a == "sensor") C.settings.align = a == "sensor" ? CameraAlign::Sensor : CameraAlign::Sky;
    flag("save_subs", C.settings.saveSubs);
    if (const int v = indexOf(kViewKey, 5, str("view")); v >= 0)
    {
        viewAfter = -1;
        setView(v);
    }
    flag("viewfinder", viewfinder);
    flag("viewfinder_panel", viewPanel);
    if (has("iso") && !busy(sim)) iso = std::clamp(p["iso"].get<double>(), 25.0, 409600.0);
    flag("field_frame", fieldFrame);
    if (has("black") && has("white")) P.setStretch(p["black"].get<float>(), p["white"].get<float>());
    flag("stretch_auto", P.autoStretch);
    flag("stretch_linked", P.stretchLinked);
    if (p.contains("stretch_neutral") && p["stretch_neutral"].is_boolean()) neutralSkyLevels() = p["stretch_neutral"].get<bool>();
    if (has("beta")) P.setBeta(p["beta"].get<double>());
    flag("stars", P.wantStars);
    flag("planets", P.wantPlanets);
    flag("satellites", P.wantSats);
    flag("sky", P.wantSky);
    flag("extinction", P.extinction);
    // Sky content (photo-mode.md "Sky content", "Nebula layers in exposures", "The scene in an exposure"): a file
    // from before these keys loads with all of it on, the PhotoState defaults.
    flag("deep_stars", P.wantDeepStars);
    flag("faint_fill", P.wantFill);
    flag("deep_sky_objects", P.wantDso);
    flag("nebulae", P.wantNebulae);
    flag("h_alpha_underlay", P.nebulaUnderlay);
    flag("scene", P.wantScene);
    flag("scene_milky_way", P.sceneMilkyWay);
    flag("scene_zodiacal", P.sceneZodiacal);
    flag("scene_occlude", P.sceneOcclude);
    // ("frame_readout", This frame's fold, is still written but no longer read: true in every file from before
    // `groups_open`, the old default, it would open the group a new window keeps folded.)
    // The frame lock (a file from before the key follows the view, the default). A whole block (the settings file, a
    // report) re-marks the pointing it set: unlocked, following takes over from it on the next frame.
    flag("frame_locked", locked);
    // The light meter (SatelliteSimPhotoMeter.h): metering mode, compensation in EV (thirds), auto exposure on the shutter.
    if (satphoto::MeterMode mm; p.contains("metering") && p["metering"].is_string() && satphoto::meterModeFrom(p["metering"].get<std::string>(), mm))
        satphoto::meter().setMode(mm);
    if (has("ev_comp")) satphoto::meter().setCompensation(p["ev_comp"].get<double>());
    if (p.contains("auto_exposure") && p["auto_exposure"].is_boolean()) satphoto::meter().setAuto(p["auto_exposure"].get<bool>());
    if (p.contains("video") && !satphoto::photoVideo().busy()) satphoto::PhotoVideo::fromJson(p["video"], satphoto::photoVideo().settings);
    if (p.contains("live_view") && p["live_view"].is_boolean() && sim.ctx_) P.liveSet(sim, *sim.ctx_, p["live_view"].get<bool>());
    if (has("f_number") && !busy(sim)) P.setFNumber(p["f_number"].get<double>()); // the current lens's stop (a telescope keeps its own)
    if (!patch || !p.contains("pointing")) mark(P);
    // Which groups are open (PhotoGrp:<g> order), and the Instrument group's read-outs (issue_20261213_014255).
    if (p.contains("groups_open") && p["groups_open"].is_array())
        for (size_t g = 0; g < p["groups_open"].size() && g < (size_t)kGrpCount; ++g)
            if (p["groups_open"][g].is_boolean()) open[g] = p["groups_open"][g].get<bool>();
    flag("instrument_details", instDetails);
    if (p.contains("target") && p["target"].is_string()) sim.photoTargetName_ = p["target"].get<std::string>(); // (the lookup's last target)
    // The display (photo-mode.md "Display: as shot, auto, manual"): "display" = camera | auto | manual ("" or absent =
    // the instrument's default), the manual levels on the levels' axis.
    {
        DisplayLevels L = C.manualLevels();
        bool lv = false;
        if (has("levels_black")) L.black = p["levels_black"].get<float>(), lv = true;
        if (has("levels_white")) L.white = p["levels_white"].get<float>(), lv = true;
        if (has("levels_mid")) L.gamma = std::clamp(p["levels_mid"].get<float>(), 0.1f, 10.0f), lv = true;
        if (const std::string cv = str("levels_curve"); cv == "srgb" || cv == "asinh") L.asShotCurve = cv == "srgb", lv = true;
        if (p.contains("levels_off") && p["levels_off"].is_array() && p["levels_off"].size() == 3)
            for (int b = 0; b < 3; ++b) L.off[b] = p["levels_off"][b].is_number() ? p["levels_off"][b].get<float>() : 0.0f, lv = true;
        if (lv) C.setManualLevels(L);
        if (p.contains("display") && p["display"].is_string())
        {
            const std::string d = str("display");
            if (d == "camera") C.setDisplay(DisplayMode::Camera);
            else if (d == "auto") C.setDisplay(DisplayMode::Auto);
            else if (d == "manual")
            {
                C.setDisplay(DisplayMode::Manual);
                C.setManualLevels(L); // (setDisplay took the levels shown: the file's replace them)
            }
            else C.displayDefault();
        }
    }
}

// The block as settings.json keeps it (the tracked satellite as its constellation and place in it: satKey).
nlohmann::json SatelliteSim::PhotoWin::prefs(const SatelliteSim &sim) const
{
    const PhotoState &P = *sim.photo_;
    const CameraSettings &S = satphoto::camera().settings;
    nlohmann::json j;
    j["instrument"] = P.cur().id;
    j["mode"] = P.mode == 1 ? "binned" : "window";
    j["tracking"] = kTrackKey[std::clamp(P.tracking, 0, 4)];
    j["pointing"] = {{"frame", P.pointRaDec ? "radec" : "azalt"}, {"az", P.az}, {"alt", P.alt}, {"ra", P.ra}, {"dec", P.dec}, {"roll", P.roll}};
    j["exposure_s"] = P.exposureS;
    j["sequence"] = sequence;
    j["subs"] = subs;
    j["gap_s"] = gapS;
    j["live"] = live;
    j["live_stack"] = liveStack;
    j["seeing_arcsec"] = P.seeing;
    j["focus_offset_um"] = focusUm;
    j["mask"] = mask == 1 ? "bahtinov" : "none";
    j["shot_noise"] = S.shotNoise;
    j["read_noise"] = S.readNoise;
    j["hot_pixels"] = S.hotFraction > 0.0;
    j["combine"] = kCombineKey[std::clamp((int)S.combine, 0, 2)];
    j["kappa"] = S.kappa;
    j["align"] = S.align == CameraAlign::Sensor ? "sensor" : "sky";
    j["save_subs"] = S.saveSubs;
    j["view"] = kViewKey[std::clamp(viewAfter >= 0 ? viewAfter : view, 0, 4)];
    j["viewfinder"] = viewfinder;
    j["viewfinder_panel"] = viewPanel;
    j["iso"] = iso;
    j["field_frame"] = fieldFrame;
    j["stretch_auto"] = P.autoStretch;
    j["stretch_linked"] = P.stretchLinked;
    j["stretch_neutral"] = neutralSkyLevels().load();
    j["black"] = P.black[0];
    j["white"] = P.white[0];
    j["beta"] = P.beta;
    j["stars"] = P.wantStars;
    j["planets"] = P.wantPlanets;
    j["satellites"] = P.wantSats;
    j["sky"] = P.wantSky;
    j["extinction"] = P.extinction;
    j["deep_stars"] = P.wantDeepStars;
    j["faint_fill"] = P.wantFill;
    j["deep_sky_objects"] = P.wantDso;
    j["nebulae"] = P.wantNebulae;
    j["h_alpha_underlay"] = P.nebulaUnderlay;
    j["scene"] = P.wantScene;
    j["scene_milky_way"] = P.sceneMilkyWay;
    j["scene_zodiacal"] = P.sceneZodiacal;
    j["scene_occlude"] = P.sceneOcclude;
    j["frame_readout"] = open[kGrpFrame];
    j["frame_locked"] = locked;
    {
        // A mono instrument's filter when it is not the table's own ("" = as built).
        const photo::Instrument &I = P.cur();
        const bool asBuilt = I.baseBands.empty() || I.bands.empty() || I.bands[0].name == I.baseBands[0].name;
        j["filter"] = asBuilt ? std::string() : I.bands[0].name;
        j["solar_nd"] = I.solarNd;
    }
    if (P.tracking == 3)
        if (nlohmann::json k = satKey(sim, P.trackSat); !k.is_null()) j["track_sat"] = k;
    j["groups_open"] = std::vector<bool>(open, open + kGrpCount);
    j["instrument_details"] = instDetails;
    j["target"] = sim.photoTargetName_; // the target lookup's last go-to ("" = none)
    {
        const Camera &K = satphoto::camera();
        const DisplayLevels L = K.manualLevels();
        const DisplayMode m = K.display();
        j["display"] = !K.displayChosen() ? "" : (m == DisplayMode::Camera ? "camera" : (m == DisplayMode::Manual ? "manual" : "auto"));
        j["levels_black"] = L.black;
        j["levels_white"] = L.white;
        j["levels_mid"] = L.gamma;
        j["levels_curve"] = L.asShotCurve ? "srgb" : "asinh";
        j["levels_off"] = {L.off[0], L.off[1], L.off[2]};
    }
    j["metering"] = satphoto::meterModeName(satphoto::meter().mode);
    j["ev_comp"] = satphoto::meter().evComp;
    j["auto_exposure"] = satphoto::meter().autoExposure;
    j["live_view"] = P.liveView;
    {
        nlohmann::json v = satphoto::PhotoVideo::toJson(satphoto::photoVideo().settings);
        for (const char *k : {"seed", "keeptime", "iso", "kbps", "settle", "white", "skye"}) v.erase(k); // (a script's)
        j["video"] = v;
    }
    j["f_number"] = P.cur().focalRatio();
    return j;
}

// ── Settings: the "photo" block ───────────────────────────────────────────────────────────────────────────────────
void SatelliteSim::photoPrefsLoad(const nlohmann::json &p, bool isPatch)
{
    if (!p.is_object()) return;
    if (photoWin_ && photoWin_->adopted && photo_)
    {
        photoWin_->applyPrefs(*this, p, isPatch); // the window is live: the keys go straight to the state it shows
        return;
    }
    // Not opened yet: kept for the first open (loading settings never makes PhotoState).
    if (isPatch && photoPrefs_.is_object()) photoPrefs_.merge_patch(p);
    else photoPrefs_ = p;
}

nlohmann::json SatelliteSim::photoPrefsJson() const
{
    // (A video run borrows the exposure, the binning and the pointing: until it gives them back the block is the one kept
    // at its start, photoVideoPoll.)
    if (photoWin_ && photoWin_->adopted && photo_ && !(photo_->videoRun && !photoPrefs_.is_null())) return photoWin_->prefs(*this);
    return photoPrefs_; // as loaded; null = no block is written
}

// ── Open / close, and what runs every frame once the window has been opened ───────────────────────────────────────
void SatelliteSim::photoWindowToggle()
{
    if (phone::active()) return;   // (no photo mode there: web/MOBILE.md, "Not on a phone")
    photoChrome.open = !photoChrome.open;
    if (photoChrome.open) uiVisible = true;
}

void SatelliteSim::photoWindowTick()
{
    if (!photoWin_ || !photoWin_->adopted || !photo_) return;
    PhotoWin &W = *photoWin_;
    PhotoState &P = *photo_;
    Camera &C = satphoto::camera();
    const bool open = photoChrome.open;
    // The ISO's gain (an instrument without base_iso: 1). Not while a run goes: its subs keep the gain they began with.
    if (!W.busy(*this)) C.settings.gainScale = W.gainScale(P);
    P.viewBox[2] = P.viewBox[3] = 0.0f; // (buildPhotoWindow sets the panel's box again this frame)
    // Closed with nothing running: photo mode's video memory goes back to the eye (the target, the camera's display image,
    // the scene render's target, the layers; ~550 MB for the 135 mm 4096^2 window); the last frame waits in host memory
    // and is put back on the next open (PhotoState::parkGpu / ensureGpu). Held, it kept the eye near its VRAM budget
    // (issue_20261212_204114; perf.md "VRAM pressure: frame-size targets re-placed").
    if (ctx_)
    {
        const bool sceneBusy = photoSceneBusy();
        if (!open && !W.runOwned && !P.exposing && !satphoto::photoVideo().busy() && C.idle() && !sceneBusy && !P.parked && P.img != VK_NULL_HANDLE)
        {
            P.parkGpu(*ctx_);
            satphoto::cameraReleaseGpu(ctx_->device);
            photoSceneReleaseImage();
            Log::line("photo: closed, video memory released (the frame kept in host memory)");
        }
        else if (open && P.parked)
        {
            P.ensureGpu(*this, *ctx_);
            satphoto::cameraRefreshDisplay();
        }
    }
    if (open)
    {
        P.psfReady(); // the kernels follow the optics' settings on another thread: poll them in
        W.followTick(*this); // unlocked: the camera points where the eye looks
        // The viewfinder is this window's while it is open: shown once there is an image to show, unless the player
        // went back to the sky. (An exposure's start turns PhotoState::viewOn on by itself: the switch has to hold
        // against that.) In its panel the frame needs the UI (Tab hides both) and the panel's first layout.
        const bool panelOk = !W.viewPanel || (uiVisible && W.pip.w > 0.0f && W.pip.h > 0.0f);
        const bool haveFrame = ((P.exposing || P.done) && P.img != VK_NULL_HANDLE) || (P.liveView && P.liveReady()) ||
                               (satphoto::photoVideo().busy() && P.img != VK_NULL_HANDLE);
        P.viewOn = W.viewfinder && !W.frameHidden && panelOk && haveFrame;
        if (P.viewOn && W.viewPanel)
        {
            std::copy(W.pipBox, W.pipBox + 4, P.viewBox);
            std::copy(W.pipScreen, W.pipScreen + 2, P.viewBoxScreen);
        }
    }
    else if (W.wasOpen || W.runOwned)
        P.viewOn = false; // closing the window gives the view back; a run started here goes on unseen
    P.liveLevelsWanted = open; // an exposure still building is shown against the sky it has collected so far
    // A scene render takes the eye's camera for ~0.9 s: with the viewfinder off the player sees the last picture of
    // their own view instead (PhotoState::sceneHoldEye; photo-mode.md "The scene in an exposure"), held a few frames
    // past the render while the eye's clouds rebuild their history.
    P.sceneHoldEye = open || W.runOwned;
    P.sceneHoldTail = 8;
    if (W.wasOpen && !open) saveSettings();
    W.wasOpen = open;
    if (W.runOwned && !P.exposing && C.idle() && !satphoto::meter().shotPending()) // (auto: metering before the start)
    {
        W.runOwned = false;
        if (W.viewAfter >= 0) W.setView(W.viewAfter);
        W.viewAfter = -1;
    }
    if (W.exportJob != 0 && C.jobDone(W.exportJob))
    {
        const nlohmann::json r = C.jobResult(W.exportJob);
        W.exportJob = 0;
        W.exportOk = !r.contains("error");
        if (W.exportOk)
        {
            // Shown from the user data folder down: the full path has no space to wrap at.
            const std::filesystem::path dir(r.value("dir", std::string()));
            const int n = r.contains("files") && r["files"].is_array() ? (int)r["files"].size() : 0;
            char buf[160];
            std::snprintf(buf, sizeof(buf), tx(Txt::FmtPhotoExported), n, ("exports/photo/" + dir.filename().string()).c_str());
            W.exportMsg = buf;
        }
        else
        {
            char buf[160];
            std::snprintf(buf, sizeof(buf), tx(Txt::FmtPhotoExportFailed), r.value("error", std::string("?")).c_str());
            W.exportMsg = buf;
        }
    }
}

// ── Back to the sky ───────────────────────────────────────────────────────────────────────────────────────────────
// The window shows a frame (in its panel or over the whole view): Esc is photo mode's then, not the app's quit.
bool SatelliteSim::photoFrameShown() const
{
    return photoChrome.open && photoWin_ && photoWin_->adopted && photo_ && photo_->viewOn;
}

// Esc: the frame is put away (kept: "Show the frame" in the window, or the next Start, brings it back).
bool SatelliteSim::photoBackToSky()
{
    if (!photoFrameShown()) return false;
    photoWin_->frameHidden = true;
    photo_->viewOn = false;
    return true;
}

// ── The field frame ───────────────────────────────────────────────────────────────────────────────────────────────
// The sensor's rectangle and its centre on the eye view, while the window is open and the viewfinder is not shown.
// A straight line on the sensor is a great circle, and so a straight line in the eye's perspective too: each edge
// is cut into pieces only so that a part behind the eye can be dropped, then clipped to the screen. At most ~100
// segments, drawn anti-aliased by one UILines element under the windows; nothing is built when it is not drawn.
// Geometric directions, as the sensor's own: the eye view's refraction is not applied (under 0.1 deg above 10 deg).
// The segments are made by the window's build (fieldGeometry: the camera bar goes under the rectangle the same frame)
// and drawn by buildPhotoFieldFrame right after it.
void SatelliteSim::PhotoWin::fieldGeometry(SatelliteSim &sim, const UIInput &inp)
{
    segs.clear();
    frameFits = false;
    PhotoState &P = *sim.photo_;
    if (!fieldFrame || (P.viewOn && !P.viewBoxed()) || P.tw == 0 || P.th == 0) return; // (the panel leaves the sky live)
    // (not while a scene render has the camera, nor while the eye's picture is held over it: the frame would be
    // drawn through the render's camera)
    if ((P.exposing && P.scenePending()) || P.holdState != 0) return;
    const Basis B = P.basisNow(sim);
    const double f = P.focalPx(), cx = P.centreX(), cy = P.centreY();
    const glm::dvec3 ex(sim.eci2enuX), ey(sim.eci2enuY), ez(sim.eci2enuZ);
    const float sw = inp.screenW, sh = inp.screenH;
    auto project = [&](double px, double py, float &sx, float &sy) {
        const glm::dvec3 e = glm::normalize(B.z + B.x * ((px - cx) / f) - B.y * ((py - cy) / f));
        return sim.projectSkyDirToScreen(glm::vec3((float)glm::dot(e, ex), (float)glm::dot(e, ey), (float)glm::dot(e, ez)), sw, sh, sx, sy);
    };
    // The frame's panel has no background (the image under it is drawn before the UI): the lines stay out of it.
    const bool hole = P.viewOn && P.viewBoxed();
    const float hx = pip.x, hy = pip.y;
    auto add = [&](float ax, float ay, float bx, float by) {
        double u0, u1;
        if (!clipSeg(ax, ay, bx, by, sw, sh, u0, u1)) return;
        const float px0 = ax + (bx - ax) * (float)u0, py0 = ay + (by - ay) * (float)u0;
        const float px1 = ax + (bx - ax) * (float)u1, py1 = ay + (by - ay) * (float)u1;
        double h0, h1;
        if (!hole || !clipSeg(px0 - hx, py0 - hy, px1 - hx, py1 - hy, pip.w, pip.h, h0, h1))
        {
            segs.push_back({px0, py0, px1, py1});
            return;
        }
        // (the parts before and after the panel)
        if (h0 > 1e-4) segs.push_back({px0, py0, px0 + (px1 - px0) * (float)h0, py0 + (py1 - py0) * (float)h0});
        if (h1 < 1.0 - 1e-4) segs.push_back({px0 + (px1 - px0) * (float)h1, py0 + (py1 - py0) * (float)h1, px1, py1});
    };
    // (every point of the edges in front of the eye and on screen: the rectangle fits, the bar can go under it)
    bool fits = true;
    float x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f;
    auto edge = [&](double ax, double ay, double bx, double by) {
        constexpr int kPieces = 24;
        float px = 0.0f, py = 0.0f;
        bool pok = false;
        for (int i = 0; i <= kPieces; ++i)
        {
            const double u = (double)i / kPieces;
            float sx = 0.0f, sy = 0.0f;
            const bool ok = project(ax + (bx - ax) * u, ay + (by - ay) * u, sx, sy);
            if (ok && pok) add(px, py, sx, sy);
            if (!ok || sx < 0.0f || sy < 0.0f || sx > sw || sy > sh) fits = false;
            if (ok) x0 = std::min(x0, sx), y0 = std::min(y0, sy), x1 = std::max(x1, sx), y1 = std::max(y1, sy);
            px = sx, py = sy, pok = ok;
        }
    };
    const double w = (double)P.tw, h = (double)P.th;
    edge(0.0, 0.0, w, 0.0);
    edge(w, 0.0, w, h);
    edge(w, h, 0.0, h);
    edge(0.0, h, 0.0, 0.0);
    frameFits = fits;
    frameBox[0] = x0, frameBox[1] = y0, frameBox[2] = x1, frameBox[3] = y1;
    {
        // The boresight: a small cross, and a tick towards image-up so the roll can be read.
        float sx = 0.0f, sy = 0.0f, ux = 0.0f, uy = 0.0f;
        if (project(cx, cy, sx, sy) && project(cx, cy - 0.04 * h, ux, uy))
        {
            const float r = (float)sim.fs(6);
            add(sx - r, sy, sx + r, sy);
            add(sx, sy - r, sx, sy + r);
            add(sx, sy, ux, uy);
        }
    }
}

void SatelliteSim::buildPhotoFieldFrame(const UIInput &inp)
{
    if (!photoChrome.open || !uiVisible || !photoWin_ || !photoWin_->adopted || !photo_) return;
    PhotoWin &W = *photoWin_;
    if (W.segs.empty()) return; // (fieldGeometry, in the window's build this frame)
    const float sw = inp.screenW, sh = inp.screenH;
    W.lines.segs = W.segs.data();
    W.lines.count = (int)W.segs.size();
    W.lines.color = palV(Pal::textBright, 0.85f);
    W.lines.thickness = 1.25f;
    CLAY(CLAY_ID("PhotoFieldFrame"), {.layout = {.sizing = {CLAY_SIZING_FIXED(sw), CLAY_SIZING_FIXED(sh)}},
                                      .floating = {.zIndex = 1,
                                                   .attachPoints = {.element = CLAY_ATTACH_POINT_LEFT_TOP,
                                                                    .parent = CLAY_ATTACH_POINT_LEFT_TOP},
                                                   .pointerCaptureMode = CLAY_POINTER_CAPTURE_MODE_PASSTHROUGH,
                                                   .attachTo = CLAY_ATTACH_TO_ROOT},
                                      .custom = {.customData = &W.lines}})
    {
    }
}

// ── The window ────────────────────────────────────────────────────────────────────────────────────────────────────
void SatelliteSim::buildPhotoWindow(const UIInput &inp, UIRenderer &ui)
{
    if (!photoChrome.open) return;
    if (!photoWin_) photoWin_ = std::make_shared<PhotoWin>();
    PhotoWin &W = *photoWin_;
    W.adopt(*this);
    PhotoState &P = *photo_;
    Camera &C = satphoto::camera();
    const CameraStatus st = C.status();
    satphoto::PhotoVideo &V = satphoto::photoVideo();
    const bool filming = V.busy();
    const bool busy = P.exposing || st.sequenceActive || filming;

    if (photoChrome.w <= 0.0f)
    {
        photoChrome.w = winDefault(400.0f, 0.40f, inp.screenW, 380.0f);
        photoChrome.h = winDefault(std::min(860.0f, inp.screenH - 130.0f), 0.80f, inp.screenH, 420.0f);
    }
    const float defaultX = std::max(16.0f, inp.screenW - photoChrome.w - 24.0f);
    const float defaultY = 48.0f;

    // What a click asks for runs after the layout: several control methods wait for the GPU.
    std::vector<std::function<void()>> acts;

    auto text = [&](const char *s, Clay_Color c, int size, bool wrap = false) {
        CLAY_TEXT(pcs(s), CLAY_TEXT_CONFIG({.textColor = c, .fontSize = fs(size),
                                            .wrapMode = wrap ? CLAY_TEXT_WRAP_WORDS : CLAY_TEXT_WRAP_NONE}));
    };
    auto rowCfg = [&](float gap) {
        Clay_LayoutConfig l{};
        l.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT((float)fs(20) + 6.0f)};
        l.padding = {2, 2, 2, 2};
        l.childGap = (uint16_t)gap;
        l.childAlignment = {.y = CLAY_ALIGN_Y_CENTER};
        l.layoutDirection = CLAY_LEFT_TO_RIGHT;
        return l;
    };
    auto label = [&](const char *key, uint32_t idx, const char *s, const char *tip) {
        CLAY(CLAY_SIDI(pcs(key), idx), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)}}})
        {
            const bool h = Clay_Hovered();
            if (tip) ui.tooltip(inp, h, tip, fs(11));
            text(s, Pal::volLabel, 12, true);
        }
    };
    // A number: a text box on click when enabled, plain text when not.
    auto field = [&](int id, double &v, double vmin, double vmax, const char *fmt, bool enabled) {
        if (enabled)
            numberFieldD(inp, ui, CLAY_IDI("PhotoNumV", (uint32_t)id), v, vmin, vmax, fmt, 66.0f, 12, Pal::volValue);
        else
            text(uiKitStr(fmt, v), Pal::textHint, 12);
    };
    // A value row: label, the value, - / +. True when v changed.
    auto num = [&](int id, const char *lbl, double &v, double vmin, double vmax, double step, const char *fmt,
                   const char *tip, bool enabled = true) {
        const double old = v;
        CLAY(CLAY_IDI("PhotoNum", (uint32_t)id), {.layout = rowCfg(6.0f)})
        {
            label("PhotoNumL", (uint32_t)id, lbl, tip);
            field(id, v, vmin, vmax, fmt, enabled);
            if (uiButton(inp, ui, "PhotoMinus", id, "-", nullptr, false, enabled))
                v = std::clamp(v - step, vmin, vmax);
            if (uiButton(inp, ui, "PhotoPlus", id, "+", nullptr, false, enabled))
                v = std::clamp(v + step, vmin, vmax);
        }
        return v != old;
    };
    // Two values on one row (a coordinate pair). Returns 1 / 2 for the one that changed, else 0.
    auto pair = [&](int idA, int idB, const char *lbl, double &a, double aMin, double aMax, double &b, double bMin,
                    double bMax, const char *fmt, const char *tip, bool enabled) {
        const double oa = a, ob = b;
        CLAY(CLAY_IDI("PhotoNum", (uint32_t)idA), {.layout = rowCfg(6.0f)})
        {
            label("PhotoNumL", (uint32_t)idA, lbl, tip);
            field(idA, a, aMin, aMax, fmt, enabled);
            field(idB, b, bMin, bMax, fmt, enabled);
        }
        return a != oa ? 1 : (b != ob ? 2 : 0);
    };
    // One of a few: a label and the kit's segmented control (ids key:<option>); the choice as plain text while it is
    // locked. Returns the option clicked, or -1.
    auto choice = [&](const char *key, const char *lbl, const char *const *opts, const char *const *tips, int n, int cur,
                      const char *tip, bool enabled = true) {
        int picked = -1;
        CLAY(CLAY_SIDI(pcs(key), 900u), {.layout = rowCfg(4.0f)})
        {
            label(key, 901u, lbl, tip);
            if (enabled)
                picked = uiSegmented(inp, ui, key, opts, tips, n, cur);
            else
                text(opts[std::clamp(cur, 0, n - 1)], Pal::textHint, 12);
        }
        return picked == cur ? -1 : picked;
    };
    auto toggle = [&](const char *key, const char *lbl, bool v, const char *tip) {
        bool b = v;
        return uiToggleRow(inp, ui, key, 0, lbl, b, tip) ? 1 : 0;
    };
    // A switch under another one (indented by `level`). Without what it needs (`enabled` false) it is drawn greyed,
    // with the kit row's ids (key:0 is the pill) so a click lands and does nothing, and `why` as its tooltip.
    auto toggleIf = [&](const char *key, const char *lbl, bool v, const char *tip, int level, bool enabled, const char *why) {
        int r = 0;
        CLAY(CLAY_SIDI(pcs(key), 950u), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                                     .padding = {(uint16_t)(14 * level), 0, 0, 0}}})
        {
            if (enabled)
                r = toggle(key, lbl, v, tip);
            else
            {
                CLAY(CLAY_SIDI(pcs(key), 0x30000u), {.layout = rowCfg(8.0f)})
                {
                    CLAY(CLAY_SIDI(pcs(key), 0x40000u), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)}}})
                    {
                        ui.tooltip(inp, Clay_Hovered(), why, fs(11));
                        text(lbl, Pal::textHint, 12, true);
                    }
                    Clay_Color bg = Pal::btnIdle;
                    bg.a *= 0.5f;
                    CLAY(CLAY_SIDI(pcs(key), 0u), {.layout = {.sizing = {CLAY_SIZING_FIXED((float)fs(40)), CLAY_SIZING_FIXED((float)fs(20))},
                                                              .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER}},
                                                   .backgroundColor = bg,
                                                   .cornerRadius = CLAY_CORNER_RADIUS(3)})
                    {
                        ui.tooltip(inp, Clay_Hovered(), why, fs(11));
                        text(v ? tx(Txt::LblOn) : tx(Txt::LblOff), Pal::textHint, 11);
                    }
                }
            }
        }
        return r;
    };

    // ── 1. Instrument (its name and "Change" are the window's top line) ──
    auto grpInstrument = [&]() {
        const photo::Instrument &I = P.cur();
        if (W.instList)
        {
            // Choosing: only the list (a pick folds it back to the summary below).
            for (int i = 0; i < (int)P.instruments.size(); ++i)
                if (uiButton(inp, ui, "PhotoInst", i, P.instruments[(size_t)i].name.c_str(), nullptr, i == P.inst, !busy || i == P.inst, true))
                {
                    if (!busy && i != P.inst) acts.push_back([this, &W, i]() { W.setInstrument(*this, i); });
                    W.instList = false; // picked (or the chosen one confirmed): the list folds to its name
                }
            return;
        }
        // The summary: what the frame covers and its image, in one line (the read-outs are under Details).
        text(uiKitStr(tx(Txt::FmtPhotoInstSummary), I.fieldDeg((double)P.tw, P.bin), I.fieldDeg((double)P.th, P.bin),
                      I.plateScaleArcsec(P.bin), P.tw, P.th),
             Pal::textDim, 11, true);
        const bool big = I.widthPx > (int)kMaxSide || I.heightPx > (int)kMaxSide;
        if (big)
        {
            const char *const opts[2] = {tx(Txt::OptPhotoAreaCrop), tx(Txt::OptPhotoAreaWhole)};
            const int m = choice("PhotoArea", tx(Txt::LblPhotoArea), opts, nullptr, 2, P.mode == 1 ? 1 : 0, tx(Txt::TipPhotoArea), !busy);
            if (m >= 0)
                acts.push_back([this, &W, &P, m]() {
                    P.setMode(m);
                    W.retarget(*this);
                });
        }
        // The filter: a mono sensor takes another one (PhotoState::setFilter); a colour sensor's are in its pixels.
        const bool mono = !I.bayer && I.bands.size() == 1;
        CLAY(CLAY_ID("PhotoFilterRow"), {.layout = rowCfg(6.0f)})
        {
            label("PhotoFilterL", 0, tx(Txt::LblPhotoFilter), mono ? nullptr : tx(Txt::TipPhotoFilterColour));
            if (mono)
                text(uiKitStr(tx(Txt::FmtPhotoFilterMono), I.bands[0].name.c_str(), I.bands[0].lambdaNm), Pal::volValue, 12);
            else
            {
                std::string names;
                for (const photo::InstrumentBand &b : I.bands) names += (names.empty() ? "" : " ") + b.name;
                text(uiKitStr(tx(Txt::FmtPhotoFilterColour), names.c_str()), Pal::textHint, 12);
            }
            if (uiButton(inp, ui, "PhotoFilterPick", 0, tx(Txt::BtnPhotoFilterPick), mono ? tx(Txt::TipPhotoFilterPick) : tx(Txt::TipPhotoFilterColour),
                         W.filterList && mono, mono && !busy) &&
                mono && !busy)
                W.filterList = !W.filterList;
        }
        if (mono && W.filterList && !busy)
        {
            // (photo::filterNames() without G, a colour camera's green: no filter a mono camera is sold with)
            static const std::vector<std::string> kFilters = [] {
                std::vector<std::string> v;
                for (const std::string &s : photo::filterNames())
                    if (s != "G") v.push_back(s);
                return v;
            }();
            const bool asBuilt = I.baseBands.empty() || I.bands[0].name == I.baseBands[0].name;
            const int n = (int)kFilters.size() + 1, perRow = (n + 1) / 2;
            for (int row = 0; row < 2; ++row)
                CLAY(CLAY_IDI("PhotoFilterBtns", (uint32_t)row), {.layout = rowCfg(4.0f)})
                {
                    for (int i = row * perRow; i < std::min(n, (row + 1) * perRow); ++i)
                    {
                        const bool narrow = i > 0 && (kFilters[(size_t)i - 1] == "Ha" || kFilters[(size_t)i - 1] == "OIII" || kFilters[(size_t)i - 1] == "SII");
                        const char *lbl = i == 0 ? tx(Txt::OptPhotoFilterAsBuilt) : kFilters[(size_t)i - 1].c_str();
                        const char *tip = i == 0 ? tx(Txt::TipPhotoFilterAsBuilt) : (narrow ? tx(Txt::TipPhotoFilterNarrow) : tx(Txt::TipPhotoFilterBand));
                        const bool on = i == 0 ? asBuilt : (!asBuilt && I.bands[0].name == kFilters[(size_t)i - 1]);
                        if (uiButton(inp, ui, "PhotoFilter", i, lbl, tip, on, true, true))
                        {
                            const std::string name = i == 0 ? std::string() : kFilters[(size_t)i - 1];
                            acts.push_back([&W, &P, name]() {
                                std::string err;
                                if (!P.setFilter(name, &err)) W.note = err;
                                W.filterList = false;
                                W.frameWall = -1e300;
                            });
                        }
                    }
                }
        }
        // The solar filter: a film over the front of any instrument (Instrument::solarNd).
        {
            const char *const sOpts[3] = {tx(Txt::OptPhotoSolarOff), tx(Txt::OptPhotoSolarNd5), tx(Txt::OptPhotoSolarNd38)};
            const char *const sTips[3] = {tx(Txt::TipPhotoSolarOff), tx(Txt::TipPhotoSolarNd5), tx(Txt::TipPhotoSolarNd38)};
            const int cur = I.solarNd <= 0.0 ? 0 : (std::abs(I.solarNd - 5.0) < 0.05 ? 1 : (std::abs(I.solarNd - 3.8) < 0.05 ? 2 : -1));
            if (const int m = choice("PhotoSolar", tx(Txt::LblPhotoSolar), sOpts, sTips, 3, cur, nullptr, !busy); m >= 0)
                acts.push_back([&W, &P, m]() {
                    P.setSolar(m == 0 ? 0.0 : (m == 1 ? 5.0 : 3.8));
                    W.frameWall = -1e300;
                });
        }
        // The read-outs: reference, not controls (folded by default; `instrument_details` in the block).
        uiGroup(inp, "PhotoInstDetails", 0, tx(Txt::SecPhotoInstDetails), W.instDetails, [&]() {
            const char *image = big ? (P.mode == 1 ? uiKitStr(tx(Txt::FmtPhotoImageBinned), P.tw, P.th, P.bin)
                                                   : uiKitStr(tx(Txt::FmtPhotoImageCrop), P.tw, P.th))
                                    : uiKitStr(tx(Txt::FmtPhotoImageWhole), P.tw, P.th);
            const UIDataRow rows[] = {
                {tx(Txt::LblPhotoAperture), uiKitStr(tx(Txt::FmtPhotoAperture), I.apertureMm, I.focalRatio())},
                {tx(Txt::LblPhotoFocal), uiKitStr(tx(Txt::FmtPhotoFocal), I.focalMm)},
                {tx(Txt::LblPhotoField), uiKitStr(tx(Txt::FmtPhotoField), I.fieldDeg((double)P.tw, P.bin), I.fieldDeg((double)P.th, P.bin))},
                {tx(Txt::LblPhotoScale), uiKitStr(tx(Txt::FmtPhotoScale), I.plateScaleArcsec(P.bin))},
                {tx(Txt::LblPhotoSensorSize), uiKitStr(tx(Txt::FmtPhotoSensorSize), I.widthPx, I.heightPx, I.pixelUm)},
                {tx(Txt::LblPhotoImage), image},
            };
            uiDataList("PhotoInstFacts", 0, rows, (int)(sizeof(rows) / sizeof(rows[0])));
        });
    };

    // ── 2. Pointing and tracking ──
    auto grpPointing = [&]() {
        buildPhotoTargetLookup(inp, ui); // "Target" and its look-up popup (SatelliteSimPhotoTargets.cpp)
        // Where the boresight is now, both ways (satellite-rate: where its satellite is).
        const Basis B = P.basisNow(*this);
        double ra = std::fmod(std::atan2(B.z.y, B.z.x) / kRadP + 360.0, 360.0);
        double dec = std::asin(std::clamp(B.z.z, -1.0, 1.0)) / kRadP;
        const glm::dvec3 enu(glm::dot(B.z, glm::dvec3(eci2enuX)), glm::dot(B.z, glm::dvec3(eci2enuY)), glm::dot(B.z, glm::dvec3(eci2enuZ)));
        double az = std::fmod(std::atan2(enu.x, enu.y) / kRadP + 360.0, 360.0);
        double alt = std::asin(std::clamp(enu.z, -1.0, 1.0)) / kRadP;
        const bool onSat = P.tracking == 3 && P.trackingValid(*this);
        {
            const double hrs = ra / 15.0, ad = std::abs(dec);
            int rh = (int)hrs, rm = (int)((hrs - rh) * 60.0);
            double rs = ((hrs - rh) * 60.0 - rm) * 60.0;
            if (rs >= 59.95) rs = 0.0, rm += 1;
            if (rm >= 60) rm -= 60, rh = (rh + 1) % 24;
            int ds = (int)std::lround(ad * 3600.0);
            const int dd = ds / 3600, dm = (ds % 3600) / 60;
            ds %= 60;
            UIDataRow rows[3] = {
                {tx(Txt::LblPhotoRaDec), uiKitStr(tx(Txt::FmtPhotoRaDec), rh, rm, rs, dec < 0.0 ? '-' : '+', dd, dm, ds)},
                {tx(Txt::LblPhotoAzAlt), uiKitStr(tx(Txt::FmtPhotoAzAlt), az, alt)},
                {tx(Txt::LblPhotoTrackedSat), uiKitStr(tx(Txt::FmtPhotoTrackedSat), P.trackSat)},
            };
            uiDataList("PhotoPointNow", 0, rows, onSat ? 3 : 2);
        }
        const bool edit = !busy && !onSat;
        if (const int ch = pair(kNumAz, kNumAlt, tx(Txt::LblPhotoSetAzAlt), az, 0.0, 360.0, alt, -90.0, 90.0, "%.2f",
                                tx(Txt::TipPhotoSetAzAlt), edit);
            ch != 0)
            acts.push_back([&W, &P, az, alt, ch]() {
                W.locked = true; // (a typed pointing holds the frame)
                // (the coordinate that was not typed keeps its stored value when the pointing is held in this frame)
                const bool own = !P.pointRaDec;
                P.pointAtAzAlt(ch == 1 || !own ? az : P.az, ch == 2 || !own ? alt : P.alt);
            });
        if (const int ch = pair(kNumRa, kNumDec, tx(Txt::LblPhotoSetRaDec), ra, 0.0, 360.0, dec, -90.0, 90.0, "%.3f",
                                tx(Txt::TipPhotoSetRaDec), edit);
            ch != 0)
            acts.push_back([&W, &P, ra, dec, ch]() {
                W.locked = true;
                const bool own = P.pointRaDec;
                P.pointAtRaDec(ch == 1 || !own ? ra : P.ra, ch == 2 || !own ? dec : P.dec);
            });
        double roll = P.roll;
        if (num(kNumRoll, tx(Txt::LblPhotoRoll), roll, -180.0, 180.0, 5.0, "%.1f", tx(Txt::TipPhotoRoll), !busy))
            acts.push_back([&P, roll]() { P.setRoll(roll); });
        CLAY(CLAY_ID("PhotoPointBtns"), {.layout = rowCfg(6.0f)})
        {
            // (unlocked, the camera already points where the eye looks: the button is for a locked frame)
            const bool can = !busy && W.locked;
            if (uiButton(inp, ui, "PhotoPointHere", 0, tx(Txt::BtnPhotoPointHere), tx(Txt::TipPhotoPointHere), false, can, true) && can)
                acts.push_back([this, &W]() { W.lookHere(*this); });
        }
        CLAY(CLAY_ID("PhotoPointBtns2"), {.layout = rowCfg(6.0f)})
        {
            const bool sel = selectedSatIndex >= 0 && (uint32_t)selectedSatIndex < activeSatCount;
            // The Moon, a planet, a comet or a star selected in the sky (2026-12-15, issue_20261215_203855): the row's
            // button aims at it in one click (the target go-to; the tracking chosen below holds it).
            if (!sel && photoSelectionIsBody())
            {
                if (uiButton(inp, ui, "PhotoPointSel", 0, tx(Txt::BtnPhotoPointSel), tx(Txt::TipPhotoPointSel), false, !busy, true) &&
                    !busy)
                    acts.push_back([this]() {
                        std::string msg;
                        photoGotoSelected(msg);
                    });
            }
            else if (uiButton(inp, ui, "PhotoFollowSat", 0, tx(Txt::BtnPhotoFollowSat),
                              sel ? tx(Txt::TipPhotoFollowSat) : tx(Txt::TipPhotoFollowSatNone), onSat && P.trackSat == selectedSatIndex,
                              sel && !busy, true) &&
                     sel && !busy)
                acts.push_back([this, &W]() { W.followSelected(*this); });
        }
        const char *const opts[5] = {tx(Txt::OptPhotoTrackFixed), tx(Txt::OptPhotoTrackAltAz), tx(Txt::OptPhotoTrackEq), tx(Txt::OptPhotoTrackSat),
                                     tx(Txt::OptPhotoTrackSun)};
        const char *const tips[5] = {tx(Txt::TipPhotoTrackFixed), tx(Txt::TipPhotoTrackAltAz), tx(Txt::TipPhotoTrackEq), tx(Txt::TipPhotoTrackSat),
                                     tx(Txt::TipPhotoTrackSun)};
        if (const int m = choice("PhotoTrack", tx(Txt::LblPhotoTracking), opts, tips, 5, std::clamp(P.tracking, 0, 4), nullptr, !busy); m >= 0)
            acts.push_back([this, &W, m]() { W.setTracking(*this, m); });
        if (toggle("PhotoFrameOn", tx(Txt::LblPhotoFieldFrame), W.fieldFrame, tx(Txt::TipPhotoFieldFrame)))
            W.fieldFrame = !W.fieldFrame;
    };

    // The progress: "sub k of n, seconds" (the window's status line, the camera bar, the frame's panel).
    const char *prog = tx(Txt::NotePhotoReady);
    if (busy)
    {
        const int n = std::max(st.subsWanted, 1), k = std::clamp(st.subsStarted, 1, n);
        const double total = st.subExposureS > 0.0 ? st.subExposureS : P.exposureS;
        prog = n > 1 ? uiKitStr(tx(Txt::FmtPhotoProgressSeq), k, n, P.exposing ? P.accS : total, total)
                     : uiKitStr(tx(Txt::FmtPhotoProgressOne), P.accS, total);
        // (the exposure waits for its scene render(s), ~0.9 s each, before its first light)
        if (P.exposing && P.scenePending()) prog = tx(Txt::NotePhotoRenderingScene);
    }
    else if (satphoto::meter().shotPending())
        prog = tx(Txt::NotePhotoMetering); // (auto exposure: the reading before the shutter opens)
    else if (st.jobsQueued > 0)
        prog = tx(Txt::NotePhotoProcessing);
    else if (st.stackFrames > 1)
        prog = uiKitStr(tx(Txt::FmtPhotoDone), st.stackFrames);
    else if (st.stackFrames == 1)
        prog = tx(Txt::NotePhotoDoneOne);
    // What keeps the shutter from opening, or a note: the status line shows it in place of the progress (a run on the
    // clock waits while time is paused: said for as long as that is so).
    const bool waiting = busy && timePaused && (P.exposing ? P.live : st.live);
    const char *warn = !st.lastError.empty() ? uiKitStr("%s", st.lastError.c_str())
                       : waiting             ? tx(Txt::NotePhotoPaused)
                       : !W.note.empty()     ? uiKitStr("%s", W.note.c_str())
                       : !P.trackingValid(*this) ? tx(Txt::NotePhotoNoSat)
                                                 : nullptr;

    // ── The window's top (issue_20261213_014255, "the top is a mess"): the instrument's name with Change, and one
    // status line; nothing else is pinned. What is touched for every shot is on the camera bar under the field frame
    // (below); the rest of the capture is the Capture group. ──
    auto top = [&]() {
        CLAY(CLAY_ID("PhotoInstRow"), {.layout = rowCfg(6.0f)})
        {
            CLAY(CLAY_ID("PhotoInstName"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)}}})
            {
                text(P.cur().name.c_str(), Pal::textPrimary, 12, true);
            }
            if (uiButton(inp, ui, "PhotoInstList", 0, tx(Txt::BtnPhotoChange), tx(Txt::TipPhotoChange), W.instList, !busy) && !busy)
            {
                W.instList = !W.instList;
                if (W.instList) W.open[kGrpInstrument] = true; // (the list is in the Instrument group)
            }
        }
        CLAY(CLAY_ID("PhotoStatus"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)}, .padding = {2, 2, 0, 2}}})
        {
            if (warn) text(warn, Pal::textWarn, 11, true);
            else text(prog, busy ? Pal::textBright : Pal::textDim, 11, true);
        }
    };

    // ── 3. Capture: what of the capture is not on the camera bar (the shutter's clock; a sequence's gap, total and
    // running stack). ──
    auto grpCapture = [&]() {
        const char *const clk[2] = {tx(Txt::OptPhotoClockInstant), tx(Txt::OptPhotoClockLive)};
        const char *const clkTips[2] = {tx(Txt::TipPhotoClockInstant), tx(Txt::TipPhotoClockLive)};
        if (const int m = choice("PhotoClock", tx(Txt::LblPhotoClock), clk, clkTips, 2, W.live ? 1 : 0, nullptr, !busy); m >= 0)
            W.live = m == 1;
        // The light meter: how it reads the frame, and the compensation (thirds of a stop) its target moves by.
        {
            satphoto::Meter &M = satphoto::meter();
            const char *const mm[3] = {tx(Txt::OptPhotoMeterAverage), tx(Txt::OptPhotoMeterCentre), tx(Txt::OptPhotoMeterHighlight)};
            const char *const mmTips[3] = {tx(Txt::TipPhotoMeterAverage), tx(Txt::TipPhotoMeterCentre), tx(Txt::TipPhotoMeterHighlight)};
            if (const int m = choice("PhotoMeterMode", tx(Txt::LblPhotoMeterMode), mm, mmTips, 3, std::clamp((int)M.mode, 0, 2), nullptr); m >= 0)
                M.setMode((satphoto::MeterMode)m);
            double ev = M.evComp;
            if (num(kNumEvComp, tx(Txt::LblPhotoEvComp), ev, -3.0, 3.0, 1.0 / 3.0, "%+.1f", tx(Txt::TipPhotoEvComp)))
                M.setCompensation(ev);
        }
        if (W.sequence)
        {
            num(kNumGap, tx(Txt::LblPhotoGapShort), W.gapS, 0.0, 3600.0, 1.0, "%.4g", tx(Txt::TipPhotoGapS), !busy);
            const UIDataRow total[1] = {{tx(Txt::LblPhotoTotal), uiKitStr(tx(Txt::FmtPhotoTotal), W.subs, P.exposureS, W.subs * P.exposureS)}};
            uiDataList("PhotoTotal", 0, total, 1);
            if (toggle("PhotoLiveStack", tx(Txt::LblPhotoLiveStack), W.liveStack, tx(Txt::TipPhotoLiveStack)))
                W.liveStack = !W.liveStack;
        }
        else
            text(tx(Txt::NotePhotoCaptureOne), Pal::textHint, 11, true);
    };

    // ── The camera bar's pieces (placed under the field frame after the window, below). ──
    // One cell: [label] value [unit] - +, with the ids of `num` (PhotoNum / PhotoNumV / PhotoMinus / PhotoPlus :<id>);
    // `down` / `up` are what - and + give. True when v changed.
    auto cell = [&](int id, const char *lbl, const char *unit, const char *tip, double &v, double vmin, double vmax, double down,
                    double up, const char *fmt, bool enabled) {
        const double old = v;
        CLAY(CLAY_IDI("PhotoNum", (uint32_t)id), {.layout = {.sizing = {CLAY_SIZING_FIT(0), CLAY_SIZING_FIT(0)},
                                                              .childGap = 4,
                                                              .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                                              .layoutDirection = CLAY_LEFT_TO_RIGHT}})
        {
            if (lbl)
                CLAY(CLAY_IDI("PhotoNumL", (uint32_t)id), {.layout = {.sizing = {CLAY_SIZING_FIT(0), CLAY_SIZING_FIT(0)}}})
                {
                    if (tip) ui.tooltip(inp, Clay_Hovered(), tip, fs(11));
                    text(lbl, Pal::volLabel, 11);
                }
            field(id, v, vmin, vmax, fmt, enabled);
            if (unit)
                CLAY(CLAY_IDI("PhotoNumU", (uint32_t)id), {.layout = {.sizing = {CLAY_SIZING_FIT(0), CLAY_SIZING_FIT(0)}}})
                {
                    if (tip) ui.tooltip(inp, Clay_Hovered(), tip, fs(11));
                    text(unit, Pal::volLabel, 11);
                }
            if (uiButton(inp, ui, "PhotoMinus", id, "-", nullptr, false, enabled)) v = std::clamp(down, vmin, vmax);
            if (uiButton(inp, ui, "PhotoPlus", id, "+", nullptr, false, enabled)) v = std::clamp(up, vmin, vmax);
        }
        return v != old;
    };
    // An icon button (<key>:0, a square with the icon atlas' `icon` and a tooltip; lit when `on`; `primary`: the
    // shutter, larger, round, in the accent colour).
    auto barIcon = [&](const char *key, int icon, const char *tip, bool on, bool enabled, bool primary) {
        const Clay_ElementId id = CLAY_SIDI(pcs(key), 0u);
        const bool hov = enabled && uiHov_[id.id];
        Clay_Color bg = primary || on ? (hov ? Pal::btnAccentHv : Pal::btnAccent) : (hov ? Pal::btnHover : Pal::btnIdle);
        if (!enabled) bg.a *= 0.5f;
        const float sz = (float)fs(primary ? 30 : 24), isz = (float)fs(primary ? 18 : 15);
        bool click = false;
        CLAY(id, {.layout = {.sizing = {CLAY_SIZING_FIXED(sz), CLAY_SIZING_FIXED(sz)},
                             .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER}},
                  .backgroundColor = bg,
                  .cornerRadius = CLAY_CORNER_RADIUS(primary ? sz * 0.5f : 4.0f)})
        {
            const bool n = Clay_Hovered();
            if (enabled)
            {
                uiHovRoll(id.id, n);
                sndClick(n, inp.lmbPressed);
                click = n && inp.lmbPressed;
            }
            if (tip) ui.tooltip(inp, n, tip, fs(11));
            CLAY(CLAY_SIDI(pcs(key), 1u), {.layout = {.sizing = {CLAY_SIZING_FIXED(isz), CLAY_SIZING_FIXED(isz)}},
                                           .image = {.imageData = (void *)(intptr_t)(icon + 1)}})
            {
            }
        }
        return click;
    };
    auto barDivider = [&](uint32_t i) {
        CLAY(CLAY_IDI("PhotoBarDiv", i), {.layout = {.sizing = {CLAY_SIZING_FIXED(1), CLAY_SIZING_FIXED((float)fs(20))}},
                                          .backgroundColor = Pal::divider})
        {
        }
    };
    // A value shown as a label ("1/4000", "f/5.6") on a stepped scale: - / + step to the neighbouring step, a click
    // types (`parse` reads the text; false: ignored). Ids as `cell` (PhotoNum / PhotoNumV / PhotoMinus / PhotoPlus :<id>).
    // Returns the new value, or 0 when nothing changed.
    auto stepCell = [&](int id, const char *lbl, const char *tip, const std::vector<double> &steps, double v, double vmin, double vmax,
                        const std::string &shown, auto parse, bool enabled) {
        double nv = 0.0;
        double down = vmin, up = vmax;
        bool haveDown = false, haveUp = false;
        for (const double s : steps)
        {
            if (s < v * (1.0 - 1e-6)) down = s, haveDown = true;
            if (s > v * (1.0 + 1e-6) && !haveUp) up = s, haveUp = true;
        }
        if (!haveDown) down = vmin;
        if (!haveUp) up = std::min(vmax, v * std::exp2(1.0 / 3.0)); // (past the last step: thirds of a stop)
        const Clay_ElementId fid = CLAY_IDI("PhotoNumV", (uint32_t)id);
        CLAY(CLAY_IDI("PhotoNum", (uint32_t)id), {.layout = {.sizing = {CLAY_SIZING_FIT(0), CLAY_SIZING_FIT(0)},
                                                              .childGap = 4,
                                                              .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                                              .layoutDirection = CLAY_LEFT_TO_RIGHT}})
        {
            if (lbl)
                CLAY(CLAY_IDI("PhotoNumL", (uint32_t)id), {.layout = {.sizing = {CLAY_SIZING_FIT(0), CLAY_SIZING_FIT(0)}}})
                {
                    if (tip) ui.tooltip(inp, Clay_Hovered(), tip, fs(11));
                    text(lbl, Pal::volLabel, 11);
                }
            if (textEdit_.doneId == fid.id)
            {
                const std::string typed = textEdit_.doneBuf;
                textEdit_.doneId = 0;
                double t = 0.0;
                if (parse(typed, t) && std::isfinite(t) && t > 0.0) nv = std::clamp(t, vmin, vmax);
            }
            const float w = (float)fs(12) * 4.4f;
            if (!enabled)
                text(uiKitStr("%s", shown.c_str()), Pal::textHint, 12);
            else if (textEdit_.id == fid.id)
            {
                std::string val = shown;
                textField(inp, ui, fid, val, w, 12.0f);
            }
            else
            {
                const uint16_t f = fs(12);
                const bool hovPrev = Clay_PointerOver(fid);
                CLAY(fid, {.layout = {.sizing = {CLAY_SIZING_FIXED(w), CLAY_SIZING_FIXED((float)f + 8.0f)},
                                      .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER}},
                           .backgroundColor = hovPrev ? Pal::ghostHover : Clay_Color{0, 0, 0, 0},
                           .cornerRadius = CLAY_CORNER_RADIUS(3),
                           .border = {.color = hovPrev ? Pal::fieldBorderHv : Clay_Color{0, 0, 0, 0}, .width = CLAY_BORDER_ALL(1)}})
                {
                    const bool hov = Clay_Hovered();
                    ui.tooltip(inp, hov, tip ? tip : tx(Txt::TipClickToTypeAValue), fs(11));
                    const char *s = textFieldStr(shown);
                    CLAY_TEXT((Clay_String{false, (int32_t)strlen(s), s}),
                              CLAY_TEXT_CONFIG({.textColor = Pal::volValue, .fontSize = f, .wrapMode = CLAY_TEXT_WRAP_NONE}));
                    if (hov && inp.lmbPressed)
                    {
                        textEditFocus(fid.id, shown);
                        textEdit_.drawn = textEdit_.hovered = true;
                    }
                }
            }
            if (uiButton(inp, ui, "PhotoMinus", id, "-", nullptr, false, enabled && down < v)) nv = down;
            if (uiButton(inp, ui, "PhotoPlus", id, "+", nullptr, false, enabled && up > v)) nv = up;
        }
        return nv != v ? nv : 0.0;
    };
    // Typed text to a number: spaces, a leading "f/" or "f" and a trailing "s" / '"' dropped; "a/b" is a / b ("1/4000").
    auto parseValue = [](const std::string &in, double &out) {
        std::string s;
        for (const char ch : in)
            if (ch != ' ') s += (char)std::tolower((unsigned char)ch);
        if (s.rfind("f/", 0) == 0) s.erase(0, 2);
        else if (!s.empty() && s[0] == 'f') s.erase(0, 1);
        while (!s.empty() && (s.back() == 's' || s.back() == '"')) s.pop_back();
        const char *c = s.c_str();
        char *end = nullptr;
        const double a = std::strtod(c, &end);
        if (end == c) return false;
        if (*end == '/')
        {
            const char *c2 = end + 1;
            char *end2 = nullptr;
            const double b = std::strtod(c2, &end2);
            if (end2 == c2 || !(b > 0.0)) return false;
            out = a / b;
        }
        else
            out = a;
        return std::isfinite(out);
    };

    // The meter on the bar: an EV scale (-3 .. +3, a tick per stop) with a marker at the reading's offset as the
    // settings are now (the reading's rates follow the exposure, the ISO and the stop: no new reading for that), an arrow
    // at the end past the scale; dimmed "no reading" before the first reading; "stale" once the camera has turned from
    // the reading (more than 2 deg or a quarter of the field) or the sim clock has moved 2 min from it. A click meters
    // (the only way it meters, apart from the auto shutter).
    satphoto::Meter &M = satphoto::meter();
    const satphoto::MeterReading &R = M.reading();
    const Basis Bnow = P.basisNow(*this);
    if (R.valid && R.serial != W.meterSerial)
    {
        W.meterSerial = R.serial;
        W.meterDir = Bnow.z;
    }
    const double simT = (double)simDayJ2000 * 86400.0 + simSecInDay;
    const double fieldMin = std::min(P.cur().fieldDeg((double)P.tw, P.bin), P.cur().fieldDeg((double)P.th, P.bin));
    const double turnDeg = glm::degrees(std::acos(std::clamp(glm::dot(glm::normalize(W.meterDir), glm::normalize(Bnow.z)), -1.0, 1.0)));
    const bool meterValid = R.valid && W.meterSerial != 0;
    const bool meterStale = meterValid && (turnDeg > std::max(2.0, 0.25 * fieldMin) || std::abs(simT - R.simTimeJ2000S) > 120.0 ||
                                           R.instrument != P.cur().id);
    auto meterCell = [&]() {
        const Clay_ElementId mid = CLAY_ID("PhotoBarMeter");
        const float mw = (float)fs(140), slot = (float)fs(8), sh = (float)fs(8);
        const float scaleW = std::floor(mw - 8.0f - 2.0f * slot - 4.0f);
        const bool hovPrev = Clay_PointerOver(mid);
        const bool pending = M.busy() || M.shotPending();
        Clay_Color bg = hovPrev ? Pal::btnHover : Pal::btnIdle;
        if (!meterValid) bg.a *= 0.6f;
        CLAY(mid, {.layout = {.sizing = {CLAY_SIZING_FIXED(mw), CLAY_SIZING_FIT(0)},
                              .padding = {4, 4, 3, 2},
                              .childGap = 1,
                              .childAlignment = {.x = CLAY_ALIGN_X_CENTER},
                              .layoutDirection = CLAY_TOP_TO_BOTTOM},
                   .backgroundColor = bg,
                   .cornerRadius = CLAY_CORNER_RADIUS(4)})
        {
            const bool hov = Clay_Hovered();
            uiHovRoll(mid.id, hov);
            sndClick(hov, inp.lmbPressed);
            if (hov && inp.lmbPressed && !pending) M.request();
            // The tooltip: the reading, what it recommends and why it stops there, how it meters, and that a click meters.
            {
                std::string t = tx(Txt::NotePhotoMeterHead);
                if (!meterValid)
                    t += std::string("\n") + tx(Txt::NotePhotoMeterNone);
                else
                {
                    t += std::string("\n") + uiKitStr(tx(Txt::FmtPhotoMeterNow), R.evOffset);
                    std::string rec = satphoto::shutterLabel(R.recExposureS);
                    if (P.cur().hasStop() && R.recFNumber > 0.0) rec += ", " + satphoto::fStopLabel(R.recFNumber);
                    if (R.recIso > 0.0) rec += uiKitStr(", ISO %.0f", R.recIso);
                    t += std::string("\n") + uiKitStr(tx(Txt::FmtPhotoMeterRec), rec.c_str());
                    if (!R.recLimit.empty()) t += std::string("\n") + uiKitStr(tx(Txt::FmtPhotoMeterLimit), R.recLimit.c_str());
                    if (meterStale) t += std::string("\n") + tx(Txt::NotePhotoMeterStaleWhy);
                }
                const char *const modes[3] = {tx(Txt::OptPhotoMeterAverage), tx(Txt::OptPhotoMeterCentre), tx(Txt::OptPhotoMeterHighlight)};
                t += std::string("\n") + uiKitStr(tx(Txt::FmtPhotoMeterMode), modes[std::clamp((int)M.mode, 0, 2)], M.evComp);
                t += std::string("\n") + tx(Txt::NotePhotoMeterClick);
                W.meterTip = std::move(t);
                ui.tooltip(inp, hov, W.meterTip.c_str(), fs(11));
            }
            const double ev = R.evOffset;
            const bool lo = meterValid && ev < -3.0, hi = meterValid && ev > 3.0;
            const Clay_Color arrowCol = meterStale ? Pal::textHint : Pal::textWarn;
            CLAY(CLAY_ID("PhotoBarMeterRow"), {.layout = {.sizing = {CLAY_SIZING_FIT(0), CLAY_SIZING_FIXED(sh)},
                                                          .childGap = 2,
                                                          .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                                          .layoutDirection = CLAY_LEFT_TO_RIGHT}})
            {
                CLAY(CLAY_ID("PhotoBarMeterLo"), {.layout = {.sizing = {CLAY_SIZING_FIXED(slot), CLAY_SIZING_FIXED(sh)},
                                                             .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER}}})
                {
                    if (lo) text("<", arrowCol, 10);
                }
                CLAY(CLAY_ID("PhotoBarMeterScale"), {.layout = {.sizing = {CLAY_SIZING_FIXED(scaleW), CLAY_SIZING_FIXED(sh)}}})
                {
                    auto mark = [&](const char *key, uint32_t i, float x, float y, float w, float h, Clay_Color c) {
                        CLAY(CLAY_SIDI(pcs(key), i), {.layout = {.sizing = {CLAY_SIZING_FIXED(w), CLAY_SIZING_FIXED(h)}},
                                                .backgroundColor = c,
                                                .floating = {.offset = {x, y},
                                                             .zIndex = 8, // (the bar's)
                                                             .attachPoints = {.element = CLAY_ATTACH_POINT_LEFT_TOP,
                                                                              .parent = CLAY_ATTACH_POINT_LEFT_TOP},
                                                             .pointerCaptureMode = CLAY_POINTER_CAPTURE_MODE_PASSTHROUGH,
                                                             .attachTo = CLAY_ATTACH_TO_PARENT}})
                        {
                        }
                    };
                    const Clay_Color tick = meterValid ? Pal::volLabel : Pal::textHint;
                    mark("PhotoBarMeterTick", 7u, 0.0f, sh - 1.0f, scaleW, 1.0f, tick);
                    for (int k = -3; k <= 3; ++k)
                    {
                        const float x = std::min(std::round(scaleW * (float)(k + 3) / 6.0f), scaleW - 1.0f);
                        const float h = k == 0 ? sh : std::round(sh * 0.5f);
                        mark("PhotoBarMeterTick", (uint32_t)(k + 3), x, sh - h, 1.0f, h, tick);
                    }
                    if (meterValid && !lo && !hi)
                    {
                        const float x = std::round(scaleW * (float)((ev + 3.0) / 6.0)) - 1.0f;
                        mark("PhotoBarMeterMark", 0u, std::clamp(x, -1.0f, scaleW - 2.0f), 0.0f, 3.0f, sh,
                             meterStale ? Pal::textHint : Pal::textBright);
                    }
                }
                CLAY(CLAY_ID("PhotoBarMeterHi"), {.layout = {.sizing = {CLAY_SIZING_FIXED(slot), CLAY_SIZING_FIXED(sh)},
                                                             .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER}}})
                {
                    if (hi) text(">", arrowCol, 10);
                }
            }
            CLAY(CLAY_ID("PhotoBarMeterText"), {.layout = {.sizing = {CLAY_SIZING_FIT(0), CLAY_SIZING_FIT(0)}}})
            {
                if (M.busy())
                    text(tx(Txt::LblPhotoMeterBusy), Pal::textBright, 10);
                else if (!meterValid)
                    text(tx(Txt::LblPhotoMeterNone), Pal::textHint, 10);
                else if (meterStale)
                    text(uiKitStr(tx(Txt::FmtPhotoMeterStale), ev), Pal::textWarn, 10);
                else
                    text(uiKitStr(tx(Txt::FmtPhotoMeterEv), ev), lo || hi ? Pal::textWarn : Pal::textPrimary, 10);
            }
        }
    };

    // What the bar holds, left to right: the shutter (Stop while a run goes) and the progress while it goes; the
    // exposure time, the lens's stop (a camera lens only) and the ISO (a camera body) or the gain (an astronomy camera);
    // one exposure or a sequence, and the subs; the frame lock; the meter and "A" (auto exposure); "Show the last frame"
    // while a frame is put away. `part`: 0 all on one row, 1 / 2 the first / the second of two rows (the break after the
    // ISO).
    auto barBody = [&](int part) {
        const bool pending = M.shotPending();
        if (part != 2)
        {
            const bool canStart = !busy && !pending && P.trackingValid(*this);
            if (!busy)
            {
                const char *tip = tx(W.sequence ? Txt::TipPhotoStartSeq : Txt::TipPhotoStart);
                if (M.autoExposure)
                {
                    W.startTip = std::string(tip) + "\n" + tx(Txt::NotePhotoStartAuto);
                    tip = W.startTip.c_str();
                }
                if (barIcon("PhotoStart", kIconCamera, tip, false, canStart, true) && canStart)
                    acts.push_back([this, &W, &C]() {
                        const int n = W.sequence ? W.subs : 1;
                        const double gap = W.sequence ? W.gapS : 0.0;
                        satphoto::Meter &Mt = satphoto::meter();
                        if (Mt.autoExposure)
                            Mt.shootAuto(n, gap, W.live); // (meters, applies the recommendation, then opens the shutter)
                        else if (!C.startSequence(n, gap, W.live))
                            return;
                        W.runOwned = true;
                        W.frameHidden = false; // a new exposure is shown (in its panel or over the view)
                        W.exportMsg.clear();
                        W.note.clear();
                        if (W.sequence && W.liveStack)
                        {
                            W.viewAfter = -1;
                            W.setView(4);
                        }
                    });
            }
            else if (uiButton(inp, ui, "PhotoStop", 0, tx(Txt::BtnPhotoStop), tx(Txt::TipPhotoStop)))
                acts.push_back([&P, &C]() {
                    C.stopSequence();
                    P.stopExposure();
                });
            if (busy || pending || st.jobsQueued > 0)
                CLAY(CLAY_ID("PhotoBarProgress"), {.layout = {.sizing = {CLAY_SIZING_FIXED((float)fs(11) * 9.0f), CLAY_SIZING_FIT(0)}}})
                {
                    text(prog, busy || pending ? Pal::textBright : Pal::textDim, 11, true);
                }
            barDivider(0);
            const bool canSet = !busy && !pending;
            // The exposure time: the shutter speeds in thirds of a stop (1/32000 s up), typed as "1/4000" or seconds.
            {
                const double e = P.exposureS;
                if (const double ne = stepCell(kNumExposure, nullptr, tx(Txt::TipPhotoShutterSpeed), satphoto::shutterSpeeds(), e,
                                               satphoto::kShutterMinS, 3600.0, satphoto::shutterLabel(e), parseValue, canSet);
                    ne > 0.0)
                    acts.push_back([&P, ne]() { P.setExposure(ne); });
            }
            // A camera lens's stop (Instrument::hasStop; a telescope has none): its third stops, typed as "8" or "f/8".
            if (P.cur().hasStop())
            {
                const photo::Instrument &I = P.cur();
                const double n = I.focalRatio();
                const std::vector<double> stops = I.fStops();
                if (const double nn = stepCell(kNumFStop, nullptr, tx(Txt::TipPhotoFStop), stops, n, I.fNumberWide(), I.fNumberMax,
                                               satphoto::fStopLabel(n), parseValue, canSet);
                    nn > 0.0)
                    acts.push_back([&P, &W, nn]() {
                        std::string err;
                        if (!P.setFNumber(nn, &err)) W.note = err;
                    });
            }
            // A camera body's ISO (base_iso in data/instruments.json): whole stops with - / +, any value typed. An
            // astronomy camera has none: its gain, as a read-out.
            if (const int base = P.cur().baseIso; base > 0)
            {
                const double lo = base / 2.0, hi = base * 256.0;
                double iso = std::clamp(W.iso, lo, hi);
                const double stop = std::round(std::log2(iso / base));
                cell(kNumIso, tx(Txt::LblPhotoIso), nullptr, tx(Txt::TipPhotoIso), iso, lo, hi, base * std::exp2(stop - 1.0),
                     base * std::exp2(stop + 1.0), "%.0f", canSet);
                if (canSet) W.iso = iso;
            }
            else
                CLAY(CLAY_ID("PhotoGainCell"), {.layout = {.sizing = {CLAY_SIZING_FIT(0), CLAY_SIZING_FIT(0)},
                                                           .childGap = 4,
                                                           .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                                           .layoutDirection = CLAY_LEFT_TO_RIGHT}})
                {
                    text(tx(Txt::LblPhotoGain), Pal::volLabel, 11);
                    text(uiKitStr(tx(Txt::FmtPhotoGainShort), P.cur().gainEPerAdu), Pal::textHint, 12);
                }
        }
        if (part == 0) barDivider(1);
        if (part != 1)
        {
            const bool canSet = !busy && !pending;
            {
                const char *const shots[2] = {tx(Txt::OptPhotoShotOne), tx(Txt::OptPhotoShotSeq)};
                const char *const shotTips[2] = {tx(Txt::TipPhotoShots), tx(Txt::TipPhotoShots)};
                if (canSet)
                {
                    if (const int m = uiSegmented(inp, ui, "PhotoShots", shots, shotTips, 2, W.sequence ? 1 : 0); m >= 0) W.sequence = m == 1;
                }
                else
                    text(shots[W.sequence ? 1 : 0], Pal::textHint, 12);
            }
            if (W.sequence)
            {
                double n = (double)W.subs;
                if (cell(kNumSubs, tx(Txt::LblPhotoSubs), nullptr, tx(Txt::TipPhotoSubs), n, 1.0, 1000.0, n - 1.0, n + 1.0, "%.0f", canSet))
                    W.subs = std::clamp((int)std::lround(n), 1, 1000);
            }
            barDivider(2);
            // The frame lock (unlocked: the camera points where the eye looks; a run holds it): the pin, lit when locked.
            {
                const bool held = busy && !W.locked;
                if (barIcon("PhotoLock", kIconPin, tx(held ? Txt::TipPhotoHeld : W.locked ? Txt::TipPhotoLocked : Txt::TipPhotoLock), W.locked,
                            canSet, false) &&
                    canSet)
                    acts.push_back([this, &W]() {
                        W.locked = !W.locked;
                        if (!W.locked) W.lookHere(*this); // (off a satellite too: following starts where the eye looks)
                    });
            }
            barDivider(3);
            meterCell();
            // "A": auto exposure (the shutter meters first and takes the recommendation; off: the bar's values as set).
            if (uiButton(inp, ui, "PhotoAutoExp", 0, tx(Txt::BtnPhotoAutoExp),
                         tx(M.autoExposure ? Txt::TipPhotoAutoExpOn : Txt::TipPhotoAutoExpOff), M.autoExposure, canSet) &&
                canSet)
                M.setAuto(!M.autoExposure);
            // "Live": GPU-resident 30-60 fps Live Viewfinder with continuous aperture/ISO metering.
            if (uiButton(inp, ui, "PhotoLive", 0, tx(Txt::BtnPhotoLive),
                         tx(P.liveView ? Txt::TipPhotoLiveOn : Txt::TipPhotoLiveOff), P.liveView, canSet) &&
                canSet)
                acts.push_back([this, &W]() {
                    if (!ctx_) return;
                    PhotoState &P2 = PhotoState::ensure(*this);
                    const bool next = !P2.liveView;
                    P2.liveSet(*this, *ctx_, next);
                    if (next)
                    {
                        W.viewfinder = true;
                        W.frameHidden = false;
                    }
                });
            if (W.viewfinder && ((P.exposing || P.done) && P.img != VK_NULL_HANDLE || P.liveView) && !P.viewOn)
                if (barIcon("PhotoShowFrame", kIconEye, tx(Txt::TipPhotoShowFrame), false, true, false)) W.frameHidden = false;
        }
    };

    // ── Sky content: what the exposure collects (read at the next exposure's start). A source that needs another is
    // indented under it and greyed without it: the deep stars, the fill and the deep-sky objects are the star
    // provider's (photo-mode.md "Sky content"), the H-alpha underlay the nebulae's, the scene needs the sky background
    // (with the scene the background is the render's, the flat model its fallback: PhotoState::sceneWanted / sceneOwnsSky),
    // and the Milky Way, the zodiacal light and the occlusion are the scene's. ──
    auto grpSky = [&]() {
        auto flip = [](bool &v) { v = !v; };
        if (toggle("PhotoStars", tx(Txt::LblPhotoStars), P.wantStars, tx(Txt::TipPhotoStars))) flip(P.wantStars);
        if (toggleIf("PhotoDeep", tx(Txt::LblPhotoDeepStars), P.wantDeepStars, tx(Txt::TipPhotoDeepStars), 1, P.wantStars, tx(Txt::TipPhotoNeedsStars)))
            flip(P.wantDeepStars);
        if (toggleIf("PhotoFill", tx(Txt::LblPhotoFill), P.wantFill, tx(Txt::TipPhotoFill), 2, P.wantStars && P.wantDeepStars,
                     tx(P.wantStars ? Txt::TipPhotoNeedsDeep : Txt::TipPhotoNeedsStars)))
            flip(P.wantFill);
        if (toggleIf("PhotoDso", tx(Txt::LblPhotoDso), P.wantDso, tx(Txt::TipPhotoDso), 1, P.wantStars, tx(Txt::TipPhotoNeedsStars)))
            flip(P.wantDso);
        if (toggle("PhotoNebulae", tx(Txt::LblPhotoNebulae), P.wantNebulae, tx(Txt::TipPhotoNebulae))) flip(P.wantNebulae);
        if (toggleIf("PhotoUnderlay", tx(Txt::LblPhotoUnderlay), P.nebulaUnderlay, tx(Txt::TipPhotoUnderlay), 1, P.wantNebulae,
                     tx(Txt::TipPhotoNeedsNebulae)))
            flip(P.nebulaUnderlay);
        if (toggle("PhotoPlanets", tx(Txt::LblPhotoPlanets), P.wantPlanets, tx(Txt::TipPhotoPlanets))) flip(P.wantPlanets);
        if (toggle("PhotoSats", tx(Txt::LblPhotoSatellites), P.wantSats, tx(Txt::TipPhotoSatellites))) flip(P.wantSats);
        if (toggle("PhotoSkyOn", tx(Txt::LblPhotoSkyGlow), P.wantSky, tx(Txt::TipPhotoSkyGlow))) flip(P.wantSky);
        if (toggleIf("PhotoScene", tx(Txt::LblPhotoScene), P.wantScene, tx(Txt::TipPhotoScene), 1, P.wantSky, tx(Txt::TipPhotoNeedsSky)))
            flip(P.wantScene);
        const bool scene = P.sceneWanted();
        const char *needScene = tx(P.wantSky ? Txt::TipPhotoNeedsScene : Txt::TipPhotoNeedsSky);
        if (toggleIf("PhotoMilkyWay", tx(Txt::LblPhotoMilkyWay), P.sceneMilkyWay, tx(Txt::TipPhotoMilkyWay), 2, scene, needScene))
            flip(P.sceneMilkyWay);
        if (toggleIf("PhotoZodiacal", tx(Txt::LblPhotoZodiacal), P.sceneZodiacal, tx(Txt::TipPhotoZodiacal), 2, scene, needScene))
            flip(P.sceneZodiacal);
        if (toggleIf("PhotoOcclude", tx(Txt::LblPhotoOcclude), P.sceneOcclude, tx(Txt::TipPhotoOcclude), 2, scene, needScene))
            flip(P.sceneOcclude);
        {
            // Where the exposure's background comes from: the running (or last) exposure's render, the render an
            // exposure started now would make, or the flat model.
            const char *bg = !P.wantSky                                      ? tx(Txt::ValPhotoBgNone)
                             : P.exposing && P.scenePending()                ? tx(Txt::NotePhotoRenderingScene)
                             : (P.exposing || P.done) && P.sceneOwnsSky()    ? tx(Txt::ValPhotoBgScene)
                             : scene                                         ? tx(Txt::ValPhotoBgSceneNext)
                                                                             : tx(Txt::ValPhotoBgModel);
            const UIDataRow rows[1] = {{tx(Txt::LblPhotoBgFrom), bg}};
            uiDataList("PhotoBgFrom", 0, rows, 1);
        }
        if (toggle("PhotoExt", tx(Txt::LblPhotoExtinction), P.extinction, tx(Txt::TipPhotoExtinction))) flip(P.extinction);
    };

    // ── This frame: the read-outs (PhotoWin::refreshFrame, four times a second while the group is open) ──
    auto grpFrame = [&]() {
        if (const double now = glfwGetTime(); now - W.frameWall > 0.25)
        {
            W.frameWall = now;
            W.refreshFrame(*this);
        }
        std::vector<UIDataRow> rows;
        rows.reserve(W.frameRows.size());
        for (const auto &r : W.frameRows)
        {
            rows.push_back(UIDataRow{r.first.c_str(), r.second.c_str()});
        }
        uiDataList("PhotoFrameFacts", 0, rows.data(), (int)rows.size());
        if (W.framePreview) text(tx(Txt::TipPhotoFromPreview), Pal::textHint, 11, true);
        if (!W.framePreview && P.wantNebulae)
        {
            const UIDataRow hdr[1] = {{tx(Txt::LblPhotoNebulaeIn), W.nebRows.empty() ? tx(Txt::ValPhotoNebulaNone) : ""}};
            uiDataList("PhotoNebHdr", 0, hdr, 1);
            // The 5 brightest (refreshFrame sorts them); "+ N more" lists the rest (PhotoNebMore:0, again to fold).
            constexpr size_t kNebShown = 5;
            const size_t shown = W.nebAll ? W.nebRows.size() : std::min(W.nebRows.size(), kNebShown);
            for (size_t i = 0; i < shown; ++i)
                CLAY(CLAY_IDI("PhotoNebRow", (uint32_t)i), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)}, .padding = {10, 2, 1, 1}}})
                {
                    if (!W.nebRows[i].second.empty()) ui.tooltip(inp, Clay_Hovered(), W.nebRows[i].second.c_str(), fs(11));
                    text(W.nebRows[i].first.c_str(), Pal::textDim, 11, true);
                }
            if (W.nebRows.size() > kNebShown &&
                uiButton(inp, ui, "PhotoNebMore", 0,
                         W.nebAll ? tx(Txt::BtnPhotoNebFewer) : uiKitStr(tx(Txt::FmtPhotoNebMore), (int)(W.nebRows.size() - kNebShown)), nullptr))
                W.nebAll = !W.nebAll;
        }
    };

    // ── 4. Optics and seeing ──
    auto grpOptics = [&]() {
        double s = P.seeing;
        if (num(kNumSeeing, tx(Txt::LblPhotoSeeing), s, 0.0, 10.0, 0.1, "%.1f", tx(Txt::TipPhotoSeeing)))
            acts.push_back([&P, s]() {
                P.setSeeing(s);
                P.refreshPsf();
            });
        double fo = W.focusUm;
        if (num(kNumFocus, tx(Txt::LblPhotoFocus), fo, -5000.0, 5000.0, 10.0, "%.0f", tx(Txt::TipPhotoFocus)))
            acts.push_back([&W, &P, fo]() {
                W.focusUm = fo;
                P.setPsfFocusOffset(fo);
            });
        const char *const opts[2] = {tx(Txt::OptPhotoMaskNone), tx(Txt::OptPhotoMaskBahtinov)};
        if (const int m = choice("PhotoMask", tx(Txt::LblPhotoMask), opts, nullptr, 2, W.mask, tx(Txt::TipPhotoMask)); m >= 0)
            acts.push_back([&W, &P, m]() {
                W.mask = m;
                P.setPsfMask(m == 1 ? 1 : -1);
            });
        // The star image the settings give (the first band's width at half maximum), a few times a second.
        if (const double now = glfwGetTime(); now - W.psfWall > 0.25)
        {
            W.psfWall = now;
            const nlohmann::json j = P.psfJson();
            const bool ready = j.value("ready", true);
            double fwhm = 0.0;
            if (j.contains("bands") && j["bands"].is_array() && !j["bands"].empty()) fwhm = j["bands"][0].value("fwhm_arcsec", 0.0);
            char buf[64];
            if (ready && fwhm > 0.0) std::snprintf(buf, sizeof(buf), tx(Txt::FmtPhotoStarFwhm), fwhm);
            else std::snprintf(buf, sizeof(buf), "%s", ready ? "-" : tx(Txt::ValPhotoStarBuilding));
            W.psfText = buf;
        }
        const UIDataRow rows[1] = {{tx(Txt::LblPhotoStarImage), W.psfText.c_str()}};
        uiDataList("PhotoStarImage", 0, rows, 1);
    };

    // ── 5. Sensor ──
    auto grpSensor = [&]() {
        CameraSettings &S = C.settings;
        if (toggle("PhotoShot", tx(Txt::LblPhotoShotNoise), S.shotNoise, tx(Txt::TipPhotoShotNoise))) S.shotNoise = !S.shotNoise;
        if (toggle("PhotoRead", tx(Txt::LblPhotoReadNoise), S.readNoise, tx(Txt::TipPhotoReadNoise))) S.readNoise = !S.readNoise;
        if (toggle("PhotoHot", tx(Txt::LblPhotoHotPixels), S.hotFraction > 0.0, tx(Txt::TipPhotoHotPixels)))
            setHotPixels(S, P.cur(), !(S.hotFraction > 0.0));
        const char *const comb[3] = {tx(Txt::OptPhotoCombineMean), tx(Txt::OptPhotoCombineClip), tx(Txt::OptLive)};
        const char *const combTips[3] = {tx(Txt::TipPhotoCombineMean), tx(Txt::TipPhotoCombineClip), tx(Txt::TipPhotoCombineLive)};
        if (const int m = choice("PhotoCombine", tx(Txt::LblPhotoCombine), comb, combTips, 3, std::clamp((int)S.combine, 0, 2), nullptr); m >= 0)
            S.combine = (CameraCombine)m;
        num(kNumKappa, tx(Txt::LblPhotoKappa), S.kappa, 1.0, 10.0, 0.5, "%.1f", tx(Txt::TipPhotoKappa), S.combine == CameraCombine::SigmaClip);
        const char *const al[2] = {tx(Txt::OptPhotoAlignSky), tx(Txt::OptPhotoAlignSensor)};
        const char *const alTips[2] = {tx(Txt::TipPhotoAlignSky), tx(Txt::TipPhotoAlignSensor)};
        if (const int m = choice("PhotoAlign", tx(Txt::LblPhotoAlign), al, alTips, 2, S.align == CameraAlign::Sensor ? 1 : 0, nullptr, !busy); m >= 0)
            S.align = m == 1 ? CameraAlign::Sensor : CameraAlign::Sky;
        CLAY(CLAY_ID("PhotoSensorBtns"), {.layout = rowCfg(6.0f)})
        {
            const bool can = !busy && st.stackFrames > 1 && st.batchKept && S.combine != CameraCombine::Live;
            if (uiButton(inp, ui, "PhotoRecombine", 0, tx(Txt::BtnPhotoRecombine), tx(Txt::TipPhotoRecombine), false, can) && can)
                acts.push_back([&C]() { C.recombine(); });
        }
        const photo::Instrument &I = P.cur();
        const UIDataRow rows[] = {
            {tx(Txt::LblPhotoReadNoise), uiKitStr(tx(Txt::FmtPhotoElectrons), I.readNoiseE)},
            {tx(Txt::LblPhotoDark), uiKitStr(tx(Txt::FmtPhotoDark), I.darkEPerS)},
            {tx(Txt::LblPhotoFullWell), uiKitStr(tx(Txt::FmtPhotoFullWell), I.fullWellE)},
            {tx(Txt::LblPhotoGain), uiKitStr(tx(Txt::FmtPhotoGain), I.gainEPerAdu / W.gainScale(P), I.bitDepth)}, // (at the ISO chosen)
        };
        uiDataList("PhotoSensorFacts", 0, rows, (int)(sizeof(rows) / sizeof(rows[0])));
    };

    // ── 6. View ──
    auto grpView = [&]() {
        if (toggle("PhotoFinder", tx(Txt::LblPhotoViewfinder), W.viewfinder, tx(Txt::TipPhotoViewfinder)))
            W.viewfinder = !W.viewfinder;
        if (toggle("PhotoFramePanel", tx(Txt::LblPhotoFramePanel), W.viewPanel, tx(Txt::TipPhotoFramePanel)))
            W.viewPanel = !W.viewPanel;
        const char *const opts[5] = {tx(Txt::OptPhotoViewIdeal), tx(Txt::OptPhotoViewRaw), tx(Txt::OptPhotoViewStack),
                                     tx(Txt::OptPhotoViewRejected), tx(Txt::OptLive)};
        const char *const tips[5] = {tx(Txt::TipPhotoViewIdeal), tx(Txt::TipPhotoViewRaw), tx(Txt::TipPhotoViewStack),
                                     tx(Txt::TipPhotoViewRejected), tx(Txt::TipPhotoViewLive)};
        if (const int m = choice("PhotoView", tx(Txt::LblPhotoImage), opts, tips, 5, std::clamp((int)C.view(), 0, 4), nullptr); m >= 0)
            acts.push_back([&W, m]() {
                W.viewAfter = -1;
                W.setView(m);
            });
        if (toggle("PhotoAuto", tx(Txt::LblPhotoAutoStretch), P.autoStretch, tx(Txt::TipPhotoAutoStretch)))
        {
            if (P.autoStretch)
                P.autoStretch = false;
            else
                acts.push_back([this, &P]() {
                    if (ctx_) P.stretchAuto(*ctx_);
                });
        }
        double b = P.black[0], w = P.white[0];
        if (pair(kNumBlack, kNumWhite, tx(Txt::LblPhotoLevels), b, -1e9, 1e9, w, -1e9, 1e9, "%.4g", tx(Txt::TipPhotoLevels), !P.autoStretch) != 0)
            acts.push_back([&P, b, w]() { P.setStretch((float)b, (float)std::max(w, b + 1e-6)); });
        double beta = P.beta;
        const double bstep = beta < 10.0 ? 1.0 : (beta < 100.0 ? 10.0 : 100.0);
        if (num(kNumBeta, tx(Txt::LblPhotoBeta), beta, 0.0, 10000.0, bstep, "%.4g", tx(Txt::TipPhotoBeta)))
            acts.push_back([&P, beta]() { P.setBeta(beta); });
    };

    // ── 7. Export ──
    auto grpExport = [&]() {
        // What is and is not on disk (the picture's PNG / JPG save is on the frame's panel).
        text(tx(Txt::NotePhotoNothingSaved), Pal::textHint, 11, true);
        if (toggle("PhotoSaveSubs", tx(Txt::LblPhotoSaveSubs), C.settings.saveSubs, tx(Txt::TipPhotoSaveSubs)))
            C.settings.saveSubs = !C.settings.saveSubs;
        CLAY(CLAY_ID("PhotoExportRow"), {.layout = rowCfg(6.0f)})
        {
            const bool can = !busy && W.exportJob == 0 && st.stackFrames > 0;
            if (uiButton(inp, ui, "PhotoExport", 0, tx(Txt::BtnPhotoExport), tx(Txt::TipPhotoExport), false, can) && can)
                acts.push_back([&W, &C]() {
                    W.exportJob = C.exportAll();
                    W.exportMsg.clear();
                });
            if (W.exportJob != 0) text(tx(Txt::NotePhotoExporting), Pal::textDim, 11);
        }
        if (!W.exportMsg.empty()) text(uiKitStr("%s", W.exportMsg.c_str()), W.exportOk ? Pal::textOk : Pal::textWarn, 11, true);
    };

    // ── 8. Video: one exposure after another in sim time, straight into an MP4 (SatelliteSimPhotoVideo.cpp) ──
    auto grpVideo = [&]() {
        using satphoto::VideoLevels, satphoto::VideoMode, satphoto::VideoSource;
        satphoto::PhotoVideoSettings &S = V.settings;
        const char *const modes[3] = {tx(Txt::OptPhotoVidTrails), tx(Txt::OptPhotoVidLapse), tx(Txt::OptPhotoVidReal)};
        const char *const modeTips[3] = {tx(Txt::TipPhotoVidTrails), tx(Txt::TipPhotoVidLapse), tx(Txt::TipPhotoVidReal)};
        static const char *const modeKeys[3] = {"trails", "lapse", "realtime"};
        if (const int m = choice("PhotoVidMode", tx(Txt::LblPhotoVidMode), modes, modeTips, 3, (int)S.mode, nullptr, !filming); m >= 0)
            satphoto::PhotoVideo::fromJson({{"mode", modeKeys[m]}, {"source", "sensor"}}, S); // (with the times that suit it)
        const bool eye = S.source == VideoSource::Eye;
        if (S.mode == VideoMode::Realtime)
        {
            const char *const src[2] = {tx(Txt::OptPhotoVidSensor), tx(Txt::OptPhotoVidEye)};
            const char *const srcTips[2] = {tx(Txt::TipPhotoVidSensor), tx(Txt::TipPhotoVidEye)};
            if (const int m = choice("PhotoVidSrc", tx(Txt::LblPhotoVidSource), src, srcTips, 2, (int)S.source, nullptr, !filming); m >= 0)
                S.source = (VideoSource)m;
            if (eye && toggle("PhotoVidMono", tx(Txt::LblPhotoVidMono), S.mono, tx(Txt::TipPhotoVidMono)) && !filming) S.mono = !S.mono;
            num(kNumVideo + 0, tx(Txt::LblPhotoVidSpeed), S.speed, 0.001, 1000.0, S.speed > 1.0 ? 1.0 : (S.speed > 0.1 ? 0.1 : 0.01), "%.4g",
                tx(Txt::TipPhotoVidSpeed), !filming);
        }
        num(kNumVideo + 1, tx(Txt::LblPhotoVidExposure), S.exposureS, 1e-4, 600.0, S.exposureS > 5.0 ? 5.0 : (S.exposureS > 0.2 ? 0.25 : 0.01), "%.4g",
            tx(S.mode == VideoMode::Trails ? Txt::TipPhotoVidExposureTrails : Txt::TipPhotoVidExposure), !filming);
        if (S.mode != VideoMode::Realtime)
            num(kNumVideo + 2, tx(Txt::LblPhotoVidGap), S.gapS, 0.0, 86400.0, S.gapS >= 60.0 ? 60.0 : (S.gapS >= 10.0 ? 10.0 : 1.0), "%.4g",
                tx(Txt::TipPhotoVidGap), !filming);
        if (S.mode == VideoMode::Trails)
        {
            double n = S.subsPerFrame;
            if (num(kNumVideo + 3, tx(Txt::LblPhotoVidSubs), n, 1.0, 1000.0, 1.0, "%.0f", tx(Txt::TipPhotoVidSubs), !filming)) S.subsPerFrame = (int)std::lround(n);
            num(kNumVideo + 4, tx(Txt::LblPhotoVidTail), S.tailS, 0.0, 86400.0, 10.0, "%.4g", tx(Txt::TipPhotoVidTail), !filming);
            const char *const st2[2] = {tx(Txt::OptPhotoVidLighten), tx(Txt::OptPhotoVidAdd)};
            const char *const stTips[2] = {tx(Txt::TipPhotoVidLighten), tx(Txt::TipPhotoVidAdd)};
            if (const int m = choice("PhotoVidStack", tx(Txt::LblPhotoVidStack), st2, stTips, 2, S.add ? 1 : 0, nullptr, !filming); m >= 0) S.add = m == 1;
        }
        double secs = S.frames / std::max(S.fps, 1.0), fps = S.fps;
        const bool secsCh = num(kNumVideo + 5, tx(Txt::LblPhotoVidLength), secs, 0.1, 3600.0, 1.0, "%.4g", tx(Txt::TipPhotoVidLength), !filming);
        const bool fpsCh = num(kNumVideo + 6, tx(Txt::LblPhotoVidFps), fps, 1.0, 120.0, 6.0, "%.0f", nullptr, !filming);
        if (secsCh || fpsCh) S.fps = fps, S.frames = std::max(1, (int)std::lround(secs * fps));
        {
            static const int kSize[4][2] = {{1920, 1080}, {3840, 2160}, {1080, 1080}, {1080, 1920}};
            const char *const sz[4] = {"1080p", "4K", tx(Txt::OptPhotoVidSquare), tx(Txt::OptPhotoVidTall)};
            const char *const szTips[4] = {"1920 x 1080", "3840 x 2160", "1080 x 1080", "1080 x 1920"};
            int cur = -1;
            for (int i = 0; i < 4; ++i)
                if (S.width == kSize[i][0] && S.height == kSize[i][1]) cur = i;
            if (filming || cur >= 0)
            {
                if (const int m = choice("PhotoVidSize", tx(Txt::LblPhotoVidSize), sz, szTips, 4, std::max(cur, 0), nullptr, !filming); m >= 0)
                    S.width = kSize[m][0], S.height = kSize[m][1];
            }
            else
                S.width = 1920, S.height = 1080; // (a script's own size)
        }
        if (!eye)
        {
            const char *const lv[4] = {tx(Txt::OptPhotoVidNight), tx(Txt::BtnPhotoDispCamera), tx(Txt::BtnPhotoDispAuto), tx(Txt::BtnPhotoDispManual)};
            const char *const lvTips[4] = {tx(Txt::TipPhotoVidNight), tx(Txt::TipPhotoVidAsShot), tx(Txt::TipPhotoVidAuto), tx(Txt::TipPhotoVidManual)};
            if (const int m = choice("PhotoVidLevels", tx(Txt::LblPhotoVidLevels), lv, lvTips, 4, (int)S.levels, nullptr, !filming); m >= 0)
                S.levels = (VideoLevels)m;
            if (S.levels != VideoLevels::Manual)
                num(kNumVideo + 7, tx(Txt::LblPhotoVidGain), S.gain, -6.0, 6.0, 0.5, "%+.1f", tx(Txt::TipPhotoVidGain), !filming);
            if (P.cur().baseIso > 0 && toggle("PhotoVidIso", tx(Txt::LblPhotoVidIso), S.autoIso, tx(Txt::TipPhotoVidIso)) && !filming)
                S.autoIso = !S.autoIso;
        }
        else
            num(kNumVideo + 7, tx(Txt::LblPhotoVidGain), S.eyeGain, -6.0, 6.0, 0.5, "%+.1f", tx(Txt::TipPhotoVidGain), !filming);
        num(kNumVideo + 8, tx(Txt::LblPhotoVidGrain), S.grain, 0.0, 5.0, 0.1, "%.2f", tx(Txt::TipPhotoVidGrain), !filming);

        const satphoto::PhotoVideoStatus vs = V.status();
        auto dur = [&](double s) {
            return s < 90.0 ? uiKitStr(tx(Txt::FmtPhotoVidSec), s) : s < 5400.0 ? uiKitStr(tx(Txt::FmtPhotoVidMin), s / 60.0) : uiKitStr(tx(Txt::FmtPhotoVidHour), s / 3600.0);
        };
        if (!filming)
        {
            const UIDataRow rows[] = {
                {tx(Txt::LblPhotoVidFrames), uiKitStr("%d", S.frames)},
                {tx(Txt::LblPhotoVidSky), dur(satphoto::PhotoVideo::frameStepS(S) * S.frames)},
                {tx(Txt::LblPhotoVidCost), dur(V.estimateS(S))},
            };
            uiDataList("PhotoVidFacts", 0, rows, (int)(sizeof(rows) / sizeof(rows[0])));
        }
        CLAY(CLAY_ID("PhotoVidRow"), {.layout = rowCfg(6.0f)})
        {
            const bool can = filming ? !vs.stopping : !busy;
            if (uiButton(inp, ui, "PhotoVidGo", 0, tx(filming ? Txt::BtnPhotoVidStop : Txt::BtnPhotoVidStart),
                         tx(filming ? Txt::TipPhotoVidStop : Txt::TipPhotoVidStart), filming, can) &&
                can)
            {
                if (filming) V.stop();
                else
                {
                    S.path.clear(), S.iso = 0.0, S.whiteX = 0.0, S.skyRefE[0] = S.skyRefE[1] = S.skyRefE[2] = 0.0, S.keepTime = false;
                    W.frameHidden = false;
                    V.start();
                }
            }
            if (filming)
                text(vs.stopping              ? tx(Txt::NotePhotoVidStopping)
                     : vs.phase == "metering" ? tx(Txt::LblPhotoMeterBusy)
                     : vs.framesWritten == 0   ? tx(Txt::NotePhotoVidFirst)
                                               : uiKitStr(tx(Txt::FmtPhotoVidProgress), vs.framesWritten, vs.frames, dur(vs.etaS)),
                     Pal::textBright, 11, true);
        }
        if (!filming && vs.finished)
        {
            if (!vs.error.empty()) text(uiKitStr(tx(Txt::ToastVideoFailed), vs.error.c_str()), Pal::textWarn, 11, true);
            else if (!vs.path.empty())
                text(uiKitStr(tx(Txt::FmtPhotoVidSaved), ("exports/photo/" + std::filesystem::path(vs.path).filename().string()).c_str(), vs.videoS),
                     Pal::textOk, 11, true);
        }
    };

    buildResizableWindow(
        inp, ui, photoChrome, 16, tx(Txt::TtlPhotoMode), true, hovPhotoClose, defaultX, defaultY, 360.0f, 300.0f, 720.0f, 1400.0f,
        [&]()
        {
            CLAY(CLAY_ID("PhotoBody"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0)},
                                                   .padding = {10, 4, 6, 8},
                                                   .layoutDirection = CLAY_TOP_TO_BOTTOM}})
            {
                // The top: always in view, whatever the groups below are scrolled to (two rows).
                CLAY(CLAY_ID("PhotoTop"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                                      .padding = {0, 12, 2, 6},
                                                      .childGap = 2,
                                                      .layoutDirection = CLAY_TOP_TO_BOTTOM},
                                           .border = {.color = Style::borderColor, .width = {.bottom = 1}}})
                {
                    top();
                }
                CLAY(CLAY_ID("PhotoScroll"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0)},
                                                         .padding = {0, 12, 0, 6},
                                                         .childGap = 2,
                                                         .layoutDirection = CLAY_TOP_TO_BOTTOM},
                                              .clip = {.vertical = true, .childOffset = Clay_GetScrollOffset()}})
                {
                    uiGroup(inp, "PhotoGrp", kGrpInstrument, tx(Txt::SecPhotoInstrument), W.open[kGrpInstrument], grpInstrument);
                    uiGroup(inp, "PhotoGrp", kGrpPointing, tx(Txt::SecPhotoTargetPointing), W.open[kGrpPointing], grpPointing);
                    uiGroup(inp, "PhotoGrp", kGrpCapture, tx(Txt::SecPhotoCapture), W.open[kGrpCapture], grpCapture);
                    uiGroup(inp, "PhotoGrp", kGrpVideo, tx(Txt::SecPhotoVideo), W.open[kGrpVideo], grpVideo);
                    uiGroup(inp, "PhotoGrp", kGrpSky, tx(Txt::SecPhotoSky), W.open[kGrpSky], grpSky);
                    uiGroup(inp, "PhotoGrp", kGrpFrame, tx(Txt::SecPhotoFrame), W.open[kGrpFrame], grpFrame);
                    uiGroup(inp, "PhotoGrp", kGrpOptics, tx(Txt::SecPhotoOptics), W.open[kGrpOptics], grpOptics);
                    uiGroup(inp, "PhotoGrp", kGrpSensor, tx(Txt::SecPhotoSensor), W.open[kGrpSensor], grpSensor);
                    uiGroup(inp, "PhotoGrp", kGrpView, tx(Txt::SecPhotoView), W.open[kGrpView], grpView);
                    uiGroup(inp, "PhotoGrp", kGrpExport, tx(Txt::SecPhotoExport), W.open[kGrpExport], grpExport);
                    // Reset: two clicks within 3 s (the first arms it); not while a run is going.
                    CLAY(CLAY_ID("PhotoResetRow"), {.layout = rowCfg(6.0f)})
                    {
                        const double now = glfwGetTime();
                        const bool armed = now - W.resetArmT < 3.0;
                        if (uiDangerButton(inp, ui, "PhotoReset", 0, armed ? tx(Txt::BtnPhotoResetConfirm) : tx(Txt::BtnPhotoReset),
                                           tx(Txt::TipPhotoReset), armed, !busy, true) &&
                            !busy)
                        {
                            if (armed)
                            {
                                W.resetArmT = -1e300;
                                acts.push_back([this, &W]() { W.reset(*this); });
                            }
                            else
                                W.resetArmT = now;
                        }
                    }
                }
                ui.scrollbar(CLAY_ID("PhotoScroll"));
            }
        });

    // ── The frame's panel (picture-in-picture): a title bar to move it by, the image below it, drawn by recordPhotoView
    // into PhotoState::viewBox (the panel has no background there: the UI is drawn over the frame). Sized once, to
    // the image's shape, left of the window; moved and resized like a window. ──
    const float pipBarH = std::max(28.0f, (float)fs(13) + 12.0f);
    const float bw = (float)Style::borderWidthPx;
    // Beneath the image: the histogram with its handles and the rendering's buttons (photo-mode.md "Display").
    const float histH = (float)fs(64);
    const float stripH = histH + (float)fs(20) + 16.0f;
    if (W.pip.w <= 0.0f || W.pip.h <= 0.0f)
    {
        const float aspect = P.tw > 0 && P.th > 0 ? (float)P.th / (float)P.tw : 2.0f / 3.0f;
        W.pip.w = winDefault(560.0f, 0.42f, inp.screenW, 240.0f);
        W.pip.h = std::min(pipBarH + bw + (W.pip.w - 2.0f * bw) * aspect + stripH, inp.screenH - 96.0f);
        W.pip.x = std::max(16.0f, photoChrome.x - W.pip.w - 12.0f);
        W.pip.y = 48.0f;
    }

    // ── The display strip and the picture (photo-mode.md "Display: as shot, auto, manual") ──
    const DisplayShown shownD = C.shown();
    auto iconBtn = [&](const char *key, uint32_t idx, int icon, const char *lbl, const char *tip, bool enabled) {
        const Clay_ElementId id = CLAY_SIDI(pcs(key), idx);
        const bool hov = enabled && uiHov_[id.id];
        Clay_Color bg = enabled ? (hov ? Pal::btnHover : Pal::btnIdle) : Pal::btnDisabled;
        bool hit = false;
        CLAY(id, {.layout = {.sizing = {CLAY_SIZING_FIT(0), CLAY_SIZING_FIXED((float)fs(20))},
                             .padding = {6, 6, 0, 0},
                             .childGap = 4,
                             .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                             .layoutDirection = CLAY_LEFT_TO_RIGHT},
                  .backgroundColor = bg,
                  .cornerRadius = CLAY_CORNER_RADIUS(4)})
        {
            const bool n = Clay_Hovered();
            if (enabled)
            {
                uiHovRoll(id.id, n);
                sndClick(n, inp.lmbPressed);
                hit = n && inp.lmbPressed;
            }
            ui.tooltip(inp, n, tip, fs(11));
            CLAY_AUTO_ID({.layout = {.sizing = {CLAY_SIZING_FIXED((float)fs(14)), CLAY_SIZING_FIXED((float)fs(14))}},
                          .image = {.imageData = (void *)(intptr_t)(icon + 1)}})
            {
            }
            if (lbl) text(lbl, enabled ? Pal::btnLabel : Pal::textHint, 11);
        }
        return hit;
    };
    // The save state of the frame shown: "Not saved" / "Saved: <file>" (+ FITS) / "Exported as FITS".
    const char *saveText = tx(Txt::ValPhotoNotSaved);
    Clay_Color saveColor = Pal::textDim;
    if (st.pictureBusy || !W.savePending.empty())
        saveText = tx(Txt::ValPhotoSaving);
    else if (st.pictureSaved)
    {
        const std::string fn = std::filesystem::path(st.picturePath).filename().string();
        saveText = uiKitStr(tx(st.fitsExported ? Txt::FmtPhotoSavedPicFits : Txt::FmtPhotoSavedPic), fn.c_str());
        saveColor = Pal::textOk;
    }
    else if (st.fitsExported)
        saveText = tx(Txt::ValPhotoSavedFits), saveColor = Pal::textOk;
    else if (!W.saveMsg.empty())
        saveText = uiKitStr(tx(Txt::FmtPhotoSaveFailed), W.saveMsg.c_str()), saveColor = Pal::textWarn;
    const bool canSave = P.done && !P.exposing && W.saveJob == 0 && W.savePending.empty() && !st.pictureBusy;
    auto askSave = [&](const char *fmt) {
        W.savePending = fmt, W.saveTries = 0, W.saveMsg.clear();
        // The Ideal view saves the target's CPU copy: read back now when it is not this exposure's.
        if (C.view() == CameraView::Electrons && !(P.cpuPx && P.cpuSerial == P.drawSerial))
            acts.push_back([this, &P]() {
                if (ctx_) P.readTarget(*ctx_);
            });
    };
    if (!W.savePending.empty() && ++W.saveTries > 1) // (a frame after the ask: recordPhotoView has seen the copy)
    {
        const double simT = (double)simDayJ2000 * 86400.0 + simSecInDay;
        const uint64_t id = C.savePicture(W.savePending, std::string(), userDataDir_ + "/exports", simT, P.cur().id);
        if (id != 0) W.saveJob = id, W.savePending.clear();
        else if (W.saveTries > 8) W.saveMsg = "no image", W.savePending.clear();
    }
    if (W.saveJob != 0 && C.jobDone(W.saveJob))
    {
        const nlohmann::json r = C.jobResult(W.saveJob);
        W.saveJob = 0;
        if (r.contains("error")) W.saveMsg = r["error"].get<std::string>();
    }
    auto dispButtons = [&](const char *key) {
        const DisplayMode m = C.display();
        if (uiButton(inp, ui, key, 0, tx(Txt::BtnPhotoDispCamera), tx(Txt::TipPhotoDispCamera), m == DisplayMode::Camera))
            C.setDisplay(DisplayMode::Camera);
        if (uiButton(inp, ui, key, 1, tx(Txt::BtnPhotoDispAuto), tx(Txt::TipPhotoDispAuto), m == DisplayMode::Auto))
        {
            C.setDisplay(DisplayMode::Auto);
            if (!P.autoStretch)
                acts.push_back([this, &P]() {
                    if (ctx_) P.stretchAuto(*ctx_);
                });
        }
        if (uiButton(inp, ui, key, 2, tx(Txt::BtnPhotoDispManual), tx(Txt::TipPhotoDispManual), m == DisplayMode::Manual))
            C.setDisplay(DisplayMode::Manual);
    };
    // The mid handle sits where the output is half way: the curve inverted at 0.5^gamma (on the encoded value).
    auto srgbEncF = [](double l) { l = std::clamp(l, 0.0, 1.0); return l < 0.0031308 ? 12.92 * l : 1.055 * std::pow(l, 1.0 / 2.4) - 0.055; };
    auto srgbDecF = [](double e) { e = std::clamp(e, 0.0, 1.0); return e < 0.04045 ? e / 12.92 : std::pow((e + 0.055) / 1.055, 2.4); };
    const double betaD = std::max(shownD.beta, 1e-6);
    auto curveOf = [&](double t, bool asShot) { // t (0..1 between black and white) -> the encoded value before the mid
        t = std::clamp(t, 0.0, 1.0);
        return srgbEncF(asShot ? t : std::pow(std::asinh(betaD * t) / std::asinh(betaD), 2.2));
    };
    auto curveInv = [&](double enc, bool asShot) {
        const double lin = srgbDecF(enc);
        return asShot ? lin : std::sinh(std::pow(lin, 1.0 / 2.2) * std::asinh(betaD)) / betaD;
    };
    auto histStrip = [&]() {
        const DisplayHistogram H = C.histogram();
        const DisplayLevels &L = shownD.levels;
        const double xMid = L.black + (L.white - L.black) * curveInv(std::pow(0.5, (double)L.gamma), L.asShotCurve);
        const double hB = histAxis(L.black), hM = histAxis(xMid), hW = histAxis(L.white);
        // The plot's box last frame: the handles are dragged in it.
        const Clay_ElementData hd = Clay_GetElementData(CLAY_ID("PhotoHist"));
        const float bx0 = hd.found ? hd.boundingBox.x : 0.0f, bwid = hd.found ? std::max(hd.boundingBox.width, 1.0f) : 1.0f;
        if (hd.found && inp.lmbPressed && inp.mouseY >= hd.boundingBox.y && inp.mouseY <= hd.boundingBox.y + hd.boundingBox.height &&
            inp.mouseX >= bx0 - 6.0f && inp.mouseX <= bx0 + bwid + 6.0f)
        {
            // The nearest handle within 10 px; none = the nearest anyway when the press is on the plot.
            const double hx[3] = {hB, hM, hW};
            int best = 0;
            double bd = 1e9;
            for (int k = 0; k < 3; ++k)
                if (const double dd = std::abs(bx0 + hx[k] * bwid - inp.mouseX); dd < bd) bd = dd, best = k;
            W.histDrag = best;
        }
        if (!inp.lmbDown) W.histDrag = -1;
        if (W.histDrag >= 0 && hd.found && (inp.dMouseX != 0.0f || inp.lmbPressed))
        {
            const double x = histAxisInv(std::clamp((inp.mouseX - bx0) / bwid, 0.0f, 1.0f));
            if (W.histDrag == 0) C.setLevels(std::min(x, (double)L.white - 1e-4), kNaNw, kNaNw);
            else if (W.histDrag == 2) C.setLevels(kNaNw, std::max(x, (double)L.black + 1e-4), kNaNw);
            else
            {
                const double t = std::clamp((x - L.black) / std::max((double)L.white - L.black, 1e-9), 1e-4, 1.0 - 1e-4);
                const double enc = std::clamp(curveOf(t, L.asShotCurve), 1e-4, 1.0 - 1e-4);
                C.setLevels(kNaNw, kNaNw, std::log(enc) / std::log(0.5));
            }
        }
        CLAY(CLAY_ID("PhotoHist"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(histH)}},
                                    .backgroundColor = Pal::plotBg,
                                    .cornerRadius = CLAY_CORNER_RADIUS(3)})
        {
            ui.tooltip(inp, Clay_Hovered() && W.histDrag < 0, tx(Txt::TipPhotoHist), fs(11));
            const float w = bwid, h = histH;
            for (int k = 0; k < 4; ++k) W.histSegs[k].clear();
            if (H.valid && !H.counts.empty())
            {
                uint32_t mx = 1;
                for (uint32_t v : H.counts) mx = std::max(mx, v);
                const double lm = std::log1p((double)mx);
                for (int b = 0; b < H.bands; ++b)
                {
                    float px = 0.0f, py = h;
                    for (int i = 0; i < kHistBins; ++i)
                    {
                        const float x = w * ((float)i + 0.5f) / kHistBins;
                        const float y = h - 2.0f - (h - 4.0f) * (float)(std::log1p((double)H.counts[(size_t)b * kHistBins + i]) / lm);
                        if (i > 0) W.histSegs[b].push_back({px, py, x, y});
                        px = x, py = y;
                    }
                }
            }
            // The handles: black, mid, white.
            for (const double hx : {hB, hM, hW})
                W.histSegs[3].push_back({(float)(hx * w), 0.0f, (float)(hx * w), h});
            const Clay_Color cols[4] = {H.bands == 1 ? Pal::textPrimary : Pal::trkLineCat, Pal::textOk, Pal::trkWork, Pal::textBright};
            for (int k = 0; k < 4; ++k)
            {
                W.histLines[k].segs = W.histSegs[k].data();
                W.histLines[k].count = (int)W.histSegs[k].size();
                W.histLines[k].color = palV(cols[k], k == 3 ? 0.9f : 0.85f);
                W.histLines[k].thickness = k == 3 ? 1.5f : 1.25f;
                if (W.histLines[k].count == 0) continue;
                CLAY(CLAY_IDI("PhotoHistLine", (uint32_t)k), {.layout = {.sizing = {CLAY_SIZING_FIXED(w), CLAY_SIZING_FIXED(h)}},
                                                             .floating = {.zIndex = 9, // (the panel's: a lower one draws under it)
                                                                          .attachPoints = {.element = CLAY_ATTACH_POINT_LEFT_TOP,
                                                                                           .parent = CLAY_ATTACH_POINT_LEFT_TOP},
                                                                          .pointerCaptureMode = CLAY_POINTER_CAPTURE_MODE_PASSTHROUGH,
                                                                          .attachTo = CLAY_ATTACH_TO_PARENT},
                                                             .custom = {.customData = &W.histLines[k]}})
                {
                }
            }
        }
        CLAY(CLAY_ID("PhotoHistRow"), {.layout = rowCfg(6.0f)})
        {
            dispButtons("PhotoDisp");
            CLAY_AUTO_ID({.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1.0f)}}}) {}
            if (H.valid && H.pixels > 0)
            {
                uint64_t below = 0;
                const int bb = L.black <= 0.0f ? 0 : std::clamp((int)(hB * kHistBins), 0, kHistBins - 1);
                for (int i = 0; i <= bb; ++i) below += H.maxBand[(size_t)i];
                CLAY(CLAY_ID("PhotoClipLo"), {})
                {
                    ui.tooltip(inp, Clay_Hovered(), tx(Txt::TipPhotoClipLo), fs(11));
                    text(uiKitStr(tx(Txt::FmtPhotoClipLo), 100.0 * (double)below / (double)H.pixels), Pal::textDim, 11);
                }
                CLAY(CLAY_ID("PhotoClipHi"), {})
                {
                    ui.tooltip(inp, Clay_Hovered(), tx(Txt::TipPhotoClipHi), fs(11));
                    text(uiKitStr(tx(Txt::FmtPhotoClipHi), 100.0 * (double)H.clipped / (double)H.pixels),
                         H.clipped > 0 ? Pal::textWarn : Pal::textDim, 11);
                }
            }
        }
    };
    W.pipBox[2] = W.pipBox[3] = 0.0f;
    if (P.viewOn && W.viewPanel)
    {
        const float maxW = std::max(240.0f, inp.screenW - 16.0f), maxH = std::max(pipBarH + 120.0f + stripH, inp.screenH - 16.0f);
        ui.updateWindowChrome(W.pip, inp, 240.0f, pipBarH + 120.0f + stripH, maxW, maxH);
        W.pip.w = std::clamp(W.pip.w, std::min(240.0f, maxW), maxW);
        W.pip.h = std::clamp(W.pip.h, std::min(pipBarH + 120.0f + stripH, maxH), maxH);
        W.pip.x = std::clamp(W.pip.x, 0.0f, std::max(0.0f, inp.screenW - W.pip.w));
        W.pip.y = std::clamp(W.pip.y, 0.0f, std::max(0.0f, inp.screenH - W.pip.h));
        CLAY(CLAY_ID("PhotoPip"), {.layout = {.sizing = {CLAY_SIZING_FIXED(W.pip.w), CLAY_SIZING_FIXED(W.pip.h)},
                                              .layoutDirection = CLAY_TOP_TO_BOTTOM},
                                   .floating = {.offset = {W.pip.x, W.pip.y}, .zIndex = 9,
                                                .pointerCaptureMode = CLAY_POINTER_CAPTURE_MODE_CAPTURE, .attachTo = CLAY_ATTACH_TO_ROOT},
                                   .border = {.color = Style::borderColor, .width = CLAY_BORDER_ALL(Style::borderWidthPx)}})
        {
            CLAY(CLAY_ID("PhotoPipBar"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(pipBarH)},
                                                     .padding = {10, 6, 0, 0},
                                                     .childGap = 6,
                                                     .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                                     .layoutDirection = CLAY_LEFT_TO_RIGHT},
                                          .backgroundColor = Pal::titleBar})
            {
                CLAY(CLAY_ID("PhotoPipTitle"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0)},
                                                           .childAlignment = {.y = CLAY_ALIGN_Y_CENTER}},
                                                .clip = {.horizontal = true}})
                {
                    if (Clay_Hovered() && inp.lmbPressed) W.pip.dragging = true; // (the buttons are beside it, not in it)
                    text(uiKitStr(tx(Txt::FmtPhotoPipTitle), prog), Pal::textPrimary, 12);
                }
                text(saveText, saveColor, 11);
                if (iconBtn("PhotoPipSave", 0, kIconSave, tx(Txt::BtnPhotoSavePng), tx(Txt::TipPhotoSavePng), canSave)) askSave("png");
                if (iconBtn("PhotoPipSave", 1, kIconSave, tx(Txt::BtnPhotoSaveJpg), tx(Txt::TipPhotoSaveJpg), canSave)) askSave("jpg");
                if (iconBtn("PhotoPipFull", 0, kIconMaximize, nullptr, tx(Txt::TipPhotoFullScreen), true))
                    W.viewPanel = false;
                if (uiButton(inp, ui, "PhotoPipClose", 0, "X", tx(Txt::TipPhotoPipClose)))
                    acts.push_back([this]() { photoBackToSky(); });
            }
            CLAY(CLAY_ID("PhotoPipImage"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0)}}})
            {
            }
            CLAY(CLAY_ID("PhotoPipStrip"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(stripH)},
                                                       .padding = {8, 8, 6, 6},
                                                       .childGap = 4,
                                                       .layoutDirection = CLAY_TOP_TO_BOTTOM},
                                            .backgroundColor = Pal::panelSolid})
            {
                histStrip();
            }
        }
        ui.addMouseCaptureRect(W.pip.x, W.pip.y, W.pip.w, W.pip.h);
        // The image's box this frame (inside the border, under the bar), for recordPhotoView and the next tick.
        W.pipBox[0] = W.pip.x + bw, W.pipBox[1] = W.pip.y + pipBarH;
        W.pipBox[2] = W.pip.w - 2.0f * bw, W.pipBox[3] = W.pip.h - pipBarH - bw - stripH;
        W.pipScreen[0] = inp.screenW, W.pipScreen[1] = inp.screenH;
        std::copy(W.pipBox, W.pipBox + 4, P.viewBox);
        std::copy(W.pipScreen, W.pipScreen + 2, P.viewBoxScreen);
    }
    else if (P.viewOn)
    {
        // Over the whole view: a bar at the top with the way back.
        CLAY(CLAY_ID("PhotoFullBar"), {.layout = {.sizing = {CLAY_SIZING_FIT(0), CLAY_SIZING_FIT(0)},
                                                  .padding = {12, 8, 6, 6},
                                                  .childGap = 8,
                                                  .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                                  .layoutDirection = CLAY_LEFT_TO_RIGHT},
                                       .backgroundColor = Pal::panelSolid,
                                       .cornerRadius = CLAY_CORNER_RADIUS(Style::windowCornerRadius),
                                       .floating = {.offset = {0.0f, 12.0f}, .zIndex = 11,
                                                    .attachPoints = {.element = CLAY_ATTACH_POINT_CENTER_TOP, .parent = CLAY_ATTACH_POINT_CENTER_TOP},
                                                    .pointerCaptureMode = CLAY_POINTER_CAPTURE_MODE_CAPTURE,
                                                    .attachTo = CLAY_ATTACH_TO_ROOT},
                                       .border = {.color = Style::borderColor, .width = CLAY_BORDER_ALL(Style::borderWidthPx)}})
        {
            text(prog, Pal::textDim, 11);
            // (the histogram is the panel's only: here the rendering and the save buttons)
            dispButtons("PhotoFullDisp");
            text(saveText, saveColor, 11);
            if (iconBtn("PhotoFullSave", 0, kIconSave, tx(Txt::BtnPhotoSavePng), tx(Txt::TipPhotoSavePng), canSave)) askSave("png");
            if (iconBtn("PhotoFullSave", 1, kIconSave, tx(Txt::BtnPhotoSaveJpg), tx(Txt::TipPhotoSaveJpg), canSave)) askSave("jpg");
            if (uiButton(inp, ui, "PhotoFullBack", 0, tx(Txt::BtnPhotoBackToSkyEsc), tx(Txt::TipPhotoBackToSky), true))
                acts.push_back([this]() { photoBackToSky(); });
            if (uiButton(inp, ui, "PhotoFullPanel", 0, tx(Txt::BtnPhotoInPanel), tx(Txt::TipPhotoInPanel)))
                W.viewPanel = true;
        }
        if (const Clay_ElementData ed = Clay_GetElementData(CLAY_ID("PhotoFullBar")); ed.found)
            ui.addMouseCaptureRect(ed.boundingBox.x, ed.boundingBox.y, ed.boundingBox.width, ed.boundingBox.height);
    }

    // ── The camera bar (issue_20261213_014255): the HUD's black rounded panel, centred under the field frame while the
    // whole rectangle is on screen and the bar fits under it; else (off screen, partly off the bottom, wider than the
    // view, no frame drawn, the frame full screen) docked at the bottom centre above the HUD's bottom bars. Never over
    // the window or the frame's panel: a following bar that would be docks, a docked one moves beside them. Whole
    // pixels; its size is last frame's layout (it changes only with what it holds). ──
    W.fieldGeometry(*this, inp); // (the frame's segments for buildPhotoFieldFrame, and its box)
    {
        const Clay_ElementData bd = Clay_GetElementData(CLAY_ID("PhotoBar"));
        const float bw = bd.found && bd.boundingBox.width > 0.0f ? bd.boundingBox.width : (float)fs(12) * 34.0f;
        const float bh = bd.found && bd.boundingBox.height > 0.0f ? bd.boundingBox.height : (float)fs(30) + 12.0f;
        const float sw = inp.screenW, sh = inp.screenH, m = 8.0f;
        const float yMax = sh - uiBottomClearance(sh, 12.0f, 8.0f);
        // One row or two: two when the one-row width (measured while it was one row, else the two rows' sum) does not
        // fit the width it has: the screen, or beside the window when the window reaches down to the bar's strip.
        {
            const Clay_ElementData r0 = Clay_GetElementData(CLAY_IDI("PhotoBarRow", 0)), r1 = Clay_GetElementData(CLAY_IDI("PhotoBarRow", 1));
            if (!W.barTwoRows && bd.found) W.barWideW = bw;
            else if (W.barTwoRows && r0.found && r1.found) W.barWideW = r0.boundingBox.width + r1.boundingBox.width + 8.0f + 20.0f;
            const float oneRowH = (float)fs(30) + 12.0f;
            const bool winLow = photoChrome.w > 0.0f && photoChrome.y + photoChrome.h + m > yMax - oneRowH - m;
            const float avail = winLow ? std::max(photoChrome.x, sw - photoChrome.x - photoChrome.w) - 2.0f * m : sw - 2.0f * m;
            if (!W.barTwoRows && W.barWideW > avail) W.barTwoRows = true;
            else if (W.barTwoRows && W.barWideW + 24.0f < avail) W.barTwoRows = false;
        }
        struct Box
        {
            float x, y, w, h;
        };
        Box obs[2] = {{photoChrome.x, photoChrome.y, photoChrome.w, photoChrome.h}, {W.pip.x, W.pip.y, W.pip.w, W.pip.h}};
        const int nObs = P.viewOn && W.viewPanel ? 2 : 1;
        auto over = [&](const Box &o, float x, float y) { return x < o.x + o.w + m && x + bw + m > o.x && y < o.y + o.h + m && y + bh + m > o.y; };
        auto overAny = [&](float x, float y) {
            for (int i = 0; i < nObs; ++i)
                if (over(obs[i], x, y)) return true;
            return false;
        };
        float x = 0.0f, y = 0.0f;
        bool follow = W.frameFits && !W.segs.empty();
        if (follow)
        {
            x = std::round(0.5f * (W.frameBox[0] + W.frameBox[2] - bw));
            y = std::round(W.frameBox[3] + (float)fs(8));
            follow = x >= m && x + bw <= sw - m && y + bh <= yMax && !overAny(x, y);
        }
        if (!follow)
        {
            x = std::round(0.5f * (sw - bw));
            y = std::round(yMax - bh);
            for (int i = 0; i < nObs; ++i)
                if (over(obs[i], x, y))
                {
                    if (obs[i].x - m - bw >= m) x = std::min(x, std::round(obs[i].x - m - bw)); // beside it: left first
                    else if (obs[i].x + obs[i].w + m + bw <= sw - m) x = std::max(x, std::round(obs[i].x + obs[i].w + m));
                }
            x = std::clamp(x, m, std::max(m, std::round(sw - bw - m)));
        }
        Clay_FloatingElementConfig fl{};
        fl.offset = {x, y};
        fl.zIndex = 8; // (over the HUD, under the windows and the frame's panel)
        fl.attachPoints = {.element = CLAY_ATTACH_POINT_LEFT_TOP, .parent = CLAY_ATTACH_POINT_LEFT_TOP};
        fl.attachTo = CLAY_ATTACH_TO_ROOT;
        Clay_ElementDeclaration d = uiHudPanel(fl, 8);
        d.layout.layoutDirection = CLAY_LEFT_TO_RIGHT;
        d.layout.childAlignment = {.y = CLAY_ALIGN_Y_CENTER};
        d.layout.padding = {10, 10, 6, 6};
        const uint16_t rowGap = d.layout.childGap;
        if (W.barTwoRows)
        {
            d.layout.layoutDirection = CLAY_TOP_TO_BOTTOM;
            d.layout.childAlignment = {.x = CLAY_ALIGN_X_CENTER};
            d.layout.childGap = 4;
        }
        CLAY(CLAY_ID("PhotoBar"), d)
        {
            if (!W.barTwoRows)
                barBody(0);
            else
                for (int r = 0; r < 2; ++r)
                    CLAY(CLAY_IDI("PhotoBarRow", (uint32_t)r), {.layout = {.sizing = {CLAY_SIZING_FIT(0), CLAY_SIZING_FIT(0)},
                                                                           .childGap = rowGap,
                                                                           .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                                                           .layoutDirection = CLAY_LEFT_TO_RIGHT}})
                    {
                        barBody(r + 1);
                    }
        }
        ui.addMouseCaptureRect(x, y, bw, bh);
    }

    for (const auto &act : acts) act();
}
