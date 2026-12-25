// Where phone.h's fingers and attitude come from (docs: web/MOBILE.md "Touch and the gyroscope"). Three sources, one queue:
// the page's touch events (web/vkwgpu/touch.cpp), the mouse as one finger on the desktop, and the harness's `touch` command.
// App calls beginFrame() once a frame; SatelliteSimTouch.cpp turns the view's fingers into camera moves.
#pragma once
#include "Phone.h"
#include <functional>
#include <string>

struct GLFWwindow;

namespace phone
{
struct Event
{
    enum Kind { Down, Move, Up, Cancel } kind = Down;   // Cancel: the system took the finger (an edge swipe): no tap
    int id = 0;
    glm::vec2 pos{0};     // framebuffer pixels
    double t = 0;         // clock() when it happened
    bool ui = false;      // the finger's owner (Touch::ui), filled in by beginFrame
};
void push(Event e);       // the sources write here; beginFrame hands them out in order
// The next frame: takes the waiting events, decides who owns each new finger (overUi, framebuffer pixels) and updates
// touches(). A finger that went down and up again between two frames stays in touches() for one frame, its Up follows in the next.
void beginFrame(GLFWwindow *win, float dt, bool harness, const std::function<bool(float, float)> &overUi);
const std::vector<Event> &events();   // this frame's
double clock();                       // seconds, summed from the frames' dt (so a fixed-step harness run has its own time)

// The attitude sensor. Angles as a deviceorientation event has them (degrees, intrinsic Z-X'-Y''), screenDeg as
// screen.orientation.angle. toNorth: alpha counts from north (a compass is in it); otherwise from wherever it started.
void releaseGyro();                   // stop listening to the sensor (requestGyro starts it)
void feedAttitude(double alpha, double beta, double gamma, double screenDeg, bool toNorth);
void dropAttitude();                  // the sensor is off
bool attitudeToNorth();
bool gyroPending();                   // the phone is still asking the user whether we may read the sensor
glm::quat attitudeFrom(double alpha, double beta, double gamma, double screenDeg);
// The maths against directions worked out by hand: zenith, horizon north and east, on all four screen angles, and round trips.
// Returns "" when right, otherwise the first mistake; worstDeg gets the largest error.
std::string checkAttitude(double *worstDeg = nullptr);

void setKeyboard(bool wanted);        // a text field is being edited: the page brings up the phone's keyboard
void buzz(int ms);                    // a short vibration where there is one
// The phone's Back: true once per press. The app answers with backHandled(did it close something): if not, the page lets the
// next press within a few seconds leave.
bool backPressed();
void backHandled(bool handled);

struct TypedKey { unsigned codepoint = 0; int key = 0; };   // from the phone's keyboard: a character, or a GLFW key (Backspace, Enter)
std::vector<TypedKey> takeTyped();
}
