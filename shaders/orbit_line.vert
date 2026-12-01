#version 450

// Orbit lines (2026-11-30): one closed ring per orbital plane of a constellation whose "Orbits" toggle is on, plus
// the reference circles (the terminator, the equator). A ring is ONE instance of a line strip; its points are
// generated here from the plane's elements with the same node formula the satellites use (sat_orbit.comp: a
// sun-synchronous plane's node advances at kSSOPrecRate), so a line stays under its satellites at every date.
// Drawn in the main pass after the points; terrain and opaque cloud hide it per pixel (orbit_line.frag).

// Per instance (GpuOrbitRing, SatelliteSim.h).
layout(location = 0) in vec4 inRing;  // x = node (rad; a sun-synchronous ring: at the anchor), y = inclination (rad),
                                      // z = radius (m), w = 1 for a sun-synchronous ring (the node advances)
layout(location = 1) in vec4 inColor; // rgb (linear), a = opacity

layout(push_constant) uniform PC {
    mat4 camFromEci;  // rotation: ECI -> camera (the sky view x ECI->ENU)
    vec4 obsEci;      // xyz = the observer (ECI, m), w = the sun-synchronous node advance since the anchor (rad)
    vec4 proj;        // x = tan(fovY / 2), y = aspect, zw = the target's size (px)
    vec4 misc;        // x = segments per ring, y = opacity, z = fade start (m), w = fade end (m; 0 = no fade)
} pc;

layout(location = 0) out vec4 fragColor;
layout(location = 1) out vec3 fragCam; // camera-space position (m): its length is the pixel's true distance

void main() {
    const float kTwoPi = 6.28318530718;
    float u    = kTwoPi * float(gl_VertexIndex) / max(pc.misc.x, 3.0);
    float raan = inRing.x + inRing.w * pc.obsEci.w;
    float cr = cos(raan), sr = sin(raan), ci = cos(inRing.y), si = sin(inRing.y);
    vec3 P = vec3(cr, sr, 0.0);              // toward the ascending node
    vec3 Q = vec3(-ci * sr, ci * cr, si);    // 90 deg ahead of it, in the plane
    vec3 pos = inRing.z * (cos(u) * P + sin(u) * Q);
    vec3 cam = (pc.camFromEci * vec4(pos - pc.obsEci.xyz, 0.0)).xyz;

    // A real perspective divide (w = the depth along the view axis), so the clipper cuts a ring that passes behind
    // the camera. The depth test is the fragment shader's, against the scene's true distance.
    float w = -cam.z;
    gl_Position = vec4(cam.x / (pc.proj.x * pc.proj.y), -cam.y / pc.proj.x, 0.5 * w, w);
    fragColor = inColor;
    fragCam   = cam;
}
