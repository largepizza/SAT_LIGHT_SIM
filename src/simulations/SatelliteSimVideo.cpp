// Video export (2026-10-25): the player's recording (KB_VIDEO, the HUD's video button), the harness's `video` /
// `path play ... video=` (SatelliteSimHarness.cpp), and the harness's settle probe (`wait settle auto`).
// The frame-side pieces: VideoRecorder.h / FrameCapture.h (src/). See CLAUDE.md "Video export".
#include "../AudioSystem.h"
#include "../FrameProfile.h"
#include "SatelliteSimPhotoVideo.h"
#include "../Harness.h"
#include "SatelliteSim.h"
#include "../Log.h"
#include "../UIRenderer.h"
#include "../VulkanContext.h"
#include "clay.h"
#include "UIPalette.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <thread>

namespace fs = std::filesystem;

const char *keyDisplayName(int key); // SatelliteSimUI.cpp

// ─── Start / stop ─────────────────────────────────────────────────────────────────────────────────
static double steadyS()
{
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

bool SatelliteSim::videoStart(const VideoRecordOptions &o, bool byHarness, std::string &err, int sound, bool forced)
{
    if (!ctx_)
    {
        err = tx(Txt::ValNoVulkanContext);
        return false;
    }
    if (video_.busy())
    {
        err = video_.recording() ? tx(Txt::ValAlreadyRecording) : tx(Txt::ValThePreviousVideoIsStillBeing);
        return false;
    }
    if (forced && cineFixedDt_ > 0.0f)
    {
        err = tx(Txt::ValACinematicExportIsRunning); // it owns the frame step (frameDt)
        return false;
    }
    // The swapchain's size (the photo target is never recorded: App skips the copy while it is up).
    const uint32_t w = ctx_->photoActive ? 0 : ctx_->swapExtent.width, h = ctx_->photoActive ? 0 : ctx_->swapExtent.height;
    if (w < 16 || h < 16)
    {
        err = tx(Txt::ValNoWindowToRecordMinimisedOr);
        return false;
    }
    // The sound: the AudioSystem tap (every bus passes through it to the speakers) copies the chosen buses into a ring
    // that VideoRecorder drains each frame into an AAC track. Live, the mix runs on the device's clock, i.e. wall
    // time, which is the live video's clock too; a lossless export (cinematics, path play) runs slower than real time,
    // so it is silent unless no device runs the mix (offline: a harness run without --sound), where the recorder pumps
    // the mix with the video's own clock.
    if (sound < 0)
        sound = videoSoundSetting;
    const uint32_t buses = sound == 2 ? AudioSystem::BusAmbience : (sound == 1 ? (uint32_t)AudioSystem::BusAll : 0u);
    const bool offline = audio_ && audio_->isOffline();
    VideoRecordOptions opt = o;
    opt.wallClock = !harness::active() || harness::options().fixedDt <= 0.0f;
    opt.fps = std::clamp(opt.fps, 1.0, 240.0);
    if (forced)
        opt.lossless = true; // every frame drawn is one video frame (and silent unless offline, as any lossless export)
    if (buses && audio_ && audio_->isInitialized() && (!opt.lossless || offline))
    {
        AudioSystem *a = audio_;
        opt.audioRate = (int)a->captureRate();
        opt.audioPull = [a](float *dst, uint32_t n) { return a->readCapture(dst, n); };
        if (offline)
            opt.audioPump = [a](uint32_t n) { a->pumpOffline(n); };
    }
    const double t0 = harness::nowS();
    if (!video_.start(*ctx_, w, h, opt, err))
    {
        Log::line("video: start failed: " + err);
        return false;
    }
    videoSoundOn_ = opt.audioRate > 0 && audio_->startCapture(buses);
    videoByHarness_ = byHarness;
    videoForced_ = forced;
    videoForcedDt_ = (float)(1.0 / opt.fps);
    videoLookScale_ = videoForcedSpeed_ = 1.0f;
    videoForcedLastWall_ = 0.0;
    Log::line("video: recording " + o.path + (forced ? " [every frame]" : "") + " (" + video_.stats().value("encoder", std::string()) + ", " +
              std::to_string(video_.stats().value("width", 0)) + "x" + std::to_string(video_.stats().value("height", 0)) +
              " @ " + std::to_string((int)o.fps) + " fps, sound " +
              (videoSoundOn_ ? (sound == 2 ? std::string("ambience") : std::string("all")) : std::string("off")) + ", opened in " + std::to_string((int)((harness::nowS() - t0) * 1000.0)) +
              " ms)");
    return true;
}

void SatelliteSim::videoStop()
{
    if (video_.recording())
        video_.stop();
}

void SatelliteSim::videoToggle(bool forced)
{
    if (video_.recording())
    {
        video_.stop();
        if (!videoByHarness_)
        {
            snprintf(screenshotToastText, sizeof(screenshotToastText), tx(Txt::ToastFinishingTheVideo));
            screenshotToastTimer = 2.0f;
            screenshotToastWarn = false;
        }
        return;
    }
    if (video_.busy())
        return; // still writing the last one
    std::error_code ec;
    fs::path dir = fs::path(userDataDir_.empty() ? exeDir_ : userDataDir_) / "videos";
    fs::create_directories(dir, ec);
    std::time_t now = std::time(nullptr);
    struct tm *lt = localtime(&now);
    char nameBuf[64];
    if (lt)
        strftime(nameBuf, sizeof(nameBuf), "satlight_%Y-%m-%d_%H-%M-%S", lt);
    else
        snprintf(nameBuf, sizeof(nameBuf), "satlight_video");
    fs::path p = dir / (std::string(nameBuf) + ".mp4");
    for (int k = 2; k < 100 && fs::exists(p, ec); ++k)
        p = dir / (std::string(nameBuf) + "_" + std::to_string(k) + ".mp4");
    VideoRecordOptions o;
    o.path = p.string();
    o.fps = videoFpsSetting;
    o.scale = videoScaleSetting;
    o.ui = videoUiSetting;
    std::string err;
    if (!videoStart(o, false, err, -1, forced))
    {
        snprintf(screenshotToastText, sizeof(screenshotToastText), tx(Txt::ToastVideoFailed), err.c_str());
        screenshotToastTimer = 5.0f;
        screenshotToastWarn = true;
        return;
    }
    if (forced)
        snprintf(screenshotToastText, sizeof(screenshotToastText), tx(Txt::ToastRecordingEveryFrameToStop),
                 (int)std::lround(video_.options().fps), keyDisplayName(keybindings[KB_VIDEO_FORCED].key));
    else
        snprintf(screenshotToastText, sizeof(screenshotToastText), tx(Txt::ToastRecordingVideoToStop),
                 keyDisplayName(keybindings[KB_VIDEO].key));
    screenshotToastTimer = forced ? 4.0f : 2.5f;
    screenshotToastWarn = false;
}

// ─── Every-frame recording: the frame's step ──────────────────────────────────────────────────────
// frameDt calls this before the frame is built (App: after finalizeScreenshot, so last frame's copies have been
// handed to the worker). The step is 1 / fps whatever the frame took. The recording is lossless, so the frame needs a
// readback buffer: all busy means the encoder is behind, and the frame thread waits here for the worker to free one
// (never a drop; the wait is the recording running slower). A worker that frees none in kStallS has stalled: the
// recording is stopped there (what is written is kept) instead of holding the app.
float SatelliteSim::videoForcedStep(float realDt)
{
    constexpr double kStallS = 3.0;
    if (!video_.canCapture())
    {
        const double w0 = steadyS();
        while (!video_.canCapture() && video_.recording() && steadyS() - w0 < kStallS)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        if (!video_.canCapture() && video_.recording())
        {
            Log::line("video: every-frame recording stopped: no readback buffer came free in " + std::to_string((int)kStallS) +
                      " s (the encoder stalled)");
            video_.stop();
            if (!videoByHarness_)
            {
                snprintf(screenshotToastText, sizeof(screenshotToastText), tx(Txt::ToastVideoFailed),
                         tx(Txt::ValTheEncoderStalled));
                screenshotToastTimer = 5.0f;
                screenshotToastWarn = true;
            }
            videoLookScale_ = 1.0f;
            return realDt;
        }
    }
    // The wall time the last frame took, measured here (App caps realDt at 1 s; the wait above is part of it).
    const double now = steadyS();
    const double wall = videoForcedLastWall_ > 0.0 ? std::max(now - videoForcedLastWall_, 1.0e-4) : (double)std::max(realDt, 1.0e-4f);
    videoForcedLastWall_ = now;
    const double step = (double)videoForcedDt_;
    videoClockSkewS_ += wall - step;
    // Mouse look is in pixels, not a rate: scaled by step / wall, a pan plays back at the speed of the hand (unscaled,
    // 30 fps drawn into a 60-fps video would show it twice as fast). At most 1: a frame drawn early is paced by App.
    videoLookScale_ = (float)std::clamp(step / wall, 0.0, 1.0);
    videoForcedSpeed_ += ((float)std::min(step / wall, 4.0) - videoForcedSpeed_) * 0.1f;
    return videoForcedDt_;
}

double SatelliteSim::presentClockS() const
{
    return steadyS() - videoClockSkewS_;
}

// ─── Closing while a video is busy ────────────────────────────────────────────────────────────────
// App asks before it leaves the main loop (the window's close, Esc, the harness's quit). A recording is stopped and the
// app keeps drawing - the badge shows the writer's progress - until the file is written; wantsQuit() then lets it go.
// A second close by the player while held lets go at once: cleanup cancels the writer and deletes the partial file.
bool SatelliteSim::holdQuit(bool closeAgain)
{
    const bool photoVideo = photoVideoBusy();
    if (!video_.busy() && !photoVideo)
        return false;
    if (quitHeldForVideo_)
    {
        if (!closeAgain)
            return true;
        videoCancelOnQuit_ = true;
        Log::line("video: closed again while the video was written: cancelling it");
        return false;
    }
    quitHeldForVideo_ = true;
    if (video_.recording())
        video_.stop();
    if (photoVideo)
        satphoto::photoVideo().stop(); // (the frames made so far are a file that plays)
    Log::line("video: close asked while a video is busy: closing once it is written");
    return true;
}

// ─── Per frame ────────────────────────────────────────────────────────────────────────────────────
void SatelliteSim::videoFrameTick(float dt)
{
    if (!video_.recording())
    {
        // (Stopped by any path: videoStop, the harness's video_.stop(), a path play's end. stop() took the last sound.)
        if (videoSoundOn_ && audio_)
            audio_->stopCapture();
        videoSoundOn_ = false;
        videoForced_ = false;
        videoLookScale_ = 1.0f;
        return;
    }
    // An every-frame recording: this frame into the file (videoForcedStep saw to a free buffer; a harness settle
    // frame does not wait and is left out when none is free).
    if (videoForced_ && video_.canCapture())
        video_.requestFrame();
    // A harness settle frame is 0.5 s of frame time with the sim held: one video frame each (the convergence plays
    // back fast instead of as 30 copies of every settle frame).
    // (The frame a settle ends in still has its 0.5-s step: a command after the settle runs in that frame's buildUI.)
    const bool settleFrame = harnessSettleFrames_ > 0 || (harnessRunner_ && dt >= 0.99f * kHarnessSettleDt);
    const double d = settleFrame ? 1.0 / video_.options().fps : (double)dt;
    video_.tick(d, !settleFrame);
}

// The pre-UI hook (App calls it for the HQ photo's frames too, 2026-10-28): the turbulence warp runs here, then the
// clean copies (a video without the UI, the settle probe), which therefore record the warped frame. Neither copy is
// taken from the photo target.
bool SatelliteSim::wantsPreUiCopy() const
{
    const bool photo = ctx_ && ctx_->photoActive;
    // (And the frames on which the exposure meter runs: it meters the frame without the UI, issue_20261105_181849.)
    const bool meter = ctx_ && ctx_->screenshotSupported && cv2AutoExposure > 0.0f && meterDue_;
    return turbWarpActive_ || photoEyeHoldGrabWanted() || photoVideoEyeWanted() ||
           (!photo && ((video_.wantsCapture() && !video_.options().ui) || settleProbeWanted_ || meter));
}

void SatelliteSim::recordPreUiCopy(VkCommandBuffer cmd, VulkanContext &ctx, VkImage image)
{
    FPROF_SCOPE("video.preUiCopy");
    // The main pass ended in PRESENT_SRC_KHR; its colour writes must be visible to the transfer.
    ctx.imageBarrier(cmd, image, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                     VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                     VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    // Photo mode keeps this frame's picture over a scene render (before the warp: the warp then runs on the held
    // picture as on any frame).
    recordPhotoEyeHoldGrab(cmd, ctx, image);
    if (turbWarpActive_)
    {
        recordTurbWarp(cmd, ctx, image);   // leaves the image in PRESENT_SRC_KHR (the load pass's final layout)
        ctx.imageBarrier(cmd, image, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                         VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                         VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    }
    const bool photo = ctx.photoActive;
    if (!photo && video_.wantsCapture() && !video_.options().ui)
        video_.recordCopy(cmd, ctx, image, ctx.swapExtent, ctx.swapFormat);
    recordPhotoVideoEye(cmd, ctx, image);
    if (!photo && settleProbeWanted_ && settleProbe_.created())
        settleProbe_.record(cmd, ctx, image, ctx.swapExtent, ctx.swapFormat, 0);
    if (!photo)
        settleProbeWanted_ = false;
    if (!photo && ctx.screenshotSupported && cv2AutoExposure > 0.0f && meterDue_)
    {
        recordExposureMeter(cmd, ctx, image);
        meterTakenPreUi_ = true;
    }
    // The UI is drawn next in the load variant of the main pass, whose initial layout is TRANSFER_DST_OPTIMAL.
    ctx.imageBarrier(cmd, image, VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                     VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                     VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
}

void SatelliteSim::videoPostUiCopy(VkCommandBuffer cmd, VulkanContext &ctx, VkImage image)
{
    if (ctx.photoActive || !video_.wantsCapture() || !video_.options().ui)
        return;
    FPROF_SCOPE("video.copy");
    ctx.imageBarrier(cmd, image, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                     VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                     VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    video_.recordCopy(cmd, ctx, image, ctx.swapExtent, ctx.swapFormat);
    ctx.imageBarrier(cmd, image, VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_MEMORY_READ_BIT,
                     VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                     VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
}

void SatelliteSim::videoAfterFence()
{
    if (!ctx_)
        return;
    FPROF_SCOPE("video.afterFence");
    if (video_.poll(*ctx_))
    {
        const nlohmann::json &r = video_.lastResult();
        videoLastFile_ = r.value("file", std::string());
        Log::line("video: done " + r.dump());
        if (!videoByHarness_)
        {
            if (r.contains("error"))
                snprintf(screenshotToastText, sizeof(screenshotToastText), tx(Txt::ToastVideoFailed),
                         r["error"].get<std::string>().c_str());
            else
                snprintf(screenshotToastText, sizeof(screenshotToastText), tx(Txt::ToastSavedS),
                         fs::path(videoLastFile_).filename().string().c_str(), r.value("duration_s", 0.0));
            screenshotToastTimer = 4.0f;
            screenshotToastWarn = r.contains("error");
        }
    }
    settleProbeCollect();
}

// ─── The REC badge ────────────────────────────────────────────────────────────────────────────────
void SatelliteSim::buildVideoHud(const UIInput &inp, UIRenderer &ui)
{
    (void)inp;
    (void)ui;
    if (!video_.busy() || videoByHarness_)
        return;
    static char buf[192];
    const double s = video_.secondsRecorded();
    if (video_.recording() && videoForced_)
        snprintf(buf, sizeof(buf), tx(Txt::FmtRecEveryFrameToStop), (int)s / 60, (int)s % 60, (double)videoForcedSpeed_,
                 keyDisplayName(keybindings[KB_VIDEO_FORCED].key));
    else if (video_.recording())
        snprintf(buf, sizeof(buf), tx(Txt::FmtRecToStop), (int)s / 60, (int)s % 60,
                 keyDisplayName(keybindings[KB_VIDEO].key));
    else
    {
        // While the file is written: the frames written of those recorded, then the file's close (issue_20261124_190229).
        const long long done = (long long)video_.framesWritten(), total = (long long)video_.framesTotal();
        if (video_.finalizing())
            snprintf(buf, sizeof(buf), "%s", tx(Txt::ValWritingTheVideoFinishing));
        else if (total > 0)
            snprintf(buf, sizeof(buf), tx(Txt::FmtWritingTheVideoFrames),
                     (int)std::clamp(100.0 * (double)done / (double)total, 0.0, 99.0), std::min(done, total), total);
        else
            snprintf(buf, sizeof(buf), tx(Txt::FmtWritingTheVideo));
        if (quitHeldForVideo_)
        {
            const size_t n = strlen(buf);
            snprintf(buf + n, sizeof(buf) - n, "%s", tx(Txt::ValWritingTheVideoQuitWhenDone));
        }
    }
    Clay_String str{false, (int32_t)strlen(buf), buf};
    CLAY(CLAY_ID("VideoRecBadge"), {.layout = {.sizing = {CLAY_SIZING_FIT(0), CLAY_SIZING_FIT(0)}, .padding = {10, 10, 5, 5}},
                                    .backgroundColor = Pal::recActive,
                                    .cornerRadius = CLAY_CORNER_RADIUS(4),
                                    .floating = {.offset = {12, 12}, .zIndex = 30, .pointerCaptureMode = CLAY_POINTER_CAPTURE_MODE_PASSTHROUGH, .attachTo = CLAY_ATTACH_TO_ROOT}})
    {
        CLAY_TEXT(str, CLAY_TEXT_CONFIG({.textColor = Pal::textBright, .fontSize = fs(13)}));
    }
}

// ─── The harness's settle probe ───────────────────────────────────────────────────────────────────
void SatelliteSim::settleProbeReset()
{
    settleLum_.clear();
    settleTrace_.clear();
    settleTrace32_.clear();
    if (!ctx_)
        return;
    // ~1/4 of the window: fine enough to see grain settle, cheap to compare (~120 kB a copy).
    const uint32_t w = std::max(16u, ctx_->swapExtent.width / 4) & ~1u, h = std::max(16u, ctx_->swapExtent.height / 4) & ~1u;
    if (!settleProbe_.created() || settleProbe_.width() != w || settleProbe_.height() != h)
    {
        if (settleProbe_.created())
            ctx_->drainFrames(); // (only on a size change)
        std::string err;
        if (!settleProbe_.create(*ctx_, w, h, 4, err))
            Log::line("harness: settle probe: " + err);
    }
}

void SatelliteSim::settleProbeCollect()
{
    if (!ctx_ || !settleProbe_.created())
        return;
    settleProbe_.collect(*ctx_, [&](int slot, const FrameCapture::Slot &s)
    {
        const uint32_t w = settleProbe_.width(), h = settleProbe_.height();
        const bool bgra = settleProbe_.bgra();
        std::vector<float> L((size_t)w * h);
        const uint8_t *p = s.map;
        for (size_t i = 0; i < L.size(); ++i, p += 4)
        {
            const float r = p[bgra ? 2 : 0], g = p[1], b = p[bgra ? 0 : 2];
            L[i] = 0.2126f * r + 0.7152f * g + 0.0722f * b;
        }
        settleProbe_.release(slot);
        auto diff = [&](size_t lag)
        {
            if (settleLum_.size() < lag)
                return -1.0f;
            const std::vector<float> &o = settleLum_[settleLum_.size() - lag];
            double sum = 0.0;
            for (size_t i = 0; i < L.size(); ++i)
                sum += std::fabs(L[i] - o[i]);
            return (float)(sum / (double)L.size());
        };
        settleTrace_.push_back(diff(8));
        settleTrace32_.push_back(diff(32));
        settleLum_.push_back(std::move(L));
        while (settleLum_.size() > 32)
            settleLum_.pop_front();
    });
}
