// Photo mode's light meter and auto exposure (SatelliteSimPhotoMeter.cpp; docs/subsystems/photo-mode.md "The light
// meter and auto exposure"). The whole control surface a UI (the photo mode window's bar) or the harness command
// `sensor meter` needs: satphoto::meter(). Every method is called from the frame thread, outside command recording;
// none waits. A reading is a scene render on request (about 10 frames, the eye's picture held over them), reduced on
// the CPU: no GPU memory is held for it beyond what the scene render keeps for exposures.
#pragma once

#include <cstdint>
#include <string>

#include <nlohmann/json.hpp>

namespace satphoto
{
enum class MeterMode
{
    Average = 0,   // the frame's mean
    Centre = 1,    // centre-weighted: 0.75 x the middle (half the width x half the height) + 0.25 x the whole frame
    Highlight = 2, // the 99th percentile of each pixel's brightest band, put at kMeterHighlightTarget of the clip
};
const char *meterModeName(MeterMode m); // "average" | "centre" | "highlight"
bool meterModeFrom(const std::string &name, MeterMode &out);

// Where the meter puts a frame, as a fraction of the raw clip level (calibrated electrons: bias and mean dark removed).
// A camera body: mid-grey at 10 / 78 = 12.8 % of saturation, the saturation-based ISO speed of ISO 12232 with a
// reflected-light meter's K = 12.5 (a metered average sits 2.96 EV under the clip: the headroom a raw file keeps for
// highlights). An astronomy camera: the sky at 10 x the read noise squared (the sub is then sky-limited), unless that
// puts the highlights past kMeterHighlightTarget. Highlight mode, either kind: the 99th percentile at 80 % of the clip.
constexpr double kMeterMidGrey = 10.0 / 78.0;
constexpr double kMeterHighlightTarget = 0.8;
constexpr double kMeterSkyReadNoiseSq = 10.0;

// One reading and the meter's verdict on the settings as they are now. The rates are fixed at the reading; everything
// below "verdict" is recomputed every frame from them (the exposure time, the ISO, the mode and the compensation can
// change after the reading and the needle follows). A UI draws a meter scale from evOffset (the needle, -3 .. +3 is a
// camera's), recEvOffset (where the recommendation lands), clippedShare / highlightLevel (the over-exposure warning).
struct MeterReading
{
    bool valid = false;
    uint64_t serial = 0;       // +1 per completed reading
    // ── What it was metered from ──
    std::string source;        // "scene": a scene render (what an exposure adds); "model": the sky model at the boresight
    std::string note;          // why "model"; warnings (the Sun in the field: its disc is not drawn by the frame either)
    std::string instrument;    // the instrument's id
    int bin = 1;
    int width = 0, height = 0; // the target, pixels
    int gridW = 0, gridH = 0;  // the points the rates are reduced from
    bool cameraBody = false;   // an instrument with base_iso: the program line sets the time AND the ISO
    bool sunInField = false, moonInField = false;
    double skyShare = 1.0;     // of the points, the share that is sky (not terrain or sea)
    std::string starlight;     // the Milky Way: "counts" (all the starlight, smoothed) | "panorama" (no count table yet) | "off"
    double simTimeJ2000S = 0.0;
    double wallMs = 0.0;       // request to reading, wall time
    int renderFrames = 0;
    double renderMsPerFrame = 0.0;
    double finishMs = 0.0, copyMs = 0.0, reduceMs = 0.0; // the reading's frame: photoSceneFinish (drain + read-back), the image copy, the grid
    // ── The rates: electrons per pixel per second, the bands' mean per pixel (highlight: the brightest band) ──
    double rateAverage = 0.0, rateCentre = 0.0, rateHighlight = 0.0;
    double rateBandsAverage[3] = {0, 0, 0}; // per band (a mono instrument: [0])
    // ── Verdict at the current settings ──
    std::string mode;          // meterModeName
    double evComp = 0.0;       // the compensation, EV (thirds of a stop, -3 .. +3)
    double exposureS = 0.0;
    double iso = 0.0;          // 0: an astronomy camera (no ISO)
    double gainScale = 1.0;    // CameraSettings::gainScale (iso / base_iso)
    double clipE = 0.0;        // the raw clip level at these settings, electrons per pixel
    double targetFraction = 0.0; // where the metered rate should land, a fraction of clipE (the compensation in)
    double level = 0.0;        // the metered rate x exposureS / clipE
    double highlightLevel = 0.0; // the highlight rate x exposureS / clipE (>= 1: the brightest 1 % clips)
    double evOffset = 0.0;     // log2(level / targetFraction): + over, - under (clamped to -30 .. +30)
    double clippedShare = 0.0; // the points whose brightest band reaches clipE
    double skyE = 0.0;         // an astronomy camera: the average rate x exposureS (electrons; against kMeterSkyReadNoiseSq x rn^2)
    double readNoiseE = 0.0;
    // ── The recommendation (what apply() sets) ──
    double recExposureS = 0.0;
    double recIso = 0.0;       // 0: an astronomy camera
    double recGainScale = 1.0;
    double recLevel = 0.0, recEvOffset = 0.0, recClippedShare = 0.0, recHighlightLevel = 0.0;
    std::string recLimit;      // "" | "shortest shutter" | "longest shutter" | "iso ceiling" | "highlights" | "no light"
};

struct Meter
{
    MeterMode mode = MeterMode::Average;
    double evComp = 0.0;       // EV, -3 .. +3 in thirds
    bool autoExposure = false; // the shutter (shootAuto) meters, applies, then starts; off: the reading only informs
    double continuousS = 0.0;  // > 0: a new reading this often (wall s) while nothing runs; 0 = on request only
    int settleFrames = 8;      // the scene render's frames per reading (the mean is settled by 8; an exposure uses 48)

    void setMode(MeterMode m);
    void setCompensation(double ev); // snapped to thirds, clamped -3 .. +3
    void setAuto(bool on);
    // A fresh reading over the next ~settleFrames + 2 frames. False (lastError): an exposure or a sequence runs, or a
    // scene render is busy. A reading already running is not restarted (true).
    bool request();
    bool busy() const;          // a reading is wanted or rendering
    bool ready() const;         // the last request has its reading (valid or not: reading().note says)
    const MeterReading &reading() const;
    double ageS() const;        // wall seconds since the reading; 1e30 with none
    // The reading's recommendation into the exposure time and the ISO, on the next frame (photoScenePoll). False: no
    // valid reading, or a run is going.
    bool apply();
    // The shutter: auto on = meter, apply, then camera().startSequence(subs, gapS, live); auto off = start at once.
    // Runs over the next frames (shotPending); the start's failure is in lastError.
    void shootAuto(int subs = 1, double gapS = 0.0, bool live = false);
    bool shotPending() const;
    std::string lastError() const;
    nlohmann::json json() const; // the reading + the settings (`sensor meter`)
};
Meter &meter();
} // namespace satphoto
