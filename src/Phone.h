// The phone's side of the app (docs: web/MOBILE.md): what every part agrees on, whoever fills it in.
// The page fills it in the browser build; on the desktop SATLIGHTSIM_PHONE=<density> (for example 2.75) turns phone mode on
// with the mouse as one finger, so that the phone's layout, points and controls can be worked on in the ordinary build.
// Main thread only.
#pragma once
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <vector>

namespace phone
{
bool  active();        // touch is the way in, the screen is small: phone layout, phone controls, phone preset
float density();       // framebuffer pixels per CSS pixel (about 1/160 inch); 1 where phone mode is off
struct Insets { float left = 0, top = 0, right = 0, bottom = 0; };
Insets safeArea();     // framebuffer pixels taken by the notch, the round corners and the home bar

struct Touch
{
    int id = 0;
    glm::vec2 pos{0}, start{0};   // framebuffer pixels
    double t0 = 0;                // glfwGetTime() when it came down
    bool ui = false;              // it came down on a UI element: the UI has it (as the mouse), the view does not
};
const std::vector<Touch> &touches();

// What the on-screen controls ask for. The HUD writes it while it builds, the camera reads and applies it the same frame.
struct Controls
{
    glm::vec2 move{0};     // the stick: x right, y forward, length 0..1
    float climb = 0;       // -1 down .. 1 up
    bool  boost = false;
    bool  gyro = false;    // look around by turning the phone
};
Controls &controls();

// The phone's attitude: rotates device axes (x right, y up the screen, z out of it, for the way the screen is turned now)
// into east / north / up. False until the sensor has answered (permission refused, none there).
bool attitude(glm::quat &deviceToEnu);
bool requestGyro();        // call from a tap: iOS asks the user for permission then
}
