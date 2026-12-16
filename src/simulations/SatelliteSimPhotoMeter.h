// Photo mode's light meter and auto exposure (SatelliteSimPhotoMeter.cpp; docs/subsystems/photo-mode.md "The light
// meter and auto exposure"). The whole control surface a UI (the photo mode window's bar) or the harness command
// `sensor meter` needs: satphoto::meter(). Every method is called from the frame thread, outside command recording;
// none waits. A reading is a scene render on request (about 10 frames, the eye's picture held over them), reduced on
// the CPU: no GPU memory is held for it beyond what the scene render keeps for exposures.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace satphoto
{
enum class MeterMode
{
    Average = 0,   // the frame's mean; a camera body keeps at most 1 % of the frame clipped (recLimit "highlights")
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
// The specular guard (issue_20261215_203855: the Sun's disc is in the frame now, 4.6e4 u in a few pixels). A point
// brighter than kMeterSpecularCapU (8 u: three stops over a white card in full sunlight; no diffuse surface reaches it,
// a sunlit cloud beside the Sun is ~1 u) is a light source or its mirror image: the Sun's disc, the core of its flare,
// its glitter on the sea. It is metered AS the cap, the way a body's evaluative meter leaves a specular highlight out
// of the average, while such points are a small part of the frame (under 2 %; none of the guard past 4 %: the Sun
// through a telescope is the subject, and is metered as it is). Without it the reading depends on whether one of the
// grid's points lands on the disc: 4.6e4 u in one of 6144 points is 7.5 u on the mean, -6 EV.
constexpr double kMeterSpecularCapU = 8.0;
constexpr double kMeterSpecularShareLo = 0.02, kMeterSpecularShareHi = 0.04;
// Live View's meter (SatelliteSimPhotoLive.cpp livePoll; 2026-12-16, follows issue_20261215_203855) is 768 sparse
// samples, not the scene meter's render: a cell AT the cap is 1 / 768 of the frame (+0.3 EV at that issue's shot 1,
// whose mean is 0.04 u), in or out by where the samples happen to sit. So there a specular cell is LEFT OUT of the mean
// instead (it stands at the mean of the others): by value from kMeterSpecularKnee x the cap (weight 1) to the cap
// (weight 0), and by place round the Sun, whose flare falls from the cap to nothing inside one cell: weight 0 within
// kMeterSunMaskR0 cells of the Sun's centre, 1 from kMeterSunMaskR1 (cells = the meter grid's spacing: about 7 of the
// 768 samples). Measured at shot 1 (landscape f/8): the samples read over the cap within 0.2 cells of the Sun and
// above the frame's level out to 0.45. The core of the flare is therefore not in Live View's reading at all (-0.19 EV
// at shot 1 against the two samples that sat on it); the scene meter's render holds it.
constexpr double kMeterSpecularKnee = 0.5;
constexpr double kMeterSunMaskR0 = 0.75, kMeterSunMaskR1 = 1.5;
inline double meterSpecularGuard(double share) // 1 = capped, 0 = as metered
{
    const double t = std::clamp((share - kMeterSpecularShareLo) / (kMeterSpecularShareHi - kMeterSpecularShareLo), 0.0, 1.0);
    return 1.0 - t * t * (3.0 - 2.0 * t);
}

// ── Shutter speeds and stops (what a UI steps through; the program line uses the same) ──
// The shortest exposure: an electronic shutter's 1/32000 s (= SatelliteSim::PhotoState::kMinExposureS). 1/8000 s is a
// mechanical shutter's: the program line goes there before it closes the lens past f/8 (kMeterSweetStop).
constexpr double kShutterMinS = 1.0 / 32000.0;
constexpr double kShutterMechanicalS = 1.0 / 8000.0;
constexpr double kMeterStopDownS = 1.0 / 500.0; // the program line stops down rather than go shorter than this
constexpr double kMeterSweetStop = 8.0;         // ... to here, then the shutter to kShutterMechanicalS, then the stop to its smallest
// The third-stop series: 1/32000 1/25000 1/20000 1/16000 1/12800 1/10000 1/8000 1/6400 1/5000 1/4000 1/3200 1/2500
// 1/2000 1/1600 1/1250 1/1000 1/800 1/640 1/500 1/400 1/320 1/250 1/200 1/160 1/125 1/100 1/80 1/60 1/50 1/40 1/30
// 1/25 1/20 1/15 1/13 1/10 1/8 1/6 1/5 1/4, 0.3 0.4 0.5 0.6 0.8 1 1.3 1.6 2 2.5 3.2 4 5 6 8 10 13 15 20 25 30 s, then
// thirds of a stop to two figures up to 3600 s.
const std::vector<double> &shutterSpeeds();
// A camera's label: "1/4000" below 0.3 s (1 / t rounded), "0.3 s" .. "8 s" to two figures, "30 s", "1200 s" from 10 s.
std::string shutterLabel(double seconds);
// "f/1.8", "f/5.6", "f/11", "f/22" (two figures below 10, whole numbers above). The stops are Instrument::fStops().
std::string fStopLabel(double n);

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
    double specularShare = 0.0, specularGuard = 0.0; // the points over kMeterSpecularCapU, and how much of the cap they took (0..1)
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
    double fNumber = 0.0;      // the lens's stop now (a telescope: its focal ratio); the rates scale with the area
    double readFNumber = 0.0, readAreaM2 = 0.0; // the stop and the collecting area the rates were metered at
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
    double recFNumber = 0.0;   // the stop (a lens without an iris, or an astronomy camera: the stop as it is)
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
    // The reading's recommendation into the exposure time, the stop and the ISO, on the next frame (photoScenePoll). False: no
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
