// Where a harness run's window goes (Harness.h, placeWindow; docs/HARNESS.md "The window").
//
// The person at this machine works on the primary monitor while runs go, so a run's window is on a secondary one, it
// is never on another monitor as well, it is behind every other window and it never takes the focus.
#include "Harness.h"

#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>
#endif

#include <algorithm>
#include <cstdio>

namespace harness
{
namespace
{
struct Rect
{
    int x = 0, y = 0, w = 0, h = 0;
};

long long overlap(const Rect &a, const Rect &b)
{
    const long long w = std::min(a.x + a.w, b.x + b.w) - std::max(a.x, b.x);
    const long long h = std::min(a.y + a.h, b.y + b.h) - std::max(a.y, b.y);
    return w > 0 && h > 0 ? w * h : 0;
}
} // namespace

void placeWindow(GLFWwindow *window, bool maximize)
{
#ifndef __EMSCRIPTEN__
    int count = 0;
    GLFWmonitor **mons = glfwGetMonitors(&count); // [0] is the primary
    if (!window || !mons || count <= 0)
        return;
    int pick = options().monitor;
    if (pick < 0 || pick >= count)
        pick = count > 1 ? 1 : 0;

    Rect area;
    glfwGetMonitorWorkarea(mons[pick], &area.x, &area.y, &area.w, &area.h);
    // The outer rectangle: a title bar on another monitor is in the way as much as the picture is.
    int left = 0, top = 0, right = 0, bottom = 0, cw = 0, ch = 0;
    glfwGetWindowFrameSize(window, &left, &top, &right, &bottom);
    glfwGetWindowSize(window, &cw, &ch);
    const int w = cw + left + right, h = ch + top + bottom;

    // A run's window can be larger than the monitor (a report replayed at the reporter's size). What does not fit then
    // hangs over an edge with no monitor behind it; a capture is of the swapchain, so it is whole all the same. Until
    // 2026-12-30 the window started at the monitor's left edge whatever its size, and 2560 px on a 1920 px monitor left of
    // the primary put 690 px of it on the primary.
    const int xs[] = {area.x + 40, area.x, area.x + area.w - w, area.x + (area.w - w) / 2};
    const int ys[] = {area.y + 40, area.y, area.y + area.h - h, area.y + (area.h - h) / 2};
    Rect best;
    long long bestOther = -1, bestOwn = 0;
    for (int y : ys)
        for (int x : xs)
        {
            const Rect r{x, y, w, h};
            long long other = 0;
            for (int i = 0; i < count; i++)
            {
                const GLFWvidmode *mode = i == pick ? nullptr : glfwGetVideoMode(mons[i]);
                if (!mode)
                    continue;
                Rect m{0, 0, mode->width, mode->height};
                glfwGetMonitorPos(mons[i], &m.x, &m.y);
                other += overlap(r, m);
            }
            const long long own = overlap(r, area);
            if (bestOther < 0 || other < bestOther || (other == bestOther && own > bestOwn))
            {
                best = r;
                bestOther = other;
                bestOwn = own;
            }
        }
    glfwSetWindowPos(window, best.x + left, best.y + top); // (GLFW places the client area)
    if (maximize)
        glfwMaximizeWindow(window); // (on the monitor it was moved to)

#if defined(_WIN32)
    // Loading blocks the message loop for up to a minute. Windows then swaps the window for a "Not Responding" copy of its
    // own making, with a z-order this code does not control: none of that in a run.
    DisableProcessWindowsGhosting();
    SetWindowPos(glfwGetWin32Window(window), HWND_BOTTOM, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
#else
    glfwShowWindow(window); // (GLFW_FOCUS_ON_SHOW is off)
#endif
    std::printf("[harness] window %dx%d on monitor %d of %d (%s) at %d,%d%s\n", cw, ch, pick, count,
                pick == 0 ? "primary" : "secondary", best.x + left, best.y + top,
                bestOther > 0 ? ", PARTLY ON ANOTHER MONITOR" : "");
#else
    (void)window;
    (void)maximize;
#endif
}
} // namespace harness
