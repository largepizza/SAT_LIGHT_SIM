// Photo mode's camera: exposures become simulated raw frames, registered stacks and FITS files
// (SatelliteSimPhotoExport.cpp; docs/subsystems/photo-mode.md, "The camera: frames, stacks, export").
//
// This is the whole control surface a UI window or the harness command `sensor cam` needs: satphoto::camera().
// Every method is called from the frame thread, outside command recording. None of them waits: the heavy work (frame
// simulation, registration, stacking, file writing) runs on one worker thread, and status() is a snapshot of it.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>
#include <vulkan/vulkan.h>

namespace photo
{
struct Instrument;
}
namespace satphoto
{
struct SensorViewPC;

enum class CameraView
{
    Electrons = 0, // the noise-free target (the default: what photo mode showed before the camera existed)
    Raw = 1,       // the last simulated sub, calibrated (bias and dark removed, colour demosaiced), electrons
    Stack = 2,     // the running stack while a sequence runs, the batch combine once it is done
    Rejected = 3,  // the rejected-light map: what the clip removed, summed over the subs (the satellites' cost)
};
enum class CameraCombine
{
    Mean = 0,
    SigmaClip = 1,
    Live = 2, // no batch combine and no subs kept in memory: the stack is the running one (a smart telescope)
};
enum class CameraAlign
{
    Sky = 0,    // every sub resampled onto the first sub's sky grid (derotation, sidereal shift) from the known pointing
    Sensor = 1, // no registration: pixel on pixel (star trails from a fixed mount, a satellite-rate stack)
};

struct CameraSettings
{
    uint64_t seed = 1;          // the noise seed of a sequence; sub k draws from (seed, k)
    double biasAdu = -1.0;      // the pedestal; < 0 = max(2^bits / 128, 10 x read noise in ADU)
    double hotFraction = 0.0;   // share of hot pixels (the instrument table has none: off by default)
    double hotEPerS = 0.0;      // their mean extra dark rate
    bool shotNoise = true, readNoise = true;
    // A camera's ISO over its base ISO (the window's ISO control; 1 = the instrument as the table gives it). The gain
    // in e-/ADU is divided by it (the ADC clips at fewer electrons); of the read noise, the share before the
    // amplifier (a representative 0.4 of it at base ISO) stays in electrons and the rest, after it, shrinks with the gain.
    double gainScale = 1.0;
    CameraCombine combine = CameraCombine::SigmaClip;
    double kappa = 3.0;
    CameraAlign align = CameraAlign::Sky;
    bool saveSubs = true;       // write every sub of a sequence as it is made (16-bit FITS)
    double batchBudgetMB = 4096.0; // the subs kept for the batch combine; past it only the running stack is made
};

// ── How the frame is shown (photo-mode.md "Display: as shot, auto, manual") ──────────────────────────────────────
// Camera ("as shot"): the body's own JPEG: black = 0 e- above the pedestal, white = the raw clip level at the ISO in use
// (white-balanced for daylight), the sRGB display transfer, no asinh: twice the light is twice the linear signal.
// Auto: the auto stretch (asinh), its white never above the clip level. Manual: the levels below.
enum class DisplayMode
{
    Camera = 0,
    Auto = 1,
    Manual = 2,
};
// The levels, on ONE axis for every rendering: x = an image's daylight-balanced electrons / the clip level (0 = no
// signal, 1 = the sensor clips; a band's balanced value = its electrons x its daylight balance over the smallest band's).
// A band b is shown from black + off[b] to white + off[b] (auto keeps its sky's colour by a black per band: off), then
// through the curve, then the midtone: out = encoded^(1/gamma) (Photoshop's levels gamma, on the encoded value).
struct DisplayLevels
{
    float black = 0.0f, white = 1.0f, gamma = 1.0f;
    float off[3] = {0.0f, 0.0f, 0.0f};
    bool asShotCurve = true; // the curve: true = sRGB display transfer (as shot), false = the asinh stretch
};
// The histogram's horizontal axis: h = asinh(kHistK x) / asinh(kHistK) of the levels' axis x (linear below x ~ 1e-3,
// logarithmic above; h = 1 is the clip level). kHistBins bins over h in [0, 1]; x <= 0 counts in bin 0, x >= 1 in the last.
constexpr int kHistBins = 256;
constexpr double kHistK = 1000.0;
double histAxis(double x);    // x -> h
double histAxisInv(double h); // h -> x
struct DisplayHistogram
{
    bool valid = false;
    int bands = 0;                 // 1 (mono: counts[0]) or 3 (R, G, B)
    uint64_t pixels = 0;           // the pixels counted (every pixel of a camera image; the Ideal view samples its target)
    bool sampled = false;          // true: `pixels` is a sample of the image (the Ideal view's target)
    std::vector<uint32_t> counts;  // bands x kHistBins
    std::vector<uint32_t> maxBand; // kHistBins: each pixel's brightest band (what "at or below black" is counted on)
    uint64_t clipped = 0;          // pixels with a band at or above the clip level
    uint64_t clippedSamples = 0;   // band samples at or above it (= `sensor cam stats` saturated for a demosaiced-free image)
    double clipE = 0.0;            // the clip level the axis is normalised to (electrons)
    double wb[3] = {1.0, 1.0, 1.0}; // the bands' daylight balance over the smallest (x = e x wb / clipE)
    int view = 0;                  // CameraView of the image
    uint64_t serial = 0;           // the exposure it belongs to
};
// What the screen shows this frame (displayResolve), for the UI, the harness and a saved picture.
struct DisplayShown
{
    DisplayMode mode = DisplayMode::Auto;
    DisplayLevels levels;           // on the levels' axis (also for Camera / Auto: what they resolve to)
    float blackE[3] = {0, 0, 0}, whiteE[3] = {1, 1, 1}; // per band, electrons
    double clipE = 0.0;             // the clip level of the image shown (electrons; 0 = unknown)
    bool camImage = false;          // the camera's image (raw / stack / ...), else the Ideal target
    int view = 0;
    int bands = 1;
    double beta = 50.0;
    bool linked = false;
    double neutralClipE = 0.0;      // > 0: a clipped colour sample shows neutral (sensor_view.frag pc.clip)
    uint64_t serial = 0;            // the exposure shown
};
// recordPhotoView's facts about the Ideal target and the instrument (the frame thread's view of PhotoState).
struct DisplayInputs
{
    int bands = 1;
    double wb[3] = {1.0, 1.0, 1.0}; // photo::daylightBalance of the instrument (any scale)
    double idealClipE = 0.0;        // the clip level of the current setup (Camera::clipLevelFor), for the Ideal view
    bool defaultCamera = false;     // the instrument has a base ISO (a camera body): its default rendering is Camera
    double beta = 50.0;
    bool linked = false;
    uint64_t serial = 0;            // PhotoState::serial (the exposure shown)
    const float *idealRgba = nullptr; // the target's CPU copy (RGBA float) when it is this exposure's, else null
    int idealW = 0, idealH = 0;
};
// Writes the push constants' levels and curve for the rendering in use (after cameraViewOverride), and remembers what
// is shown (Camera::shown). Frame thread, inside recordPhotoView.
void displayResolve(SensorViewPC &pc, const DisplayInputs &in);

struct CameraStatus
{
    bool enabled = false;
    bool sequenceActive = false;
    int subsWanted = 0, subsStarted = 0, subsDelivered = 0, subsProcessed = 0;
    double subExposureS = 0.0, gapS = 0.0;
    bool live = false;
    int jobsQueued = 0;          // worker jobs waiting or running
    bool batchReady = false;     // the batch combine of the finished sequence exists
    bool batchKept = true;       // false: the subs passed batchBudgetMB, the stack is the running one
    int stackFrames = 0;
    uint64_t rejectedSamples = 0;
    std::string folder;          // where this sequence's files go (absolute)
    std::vector<std::string> files; // written so far, relative to the folder
    std::string lastError;
    // Worker timings of the last of each (ms).
    double simulateMs = 0.0, writeSubMs = 0.0, calibrateMs = 0.0, registerMs = 0.0, liveStackMs = 0.0, combineMs = 0.0,
           writeStackMs = 0.0;
    // The frame thread's cost (ms): the hook (readback + copy) and the display upload, last and worst this sequence.
    double deliverMs = 0.0, deliverMaxMs = 0.0, uploadMs = 0.0, uploadMaxMs = 0.0;
    // The last raw sub.
    int width = 0, height = 0, planes = 1, bitDepth = 16;
    bool bayer = false;
    uint64_t saturated = 0;
    double biasAdu = 0.0, gainEPerAdu = 1.0, readNoiseE = 0.0, darkEPerS = 0.0, fullWellE = 0.0;
    int streaksLast = 0, starsLast = 0;
    // The clip level (electrons, calibrated: a raw sample at the ADU ceiling) of the last sub, mono included.
    double clipE = 0.0;
    // What has been saved of the frame shown (the exposure PhotoState::serial). A picture: savePicture; FITS: exportAll.
    bool pictureSaved = false, fitsExported = false; // ... of the exposure shown now
    std::string picturePath;                         // the last picture written (absolute), any exposure
    std::string fitsFolder;                          // the last export's folder (absolute), any exposure
    uint64_t pictureSerial = 0, fitsSerial = 0;      // the exposures they belong to
    bool pictureBusy = false;                        // a savePicture job is queued or running
};

struct Camera
{
    CameraSettings settings; // read when a sequence (or a single exposure) starts

    // Frames are simulated only while enabled (the first enable registers the frame-complete hook, which makes every
    // finished exposure read the target back).
    void setEnabled(bool on);
    bool enabled() const;
    // N sub-exposures of the sensor's current exposure time, `gapS` apart (readout), under the sensor's tracking
    // mode. Stepped (sim time does not move, sub k starts at t0 + k x (t + gap)) or live (subs start as sim time
    // reaches those moments). Enables the camera. False while an exposure or a sequence is running.
    bool startSequence(int subs, double gapS, bool live);
    void stopSequence(); // after the sub in progress; what was taken is combined
    void recombine();    // the batch combine again on the kept subs, with settings.combine / kappa as they are now
    void setView(CameraView v);
    CameraView view() const;
    // Writes the stack (32-bit float FITS), the rejected-light map, the truth sidecar and, when it was not saved as it
    // was made, the last raw sub into the sequence's folder. Returns a job id (jobDone / jobResult).
    uint64_t exportAll();
    // Statistics of a rectangle (raster pixels, w or h <= 0 = the whole image) of raw | stack | rejected, band by band.
    uint64_t requestStats(CameraView what, int x, int y, int w, int h);
    // A stretched PNG at full resolution (black / white in electrons; NaN = the image's own auto levels; linked = one
    // asinh factor for the three bands, else each band its own curve).
    uint64_t requestPng(CameraView what, const std::string &path, double black, double white, double beta, bool linked = false);
    // Timing: a synthetic w x h mono frame simulated and written as a 16-bit FITS.
    uint64_t requestBench(int w, int h, const std::string &path);
    bool jobDone(uint64_t id) const;
    nlohmann::json jobResult(uint64_t id); // once: the entry is dropped
    bool idle() const;                     // no sequence running and the worker has nothing queued
    CameraStatus status() const;

    // ── The display (photo-mode.md "Display: as shot, auto, manual") ──
    // Camera / Auto: that rendering. Manual: the levels as shown now become the manual levels (what was on screen stays).
    void setDisplay(DisplayMode m);
    DisplayMode display() const;    // the rendering in use (the instrument's default until one is chosen)
    bool displayChosen() const;     // false: the instrument's default (Camera for a body with a base ISO, else Auto)
    void displayDefault();          // back to the instrument's default
    // Manual levels on the levels' axis (DisplayLevels); NaN = keep. Switches to Manual from what is shown.
    void setLevels(double black, double white, double gamma);
    DisplayLevels manualLevels() const;
    void setManualLevels(const DisplayLevels &l); // (the settings file: as stored, the mode unchanged)
    DisplayShown shown() const;     // what the screen showed last frame
    DisplayHistogram histogram() const; // of the image shown (its exposure); valid = false until there is one
    // The clip level (calibrated electrons of a raw sample at the ADU ceiling) for a setup: what Cam::clipE gives for
    // its frames, mono included. bin = the binning, gainScale = CameraSettings::gainScale (ISO / base ISO).
    static double clipLevelFor(const photo::Instrument &inst, int bin, double exposureS, double gainScale, double biasAdu = -1.0);
    // Saves the image shown as the screen shows it (rendering + levels; full resolution, 8-bit sRGB) on the worker:
    // fmt "png" | "jpg" (quality 92). path empty = <exportsDir>/<sim UTC stamp>_<instrument>_<view>.<fmt>. The Ideal view's
    // pixels come from DisplayInputs::idealRgba (copied here). Returns a job id (0 = nothing shown); jobResult has
    // `path`, `width`, `height`, `ms`.
    uint64_t savePicture(const std::string &fmt, const std::string &path, const std::string &exportsDir, double simT,
                         const std::string &instrumentId);
};
Camera &camera();

// recordPhotoView: the camera's image instead of the target when the view is not Electrons and one is uploaded.
// Rewrites the push constants' texture size (and its levels when `autoLevels`) and the descriptor set.
void cameraViewOverride(SensorViewPC &pc, VkDescriptorSet &set, bool autoLevels);
// destroyPhoto: stops the worker and frees the display image.
void cameraDestroy(VkDevice device);
// Photo mode closed (photoWindowTick): the display image and its staging freed (the worker's stack stays in CPU memory);
// cameraRefreshDisplay asks the worker for the display again, uploaded on the next poll into a new image.
void cameraReleaseGpu(VkDevice device);
void cameraRefreshDisplay();
} // namespace satphoto
