// The app's window is the page. GLFW calls whose meaning differs in a browser are wrapped at link time (web/CMakeLists.txt):
// the canvas fills the browser's window at the screen's own pixels, one "screen coordinate" is one pixel as on Windows
// (the app compares cursor and framebuffer coordinates), and full screen is the browser's.
#include <GLFW/glfw3.h>
#include <GLFW/emscripten_glfw3.h>
#include <emscripten/em_js.h>

EM_JS(void, vkw_exit_fullscreen, (), { if (document.fullscreenElement) document.exitFullscreen(); });

// The captured mouse (GLFW_CURSOR_DISABLED). A browser gives the mouse only to a page that was just clicked or typed in,
// and takes it back on Esc, so what the app asked for (want) and what it has may differ. While they do, the page keeps the
// mouse's movement from the app and says what to do; the next click (which is for this, not for the app) or key asks again.
EM_JS(void, vkw_lock_init, (), {
  const v = Module.vkwLock = { want: false, ask: false, had: false, lost: false, since: 0 }, c = Module.canvas;
  const has = () => document.pointerLockElement === c, off = () => v.want && !has();
  let eat = false, tries = 0;
  const stop = e => { e.stopImmediatePropagation(); e.preventDefault(); };
  addEventListener('mousedown', e => {
    if (!off() || e.target !== c || e.button !== 0) return;
    stop(e); c.focus(); eat = v.ask = true; tries = 0;
  }, true);
  addEventListener('mouseup', e => { if (eat && e.button === 0) eat = false, stop(e); }, true);
  addEventListener('mousemove', e => { if (off()) stop(e); }, true);
  addEventListener('keydown', e => { if (off() && !/^(Tab|Escape|F\d+)$/.test(e.code)) v.ask = true, tries = 0; }, true);
  document.addEventListener('pointerlockchange', () => {
    const now = has();
    if (!now && v.had && v.want) v.want = false, v.lost = true;
    v.had = now; tries = 0;
  });
  // (just after Esc the browser refuses for a second)
  document.addEventListener('pointerlockerror', () => { if (off() && tries++ < 6) setTimeout(() => { v.ask = v.want; }, 400); });
  const hint = document.getElementById('look');
  v.tick = () => {
    if (!off()) v.since = 0; else v.since ||= performance.now();
    if (hint) hint.hidden = !(v.since && performance.now() - v.since > 600);
  };
});
// 1: ask for the mouse now; 2: the app let go of it before the browser gave it.
EM_JS(int, vkw_lock_poll, (), {
  const v = Module.vkwLock, has = document.pointerLockElement === Module.canvas;
  v.tick();
  if (!v.want) return has ? 2 : 0;
  if (has || !v.ask) return 0;
  v.ask = false;
  return 1;
});
EM_JS(void, vkw_lock_want, (int on), { const v = Module.vkwLock; v.want = !!on; v.ask = false; if (on) v.lost = false; });
EM_JS(int, vkw_lock_active, (), { return navigator.userActivation && navigator.userActivation.isActive ? 1 : 0; });
EM_JS(int, vkw_lock_lost, (), { const v = Module.vkwLock, l = v.lost; v.lost = false; return l ? 1 : 0; });
EM_JS(void, vkw_lock_release, (), { document.exitPointerLock(); });

static GLFWcursorposfun g_cursor = nullptr;
static double pixels(GLFWwindow *w) { float x = 1.f; glfwGetWindowContentScale(w, &x, nullptr); return x > 0.f ? x : 1.0; }

extern "C" {
int webPhoneActive();                  // touch.cpp
GLFWwindow *__real_glfwCreateWindow(int, int, const char *, GLFWmonitor *, GLFWwindow *);
void __real_glfwGetCursorPos(GLFWwindow *, double *, double *);
void __real_glfwSetCursorPos(GLFWwindow *, double, double);
GLFWcursorposfun __real_glfwSetCursorPosCallback(GLFWwindow *, GLFWcursorposfun);
void __real_glfwSetInputMode(GLFWwindow *, int, int);
void __real_glfwPollEvents();
static GLFWwindow *g_window = nullptr;

GLFWwindow *__wrap_glfwCreateWindow(int w, int h, const char *title, GLFWmonitor *m, GLFWwindow *share)
{
    if (!g_window) vkw_lock_init();      // (first: its listeners go before GLFW's)
    // (the harness's window has a fixed size: every capture of a script is then as large as the script says. Not on a phone,
    // whose screen is the page's size and turns.)
    if (webPhoneActive()) glfwWindowHint(GLFW_RESIZABLE, GLFW_TRUE);
    GLFWwindow *win = __real_glfwCreateWindow(w, h, title, m, share);
    g_window = win;
    if (win && glfwGetWindowAttrib(win, GLFW_RESIZABLE)) emscripten_glfw_make_canvas_resizable(win, "window", nullptr);
    // Every key goes to the app and no further, except what a visitor expects of any page: reload and the developer tools
    // (F5 is the app's "Record Every Frame", which the browser has not got).
    static bool once = false;
    if (!once) emscripten::glfw3::AddBrowserKeyCallback([](GLFWwindow *, int key, int, int, int mods) {
        const bool ctrl = mods & (GLFW_MOD_CONTROL | GLFW_MOD_SUPER), shift = mods & GLFW_MOD_SHIFT;
        return key == GLFW_KEY_F5 || (ctrl && key == GLFW_KEY_R) || (ctrl && shift && (key == GLFW_KEY_I || key == GLFW_KEY_J));
    });
    once = true;
    return win;
}
void __wrap_glfwSetInputMode(GLFWwindow *w, int mode, int value)
{
    if (mode == GLFW_CURSOR)
    {
        vkw_lock_want(value == GLFW_CURSOR_DISABLED);
        if (value == GLFW_CURSOR_DISABLED && !vkw_lock_active()) return;    // (the next click or key asks: vkw_lock_poll)
    }
    __real_glfwSetInputMode(w, mode, value);
}
void __wrap_glfwPollEvents()
{
    __real_glfwPollEvents();
    if (!g_window) return;
    const int a = vkw_lock_poll();
    if (a == 1) __real_glfwSetInputMode(g_window, GLFW_CURSOR, GLFW_CURSOR_DISABLED);
    if (a == 2) vkw_lock_release();
}
// The browser took the captured mouse back (Esc): the app leaves its mouse look (SatelliteSim::fpsTick). Once.
int webMouseLost() { return vkw_lock_lost(); }
void __wrap_glfwGetWindowSize(GLFWwindow *w, int *x, int *y) { glfwGetFramebufferSize(w, x, y); }
void __wrap_glfwGetCursorPos(GLFWwindow *w, double *x, double *y)
{
    __real_glfwGetCursorPos(w, x, y);
    if (x) *x *= pixels(w);
    if (y) *y *= pixels(w);
}
void __wrap_glfwSetCursorPos(GLFWwindow *w, double x, double y) { __real_glfwSetCursorPos(w, x / pixels(w), y / pixels(w)); }
GLFWcursorposfun __wrap_glfwSetCursorPosCallback(GLFWwindow *w, GLFWcursorposfun f)
{
    GLFWcursorposfun old = g_cursor;
    g_cursor = f;
    __real_glfwSetCursorPosCallback(w, f ? [](GLFWwindow *q, double x, double y) { g_cursor(q, x * pixels(q), y * pixels(q)); }
                                         : (GLFWcursorposfun) nullptr);
    return old;
}
GLFWmonitor *__wrap_glfwGetWindowMonitor(GLFWwindow *w) { return emscripten_glfw_is_window_fullscreen(w) ? glfwGetPrimaryMonitor() : nullptr; }
void __wrap_glfwSetWindowMonitor(GLFWwindow *w, GLFWmonitor *m, int, int, int, int, int)
{
    if (m) emscripten_glfw_request_fullscreen(w, false, true);
    else vkw_exit_fullscreen();
}
}
