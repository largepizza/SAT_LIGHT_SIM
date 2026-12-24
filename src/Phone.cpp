#include "Phone.h"

#include <cstdlib>

namespace phone
{
static float envDensity()
{
    static const float d = [] { const char *e = std::getenv("SATLIGHTSIM_PHONE"); return e ? (float)std::atof(e) : 0.f; }();
    return d;
}
bool active() { return envDensity() > 0.f; }
float density() { return envDensity() > 0.f ? envDensity() : 1.f; }
Insets safeArea() { return {}; }
const std::vector<Touch> &touches() { static std::vector<Touch> t; return t; }
Controls &controls() { static Controls c; return c; }
bool attitude(glm::quat &) { return false; }
bool requestGyro() { return false; }
}
