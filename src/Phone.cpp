#include "PhoneInput.h"

#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <deque>

#ifdef __EMSCRIPTEN__
// web/vkwgpu/touch.cpp
extern "C"
{
    int webPhoneActive();
    float webPhoneDensity();
    void webPhoneInsets(float *ltrb);     // framebuffer pixels
    void webPhonePoll();                  // the page's waiting events, through phone::push and phone::feedAttitude
    int webPhoneGyro(int on);             // 0: this browser has none
    int webPhoneGyroPending();
    void webPhoneKeyboard(int on);
    void webPhoneBuzz(int ms);
    int webPhoneBack();
    void webPhoneBackHandled(int handled);
    int webPhoneTyped();                  // > 0: a character; < 0: minus a GLFW key; 0: nothing more
}
#endif

namespace phone
{
static float envDensity()
{
    static const float d = [] { const char *e = std::getenv("SATLIGHTSIM_PHONE"); return e ? (float)std::atof(e) : 0.f; }();
    return d;
}
#ifdef __EMSCRIPTEN__
bool active() { return envDensity() > 0.f || webPhoneActive(); }
float density() { return envDensity() > 0.f ? envDensity() : webPhoneActive() ? std::max(webPhoneDensity(), 0.25f) : 1.f; }
Insets safeArea()
{
    Insets i;
    if (webPhoneActive()) webPhoneInsets(&i.left);
    return i;
}
#else
bool active() { return envDensity() > 0.f; }
float density() { return envDensity() > 0.f ? envDensity() : 1.f; }
Insets safeArea() { return {}; }
#endif

static std::deque<Event> g_queue;
static std::vector<Event> g_events;
static std::vector<Touch> g_touches;
static double g_clock = 0;
const std::vector<Touch> &touches() { return g_touches; }
const std::vector<Event> &events() { return g_events; }
double clock() { return g_clock; }
Controls &controls() { static Controls c; return c; }
void push(Event e) { g_queue.push_back(e); }

// The desktop's mouse as one finger (id 1000: a harness finger beside it is another).
static void mouseFinger(GLFWwindow *w)
{
    static bool was = false;
    static glm::vec2 last{0};
    double x = 0, y = 0;
    int ww = 0, wh = 0, fw = 0, fh = 0;
    glfwGetCursorPos(w, &x, &y);
    glfwGetWindowSize(w, &ww, &wh);
    glfwGetFramebufferSize(w, &fw, &fh);
    const glm::vec2 p = ww > 0 && wh > 0 ? glm::vec2((float)(x * fw / ww), (float)(y * fh / wh)) : glm::vec2((float)x, (float)y);
    const bool down = glfwGetMouseButton(w, GLFW_MOUSE_BUTTON_LEFT) == GLFW_PRESS;
    if (down && !was) push({Event::Down, 1000, p, g_clock});
    else if (down && p != last) push({Event::Move, 1000, p, g_clock});
    else if (!down && was) push({Event::Up, 1000, p, g_clock});
    was = down;
    last = p;
}

void beginFrame(GLFWwindow *win, float dt, bool harness, const std::function<bool(float, float)> &overUi)
{
    g_events.clear();
    if (!active()) return;
    g_clock += dt;
#ifdef __EMSCRIPTEN__
    webPhonePoll();
#else
    // (a harness run never takes the real cursor: it rests on the monitor the window opens on)
    if (win && !harness) mouseFinger(win);
#endif
    (void)win;
    (void)harness;
    std::vector<int> born;
    while (!g_queue.empty())
    {
        Event e = g_queue.front();
        const auto it = std::find_if(g_touches.begin(), g_touches.end(), [&](const Touch &t) { return t.id == e.id; });
        if (e.kind == Event::Down)
        {
            if (it != g_touches.end()) break;           // its last Up is still to be seen: next frame
            Touch t;
            t.id = e.id;
            t.pos = t.start = e.pos;
            t.t0 = glfwGetTime() - std::max(0.0, g_clock - e.t);
            t.ui = e.ui = overUi && overUi(e.pos.x, e.pos.y);
            g_touches.push_back(t);
            born.push_back(e.id);
        }
        else if (it == g_touches.end()) { g_queue.pop_front(); continue; }
        else
        {
            const bool lift = e.kind != Event::Move;
            if (lift && std::find(born.begin(), born.end(), e.id) != born.end()) break;
            e.ui = it->ui;
            it->pos = e.pos;
            if (lift) g_touches.erase(it);
        }
        g_events.push_back(e);
        g_queue.pop_front();
    }
}

// ── The attitude ─────────────────────────────────────────────────────────────
static glm::quat g_att{1, 0, 0, 0};
static bool g_attValid = false, g_attNorth = false;

// The event's angles are the rotation Rz(alpha) Rx(beta) Ry(gamma) from the device (x right, y to the top, z out of the screen,
// as the phone stands at screen angle 0) to the ground (x east, y north, z up). The picture is turned against the phone by
// screenDeg, so the axes the app draws in are the device's turned about z by minus that: at 90 (the top to the left) the
// screen's right is the device's -y and its up the device's +x.
glm::quat attitudeFrom(double alpha, double beta, double gamma, double screenDeg)
{
    const auto about = [](double deg, const glm::dvec3 &k) { const double h = deg * 0.008726646259971648; const double s = std::sin(h); return glm::dquat(std::cos(h), k.x * s, k.y * s, k.z * s); };
    const glm::dvec3 X(1, 0, 0), Y(0, 1, 0), Z(0, 0, 1);
    const glm::dquat q = about(alpha, Z) * about(beta, X) * about(gamma, Y) * about(-screenDeg, Z);
    return glm::quat((float)q.w, (float)q.x, (float)q.y, (float)q.z);
}
void feedAttitude(double alpha, double beta, double gamma, double screenDeg, bool toNorth)
{
    if (!std::isfinite(alpha) || !std::isfinite(beta) || !std::isfinite(gamma) || !std::isfinite(screenDeg)) return;
    g_att = attitudeFrom(alpha, beta, gamma, screenDeg);
    g_attNorth = toNorth;
    g_attValid = true;
}
void dropAttitude() { g_attValid = false; }
bool attitudeToNorth() { return g_attValid && g_attNorth; }
bool attitude(glm::quat &q)
{
    if (g_attValid) q = g_att;
    return g_attValid;
}

std::string checkAttitude(double *worstDeg)
{
    struct Case { const char *what; double a, b, g, screen; glm::vec3 look, up; };
    const glm::vec3 E(1, 0, 0), N(0, 1, 0), U(0, 0, 1);
    // By hand, from how the phone is held. alpha turns it anticlockwise seen from above, so east is alpha -90 = 270.
    static const Case cases[] = {
        {"flat on the table, top to the north", 0, 0, 0, 0, -U, N},
        {"upright, north", 0, 90, 0, 0, N, U},
        {"upright, east", 270, 90, 0, 0, E, U},
        {"upright, west", 90, 90, 0, 0, -E, U},
        {"overhead, the top to the south", 0, 180, 0, 0, U, -N},
        {"upright, tipped back 30 to the sky, north", 0, 120, 0, 0, glm::vec3(0, 0.8660254f, 0.5f), glm::vec3(0, -0.5f, 0.8660254f)},
        // turned a quarter: the top points left (screen angle 90), the device's x is up, its y west when it looks north
        {"on its side, top left, north", 90, 0, -90, 90, N, U},
        {"on its side, top left, east", 0, 0, -90, 90, E, U},
        {"on its side, top right, north", 270, 0, 90, 270, N, U},
        {"on its side, top right, east", 180, 0, 90, 270, E, U},
        {"upside down, north", 180, -90, 0, 180, N, U},
        {"upside down, east", 90, -90, 0, 180, E, U},
        {"flat, top to the west, screen turned 90", 90, 0, 0, 90, -U, N},
    };
    double worst = 0;
    std::string bad;
    const auto off = [](const glm::vec3 &a, const glm::vec3 &b) { return (double)glm::degrees(std::atan2(glm::length(glm::cross(a, b)), glm::dot(a, b))); };
    const auto test = [&](const char *what, double a, double b, double g, double s, const glm::vec3 &look, const glm::vec3 &up) {
        const glm::quat q = attitudeFrom(a, b, g, s);
        const glm::vec3 l = q * glm::vec3(0, 0, -1), u = q * glm::vec3(0, 1, 0);
        const double e = std::max(off(l, look), off(u, up));
        worst = std::max(worst, e);
        if (e > 0.01 && bad.empty())
        {
            char m[256];
            std::snprintf(m, sizeof(m), "%s (alpha %.1f beta %.1f gamma %.1f screen %.0f): looks %.3f %.3f %.3f with %.3f %.3f %.3f up, %.2f deg off",
                          what, a, b, g, s, l.x, l.y, l.z, u.x, u.y, u.z, e);
            bad = m;
        }
    };
    for (const Case &c : cases) test(c.what, c.a, c.b, c.g, c.screen, c.look, c.up);
    // Every screen angle, looking to the zenith, the horizon and between, all round: the phone's axes from the wanted look and
    // up, the event's angles from those axes by the standard's own matrix, and back.
    for (int s = 0; s < 360; s += 90)
        for (int az = 0; az < 360; az += 30)
            for (int el = -90; el <= 90; el += 15)
            {
                const double A = glm::radians((double)az), H = glm::radians((double)el);
                const glm::dvec3 h(std::sin(A), std::cos(A), 0), look = std::cos(H) * h + std::sin(H) * glm::dvec3(0, 0, 1), up = -std::sin(H) * h + std::cos(H) * glm::dvec3(0, 0, 1);
                const glm::dvec3 sx = glm::cross(look, up), sz = -look;       // the picture's right and out of the screen
                // the phone's own right and top, by which way it is turned: 90 = its top to the picture's left
                const glm::dvec3 x = s == 0 ? sx : s == 90 ? up : s == 180 ? -sx : -up, y = s == 0 ? up : s == 90 ? -sx : s == 180 ? -up : sx;
                // the standard's matrix: row z = (-cos b sin g, sin b, cos b cos g), column y = (-sin a cos b, cos a cos b, sin b)
                double b = std::asin(std::clamp(y.z, -1.0, 1.0)), a, g;
                if (std::abs(y.z) < 0.999999) { a = std::atan2(-y.x, y.y); g = std::atan2(-x.z, sz.z); }
                else { g = 0; a = std::atan2(x.y, x.x); }
                if (g > glm::half_pi<double>() || g <= -glm::half_pi<double>() - 1e-9)     // (gamma stays in -90..90; beta goes on past 90)
                { g += g > 0 ? -glm::pi<double>() : glm::pi<double>(); b = glm::pi<double>() - b; a += glm::pi<double>(); }
                char what[64];
                std::snprintf(what, sizeof(what), "azimuth %d elevation %d", az, el);
                test(what, glm::degrees(a), glm::degrees(b), glm::degrees(g), s, glm::vec3(look), glm::vec3(up));
            }
    if (worstDeg) *worstDeg = worst;
    return bad;
}

#ifdef __EMSCRIPTEN__
bool requestGyro() { return webPhoneGyro(1) != 0; }
void releaseGyro() { webPhoneGyro(0); dropAttitude(); }
bool gyroPending() { return webPhoneGyroPending() != 0; }
void setKeyboard(bool wanted) { static bool was = false; if (wanted != was) webPhoneKeyboard(wanted); was = wanted; }
void buzz(int ms) { webPhoneBuzz(ms); }
bool backPressed() { return webPhoneBack() != 0; }
void backHandled(bool h) { webPhoneBackHandled(h); }
std::vector<TypedKey> takeTyped()
{
    std::vector<TypedKey> v;
    while (int c = webPhoneTyped()) v.push_back(c > 0 ? TypedKey{(unsigned)c, 0} : TypedKey{0, -c});
    return v;
}
#else
bool requestGyro() { return g_attValid; }       // (only the harness's `touch attitude` feeds one here)
void releaseGyro() {}
bool gyroPending() { return false; }
void setKeyboard(bool) {}
void buzz(int) {}
bool backPressed() { return false; }
void backHandled(bool) {}
std::vector<TypedKey> takeTyped() { return {}; }
#endif
}
