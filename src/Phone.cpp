#include "Phone.h"

#include <cstdlib>

#ifdef __EMSCRIPTEN__
#include <emscripten/em_js.h>
#include <emscripten/emscripten.h>
// The page decides before the program starts (web/page/diag.js: a coarse pointer and no fine one, or ?phone=0/1).
EM_JS(int, phone_js_active, (), { return Module.phone ? 1 : 0; });
EM_JS(double, phone_js_density, (), {
    const c = Module.canvas;
    return c && c.clientWidth > 0 ? c.width / c.clientWidth : (globalThis.devicePixelRatio || 1);
});
#endif

namespace phone
{
static float envDensity()
{
    static const float d = [] { const char *e = std::getenv("SATLIGHTSIM_PHONE"); return e ? (float)std::atof(e) : 0.f; }();
    return d;
}
#ifdef __EMSCRIPTEN__
bool active()
{
    static const bool on = phone_js_active() != 0;
    return on;
}
float density()
{
    if (!active())
        return 1.f;
    static float d = 0.f; // (asked again four times a second: turning the phone and the render size change it)
    static double at = -1e9;
    const double now = emscripten_get_now();
    if (now - at > 250.0)
    {
        at = now;
        d = (float)phone_js_density();
    }
    return d > 0.f ? d : 1.f;
}
#else
bool active() { return envDensity() > 0.f; }
float density() { return envDensity() > 0.f ? envDensity() : 1.f; }
#endif
Insets safeArea() { return {}; }
const std::vector<Touch> &touches() { static std::vector<Touch> t; return t; }
Controls &controls() { static Controls c; return c; }
bool attitude(glm::quat &) { return false; }
bool requestGyro() { return false; }
}
