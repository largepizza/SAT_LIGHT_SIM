// Photo mode's video export (SatelliteSimPhotoVideo.cpp; docs/subsystems/photo-mode.md "Video"): exposures of the photo
// sensor, one after another in sim time, written straight into an MP4. The whole control surface of the photo window's
// Video group and of the harness command `sensor video` is satphoto::photoVideo().
//
// Every method is called from the frame thread, outside command recording, and none waits: start() records a request,
// the run goes on over the next frames (SatelliteSim::photoVideoPoll), the stacking and the encoder run on a worker.
#pragma once

#include <cstdint>
#include <string>

#include <nlohmann/json.hpp>
#include <vulkan/vulkan.h>

namespace satphoto
{
struct SensorViewPC;
enum class VideoMode
{
    Trails = 0,   // exposures stacked: satellites and stars draw their trails, one video frame per sub (or per few)
    Lapse = 1,    // a time-lapse: every video frame is one exposure of its own
    Realtime = 2, // short exposures at the video's own pace (speed x real time)
};
enum class VideoSource
{
    Sensor = 0, // the photo sensor's exposures (photometric: electrons)
    Eye = 1,    // the app's own picture (everything it draws: satellite models, debris, flashes, dust) as a camera films it
};
enum class VideoLevels
{
    Night = 0,  // the first frame's sky at a fixed dark grey, a filmic shoulder above it (the default)
    AsShot = 1, // the camera's rendering at the ISO in use (Display: as shot)
    Auto = 2,   // the window's auto stretch, taken from the first frame
    Manual = 3, // the window's manual levels
};
const char *videoModeName(VideoMode m);     // "trails" | "lapse" | "realtime"
const char *videoLevelsName(VideoLevels l); // "night" | "asshot" | "auto" | "manual"

struct PhotoVideoSettings
{
    VideoMode mode = VideoMode::Trails;
    VideoSource source = VideoSource::Sensor;
    // ── Time ──
    double exposureS = 1.0;  // one exposure (a sub), s
    double gapS = 0.0;       // trails, lapse: from a sub's end to the next one's start, s of sim time
    double speed = 1.0;      // realtime: sim seconds per second of video (0.1 = slow motion)
    int subsPerFrame = 1;    // trails: subs added between two video frames
    int frames = 240;        // the video's length in frames
    double fps = 30.0;
    // ── Trails ──
    double tailS = 0.0;      // 0 = the trails stay; > 0 = they fade out over this much sim time (a comet's tail)
    bool add = false;        // false: lighten (the brighter of the two), true: the light adds up over the background
    // ── The picture ──
    int width = 1920, height = 1080; // both even
    VideoLevels levels = VideoLevels::Night;
    double skyLevel = 0.11;  // night levels: the display value (0..1, sRGB) the first frame's sky gets
    double gain = 0.0;       // stops brighter (+) or darker (-) than the levels give, the sky's own level kept (night)
    double whiteX = 0.0;     // night levels: white, times the sky (0 = from the first frame's brightest light): the same number gives
                             // several videos (the same sky at several dates) the same levels
    double skyRefE[3] = {0, 0, 0}; // night levels: the sky they are set from, electrons per sensor pixel (unbinned) and exposure, per
                             // band (0 = the first frame's own). With whiteX, skyLevel and gain the levels are then the
                             // same in every video whatever its sky holds; a run reports its own as `skye`.
    bool neutralSky = true;  // the sky's colour cast taken off (a subtraction: the trails keep their colour)
    double grain = 0.35;     // 1 = one exposure's own shot and read noise, 0 = none; added after the stacking
    bool autoIso = true;     // the light meter sets the ISO for exposureS once, before the first frame
    double iso = 0.0;        // > 0: this ISO (a camera body); 0 = the window's (or the meter's, autoIso)
    double sceneEveryS = 0.0; // sim seconds one render of the sky and ground serves; 0 = by the mode (trails 60, else every frame)
    int settleFrames = 0;    // frames per render of the scene (0 = the exposure's own, 48)
    // ── The eye's picture (source = Eye) ──
    bool mono = true;        // a monochrome sensor
    int samples = 4;         // app frames averaged into one exposure (the shutter's blur)
    double eyeGain = 0.0;    // stops
    // ── The file ──
    int bitrateKbps = 0;     // 0 = from the size and the rate (0.5 bit per pixel)
    std::string backend = "auto";
    std::string path;        // empty = <exports>/photo/<UTC stamp>_<instrument>_<mode>.mp4
    uint64_t seed = 1;       // the grain's
    bool keepTime = false;   // leave the clock at the video's end (default: back to its start)
};

struct PhotoVideoStatus
{
    bool active = false;    // from start() until the file is closed
    bool stopping = false;
    std::string phase;      // "" | "metering" | "exposing" | "writing"
    int frames = 0, framesWritten = 0;
    int subs = 0, subsDone = 0;
    double elapsedS = 0.0, etaS = 0.0, msPerFrame = 0.0; // wall time
    std::string path;       // the file (absolute), while running and after
    std::string error;      // why the last run failed (empty: it did not)
    std::string note;       // why it ended early
    bool finished = false;  // the last run has ended, its file (if any) closed
    int width = 0, height = 0;
    double fps = 0.0, videoS = 0.0, iso = 0.0, exposureS = 0.0;
    uint64_t runs = 0;      // runs finished so far
};

struct PhotoVideo
{
    PhotoVideoSettings settings; // read when a run starts
    void start();                // on the next frame; what stops it is in status().error
    void stop();                 // after the frame in progress: the file is closed and plays
    bool busy() const;           // requested, running, or its file still being written
    PhotoVideoStatus status() const;
    nlohmann::json lastResult() const; // the finished run's report (path, frames, timings, frame levels)
    // The sim time between two video frames, and the sim time and length of the video as the settings stand.
    static double frameStepS(const PhotoVideoSettings &s);
    static double lengthS(const PhotoVideoSettings &s) { return s.fps > 0.0 ? s.frames / s.fps : 0.0; }
    // An estimate of the render time (s), from the last run's times per sub when it had one.
    double estimateS(const PhotoVideoSettings &s) const;
    // Settings as the settings file and the harness name them; unknown keys are ignored.
    static void fromJson(const nlohmann::json &j, PhotoVideoSettings &s);
    static nlohmann::json toJson(const PhotoVideoSettings &s);
};
PhotoVideo &photoVideo();
// recordPhotoView: while a video is made the viewfinder shows its last frame (box in framebuffer pixels). False: nothing yet.
bool photoVideoViewOverride(SensorViewPC &pc, VkDescriptorSet &set, float bx, float by, float w, float h);
} // namespace satphoto
