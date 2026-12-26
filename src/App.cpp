#include "App.h"
#include "Phone.h"
#include "Harness.h"
#include "PhoneInput.h"
#include "Log.h"
#include "FrameProfile.h"
#include "version.h"
#include "simulations/UIPalette.h" // the HUD palette, for the startup chooser
#include "clay.h" // the boot screen's Clay tree (buildBootUI) — CLAY_IMPLEMENTATION lives in UIRenderer.cpp
#include "UiTextClay.h"
#include <stdexcept>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>
#include "stb_image_write.h" // boot-frame captures; the implementation lives in UIRenderer.cpp
#include "stb_image.h"       // the window icon (Linux); the implementation lives in UIRenderer.cpp

#ifdef __EMSCRIPTEN__
extern "C" void vkw_frame_interval(double ms); // web/vkwgpu/platform.cpp
#endif

// SATLIGHTSIM_FRAME_TRACE=1 → print a per-phase CPU wall-clock breakdown of drawFrame() every
// 60 frames. Pins down whether the frame is lost in vkWaitForFences (GPU busy), vkQueueSubmit
// (MoltenVK synchronous encode+submit), vkQueuePresentKHR (compositor/vsync stall), or the
// command recording itself.
namespace
{
    bool frameTraceEnabled()
    {
        static int v = -1;
        if (v < 0)
        {
            const char *e = std::getenv("SATLIGHTSIM_FRAME_TRACE");
            v = (e && e[0] == '1') ? 1 : 0;
        }
        return v == 1;
    }

    // The loading screen is on by default, harness runs included: its frames all come before init()
    // returns, i.e. before a script's first command, so a script's timing does not change and the
    // harness sees what a player sees. SATLIGHTSIM_BOOT_SCREEN=0/off turns it off (run.py
    // --boot-screen off): the old white-window launch, for comparison.
    bool bootScreenEnabled()
    {
        static int v = -1;
        if (v < 0)
        {
            v = 1;
            if (const char *e = std::getenv("SATLIGHTSIM_BOOT_SCREEN"))
            {
                std::string s(e);
                for (char &c : s)
                    c = (char)std::tolower((unsigned char)c);
                if (s == "0" || s == "off" || s == "false" || s == "no")
                    v = 0;
            }
        }
        return v == 1;
    }
}

App::App(std::unique_ptr<Simulation> s) : sim(std::move(s)) {}

void App::run()
{
    initWindow();
    ctx.init(window);
    bootT0 = glfwGetTime();

    // The loading screen (BOOT_LOADER_PLAN.md). Nothing used to be presented until sim->init()
    // returned: ~3.7 s of white window. Now the UI is created FIRST (it is the only thing that can
    // draw while init runs) with its pipeline built against ctx.renderPassBoot; init() reports each
    // step through Simulation::bootStatus and every report presents a frame. Afterwards
    // rebuildPipeline() re-points the UI at ctx.renderPass for the real frames. With the screen off
    // the old ordering is unchanged.
    const bool bootScreen = bootScreenEnabled();
    if (bootScreen)
    {
        if (const char *e = std::getenv("SATLIGHTSIM_BOOT_CAPTURE"))
            bootCapture = harness::active() && e[0] == '1' && ctx.screenshotSupported;
        ui.init(ctx, window, ctx.renderPassBoot);
        bootFrame(); // title + version, before any loading starts
        // The startup graphics chooser: before init() loads anything (CLAUDE.md "Startup graphics
        // chooser"). Closing the window while it is up quits without ever initialising the sim.
        if (!runBootChooser())
        {
            vkDeviceWaitIdle(ctx.device);
            if (bootCapBuf != VK_NULL_HANDLE)
            {
                vkDestroyBuffer(ctx.device, bootCapBuf, nullptr);
                vmaFreeMem(ctx.device, bootCapMem, nullptr);
                bootCapBuf = VK_NULL_HANDLE;
            }
            ui.cleanup(ctx.device);
            ctx.cleanup();
            glfwDestroyWindow(window);
            glfwTerminate();
            return;
        }
        sim->setBootStatus([this](const char *line)
                           { bootStatus(line); });
    }

    bootResizeDuringInit = false; // (what the chooser's frames saw: init sizes everything by what the window is now)
    sim->init(ctx);
    if (!phone::active()) // (a phone's screen goes on naming the steps: they are seconds there)
        sim->setBootStatus(nullptr);
    ctx.savePipelineCache(); // now, not only at exit: a crash or a killed run keeps what init compiled
    simInited = true;
    if (bootResizeDuringInit) // the window changed size mid-init: rebuild what init sized
        sim->onResize(ctx);
    sim->setWindow(window); // give sim access to window handle (e.g. fullscreen toggle)
    // A muted harness run gets an engine with no device: silent, and its mix is still there for
    // `audio record` to render (docs/HARNESS.md).
    if (bootScreen && phone::active())
        bootStatus(tx(Txt::BootSounds));
    audio.init(harness::active() && harness::options().mute);
    sim->setAudio(&audio); // let the simulation configure its playlist
    sim->setBootStatus(nullptr);
    // (2026-10-21) A swapchain rebuild init asked for (a saved frame-rate cap's present mode): now, during the load,
    // not on the first frame (which it cost ~215 ms: the swapchain and every size-dependent pipeline again).
    if (sim->consumeSwapchainRebuildRequest())
    {
        ctx.recreateSwapchain(window);
        sim->onResize(ctx);
        if (bootScreen)
            ui.onResize(ctx);
    }

    if (bootScreen)
    {
        std::string line;
        float done = 0.0f;
        for (bool first = true; !glfwWindowShouldClose(window) && sim->bootWait(line, done); first = false)
        {
            bootBar = done;
            if (first)
                bootStatus(line.c_str());
            else
            {
                bootLines.back() = line;
                bootFrame();
            }
        }
        bootBar = -1.0f;
        // What init() does not cover is the first drawFrame's own work (the lazy icon atlas, the
        // first-frame pipeline compiles); this last line holds the screen until then, and its log
        // line times the whole init.
        bootStatus(tx(Txt::BootStarting));
        // The frame just submitted still uses the UI pipeline rebuildPipeline() is about to destroy
        // (and maybe the capture buffer): destroying a pipeline a pending command buffer uses is
        // undefined, and here it lost the device on the first real frame's vkQueueSubmit.
        vkDeviceWaitIdle(ctx.device);
        if (bootCapBuf != VK_NULL_HANDLE)
        {
            vkDestroyBuffer(ctx.device, bootCapBuf, nullptr);
            vmaFreeMem(ctx.device, bootCapMem, nullptr);
            bootCapBuf = VK_NULL_HANDLE;
            bootCapMem = VK_NULL_HANDLE;
        }
        ui.rebuildPipeline(ctx, ctx.renderPass);
    }
    else
    {
        ui.init(ctx, window);
    }
    sim->prepareUI(ui); // (2026-10-21) the first frame's lazy UI work, here (the GPU is idle after the waits above)
    mainLoop();
    // Wait for GPU idle before tearing down
    vkDeviceWaitIdle(ctx.device);
    audio.cleanup();
    ui.cleanup(ctx.device);
    sim->cleanup(ctx.device);
    ctx.cleanup();
    glfwDestroyWindow(window);
    glfwTerminate();
}

void App::initWindow()
{
    glfwInit();
    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
    // Boot maximized (windowed, not exclusive fullscreen) rather than at the fixed WIN_W x WIN_H
    // default — a small window the player has to manually enlarge undercuts the intro cinematic's
    // impact and invites fiddling with the window instead of watching it. WIN_W/WIN_H are still
    // passed as the restore size for whenever the player un-maximizes later.
    // Harness runs (docs/HARNESS.md) use a fixed, non-resizable window instead, so every capture
    // of a script has the same pixel size, and it doesn't steal focus from whatever the user is doing.
    const bool fixedWindow = harness::active() && harness::options().winW > 0;
    glfwWindowHint(GLFW_MAXIMIZED, fixedWindow ? GLFW_FALSE : GLFW_TRUE);
    if (fixedWindow)
    {
        glfwWindowHint(GLFW_RESIZABLE, GLFW_FALSE);
        glfwWindowHint(GLFW_FOCUS_ON_SHOW, GLFW_FALSE);
    }
    // (2026-11-15, the user: harness runs must not open on the primary monitor, where they work meanwhile) Under the
    // harness the window is created hidden, moved onto a secondary monitor (--monitor N; default the first
    // non-primary one, the primary when it is the only one) and only then shown: it never flashes on the primary.
    if (harness::active())
        glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
    // macOS: render at logical (point) resolution, not the 2x Retina backing size. On the
    // integrated/older discrete GPUs these machines have, a maximized Retina framebuffer is
    // ~4x the pixels and the volumetric passes can't keep up. Also makes the fixed-bitmap
    // font atlas pixel-exact instead of upscaled. No-op on non-Apple platforms.
    glfwWindowHint(GLFW_COCOA_RETINA_FRAMEBUFFER, GLFW_FALSE);
    window = glfwCreateWindow(fixedWindow ? harness::options().winW : WIN_W,
                              fixedWindow ? harness::options().winH : WIN_H, sim->name(), nullptr, nullptr);
    if (harness::active() && window)
    {
        int nMon = 0;
        GLFWmonitor **mons = glfwGetMonitors(&nMon); // [0] is the primary
        int pick = harness::options().monitor;
        if (pick < 0 || pick >= nMon)
            pick = nMon > 1 ? 1 : 0;
        if (mons && nMon > 0)
        {
            int wx = 0, wy = 0, ww = 0, wh = 0;
            glfwGetMonitorWorkarea(mons[pick], &wx, &wy, &ww, &wh);
            glfwSetWindowPos(window, wx + 40, wy + 40);
            std::printf("[harness] window on monitor %d of %d (%s) at %d,%d\n", pick, nMon,
                        pick == 0 ? "primary" : "secondary", wx + 40, wy + 40);
        }
        if (!fixedWindow)
            glfwMaximizeWindow(window); // (maximized on the monitor it was moved to)
        glfwShowWindow(window);
    }
#if !defined(_WIN32) && !defined(__APPLE__)
    // The app icon on Linux (X11). Windows takes it from the exe's GLFW_ICON resource (resources/windows/app.rc);
    // Wayland has no window icons (the compositor uses the desktop entry) and macOS uses the bundle's, so neither
    // calls glfwSetWindowIcon, which would only report GLFW_FEATURE_UNAVAILABLE there.
    if (window && glfwGetPlatform() == GLFW_PLATFORM_X11)
    {
        int iw = 0, ih = 0, ich = 0;
        if (stbi_uc *px = stbi_load("assets/icon.png", &iw, &ih, &ich, 4))
        {
            GLFWimage icon{iw, ih, px};
            glfwSetWindowIcon(window, 1, &icon);
            stbi_image_free(px);
        }
    }
#endif
    glfwSetWindowUserPointer(window, this);
    glfwSetFramebufferSizeCallback(window, cbResize);
    glfwSetKeyCallback(window, cbKey);
    glfwSetCursorPosCallback(window, cbCursorPos);
    glfwSetScrollCallback(window, cbScroll);
    glfwSetCharCallback(window, cbChar);
}

void App::mainLoop()
{
    lastTime = glfwGetTime();
    for (;;)
    {
        // A close (the window, Esc, the harness's quit) can be held by the sim while it finishes something that must
        // not be cut off - a video still being written (issue_20261124_190229: closing then joined the writer inside
        // cleanup with the window frozen). The window keeps drawing (with the writer's progress) until it lets go.
        const bool windowClose = glfwWindowShouldClose(window) != 0;
        if (windowClose || sim->wantsQuit())
        {
            if (!sim->holdQuit(windowClose))
                break;
            if (windowClose)
                glfwSetWindowShouldClose(window, GLFW_FALSE);
        }
        double frameStart = glfwGetTime();
        {
            FPROF_SCOPE("app.poll");
            glfwPollEvents();
        }
        drawFrame();

        // NEW-7: manual pacing for numeric FPS caps (see Simulation::targetFpsCap comment —
        // FIFO/V-Sync already paces itself, this only fires for the 30/60/120 caps).
        float capHz = sim->targetFpsCap();
#ifdef __EMSCRIPTEN__
        // A phone's page paces itself on the display's own frames (web/vkwgpu/platform.cpp): a sleep first and then the
        // wait for the next one would show 30 fps as a mix of 33 and 50 ms.
        if (phone::active())
        {
            vkw_frame_interval(capHz > 0.0f ? 1000.0 / capHz : 1.0);
            continue;
        }
#endif
        if (capHz > 0.0f)
        {
            double budget = 1.0 / (double)capHz;
            double remaining = budget - (glfwGetTime() - frameStart);
            if (remaining > 0.0)
            {
                FPROF_SCOPE("app.pace");
                std::this_thread::sleep_for(std::chrono::duration<double>(remaining));
            }
        }
    }
}

// ─── Loading screen (BOOT_LOADER_PLAN.md) ─────────────────────────────────────
// While Simulation::init() runs, each step it reports (Simulation::bootStatus) is appended here and
// one frame is presented, so the screen always names the step in progress. A boot frame has no
// simulation in it: the same command buffer, fence and semaphores as drawFrame() (no new
// synchronization), ctx.renderPassBoot instead of the sim's pass, and nothing that touches the GPU
// timestamp slots — resolving a half-written boot frame at the next fence wait would put a bogus
// number in the first real --frame-trace output, which is also why submittedOnce is left alone.
void App::bootStatus(const char *line)
{
    bootLines.emplace_back(line ? line : "");
    // One fsynced line per step, with the time since launch: the per-step cost of the launch.
    char msg[224];
    std::snprintf(msg, sizeof(msg), "boot: %s (%.0f ms)", bootLines.back().c_str(),
                  (glfwGetTime() - bootT0) * 1000.0);
    Log::line(msg);
    bootFrame();
}

void App::photoProgressFrame()
{
    // The photo frame just submitted must be done before its image is read and the command buffer reused.
    vkWaitForFences(ctx.device, 1, &ctx.fenceFrame, VK_TRUE, UINT64_MAX);
    uint32_t idx = 0;
    const VkResult ar = vkAcquireNextImageKHR(ctx.device, ctx.swapchain, 0, ctx.semImageAvailable, VK_NULL_HANDLE, &idx);
    if (ar != VK_SUCCESS && ar != VK_SUBOPTIMAL_KHR)
        return; // no image right now (or out of date: the resize waits for the photo to end) — skip this one
    const VkExtent2D photoExt = ctx.swapExtent, winExt = ctx.photoSavedExtent;
    VkCommandBuffer cmd = ctx.commandBuffer;
    vkResetFences(ctx.device, 1, &ctx.fenceFrame);
    vkResetCommandBuffer(cmd, 0);
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    vkBeginCommandBuffer(cmd, &bi);
    VkImage photoImg = ctx.swapImages[ctx.photoIndex], dst = ctx.swapImages[idx];
    ctx.imageBarrier(cmd, photoImg, VK_ACCESS_MEMORY_READ_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                     VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                     VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    ctx.imageBarrier(cmd, dst, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
                     VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                     VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkImageBlit blit{};
    blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    blit.srcOffsets[1] = {(int32_t)photoExt.width, (int32_t)photoExt.height, 1};
    blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    blit.dstOffsets[1] = {(int32_t)winExt.width, (int32_t)winExt.height, 1};
    vkCmdBlitImage(cmd, photoImg, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit,
                   ctx.bestBlitFilter(ctx.swapFormat));
    // The photo pass's render pass starts from UNDEFINED, so the photo image may stay in TRANSFER_SRC.
    // The UI over it, in the load variant of the main pass (initial layout TRANSFER_DST, as the blit left it), at the
    // window's size (the UI pipeline was built for it; swapExtent is the photo's while the target is up).
    VkClearValue clears[2];
    clears[0].color = {{0.0f, 0.0f, 0.0f, 1.0f}};
    clears[1].depthStencil = {1.0f, 0};
    VkRenderPassBeginInfo rbi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    rbi.renderPass = ctx.renderPassLoad;
    rbi.framebuffer = ctx.framebuffers[idx];
    rbi.renderArea = {{0, 0}, winExt};
    rbi.clearValueCount = 2;
    rbi.pClearValues = clears;
    vkCmdBeginRenderPass(cmd, &rbi, VK_SUBPASS_CONTENTS_INLINE);
    ctx.swapExtent = winExt;
    ui.record(cmd, ctx);
    ctx.swapExtent = photoExt;
    vkCmdEndRenderPass(cmd);
    vkEndCommandBuffer(cmd);
    VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.waitSemaphoreCount = 1;
    si.pWaitSemaphores = &ctx.semImageAvailable;
    si.pWaitDstStageMask = &waitStage;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    si.signalSemaphoreCount = 1;
    si.pSignalSemaphores = &ctx.semRenderDone[idx];
    if (vkQueueSubmit(ctx.graphicsQueue, 1, &si, ctx.fenceFrame) != VK_SUCCESS)
        throw std::runtime_error("vkQueueSubmit (photo progress) failed.");
    VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &ctx.semRenderDone[idx];
    pi.swapchainCount = 1;
    pi.pSwapchains = &ctx.swapchain;
    pi.pImageIndices = &idx;
    vkQueuePresentKHR(ctx.graphicsQueue, &pi);
}

void App::bootFrame()
{
    // The window is up: keep the message pump fed (Esc/close work; the sim's input handlers are
    // held back until init() returns — see the callbacks at the bottom of this file).
    glfwPollEvents();

    vkWaitForFences(ctx.device, 1, &ctx.fenceFrame, VK_TRUE, UINT64_MAX);

    uint32_t imgIdx;
    VkResult res = vkAcquireNextImageKHR(ctx.device, ctx.swapchain, UINT64_MAX,
                                         ctx.semImageAvailable, VK_NULL_HANDLE, &imgIdx);
    if (res == VK_ERROR_OUT_OF_DATE_KHR)
    {
        // The window is resizable while it boots. Same recovery as drawFrame(), except that
        // sim->onResize() waits until init() has created what it rebuilds (bootResizeDuringInit).
        ctx.recreateSwapchain(window);
        if (simInited)
            sim->onResize(ctx);
        else
            bootResizeDuringInit = true;
        ui.onResize(ctx);
        return;
    }
    if (res != VK_SUCCESS && res != VK_SUBOPTIMAL_KHR)
        throw std::runtime_error("vkAcquireNextImageKHR failed.");

    int ww = 0, wh = 0;
    glfwGetWindowSize(window, &ww, &wh);
    // No sim is running: no cursor, no clicks, dt 0 (nothing on this screen is time-driven) — except
    // while the graphics chooser is up, which takes the mouse.
    phone::beginFrame(window, 0.016f, harness::active(), [](float, float) { return true; }); // (all of this screen is UI)
    if (chooserActive)
    {
        double mx = 0.0, my = 0.0;
        glfwGetCursorPos(window, &mx, &my);
        const bool lmb = glfwGetMouseButton(window, GLFW_MOUSE_BUTTON_LEFT) == GLFW_PRESS;
        const float px = UIRenderer::layoutScale();
        ui.beginFrame((float)ww / px, (float)wh / px, (float)mx / px, (float)my / px, lmb, false, 0.0f, 0.0f,
                      phone::active() ? 0.016f : 0.0f); // (phone: the list scrolls under a finger)
    }
    else
    {
        const float px = UIRenderer::layoutScale();
        ui.beginFrame((float)ww / px, (float)wh / px, -1.0f, -1.0f, false, false, 0.0f, 0.0f, 0.0f);
    }
    scrollX = scrollY = 0.0f;
    buildBootUI();

    vkResetFences(ctx.device, 1, &ctx.fenceFrame);
    vkResetCommandBuffer(ctx.commandBuffer, 0);
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    vkBeginCommandBuffer(ctx.commandBuffer, &bi);

    VkClearValue clearValues[2];
    clearValues[0].color = {{0.0f, 0.0f, 0.0f, 1.0f}}; // black, like buildBootUI's root
    clearValues[1].depthStencil = {1.0f, 0};
    VkRenderPassBeginInfo rbi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    rbi.renderPass = ctx.renderPassBoot;
    rbi.framebuffer = ctx.framebuffers[imgIdx]; // renderPassBoot is compatible with these
    rbi.renderArea = {{0, 0}, ctx.swapExtent};
    rbi.clearValueCount = 2;
    rbi.pClearValues = clearValues;
    vkCmdBeginRenderPass(ctx.commandBuffer, &rbi, VK_SUBPASS_CONTENTS_INLINE);
    ui.record(ctx.commandBuffer, ctx);
    vkCmdEndRenderPass(ctx.commandBuffer);

    // Harness capture of this frame: the same PRESENT_SRC -> TRANSFER_SRC -> copy -> back sequence
    // SatelliteSim::recordScreenshotCopy uses, into a host buffer read once the fence says so.
    const uint32_t capW = ctx.swapExtent.width, capH = ctx.swapExtent.height;
    if (bootCapture)
    {
        const VkDeviceSize need = (VkDeviceSize)capW * capH * 4;
        if (bootCapSize != need)
        {
            if (bootCapBuf != VK_NULL_HANDLE)
            {
                vkDestroyBuffer(ctx.device, bootCapBuf, nullptr);
                vmaFreeMem(ctx.device, bootCapMem, nullptr);
            }
            ctx.createBuffer(need, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                             VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                             bootCapBuf, bootCapMem);
            bootCapSize = need;
        }
        VkImage img = ctx.swapImages[imgIdx];
        ctx.imageBarrier(ctx.commandBuffer, img, VK_ACCESS_MEMORY_READ_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                         VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                         VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        VkBufferImageCopy region{};
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageExtent = {capW, capH, 1};
        vkCmdCopyImageToBuffer(ctx.commandBuffer, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, bootCapBuf, 1, &region);
        ctx.imageBarrier(ctx.commandBuffer, img, VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_MEMORY_READ_BIT,
                         VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                         VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
    }
    vkEndCommandBuffer(ctx.commandBuffer);

    VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.waitSemaphoreCount = 1;
    si.pWaitSemaphores = &ctx.semImageAvailable;
    si.pWaitDstStageMask = &waitStage;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &ctx.commandBuffer;
    si.signalSemaphoreCount = 1;
    si.pSignalSemaphores = &ctx.semRenderDone[imgIdx];
    if (vkQueueSubmit(ctx.graphicsQueue, 1, &si, ctx.fenceFrame) != VK_SUCCESS)
        throw std::runtime_error("vkQueueSubmit failed.");

    VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &ctx.semRenderDone[imgIdx];
    pi.swapchainCount = 1;
    pi.pSwapchains = &ctx.swapchain;
    pi.pImageIndices = &imgIdx;
    res = vkQueuePresentKHR(ctx.graphicsQueue, &pi);

    if (bootCapture)
    {
        vkWaitForFences(ctx.device, 1, &ctx.fenceFrame, VK_TRUE, UINT64_MAX);
        bootCaptureWrite(capW, capH);
    }

    if (res == VK_ERROR_OUT_OF_DATE_KHR || resized)
    {
        resized = false;
        ctx.recreateSwapchain(window);
        if (simInited)
            sim->onResize(ctx);
        else
            bootResizeDuringInit = true;
        ui.onResize(ctx);
    }
}

void App::bootCaptureWrite(uint32_t w, uint32_t h)
{
    void *mapped = nullptr;
    if (vmaMapMem(ctx.device, bootCapMem, 0, VK_WHOLE_SIZE, 0, &mapped) != VK_SUCCESS || !mapped)
        return;
    const size_t count = (size_t)w * h;
    std::vector<uint8_t> px(count * 4);
    std::memcpy(px.data(), mapped, count * 4);
    vmaUnmapMem(ctx.device, bootCapMem);
    const bool bgra = ctx.swapFormat == VK_FORMAT_B8G8R8A8_SRGB || ctx.swapFormat == VK_FORMAT_B8G8R8A8_UNORM;
    for (size_t i = 0; i < count; ++i)
    {
        if (bgra)
            std::swap(px[i * 4 + 0], px[i * 4 + 2]);
        px[i * 4 + 3] = 255;
    }
    const std::filesystem::path dir = std::filesystem::path(harness::options().outDir) / "captures";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    char name[32];
    std::snprintf(name, sizeof(name), "boot_%02d.png", bootFrameIndex++);
    stbi_write_png_compression_level = 4;
    stbi_write_png((dir / name).string().c_str(), (int)w, (int)h, 4, px.data(), (int)w * 4);
}

// ─── Startup graphics chooser (2026-10-06) ─────────────────────────────────────
// Shown on the loading screen before sim->init(): only the UI pipeline exists, so it costs nothing on
// any GPU, and the mode picked is applied before init() creates the expensive pipelines. No timeout:
// it never continues into Full graphics on its own. A harness run skips it unless
// SATLIGHTSIM_BOOT_CHOOSER asks for it, and then it is scripted ("pick=N"): it never waits for input.
void App::chooserMove(int d)
{
    const int first = chooserSpec.first, n = (int)chooserSpec.options.size() - first;
    if (n > 0)
        chooserSel = first + ((chooserSel - first + d) % n + n) % n;
}

void App::pollChooserGamepad()
{
    for (int jid = GLFW_JOYSTICK_1; jid <= GLFW_JOYSTICK_LAST && jid < 16; ++jid)
    {
        GLFWgamepadstate st{};
        if (!glfwJoystickIsGamepad(jid) || !glfwGetGamepadState(jid, &st))
            continue;
        auto pressed = [&](int b)
        { return st.buttons[b] == GLFW_PRESS && chooserPadPrev[jid][b] != GLFW_PRESS; };
        if (pressed(GLFW_GAMEPAD_BUTTON_DPAD_LEFT) || pressed(GLFW_GAMEPAD_BUTTON_DPAD_UP))
            chooserMove(-1);
        if (pressed(GLFW_GAMEPAD_BUTTON_DPAD_RIGHT) || pressed(GLFW_GAMEPAD_BUTTON_DPAD_DOWN))
            chooserMove(+1);
        if (pressed(GLFW_GAMEPAD_BUTTON_X) || pressed(GLFW_GAMEPAD_BUTTON_Y))
            chooserAsk = !chooserAsk;
        if (pressed(GLFW_GAMEPAD_BUTTON_A) || pressed(GLFW_GAMEPAD_BUTTON_START))
            chooserDone = true;
        // The left stick, as a d-pad (edge at half deflection).
        const float ax = st.axes[GLFW_GAMEPAD_AXIS_LEFT_X] + st.axes[GLFW_GAMEPAD_AXIS_LEFT_Y];
        const float prev = chooserPadAxisPrev[jid];
        if (ax > 0.5f && prev <= 0.5f)
            chooserMove(+1);
        if (ax < -0.5f && prev >= -0.5f)
            chooserMove(-1);
        chooserPadAxisPrev[jid] = ax;
        for (int b = 0; b < 15; ++b)
            chooserPadPrev[jid][b] = st.buttons[b];
    }
}

bool App::runBootChooser()
{
    // SATLIGHTSIM_BOOT_CHOOSER: "0"/"off" never shows it; "1"/"show" shows it whatever the setting
    // says; "pick=N" (harness) shows it, moves to option N after two frames and starts after four.
    std::string mode;
    if (const char *e = std::getenv("SATLIGHTSIM_BOOT_CHOOSER"))
    {
        mode = e;
        for (char &c : mode)
            c = (char)std::tolower((unsigned char)c);
    }
    if (mode == "0" || mode == "off" || mode == "false" || mode == "no")
        return true;
    int autoPick = -1;
    if (mode.rfind("pick=", 0) == 0)
        autoPick = std::max(0, std::atoi(mode.c_str() + 5));
    const bool forced = autoPick >= 0 || mode == "1" || mode == "show" || mode == "on";
    // A harness run never waits on a person: only a scripted pick may show it there.
    if (harness::active() && autoPick < 0)
        return true;

    chooserSpec = Simulation::BootChooserSpec{};
    const bool wanted = sim->prepareBootChooser(ctx, chooserSpec);
    if ((!wanted && !forced) || chooserSpec.options.empty())
        return true;

    const int n = (int)chooserSpec.options.size();
    chooserSel = std::clamp(chooserSpec.defaultIdx, chooserSpec.first, n - 1);
    chooserAsk = chooserSpec.askAgain;
    chooserHovOpt.assign((size_t)n, false);
    chooserDone = false;
    chooserActive = true;
    {
        VkPhysicalDeviceProperties props{};
        vkGetPhysicalDeviceProperties(ctx.physicalDevice, &props);
        std::snprintf(chooserGpuLine, sizeof(chooserGpuLine), tx(Txt::FmtBootGraphicsCard), props.deviceName);
    }
    Log::line("boot chooser: shown (default " + chooserSpec.options[(size_t)chooserSel].label + ")");

    int frame = 0;
    while (!chooserDone)
    {
        if (glfwWindowShouldClose(window))
        {
            chooserActive = false;
            Log::line("boot chooser: window closed");
            return false;
        }
        pollChooserGamepad();
        if (autoPick >= 0)
        {
            if (frame == 2)
                chooserSel = std::clamp(autoPick, chooserSpec.first, n - 1);
            if (frame >= 4)
                chooserDone = true;
        }
        bootFrame(); // pumps events; draws buildBootChooserUI, which also handles the clicks
        ++frame;
        // FIFO presentation paces this already; the sleep keeps an IMMEDIATE/MAILBOX swapchain from spinning.
        std::this_thread::sleep_for(std::chrono::milliseconds(8));
    }
    chooserActive = false;
    Log::line("boot chooser: picked " + chooserSpec.options[(size_t)chooserSel].label +
              (chooserAsk ? " (ask again)" : " (do not ask again)"));
    sim->setBootChoice(chooserSel, chooserAsk);
    return true;
}

// The chooser's look follows the loading screen's (black, the title centred) with a row of option
// cards — the small ones (Potato) on a line of their own below — the "ask on every startup" box and a
// Start button. Clicks are read here from this frame's hover flags (Clay_Hovered inside each body).
void App::buildBootChooserUI(float s, int wh)
{
    const bool lmb = ui.input().lmbDown;
    const bool click = chooserLmbPrev && !lmb; // on release
    chooserLmbPrev = lmb;
    const auto fsz = [&](float px)
    { return (uint16_t)std::max(16.0f, px * s); };
    Clay_String titleStr{false, (int32_t)std::strlen(sim->name()), sim->name()};
    const auto str = [](const std::string &t)
    { return Clay_String{false, (int32_t)t.size(), t.c_str()}; };
    // The HUD's palette (UIPalette.h: the settings windows, the hints) — the red accent, near-black
    // panels with the faint white border. The first cut had its own soft blue theme.
    const Clay_Color accent = Pal::btnAccent, accentHv = Pal::btnAccentHv;
    const Clay_Color cardBg = Pal::panelSolid, cardHov = Pal::btnIdle;
    const Clay_Color textMain = Pal::textPrimary, textDim = Pal::textDim;
    const Clay_Color amber = Pal::btnHighlight; // the HUD's amber (warnings, HLT)
    const int n = (int)chooserSpec.options.size();

    CLAY(CLAY_ID("BootRoot"), {.layout = {
                                   .sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0)},
                                   .padding = {0, 0, (uint16_t)(wh * 0.16f), 0},
                                   .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_TOP},
                                   .layoutDirection = CLAY_TOP_TO_BOTTOM},
                               .backgroundColor = {0, 0, 0, 255}})
    {
        CLAY_TEXT(titleStr, CLAY_TEXT_CONFIG({.textColor = {255, 255, 255, 255}, .fontSize = (uint16_t)(34 * s)}));
        CLAY(CLAY_ID("ChooserGap0"), {.layout = {.sizing = {CLAY_SIZING_FIXED(1), CLAY_SIZING_FIXED(14 * s)}}}) {}
        CLAY_TEXT(str(chooserSpec.title), CLAY_TEXT_CONFIG({.textColor = textMain, .fontSize = fsz(22)}));
        CLAY(CLAY_ID("ChooserGap1"), {.layout = {.sizing = {CLAY_SIZING_FIXED(1), CLAY_SIZING_FIXED(6 * s)}}}) {}
        if (!chooserSpec.subtitle.empty())
            CLAY_TEXT(str(chooserSpec.subtitle), CLAY_TEXT_CONFIG({.textColor = textDim, .fontSize = fsz(16)}));
        CLAY_TEXT(Clay_String({false, (int32_t)std::strlen(chooserGpuLine), chooserGpuLine}),
                  CLAY_TEXT_CONFIG({.textColor = textDim, .fontSize = fsz(16)}));
        if (!chooserSpec.note.empty())
        {
            CLAY(CLAY_ID("ChooserGapN"), {.layout = {.sizing = {CLAY_SIZING_FIXED(1), CLAY_SIZING_FIXED(10 * s)}}}) {}
            CLAY(CLAY_ID("ChooserNote"), {.layout = {.sizing = {CLAY_SIZING_FIT(0), CLAY_SIZING_FIT(0)},
                                                     .padding = {(uint16_t)(14 * s), (uint16_t)(14 * s), (uint16_t)(8 * s), (uint16_t)(8 * s)}},
                                          .backgroundColor = Pal::rowHighlight,
                                          .cornerRadius = CLAY_CORNER_RADIUS(Style::windowCornerRadius),
                                          .border = {.color = amber, .width = {1, 1, 1, 1, 0}}})
            {
                CLAY_TEXT(str(chooserSpec.note), CLAY_TEXT_CONFIG({.textColor = Pal::reticule, .fontSize = fsz(16)}));
            }
        }
        CLAY(CLAY_ID("ChooserGap2"), {.layout = {.sizing = {CLAY_SIZING_FIXED(1), CLAY_SIZING_FIXED(22 * s)}}}) {}

        // One card; `small` cards are a single line.
        auto card = [&](int i)
        {
            const auto &o = chooserSpec.options[(size_t)i];
            const bool sel = i == chooserSel, hov = chooserHovOpt[(size_t)i];
            const float w = o.small ? 656.0f * s : 320.0f * s;
            const uint16_t bw = (uint16_t)(sel ? 3 : 1);
            CLAY(CLAY_IDI("ChooserOpt", i), {.layout = {.sizing = {CLAY_SIZING_FIXED(w), CLAY_SIZING_FIT(o.small ? 0.0f : 150.0f * s)},
                                                        .padding = {(uint16_t)(18 * s), (uint16_t)(18 * s), (uint16_t)((o.small ? 10 : 16) * s), (uint16_t)((o.small ? 10 : 16) * s)},
                                                        .childGap = (uint16_t)((o.small ? 14 : 8) * s),
                                                        .childAlignment = {.y = o.small ? CLAY_ALIGN_Y_CENTER : CLAY_ALIGN_Y_TOP},
                                                        .layoutDirection = o.small ? CLAY_LEFT_TO_RIGHT : CLAY_TOP_TO_BOTTOM},
                                             .backgroundColor = hov ? cardHov : cardBg,
                                             .cornerRadius = CLAY_CORNER_RADIUS(Style::windowCornerRadius),
                                             .border = {.color = sel ? Pal::tutHot : Style::borderColor, .width = {bw, bw, bw, bw, 0}}}) // not CLAY_BORDER_ALL: that also rules between children
            {
                chooserHovOpt[(size_t)i] = Clay_Hovered();
                if (chooserHovOpt[(size_t)i] && click)
                    chooserSel = i;
                CLAY_TEXT(str(o.label), CLAY_TEXT_CONFIG({.textColor = sel ? Pal::volValue : textMain,
                                                          .fontSize = fsz(o.small ? 17.0f : 22.0f)}));
                if (i == chooserSpec.recommendedIdx)
                    CLAY_TEXT(txc(Txt::NoteRecommendedForThisComputer), CLAY_TEXT_CONFIG({.textColor = Pal::speedFwd, .fontSize = fsz(16)}));
                CLAY_TEXT(str(o.detail), CLAY_TEXT_CONFIG({.textColor = textDim, .fontSize = fsz(16)}));
            }
        };
        CLAY(CLAY_ID("ChooserRow"), {.layout = {.sizing = {CLAY_SIZING_FIT(0), CLAY_SIZING_FIT(0)},
                                                .childGap = (uint16_t)(16 * s),
                                                .layoutDirection = CLAY_LEFT_TO_RIGHT}})
        {
            for (int i = 0; i < n; ++i)
                if (!chooserSpec.options[(size_t)i].small)
                    card(i);
        }
        for (int i = 0; i < n; ++i)
        {
            if (!chooserSpec.options[(size_t)i].small)
                continue;
            CLAY(CLAY_IDI("ChooserGapS", i), {.layout = {.sizing = {CLAY_SIZING_FIXED(1), CLAY_SIZING_FIXED(12 * s)}}}) {}
            card(i);
        }

        CLAY(CLAY_ID("ChooserGap3"), {.layout = {.sizing = {CLAY_SIZING_FIXED(1), CLAY_SIZING_FIXED(22 * s)}}}) {}
        CLAY(CLAY_ID("ChooserFooter"), {.layout = {.sizing = {CLAY_SIZING_FIT(0), CLAY_SIZING_FIT(0)},
                                                   .childGap = (uint16_t)(24 * s),
                                                   .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                                   .layoutDirection = CLAY_LEFT_TO_RIGHT}})
        {
            CLAY(CLAY_ID("ChooserAsk"), {.layout = {.sizing = {CLAY_SIZING_FIT(0), CLAY_SIZING_FIT(0)},
                                                    .padding = {(uint16_t)(6 * s), (uint16_t)(6 * s), (uint16_t)(4 * s), (uint16_t)(4 * s)},
                                                    .childGap = (uint16_t)(10 * s),
                                                    .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                                    .layoutDirection = CLAY_LEFT_TO_RIGHT},
                                         .backgroundColor = chooserHovAsk ? Pal::btnIdle : Clay_Color{0, 0, 0, 255},
                                         .cornerRadius = CLAY_CORNER_RADIUS(Style::windowCornerRadius)})
            {
                chooserHovAsk = Clay_Hovered();
                if (chooserHovAsk && click)
                    chooserAsk = !chooserAsk;
                CLAY(CLAY_ID("ChooserAskBox"), {.layout = {.sizing = {CLAY_SIZING_FIXED(18 * s), CLAY_SIZING_FIXED(18 * s)}},
                                                .backgroundColor = chooserAsk ? accent : Clay_Color{0, 0, 0, 255},
                                                .cornerRadius = CLAY_CORNER_RADIUS(Style::windowCornerRadius),
                                                .border = {.color = Pal::textDim, .width = CLAY_BORDER_ALL(2)}}) {}
                CLAY_TEXT(txc(Txt::NoteAskOnEveryStartup), CLAY_TEXT_CONFIG({.textColor = textMain, .fontSize = fsz(16)}));
            }
            CLAY(CLAY_ID("ChooserGo"), {.layout = {.sizing = {CLAY_SIZING_FIT(140.0f * s), CLAY_SIZING_FIT(0)},
                                                   .padding = {(uint16_t)(22 * s), (uint16_t)(22 * s), (uint16_t)(9 * s), (uint16_t)(9 * s)},
                                                   .childAlignment = {.x = CLAY_ALIGN_X_CENTER}},
                                        .backgroundColor = chooserHovGo ? accentHv : accent,
                                        .cornerRadius = CLAY_CORNER_RADIUS(4)})
            {
                chooserHovGo = Clay_Hovered();
                if (chooserHovGo && click)
                    chooserDone = true;
                CLAY_TEXT(txc(Txt::NoteStart), CLAY_TEXT_CONFIG({.textColor = Pal::btnLabel, .fontSize = fsz(18)}));
            }
        }
        CLAY(CLAY_ID("ChooserGap4"), {.layout = {.sizing = {CLAY_SIZING_FIXED(1), CLAY_SIZING_FIXED(14 * s)}}}) {}
        std::snprintf(chooserHint, sizeof(chooserHint),
                      "");
        CLAY_TEXT(Clay_String({false, (int32_t)std::strlen(chooserHint), chooserHint}),
                  CLAY_TEXT_CONFIG({.textColor = Pal::textHint, .fontSize = fsz(16)}));
    }
}

// The look: black, the title and version centred, and the loading steps under them — the newest
// at the top in full white, each older one pushed down a row and fainter until it is gone. The
// intro's typography (white, the UI font, the title at 34 px), so the handover into the intro
// reads as one piece. Sizes follow the window height rather than uiScale: that setting is loaded
// inside init(), after the first loading frame is already on screen.
void App::buildBootUI()
{
    if (phone::active())
    {
        buildBootPhoneUI();
        return;
    }
    int ww = 0, wh = 0;
    glfwGetWindowSize(window, &ww, &wh);
    // Down to 0.8 on a short window (720 px: the steps at 13 px). It was never below 1 while the font was
    // a baked bitmap (a faded "Milky Way" lost its "l" at 13.5 px); the SDF atlas keeps thin strokes.
    const float s = std::clamp((float)wh / 900.0f, 0.8f, 1.6f);

    // Clay keeps raw pointers until ui.record(), which runs in the same bootFrame() — so static
    // storage (and bootLines' own strings, untouched until the next frame) is enough.
    static char version[32];
    std::snprintf(version, sizeof(version), "v%s", APP_VERSION);
    Clay_String titleStr{false, (int32_t)std::strlen(sim->name()), sim->name()};
    Clay_String versionStr{false, (int32_t)std::strlen(version), version};

    // The fade is set in PERCEIVED brightness (1 -> 0.06 over six rows) and raised to 2.2: the UI
    // blends linearly into an sRGB swapchain, so a linear alpha step reads far brighter than it
    // says (alpha 22 of 255 still showed at ~40 % grey).
    constexpr int kShown = 6;
    static const float kPerceived[kShown] = {1.0f, 0.60f, 0.38f, 0.23f, 0.13f, 0.06f};

    if (chooserActive)
    {
        buildBootChooserUI(s, wh);
        return;
    }

    CLAY(CLAY_ID("BootRoot"), {.layout = {
                                   .sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0)},
                                   .padding = {0, 0, (uint16_t)(wh * 0.34f), 0},
                                   .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_TOP},
                                   .layoutDirection = CLAY_TOP_TO_BOTTOM},
                               .backgroundColor = {0, 0, 0, 255}})
    {
        CLAY_TEXT(titleStr, CLAY_TEXT_CONFIG({.textColor = {255, 255, 255, 255},
                                              .fontSize = (uint16_t)(34 * s)}));
        CLAY(CLAY_ID("BootGapVersion"), {.layout = {.sizing = {CLAY_SIZING_FIXED(1), CLAY_SIZING_FIXED(8 * s)}}}) {}
        CLAY_TEXT(versionStr, CLAY_TEXT_CONFIG({.textColor = {120, 126, 138, 255},
                                                .fontSize = (uint16_t)(14 * s)}));
        if (bootBar < 0.0f)
        {
            CLAY(CLAY_ID("BootGapList"), {.layout = {.sizing = {CLAY_SIZING_FIXED(1), CLAY_SIZING_FIXED(36 * s)}}}) {}
        }
        else // (in the same 36 px: the list does not move)
        {
            const float bw = 280.0f * s;
            CLAY(CLAY_ID("BootGapBar"), {.layout = {.sizing = {CLAY_SIZING_FIXED(1), CLAY_SIZING_FIXED(17 * s)}}}) {}
            CLAY(CLAY_ID("BootBar"), {.layout = {.sizing = {CLAY_SIZING_FIXED(bw), CLAY_SIZING_FIXED(3 * s)}},
                                      .backgroundColor = {38, 41, 48, 255}})
            {
                CLAY(CLAY_ID("BootBarDone"), {.layout = {.sizing = {CLAY_SIZING_FIXED(bw * std::clamp(bootBar, 0.0f, 1.0f)), CLAY_SIZING_GROW(0)}},
                                              .backgroundColor = {225, 229, 238, 255}}) {}
            }
            CLAY(CLAY_ID("BootGapList"), {.layout = {.sizing = {CLAY_SIZING_FIXED(1), CLAY_SIZING_FIXED(16 * s)}}}) {}
        }
        const int n = (int)bootLines.size();
        for (int k = 0; k < kShown && k < n; ++k)
        {
            const std::string &l = bootLines[(size_t)(n - 1 - k)];
            Clay_String str{false, (int32_t)l.size(), l.c_str()};
            CLAY(CLAY_IDI("BootLine", k), {.layout = {.sizing = {CLAY_SIZING_FIT(0), CLAY_SIZING_FIXED(24 * s)},
                                                      .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER}}})
            {
                CLAY_TEXT(str, CLAY_TEXT_CONFIG({.textColor = {225, 229, 238, 255.0f * std::pow(kPerceived[k], 2.2f)},
                                                 .fontSize = (uint16_t)(16 * s)}));
            }
        }
    }
}

// The same two screens for a phone (web/MOBILE.md "The interface"): layout units are CSS pixels, the modes are a column (two
// columns when it lies on its side) that scrolls under a finger, and Start stays at the thumb.
void App::buildBootPhoneUI()
{
    const UIInput &in = ui.input();
    const float W = in.screenW, H = in.screenH, inv = 1.0f / UIRenderer::layoutScale();
    const phone::Insets sa = phone::safeArea();
    const uint16_t L = (uint16_t)(sa.left * inv + 16.0f), R = (uint16_t)(sa.right * inv + 16.0f);
    const uint16_t T = (uint16_t)(sa.top * inv + 16.0f), B = (uint16_t)(sa.bottom * inv + 14.0f);
    const bool land = W > H;
    const auto str = [](const std::string &t) { return Clay_String{false, (int32_t)t.size(), t.c_str()}; };
    const auto cstr = [](const char *t) { return Clay_String{false, (int32_t)std::strlen(t), t}; };
    static char version[32];
    std::snprintf(version, sizeof(version), "v%s", APP_VERSION);

    if (!chooserActive)
    {
        static const float kPerceived[5] = {1.0f, 0.60f, 0.38f, 0.23f, 0.13f};
        CLAY(CLAY_ID("BootRoot"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0)},
                                              .padding = {L, R, (uint16_t)(H * (land ? 0.18f : 0.30f)), B},
                                              .childAlignment = {.x = CLAY_ALIGN_X_CENTER},
                                              .layoutDirection = CLAY_TOP_TO_BOTTOM},
                                   .backgroundColor = {0, 0, 0, 255}})
        {
            CLAY_TEXT(cstr(sim->name()), CLAY_TEXT_CONFIG({.textColor = {255, 255, 255, 255}, .fontSize = 30, .textAlignment = CLAY_TEXT_ALIGN_CENTER}));
            CLAY(CLAY_ID("BootGapVersion"), {.layout = {.sizing = {CLAY_SIZING_FIXED(1), CLAY_SIZING_FIXED(8)}}}) {}
            CLAY_TEXT(cstr(version), CLAY_TEXT_CONFIG({.textColor = {120, 126, 138, 255}, .fontSize = 14}));
            CLAY(CLAY_ID("BootGapBar"), {.layout = {.sizing = {CLAY_SIZING_FIXED(1), CLAY_SIZING_FIXED(18)}}}) {}
            const float bw = std::min(280.0f, W * 0.7f);
            CLAY(CLAY_ID("BootBar"), {.layout = {.sizing = {CLAY_SIZING_FIXED(bw), CLAY_SIZING_FIXED(3)}},
                                      .backgroundColor = bootBar < 0.0f ? Clay_Color{0, 0, 0, 0} : Clay_Color{38, 41, 48, 255}})
            {
                if (bootBar >= 0.0f)
                    CLAY(CLAY_ID("BootBarDone"), {.layout = {.sizing = {CLAY_SIZING_FIXED(bw * std::clamp(bootBar, 0.0f, 1.0f)), CLAY_SIZING_GROW(0)}},
                                                  .backgroundColor = {225, 229, 238, 255}}) {}
            }
            CLAY(CLAY_ID("BootGapList"), {.layout = {.sizing = {CLAY_SIZING_FIXED(1), CLAY_SIZING_FIXED(16)}}}) {}
            const int n = (int)bootLines.size();
            for (int k = 0; k < (land ? 4 : 5) && k < n; ++k)
                CLAY(CLAY_IDI("BootLine", k), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(24)},
                                                          .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER}}})
                {
                    CLAY_TEXT(str(bootLines[(size_t)(n - 1 - k)]),
                              CLAY_TEXT_CONFIG({.textColor = {225, 229, 238, 255.0f * std::pow(kPerceived[k], 2.2f)}, .fontSize = 15, .textAlignment = CLAY_TEXT_ALIGN_CENTER}));
                }
        }
        return;
    }

    const int n = (int)chooserSpec.options.size();
    const auto card = [&](int i, bool half)
    {
        const auto &o = chooserSpec.options[(size_t)i];
        const bool sel = i == chooserSel;
        const uint16_t bw = (uint16_t)(sel ? 2 : 1);
        const Clay_ElementId id = CLAY_IDI("ChooserOpt", i);
        CLAY(id, {.layout = {.sizing = {half ? CLAY_SIZING_PERCENT(0.5f) : CLAY_SIZING_GROW(0), half ? CLAY_SIZING_GROW(0) : CLAY_SIZING_FIT(48)},
                             .padding = {14, 14, 11, 11},
                             .childGap = 4,
                             .layoutDirection = CLAY_TOP_TO_BOTTOM},
                  .backgroundColor = Clay_PointerOver(id) ? Pal::btnHover : sel ? Pal::btnIdle : Pal::panelSolid,
                  .cornerRadius = CLAY_CORNER_RADIUS(12),
                  .border = {.color = sel ? Pal::listenKey : Style::borderColor, .width = {bw, bw, bw, bw, 0}}})
        {
            if (Clay_Hovered() && in.lmbPressed)
                chooserSel = i;
            ui.noteTarget(Clay_GetOpenElementId());
            CLAY_TEXT(str(o.label), CLAY_TEXT_CONFIG({.textColor = sel ? Pal::textBright : Pal::textPrimary, .fontSize = 18}));
            if (i == chooserSpec.recommendedIdx)
                CLAY_TEXT(txc(Txt::PhRecommended), CLAY_TEXT_CONFIG({.textColor = Pal::speedFwd, .fontSize = 14}));
            CLAY_TEXT(str(o.detail), CLAY_TEXT_CONFIG({.textColor = Pal::textDim, .fontSize = 14}));
        }
    };
    CLAY(CLAY_ID("BootRoot"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0)}, .layoutDirection = CLAY_TOP_TO_BOTTOM},
                               .backgroundColor = {0, 0, 0, 255}})
    {
        CLAY(CLAY_ID("BootPhoneList"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0)}, .padding = {L, R, T, 10}, .childGap = 8, .layoutDirection = CLAY_TOP_TO_BOTTOM},
                                        .clip = {.vertical = true, .childOffset = Clay_GetScrollOffset()}})
        {
            CLAY_TEXT(cstr(sim->name()), CLAY_TEXT_CONFIG({.textColor = {255, 255, 255, 255}, .fontSize = 24}));
            CLAY_TEXT(str(chooserSpec.title), CLAY_TEXT_CONFIG({.textColor = Pal::textPrimary, .fontSize = 17}));
            if (!chooserSpec.subtitle.empty())
                CLAY_TEXT(str(chooserSpec.subtitle), CLAY_TEXT_CONFIG({.textColor = Pal::textDim, .fontSize = 14}));
            CLAY_TEXT(cstr(chooserGpuLine), CLAY_TEXT_CONFIG({.textColor = Pal::textDim, .fontSize = 13}));
            if (!chooserSpec.note.empty())
                CLAY(CLAY_ID("ChooserNote"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)}, .padding = {12, 12, 8, 8}},
                                              .backgroundColor = Pal::rowHighlight,
                                              .cornerRadius = CLAY_CORNER_RADIUS(8),
                                              .border = {.color = Pal::btnHighlight, .width = {1, 1, 1, 1, 0}}})
                {
                    CLAY_TEXT(str(chooserSpec.note), CLAY_TEXT_CONFIG({.textColor = Pal::reticule, .fontSize = 14}));
                }
            if (land)
                for (int i = chooserSpec.first; i < n; i += 2)
                    CLAY(CLAY_IDI("ChooserPair", i), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)}, .childGap = 8, .layoutDirection = CLAY_LEFT_TO_RIGHT}})
                    {
                        card(i, true);
                        if (i + 1 < n)
                            card(i + 1, true);
                    }
            else
                for (int i = chooserSpec.first; i < n; ++i)
                    card(i, false);
        }
        CLAY(CLAY_ID("ChooserFooter"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)}, .padding = {L, R, 8, B}, .childGap = 10,
                                                   .childAlignment = {.y = CLAY_ALIGN_Y_CENTER}, .layoutDirection = CLAY_LEFT_TO_RIGHT},
                                        .backgroundColor = Pal::titleBar})
        {
            CLAY(CLAY_ID("ChooserAsk"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(48)}, .padding = {2, 2, 0, 0}, .childGap = 10,
                                                    .childAlignment = {.y = CLAY_ALIGN_Y_CENTER}, .layoutDirection = CLAY_LEFT_TO_RIGHT}})
            {
                if (Clay_Hovered() && in.lmbPressed)
                    chooserAsk = !chooserAsk;
                ui.noteTarget(Clay_GetOpenElementId());
                CLAY(CLAY_ID("ChooserAskBox"), {.layout = {.sizing = {CLAY_SIZING_FIXED(22), CLAY_SIZING_FIXED(22)}},
                                                .backgroundColor = chooserAsk ? Pal::btnAccent : Clay_Color{0, 0, 0, 255},
                                                .cornerRadius = CLAY_CORNER_RADIUS(5),
                                                .border = {.color = Pal::textDim, .width = CLAY_BORDER_ALL(2)}}) {}
                CLAY_TEXT(txc(Txt::PhAskEachTime), CLAY_TEXT_CONFIG({.textColor = Pal::textPrimary, .fontSize = 14}));
            }
            CLAY(CLAY_ID("ChooserGo"), {.layout = {.sizing = {CLAY_SIZING_FIT(130), CLAY_SIZING_FIXED(48)}, .padding = {22, 22, 0, 0},
                                                   .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER}},
                                        .backgroundColor = Clay_PointerOver(CLAY_ID("ChooserGo")) ? Pal::btnAccentHv : Pal::btnAccent,
                                        .cornerRadius = CLAY_CORNER_RADIUS(12)})
            {
                if (Clay_Hovered() && in.lmbPressed)
                    chooserDone = true;
                ui.noteTarget(Clay_GetOpenElementId());
                CLAY_TEXT(txc(Txt::NoteStart), CLAY_TEXT_CONFIG({.textColor = Pal::textBright, .fontSize = 17}));
            }
        }
    }
}

void App::drawFrame()
{
    const bool ft = frameTraceEnabled();
    static uint64_t ftFrame = 0;
    const bool ftPrint = ft && (ftFrame % 60 == 0);
    double ftT0 = ft ? glfwGetTime() : 0.0, ftPrev = ftT0;
    auto ftMark = [&](const char *name)
    {
        if (!ftPrint)
            return;
        double now = glfwGetTime();
        std::printf("  %-14s %7.1f ms\n", name, (now - ftPrev) * 1000.0);
        ftPrev = now;
    };
    int ftRecreated = 0;

    // Frame profile (src/FrameProfile.h): publish the previous frame; a hitch is logged with its sections.
    {
        fprof::Frame hf;
        if (fprof::beginFrame(glfwGetTime(), &hf) && fprof::st().logged++ < 400)
            Log::lineDeferred("hitch: " + fprof::describe(hf));
    }

    // Frames in flight (VulkanContext "Commands & sync"): wait for THIS slot's previous frame only; with two
    // slots the GPU keeps running the frame recorded last while this one is built.
    bool slotHadFrame = false;
    {
        FPROF_SCOPE("app.wait_fence");
        slotHadFrame = ctx.beginFrameSlot();
    }
    ftMark("waitFences");

    // Resolve the slot's GPU timestamp queries now that its fence proves the GPU is done with them.
    // Skipped until the slot has held a submitted frame (there'd be no query data to read).
    if (slotHadFrame)
    {
        FPROF_SCOPE("app.resolve_finalize");
        ctx.resolveTimestamps();
        // UC6: same reasoning — a screenshot copy recorded last frame is only safe to read back
        // once this fence wait proves the GPU has finished writing it.
        sim->finalizeScreenshot();
    }

    // HQ photo (review 13): switch to / from the offscreen photo target between frames.
    {
        const uint32_t ps = sim->photoScaleRequest();
        if (ps > 0 && !ctx.photoActive)
        {
            ctx.beginPhotoTarget(ctx.swapExtent.width * ps, ctx.swapExtent.height * ps);
            sim->onResize(ctx);
        }
        else if (ps == 0 && ctx.photoActive)
        {
            ctx.endPhotoTarget();
            sim->onResize(ctx);
        }
    }
    const bool photo = ctx.photoActive;

    uint32_t imgIdx = ctx.photoIndex;
    VkResult res = VK_SUCCESS;
    if (!photo)
    {
        FPROF_SCOPE("app.acquire");
        res = vkAcquireNextImageKHR(ctx.device, ctx.swapchain, UINT64_MAX,
                                    ctx.semImageAvailable, VK_NULL_HANDLE, &imgIdx);
    }
    ftMark("acquire");
    if (res == VK_ERROR_OUT_OF_DATE_KHR)
    {
        ctx.recreateSwapchain(window);
        sim->onResize(ctx);
        ui.onResize(ctx);
        if (ft)
        {
            ++ftFrame;
            std::printf("[frame-trace] acquire OUT_OF_DATE -> full swapchain recreate\n");
        }
        return;
    }
    if (res != VK_SUCCESS && res != VK_SUBOPTIMAL_KHR)
        throw std::runtime_error("vkAcquireNextImageKHR failed.");

    // Compute dt. Clamped only against genuine multi-second hitches (first-frame shader
    // compile, window resize, breakpoint) — NOT against a merely slow GPU. The old 0.05s
    // (20 fps) ceiling silently pinned the HUD fps badge and every perf snapshot at 20 on
    // hardware actually running slower, and ran the sim in slow-motion to match. 1.0s (1 fps)
    // still bounds a pathological stall while letting true frame times through even on very
    // slow setups (MoltenVK translation on old GPUs can genuinely land here).
    double now = glfwGetTime();
    float dt = std::min((float)(now - lastTime), 1.0f);
    lastTime = now;
    dt = sim->frameDt(dt); // harness: fixed step (docs/HARNESS.md)

    // Phone mode: this frame's fingers, each the UI's or the view's by where it came down; and what its keyboard typed.
    if (phone::active())
    {
        phone::beginFrame(window, dt, harness::active(), [this](float x, float y) { return ui.uiAt(x, y); });
        for (const phone::TypedKey &k : phone::takeTyped())
        {
            if (k.codepoint)
                sim->onChar(window, k.codepoint);
            else
                sim->onKey(window, k.key, GLFW_PRESS), sim->onKey(window, k.key, GLFW_RELEASE);
        }
    }

    // Get current mouse state
    double mx, my;
    glfwGetCursorPos(window, &mx, &my);
    bool lmb = glfwGetMouseButton(window, GLFW_MOUSE_BUTTON_LEFT) == GLFW_PRESS;
    bool rmb = glfwGetMouseButton(window, GLFW_MOUSE_BUTTON_RIGHT) == GLFW_PRESS;
    int ww, wh;
    glfwGetWindowSize(window, &ww, &wh);

    // While the camera has the cursor captured (GLFW_CURSOR_DISABLED, used for
    // RMB mouse-look), GLFW reports an unbounded "virtual" position that free-drifts
    // far outside the window as the user pans. Feeding that raw value to the UI made
    // Clay's hit-testing register phantom hovers/clicks (rollover blips, accidental
    // keybind rebinds) on whatever always-visible panel the drifted coordinate landed
    // on. Freeze the UI-facing cursor at its last known on-screen position instead.
    if (glfwGetInputMode(window, GLFW_CURSOR) == GLFW_CURSOR_DISABLED)
    {
        mx = uiMouseX;
        my = uiMouseY;
    }
    else
    {
        uiMouseX = mx;
        uiMouseY = my;
    }

    // Phone mode: the UI's units are CSS pixels (UIRenderer::layoutScale). (The scripted pointers below already are.)
    const float uiPx = UIRenderer::layoutScale();
    mx /= uiPx;
    my /= uiPx;

    // UC4: gamepad virtual cursor — when active, overrides the real mouse position/click state
    // for this frame's UI pass so every existing Clay_Hovered()/click handler works unmodified.
    float vx, vy;
    bool vClick;
    if (sim->virtualCursor(vx, vy, vClick))
    {
        mx = vx;
        my = vy;
        lmb = vClick;
    }
    // FPS camera mode: the UI gets no pointer (off the window), only the buttons.
    if (sim->uiPointerInert())
        mx = my = -1.0e5;
    sim->mouseButtonOverride(lmb, rmb);

    // Prepare Clay layout for this frame — simulation may call CLAY() in buildUI()
    {
        FPROF_SCOPE("app.ui_begin");
        const bool shiftDown = glfwGetKey(window, GLFW_KEY_LEFT_SHIFT) == GLFW_PRESS ||
                               glfwGetKey(window, GLFW_KEY_RIGHT_SHIFT) == GLFW_PRESS;
        const bool ctrlDown  = glfwGetKey(window, GLFW_KEY_LEFT_CONTROL) == GLFW_PRESS ||
                               glfwGetKey(window, GLFW_KEY_RIGHT_CONTROL) == GLFW_PRESS;
        ui.beginFrame((float)ww / uiPx, (float)wh / uiPx,
                      (float)mx, (float)my, lmb, rmb,
                      scrollX, scrollY, dt, shiftDown, ctrlDown);
    }
    scrollX = scrollY = 0.0f; // consumed

    // Advance music playlist (detects track end, starts next track).
    {
        FPROF_SCOPE("app.audio");
        audio.update(dt);
    }

    // Let the simulation declare its UI elements and read input state via ui.
    {
        FPROF_SCOPE("app.build_ui");
        sim->buildUI(dt, ui);
    }
    ftMark("buildUI");

    // Record GPU commands
    {
        FPROF_SCOPE("app.cmd_begin");
        vkResetFences(ctx.device, 1, &ctx.fenceFrame);
        vkResetCommandBuffer(ctx.commandBuffer, 0);
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        vkBeginCommandBuffer(ctx.commandBuffer, &bi);
        ctx.beginFrameGpu(ctx.commandBuffer);
    }

    // GPU timestamp profiling: slot 0 marks frame start. Slots 1-5 are written inside
    // sim->recordCompute() (compute-pass breakdown: scene depth, beam cloud block, orbit compute,
    // cloud march, flare compute); slot 6 is written inside sim->recordPrePass() or
    // sim->recordDraw() (end of the sky background pass, whichever path rendered it).
    // Slots 7-8 mark the end of the satellite+star draw and the UI overlay respectively.
    // See VulkanContext::kTimestampCount for the authoritative slot table.
    ctx.resetTimestamps(ctx.commandBuffer);
    ctx.writeTimestamp(ctx.commandBuffer, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0);

    // 1. Simulation compute work (before render pass)
    {
        FPROF_SCOPE("app.record_compute");
        sim->recordCompute(ctx.commandBuffer, ctx, dt);
    }
    ftMark("recordCompute");

    // 1b. Optional offscreen pre-pass (e.g. a low-res background blitted into the swapchain
    // image ahead of time) — must run before the main render pass begins. Default: no-op.
    {
        FPROF_SCOPE("app.prepass");
        sim->recordPrePass(ctx.commandBuffer, ctx, dt, imgIdx);
    }

    // 2. Begin render pass — App now owns this
    VkClearValue clearValues[2];
    clearValues[0] = sim->clearColor();
    clearValues[1].depthStencil = {1.0f, 0}; // far depth = 1.0
    VkRenderPassBeginInfo rbi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    rbi.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    rbi.renderPass = sim->activeRenderPass(ctx);
    rbi.framebuffer = ctx.framebuffers[imgIdx];
    rbi.renderArea = {{0, 0}, ctx.swapExtent};
    rbi.clearValueCount = 2;
    rbi.pClearValues = clearValues;
    vkCmdBeginRenderPass(ctx.commandBuffer, &rbi, VK_SUBPASS_CONTENTS_INLINE);

    // 3. Simulation draw calls (render pass is already open)
    {
        FPROF_SCOPE("app.record_draw");
        sim->recordDraw(ctx.commandBuffer, ctx, dt);
    }
    ctx.writeTimestamp(ctx.commandBuffer, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 7);

    // 3b. A copy of the frame before the UI (a clean video recording, the harness's settle probe): end the pass,
    // copy, and draw the UI in the load variant of the pass (the copy leaves the image in its TRANSFER_DST layout).
    // (Also for the HQ photo's frames: the turbulence warp runs there; the sim takes no clean copy of the photo target.)
    if (sim->wantsPreUiCopy())
    {
        vkCmdEndRenderPass(ctx.commandBuffer);
        {
            FPROF_SCOPE("app.preui_copy");
            sim->recordPreUiCopy(ctx.commandBuffer, ctx, ctx.swapImages[imgIdx]);
        }
        rbi.renderPass = ctx.renderPassLoad;
        vkCmdBeginRenderPass(ctx.commandBuffer, &rbi, VK_SUBPASS_CONTENTS_INLINE);
    }

    // 3c. Post-pre-UI overlays (e.g. Photo Mode viewfinder) sit under Clay UI and out of the exposure meter / warp.
    sim->recordPostPreUiDraw(ctx.commandBuffer, ctx);

    // 4. UI draws on top of the simulation — UC6 clean-shot mode skips this for a captured frame
    // (nobody shares a screenshot with a settings panel in it).
    if (!sim->wantsCleanScreenshot() && !photo)
    {
        FPROF_SCOPE("app.ui_record");
        ui.record(ctx.commandBuffer, ctx);
    }
    ctx.writeTimestamp(ctx.commandBuffer, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 8);

    vkCmdEndRenderPass(ctx.commandBuffer);

    // UC6: record the screenshot copy (a no-op unless one is actually pending) now that the
    // swapchain image holds the fully composited frame — must happen after the render pass ends
    // (the image is back in a layout a transfer op can act on) and before the command buffer is
    // ended, since this project has one command buffer / one frame in flight.
    {
        FPROF_SCOPE("app.screenshot_copy");
        sim->recordScreenshotCopy(ctx.commandBuffer, ctx, ctx.swapImages[imgIdx]);
    }
    {
        FPROF_SCOPE("app.cmd_end");
        vkEndCommandBuffer(ctx.commandBuffer);
    }
    ftMark("record rest");

    // Submit
    // Includes TRANSFER now (not just COLOR_ATTACHMENT_OUTPUT): a simulation's recordPrePass may
    // blit directly into the swapchain image before the main render pass opens (resolution
    // scaling) — that write must also wait for the presentation engine to be done with this
    // image, the same guarantee the render pass itself already got from this semaphore.
    VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
    // The frame's uploads (mirrored buffers, patches) go first, in a batch of their own: it must not wait for
    // the swapchain image, and the main batch's commands read what it copies.
    VkCommandBuffer uploadCmd = VK_NULL_HANDLE;
    {
        FPROF_SCOPE("app.uploads");
        uploadCmd = ctx.recordFrameUploads();
    }
    VkSubmitInfo sis[2]{{VK_STRUCTURE_TYPE_SUBMIT_INFO}, {VK_STRUCTURE_TYPE_SUBMIT_INFO}};
    uint32_t nSubmit = 0;
    if (uploadCmd)
    {
        sis[0].commandBufferCount = 1;
        sis[0].pCommandBuffers = &uploadCmd;
        nSubmit = 1;
    }
    VkSubmitInfo &si = sis[nSubmit++];
    si.waitSemaphoreCount = photo ? 0 : 1;
    si.pWaitSemaphores = &ctx.semImageAvailable;
    si.pWaitDstStageMask = &waitStage;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &ctx.commandBuffer;
    si.signalSemaphoreCount = photo ? 0 : 1;
    si.pSignalSemaphores = photo ? nullptr : &ctx.semRenderDone[imgIdx];
    {
        FPROF_SCOPE("app.submit");
        if (vkQueueSubmit(ctx.graphicsQueue, nSubmit, sis, ctx.fenceFrame) != VK_SUCCESS)
            throw std::runtime_error("vkQueueSubmit failed.");
    }
    submittedOnce = true;
    ctx.markSlotSubmitted();
    ftMark("queueSubmit");
    // A photo frame is not presented; a resize waits for the photo to end (resized stays set). A few times a
    // second the window gets a progress frame instead (photoProgressFrame).
    if (photo)
    {
        if (ft)
            ++ftFrame;
        if (now - photoPresentT >= 0.25)
        {
            photoPresentT = now;
            photoProgressFrame();
        }
        return;
    }

    // Present
    VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &ctx.semRenderDone[imgIdx];
    pi.swapchainCount = 1;
    pi.pSwapchains = &ctx.swapchain;
    pi.pImageIndices = &imgIdx;
    {
        FPROF_SCOPE("app.present");
        res = vkQueuePresentKHR(ctx.graphicsQueue, &pi);
    }
    ftMark("queuePresent");
    // NOTE: VK_SUBOPTIMAL_KHR is deliberately NOT a trigger here. MoltenVK returns it on almost
    // every present on Retina/scaled displays, and recreateSwapchain() rebuilds every graphics
    // pipeline (viewport is baked in) — on MoltenVK that re-converts SPIR-V→MSL and recompiles
    // sat_sky.frag et al. into fresh MTLRenderPipelineStates, ~hundreds of ms. Doing that every
    // frame pinned the whole app at a few fps. SUBOPTIMAL still presents correctly; only a real
    // size change (resized flag) or OUT_OF_DATE actually needs a rebuild. The acquire path above
    // already ignores SUBOPTIMAL for the same reason.
    if (res == VK_ERROR_OUT_OF_DATE_KHR || resized || sim->consumeSwapchainRebuildRequest())
    {
        FPROF_SCOPE("app.recreate_swapchain");
        resized = false;
        ctx.recreateSwapchain(window);
        sim->onResize(ctx);
        ui.onResize(ctx);
        ftRecreated = 1;
    }
    ftMark("post-present");

    if (ftPrint)
    {
        std::printf("[frame-trace] frame %llu  present_res=%d  recreated=%d  TOTAL %.1f ms\n\n",
                    (unsigned long long)ftFrame, (int)res, ftRecreated,
                    (glfwGetTime() - ftT0) * 1000.0);
        std::fflush(stdout);
    }
    if (ft)
        ++ftFrame;
}

void App::cbResize(GLFWwindow *w, int, int)
{
    reinterpret_cast<App *>(glfwGetWindowUserPointer(w))->resized = true;
}

void App::cbKey(GLFWwindow *w, int key, int, int action, int)
{
    auto *app = reinterpret_cast<App *>(glfwGetWindowUserPointer(w));
    // The loading screen pumps events while init() is still running; the sim's handlers wait for
    // it to finish (Esc still closes the window, and mainLoop() then exits straight away).
    if (!app->simInited)
    {
        if (key == GLFW_KEY_ESCAPE && action == GLFW_PRESS)
            glfwSetWindowShouldClose(w, GLFW_TRUE);
        // The startup graphics chooser: arrows / Tab move, 1-9 pick, Enter or Space start.
        if (app->chooserActive && !app->chooserDone && (action == GLFW_PRESS || action == GLFW_REPEAT))
        {
            const int n = (int)app->chooserSpec.options.size();
            if (key == GLFW_KEY_LEFT || key == GLFW_KEY_UP)
                app->chooserMove(-1);
            else if (key == GLFW_KEY_RIGHT || key == GLFW_KEY_DOWN || key == GLFW_KEY_TAB)
                app->chooserMove(+1);
            else if (const int first = app->chooserSpec.first; key >= GLFW_KEY_1 && key < GLFW_KEY_1 + n - first)
                app->chooserSel = first + key - GLFW_KEY_1;
            else if ((key == GLFW_KEY_ENTER || key == GLFW_KEY_KP_ENTER || key == GLFW_KEY_SPACE) && action == GLFW_PRESS)
                app->chooserDone = true;
        }
        return;
    }
#ifndef __EMSCRIPTEN__      // (in a browser Esc leaves full screen, and a page is closed by its tab)
    // Esc quits — unless a text field (the harness console) has the keyboard; it closes that instead.
    if (key == GLFW_KEY_ESCAPE && action == GLFW_PRESS && !app->sim->capturesKeyboard())
        glfwSetWindowShouldClose(w, GLFW_TRUE);
#endif
    app->sim->onKey(w, key, action);
}

void App::cbChar(GLFWwindow *w, unsigned int codepoint)
{
    auto *app = reinterpret_cast<App *>(glfwGetWindowUserPointer(w));
    if (app->simInited)
        app->sim->onChar(w, codepoint);
}

void App::cbCursorPos(GLFWwindow *w, double x, double y)
{
    auto *app = reinterpret_cast<App *>(glfwGetWindowUserPointer(w));
    if (app->simInited)
        app->sim->onCursorPos(w, x, y);
}

void App::cbScroll(GLFWwindow *w, double dx, double dy)
{
    auto *app = reinterpret_cast<App *>(glfwGetWindowUserPointer(w));
    app->scrollX += (float)dx;
    app->scrollY += (float)dy;
}
