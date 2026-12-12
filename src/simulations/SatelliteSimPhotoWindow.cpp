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
// Ids for the harness (`ui click <Id>:<index>`): PhotoGrp:<g> the group headers (0 instrument, 1 pointing, 2 exposure,
// 3 optics, 4 sensor, 5 view, 6 export, 7 sky content); PhotoInstList:0 unfolds the instruments and PhotoInst:<i>
// picks one (which folds them again; the first open with nothing configured starts unfolded); PhotoArea / PhotoTrack /
// PhotoShots / PhotoClock / PhotoMask / PhotoCombine / PhotoAlign / PhotoView :<option>; the switches <Key>:0
// (PhotoFrameOn, PhotoStars, PhotoPlanets, PhotoSats, PhotoSkyOn, PhotoExt, PhotoShot, PhotoRead, PhotoHot,
// PhotoFinder, PhotoAuto, PhotoSaveSubs, PhotoLiveStack); the buttons PhotoPointHere / PhotoFollowSat / PhotoStart / PhotoStop /
// PhotoRecombine / PhotoExport :0; a number is PhotoNumV:<n> with PhotoMinus / PhotoPlus:<n> (kNum below).

#include "SatelliteSimPhoto.h"
#include "SatelliteSimPhotoExport.h"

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

// The hot pixels the Sensor group's switch turns on: the instrument table carries none, so these are representative
// of an uncooled CMOS sensor (0.02 % of the pixels, 20 e-/s mean extra dark current), not any one camera's.
constexpr double kHotFraction = 2e-4, kHotEPerS = 20.0;

const char *const kTrackKey[4] = {"fixed", "altaz", "equatorial", "sat"}; // PhotoState::stateJson's names
const char *const kCombineKey[3] = {"mean", "sigclip", "live"};           // `sensor cam state`'s names
const char *const kViewKey[5] = {"electrons", "raw", "stack", "rejected", "live"};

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
};
// The groups' ids (PhotoGrp:<g>), in the order the body draws them.
enum
{
    kGrpInstrument = 0,
    kGrpPointing = 1,
    kGrpExposure = 2,
    kGrpOptics = 3,
    kGrpSensor = 4,
    kGrpView = 5,
    kGrpExport = 6,
    kGrpSky = 7,
    kGrpCount = 8,
};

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
    bool open[kGrpCount] = {true, true, true, false, false, true, true, false};
    bool instList = false; // the instruments are listed (else only the chosen one's name, with "Change")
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
    bool fieldFrame = true;
    // The run and the export.
    bool runOwned = false; // a run started here is still going: the viewfinder stays this window's while it is closed
    uint64_t exportJob = 0;
    bool exportOk = true;
    std::string exportMsg, note;
    // The star image's readout (PhotoState::psfJson, a few times a second while its group is open).
    double psfWall = -1e300;
    std::string psfText;
    // The field frame: segments in screen pixels, rebuilt every frame it is drawn.
    std::vector<UILineSeg> segs;
    UILines lines;

    void adopt(SatelliteSim &sim);
    void applyPrefs(SatelliteSim &sim, const nlohmann::json &p);
    nlohmann::json prefs(const SatelliteSim &sim) const;
    bool busy(const SatelliteSim &sim) const;
    void retarget(SatelliteSim &sim);
    void setInstrument(SatelliteSim &sim, int idx);
    void setTracking(SatelliteSim &sim, int mode);
    void lookHere(SatelliteSim &sim);
    bool followSelected(SatelliteSim &sim);
    void setView(int v);
};

// An exposure or a sequence is running: what defines the frame (instrument, pointing, tracking, exposure) is locked.
bool SatelliteSim::PhotoWin::busy(const SatelliteSim &sim) const
{
    return sim.photo_->exposing || satphoto::camera().status().sequenceActive;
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
    // The boresight stays where it was, held in the new mount's frame.
    if (P.tracking == 0) P.pointAtAzAlt(now.az, now.alt);
    else P.pointAtRaDec(now.ra, now.dec);
    retarget(sim);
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
}

// "Point where I am looking": the centre of the eye view, through the view matrix (ENU -> camera, -Z forward).
void SatelliteSim::PhotoWin::lookHere(SatelliteSim &sim)
{
    PhotoState &P = *sim.photo_;
    const glm::mat3 v(sim.camera.viewMatrix());
    const glm::vec3 f = glm::normalize(glm::transpose(v) * glm::vec3(0.0f, 0.0f, -1.0f));
    if (P.tracking == 3) P.setTracking(P.cur().mount == photo::Mount::Fixed ? 0 : (P.cur().mount == photo::Mount::AltAz ? 1 : 2));
    if (P.tracking == 0)
        P.pointAtAzAlt(std::fmod(std::atan2((double)f.x, (double)f.y) / kRadP + 360.0, 360.0),
                       std::asin(std::clamp((double)f.z, -1.0, 1.0)) / kRadP);
    else
    {
        const glm::dvec3 e = glm::normalize(glm::dvec3(sim.eci2enuX) * (double)f.x + glm::dvec3(sim.eci2enuY) * (double)f.y +
                                            glm::dvec3(sim.eci2enuZ) * (double)f.z);
        P.pointAtRaDec(std::fmod(std::atan2(e.y, e.x) / kRadP + 360.0, 360.0), std::asin(std::clamp(e.z, -1.0, 1.0)) / kRadP);
    }
    note.clear();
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
    note.clear();
    return true;
}

void SatelliteSim::PhotoWin::setView(int v)
{
    view = std::clamp(v, 0, 4);
    if ((int)satphoto::camera().view() != view) satphoto::camera().setView((CameraView)view);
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
void SatelliteSim::PhotoWin::applyPrefs(SatelliteSim &sim, const nlohmann::json &p)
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
        if (target) retarget(sim);
        if (const int t = indexOf(kTrackKey, 4, str("tracking")); t >= 0)
            P.setTracking(t == 3 && !(P.trackSat >= 0 && (uint32_t)P.trackSat < sim.activeSatCount) ? 2 : t);
        if (p.contains("pointing") && p["pointing"].is_object())
        {
            const nlohmann::json &q = p["pointing"];
            const std::string frame = q.value("frame", std::string(P.pointRaDec ? "radec" : "azalt"));
            if (frame == "radec") P.pointAtRaDec(q.value("ra", P.ra), q.value("dec", P.dec));
            else P.pointAtAzAlt(q.value("az", P.az), q.value("alt", P.alt));
            P.setRoll(q.value("roll", P.roll));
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
    if (p.contains("hot_pixels") && p["hot_pixels"].is_boolean())
    {
        const bool on = p["hot_pixels"].get<bool>();
        C.settings.hotFraction = on ? kHotFraction : 0.0;
        C.settings.hotEPerS = on ? kHotEPerS : 0.0;
    }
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
    flag("field_frame", fieldFrame);
    if (has("black") && has("white")) P.setStretch(p["black"].get<float>(), p["white"].get<float>());
    flag("stretch_auto", P.autoStretch);
    if (has("beta")) P.setBeta(p["beta"].get<double>());
    flag("stars", P.wantStars);
    flag("planets", P.wantPlanets);
    flag("satellites", P.wantSats);
    flag("sky", P.wantSky);
    flag("extinction", P.extinction);
}

// The block as settings.json keeps it (the tracked satellite is not kept: a roster index means nothing next session).
nlohmann::json SatelliteSim::PhotoWin::prefs(const SatelliteSim &sim) const
{
    const PhotoState &P = *sim.photo_;
    const CameraSettings &S = satphoto::camera().settings;
    nlohmann::json j;
    j["instrument"] = P.cur().id;
    j["mode"] = P.mode == 1 ? "binned" : "window";
    j["tracking"] = kTrackKey[std::clamp(P.tracking, 0, 3)];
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
    j["field_frame"] = fieldFrame;
    j["stretch_auto"] = P.autoStretch;
    j["black"] = P.black[0];
    j["white"] = P.white[0];
    j["beta"] = P.beta;
    j["stars"] = P.wantStars;
    j["planets"] = P.wantPlanets;
    j["satellites"] = P.wantSats;
    j["sky"] = P.wantSky;
    j["extinction"] = P.extinction;
    return j;
}

// ── Settings: the "photo" block ───────────────────────────────────────────────────────────────────────────────────
void SatelliteSim::photoPrefsLoad(const nlohmann::json &p, bool isPatch)
{
    if (!p.is_object()) return;
    if (photoWin_ && photoWin_->adopted && photo_)
    {
        photoWin_->applyPrefs(*this, p); // the window is live: the keys go straight to the state it shows
        return;
    }
    // Not opened yet: kept for the first open (loading settings never makes PhotoState).
    if (isPatch && photoPrefs_.is_object()) photoPrefs_.merge_patch(p);
    else photoPrefs_ = p;
}

nlohmann::json SatelliteSim::photoPrefsJson() const
{
    if (photoWin_ && photoWin_->adopted && photo_) return photoWin_->prefs(*this);
    return photoPrefs_; // as loaded; null = no block is written
}

// ── Open / close, and what runs every frame once the window has been opened ───────────────────────────────────────
void SatelliteSim::photoWindowToggle()
{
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
    if (open)
    {
        P.psfReady(); // the kernels follow the optics' settings on another thread: poll them in
        // The viewfinder is this window's while it is open: shown once there is an image to show. (An exposure's
        // start turns PhotoState::viewOn on by itself: the switch has to hold against that.)
        P.viewOn = W.viewfinder && (P.exposing || P.done) && P.img != VK_NULL_HANDLE;
    }
    else if (W.wasOpen || W.runOwned)
        P.viewOn = false; // closing the window gives the view back; a run started here goes on unseen
    P.liveLevelsWanted = open; // an exposure still building is shown against the sky it has collected so far
    if (W.wasOpen && !open) saveSettings();
    W.wasOpen = open;
    if (W.runOwned && !P.exposing && C.idle())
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

// ── The field frame ───────────────────────────────────────────────────────────────────────────────────────────────
// The sensor's rectangle and its centre on the eye view, while the window is open and the viewfinder is not shown.
// A straight line on the sensor is a great circle, and so a straight line in the eye's perspective too: each edge
// is cut into pieces only so that a part behind the eye can be dropped, then clipped to the screen. At most ~100
// segments, drawn anti-aliased by one UILines element under the windows; nothing is built when it is not drawn.
// Geometric directions, as the sensor's own: the eye view's refraction is not applied (under 0.1 deg above 10 deg).
void SatelliteSim::buildPhotoFieldFrame(const UIInput &inp)
{
    if (!photoChrome.open || !uiVisible || !photoWin_ || !photoWin_->adopted || !photo_) return;
    PhotoWin &W = *photoWin_;
    PhotoState &P = *photo_;
    if (!W.fieldFrame || P.viewOn || P.tw == 0 || P.th == 0) return;
    W.segs.clear();
    const Basis B = P.basisNow(*this);
    const double f = P.focalPx(), cx = P.centreX(), cy = P.centreY();
    const glm::dvec3 ex(eci2enuX), ey(eci2enuY), ez(eci2enuZ);
    const float sw = inp.screenW, sh = inp.screenH;
    auto project = [&](double px, double py, float &sx, float &sy) {
        const glm::dvec3 e = glm::normalize(B.z + B.x * ((px - cx) / f) - B.y * ((py - cy) / f));
        return projectSkyDirToScreen(glm::vec3((float)glm::dot(e, ex), (float)glm::dot(e, ey), (float)glm::dot(e, ez)), sw, sh, sx, sy);
    };
    auto add = [&](float ax, float ay, float bx, float by) {
        double u0, u1;
        if (!clipSeg(ax, ay, bx, by, sw, sh, u0, u1)) return;
        W.segs.push_back({ax + (bx - ax) * (float)u0, ay + (by - ay) * (float)u0, ax + (bx - ax) * (float)u1, ay + (by - ay) * (float)u1});
    };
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
            px = sx, py = sy, pok = ok;
        }
    };
    const double w = (double)P.tw, h = (double)P.th;
    edge(0.0, 0.0, w, 0.0);
    edge(w, 0.0, w, h);
    edge(w, h, 0.0, h);
    edge(0.0, h, 0.0, 0.0);
    {
        // The boresight: a small cross, and a tick towards image-up so the roll can be read.
        float sx = 0.0f, sy = 0.0f, ux = 0.0f, uy = 0.0f;
        if (project(cx, cy, sx, sy) && project(cx, cy - 0.04 * h, ux, uy))
        {
            const float r = (float)fs(6);
            add(sx - r, sy, sx + r, sy);
            add(sx, sy - r, sx, sy + r);
            add(sx, sy, ux, uy);
        }
    }
    if (W.segs.empty()) return;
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
    const bool busy = P.exposing || st.sequenceActive;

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

    // ── 1. Instrument ──
    auto grpInstrument = [&]() {
        const photo::Instrument &I = P.cur();
        if (W.instList)
        {
            for (int i = 0; i < (int)P.instruments.size(); ++i)
                if (uiButton(inp, ui, "PhotoInst", i, P.instruments[(size_t)i].name.c_str(), nullptr, i == P.inst, !busy || i == P.inst, true))
                {
                    if (!busy && i != P.inst) acts.push_back([this, &W, i]() { W.setInstrument(*this, i); });
                    W.instList = false; // picked (or the chosen one confirmed): the list folds to its name
                }
        }
        else
        {
            CLAY(CLAY_ID("PhotoInstRow"), {.layout = rowCfg(6.0f)})
            {
                CLAY(CLAY_ID("PhotoInstName"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)}}})
                {
                    text(I.name.c_str(), Pal::textPrimary, 12, true);
                }
                if (uiButton(inp, ui, "PhotoInstList", 0, tx(Txt::BtnPhotoChange), tx(Txt::TipPhotoChange), false, !busy) && !busy)
                    W.instList = true;
            }
        }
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
    };

    // ── 2. Pointing and tracking ──
    auto grpPointing = [&]() {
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
            acts.push_back([&P, az, alt, ch]() {
                // (the coordinate that was not typed keeps its stored value when the pointing is held in this frame)
                const bool own = !P.pointRaDec;
                P.pointAtAzAlt(ch == 1 || !own ? az : P.az, ch == 2 || !own ? alt : P.alt);
            });
        if (const int ch = pair(kNumRa, kNumDec, tx(Txt::LblPhotoSetRaDec), ra, 0.0, 360.0, dec, -90.0, 90.0, "%.3f",
                                tx(Txt::TipPhotoSetRaDec), edit);
            ch != 0)
            acts.push_back([&P, ra, dec, ch]() {
                const bool own = P.pointRaDec;
                P.pointAtRaDec(ch == 1 || !own ? ra : P.ra, ch == 2 || !own ? dec : P.dec);
            });
        double roll = P.roll;
        if (num(kNumRoll, tx(Txt::LblPhotoRoll), roll, -180.0, 180.0, 5.0, "%.1f", tx(Txt::TipPhotoRoll), !busy))
            acts.push_back([&P, roll]() { P.setRoll(roll); });
        CLAY(CLAY_ID("PhotoPointBtns"), {.layout = rowCfg(6.0f)})
        {
            if (uiButton(inp, ui, "PhotoPointHere", 0, tx(Txt::BtnPhotoPointHere), tx(Txt::TipPhotoPointHere), false, !busy, true) && !busy)
                acts.push_back([this, &W]() { W.lookHere(*this); });
        }
        CLAY(CLAY_ID("PhotoPointBtns2"), {.layout = rowCfg(6.0f)})
        {
            const bool sel = selectedSatIndex >= 0 && (uint32_t)selectedSatIndex < activeSatCount;
            if (uiButton(inp, ui, "PhotoFollowSat", 0, tx(Txt::BtnPhotoFollowSat),
                         sel ? tx(Txt::TipPhotoFollowSat) : tx(Txt::TipPhotoFollowSatNone), onSat && P.trackSat == selectedSatIndex,
                         sel && !busy, true) &&
                sel && !busy)
                acts.push_back([this, &W]() { W.followSelected(*this); });
        }
        const char *const opts[4] = {tx(Txt::OptPhotoTrackFixed), tx(Txt::OptPhotoTrackAltAz), tx(Txt::OptPhotoTrackEq), tx(Txt::OptPhotoTrackSat)};
        const char *const tips[4] = {tx(Txt::TipPhotoTrackFixed), tx(Txt::TipPhotoTrackAltAz), tx(Txt::TipPhotoTrackEq), tx(Txt::TipPhotoTrackSat)};
        if (const int m = choice("PhotoTrack", tx(Txt::LblPhotoTracking), opts, tips, 4, std::clamp(P.tracking, 0, 3), nullptr, !busy); m >= 0)
            acts.push_back([this, &W, m]() { W.setTracking(*this, m); });
        if (toggle("PhotoFrameOn", tx(Txt::LblPhotoFieldFrame), W.fieldFrame, tx(Txt::TipPhotoFieldFrame)))
            W.fieldFrame = !W.fieldFrame;
    };

    // ── 3. Exposure ──
    auto grpExposure = [&]() {
        double e = P.exposureS;
        const double step = e < 1.0 ? 0.1 : (e < 10.0 ? 1.0 : (e < 60.0 ? 5.0 : 30.0));
        if (num(kNumExposure, tx(Txt::LblPhotoExposureS), e, 0.001, 3600.0, step, "%.4g", tx(Txt::TipPhotoExposureS), !busy))
            acts.push_back([&P, e]() { P.setExposure(e); });
        const char *const shots[2] = {tx(Txt::OptPhotoSingle), tx(Txt::OptPhotoSequence)};
        if (const int m = choice("PhotoShots", tx(Txt::LblPhotoShots), shots, nullptr, 2, W.sequence ? 1 : 0, tx(Txt::TipPhotoShots), !busy); m >= 0)
            W.sequence = m == 1;
        if (W.sequence)
        {
            double n = (double)W.subs;
            if (num(kNumSubs, tx(Txt::LblPhotoSubs), n, 1.0, 1000.0, 1.0, "%.0f", tx(Txt::TipPhotoSubs), !busy))
                W.subs = std::clamp((int)std::lround(n), 1, 1000);
            num(kNumGap, tx(Txt::LblPhotoGapS), W.gapS, 0.0, 3600.0, 1.0, "%.4g", tx(Txt::TipPhotoGapS), !busy);
            const UIDataRow total[1] = {{tx(Txt::LblPhotoTotal), uiKitStr(tx(Txt::FmtPhotoTotal), W.subs, P.exposureS, W.subs * P.exposureS)}};
            uiDataList("PhotoTotal", 0, total, 1);
            if (toggle("PhotoLiveStack", tx(Txt::LblPhotoLiveStack), W.liveStack, tx(Txt::TipPhotoLiveStack)))
                W.liveStack = !W.liveStack;
        }
        const char *const clk[2] = {tx(Txt::OptPhotoClockInstant), tx(Txt::OptPhotoClockLive)};
        const char *const clkTips[2] = {tx(Txt::TipPhotoClockInstant), tx(Txt::TipPhotoClockLive)};
        if (const int m = choice("PhotoClock", tx(Txt::LblPhotoClock), clk, clkTips, 2, W.live ? 1 : 0, nullptr, !busy); m >= 0)
            W.live = m == 1;
        const bool canStart = !busy && P.trackingValid(*this);
        CLAY(CLAY_ID("PhotoRun"), {.layout = rowCfg(6.0f)})
        {
            if (uiButton(inp, ui, "PhotoStart", 0, tx(Txt::BtnStart), tx(Txt::TipPhotoStart), false, canStart) && canStart)
                acts.push_back([this, &W, &C]() {
                    if (!C.startSequence(W.sequence ? W.subs : 1, W.sequence ? W.gapS : 0.0, W.live)) return;
                    W.runOwned = true;
                    W.exportMsg.clear();
                    W.note.clear();
                    if (W.sequence && W.liveStack)
                    {
                        W.viewAfter = -1;
                        W.setView(4);
                    }
                });
            if (uiButton(inp, ui, "PhotoStop", 0, tx(Txt::BtnPhotoStop), tx(Txt::TipPhotoStop), false, busy) && busy)
                acts.push_back([&P, &C]() {
                    C.stopSequence();
                    P.stopExposure();
                });
            // The progress: "sub k of n, seconds".
            const char *prog = tx(Txt::NotePhotoReady);
            if (busy)
            {
                const int n = std::max(st.subsWanted, 1), k = std::clamp(st.subsStarted, 1, n);
                const double total = st.subExposureS > 0.0 ? st.subExposureS : P.exposureS;
                prog = n > 1 ? uiKitStr(tx(Txt::FmtPhotoProgressSeq), k, n, P.exposing ? P.accS : total, total)
                             : uiKitStr(tx(Txt::FmtPhotoProgressOne), P.accS, total);
            }
            else if (st.jobsQueued > 0)
                prog = tx(Txt::NotePhotoProcessing);
            else if (st.stackFrames > 1)
                prog = uiKitStr(tx(Txt::FmtPhotoDone), st.stackFrames);
            else if (st.stackFrames == 1)
                prog = tx(Txt::NotePhotoDoneOne);
            CLAY(CLAY_ID("PhotoProgress"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)}, .padding = {4, 0, 0, 0}}})
            {
                text(prog, busy ? Pal::textBright : Pal::textDim, 11, true);
            }
        }
        // (a run on the clock waits while time is paused: said for as long as that is so)
        const bool waiting = busy && timePaused && (P.exposing ? P.live : st.live);
        const char *warn = !st.lastError.empty() ? uiKitStr("%s", st.lastError.c_str())
                           : waiting             ? tx(Txt::NotePhotoPaused)
                           : !W.note.empty()     ? uiKitStr("%s", W.note.c_str())
                           : !P.trackingValid(*this) ? tx(Txt::NotePhotoNoSat)
                                                     : nullptr;
        if (warn) text(warn, Pal::textWarn, 11, true);
    };

    // ── Sky content: what the exposure collects. Later sources (deep stars, galaxies, nebulae, the extended scene)
    // get their switches here. ──
    auto grpSky = [&]() {
        if (toggle("PhotoStars", tx(Txt::LblPhotoStars), P.wantStars, nullptr)) P.wantStars = !P.wantStars;
        if (toggle("PhotoPlanets", tx(Txt::LblPhotoPlanets), P.wantPlanets, nullptr)) P.wantPlanets = !P.wantPlanets;
        if (toggle("PhotoSats", tx(Txt::LblPhotoSatellites), P.wantSats, nullptr)) P.wantSats = !P.wantSats;
        if (toggle("PhotoSkyOn", tx(Txt::LblPhotoSkyGlow), P.wantSky, nullptr)) P.wantSky = !P.wantSky;
        if (toggle("PhotoExt", tx(Txt::LblPhotoExtinction), P.extinction, tx(Txt::TipPhotoExtinction))) P.extinction = !P.extinction;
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
        {
            const bool on = !(S.hotFraction > 0.0);
            S.hotFraction = on ? kHotFraction : 0.0;
            S.hotEPerS = on ? kHotEPerS : 0.0;
        }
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
            {tx(Txt::LblPhotoGain), uiKitStr(tx(Txt::FmtPhotoGain), I.gainEPerAdu, I.bitDepth)},
        };
        uiDataList("PhotoSensorFacts", 0, rows, (int)(sizeof(rows) / sizeof(rows[0])));
    };

    // ── 6. View ──
    auto grpView = [&]() {
        if (toggle("PhotoFinder", tx(Txt::LblPhotoViewfinder), W.viewfinder, tx(Txt::TipPhotoViewfinder)))
            W.viewfinder = !W.viewfinder;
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

    buildResizableWindow(
        inp, ui, photoChrome, 16, tx(Txt::TtlPhotoMode), true, hovPhotoClose, defaultX, defaultY, 360.0f, 300.0f, 720.0f, 1400.0f,
        [&]()
        {
            CLAY(CLAY_ID("PhotoBody"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0)},
                                                   .padding = {10, 4, 6, 8},
                                                   .layoutDirection = CLAY_TOP_TO_BOTTOM}})
            {
                CLAY(CLAY_ID("PhotoScroll"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0)},
                                                         .padding = {0, 12, 0, 6},
                                                         .childGap = 2,
                                                         .layoutDirection = CLAY_TOP_TO_BOTTOM},
                                              .clip = {.vertical = true, .childOffset = Clay_GetScrollOffset()}})
                {
                    uiGroup(inp, "PhotoGrp", kGrpInstrument, tx(Txt::SecPhotoInstrument), W.open[kGrpInstrument], grpInstrument);
                    uiGroup(inp, "PhotoGrp", kGrpPointing, tx(Txt::SecPhotoPointing), W.open[kGrpPointing], grpPointing);
                    uiGroup(inp, "PhotoGrp", kGrpExposure, tx(Txt::SecPhotoExposure), W.open[kGrpExposure], grpExposure);
                    uiGroup(inp, "PhotoGrp", kGrpSky, tx(Txt::SecPhotoSky), W.open[kGrpSky], grpSky);
                    uiGroup(inp, "PhotoGrp", kGrpOptics, tx(Txt::SecPhotoOptics), W.open[kGrpOptics], grpOptics);
                    uiGroup(inp, "PhotoGrp", kGrpSensor, tx(Txt::SecPhotoSensor), W.open[kGrpSensor], grpSensor);
                    uiGroup(inp, "PhotoGrp", kGrpView, tx(Txt::SecPhotoView), W.open[kGrpView], grpView);
                    uiGroup(inp, "PhotoGrp", kGrpExport, tx(Txt::SecPhotoExport), W.open[kGrpExport], grpExport);
                }
                ui.scrollbar(CLAY_ID("PhotoScroll"));
            }
        });

    for (const auto &act : acts) act();
}
