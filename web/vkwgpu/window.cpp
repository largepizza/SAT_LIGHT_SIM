// The app's window is the page. GLFW calls whose meaning differs in a browser are wrapped at link time (web/CMakeLists.txt):
// the canvas fills the browser's window at the screen's own pixels, one "screen coordinate" is one pixel as on Windows
// (the app compares cursor and framebuffer coordinates), and full screen is the browser's.
#include <GLFW/glfw3.h>
#include <GLFW/emscripten_glfw3.h>
#include <emscripten/em_js.h>

EM_JS(void, vkw_exit_fullscreen, (), { if (document.fullscreenElement) document.exitFullscreen(); });

static GLFWcursorposfun g_cursor = nullptr;
static double pixels(GLFWwindow *w) { float x = 1.f; glfwGetWindowContentScale(w, &x, nullptr); return x > 0.f ? x : 1.0; }

extern "C" {
GLFWwindow *__real_glfwCreateWindow(int, int, const char *, GLFWmonitor *, GLFWwindow *);
void __real_glfwGetCursorPos(GLFWwindow *, double *, double *);
void __real_glfwSetCursorPos(GLFWwindow *, double, double);
GLFWcursorposfun __real_glfwSetCursorPosCallback(GLFWwindow *, GLFWcursorposfun);

GLFWwindow *__wrap_glfwCreateWindow(int w, int h, const char *title, GLFWmonitor *m, GLFWwindow *share)
{
    GLFWwindow *win = __real_glfwCreateWindow(w, h, title, m, share);
    // (the harness's window has a fixed size: every capture of a script is then as large as the script says)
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
