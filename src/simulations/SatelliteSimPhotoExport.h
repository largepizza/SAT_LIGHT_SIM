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
