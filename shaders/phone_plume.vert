#version 450
// A phone's launch plumes, a piece a quad (SatelliteSimPhonePlumes.cpp): round the piece on the picture, or all of the picture.
#include "phone_plume.glsl"
layout(location = 0) out vec3 vDir;       // the ray, not normalised: straight across the picture
layout(location = 1) flat out int vPiece;

void main()
{
    int  c = gl_VertexIndex % 6;
    vec2 k = vec2(c == 1 || c == 2 || c == 4 ? 1.0 : 0.0, c == 2 || c == 4 || c == 5 ? 1.0 : 0.0); // along, across
    vec4 q0 = pieces[gl_InstanceIndex].q0;
    vec2 at;
    if (q0.w < 0.0) {
        at = (k * 2.0 - 1.0) * vec2(pc.right.w, pc.up.w);
    } else {
        vec2 a = q0.xy, b = vec2(q0.z, pieces[gl_InstanceIndex].q1.x), d = b - a;
        float l = length(d), wa = q0.w, wb = pieces[gl_InstanceIndex].q1.y;
        d = l > 1e-7 ? d / l : vec2(1.0, 0.0);
        // (one end inside the other's circle, a cone end-on: the larger circle's square)
        if (l < abs(wa - wb)) wa = wb = max(wa, wb);
        at = (k.x < 0.5 ? a - d * wa : b + d * wb) + vec2(-d.y, d.x) * ((k.y * 2.0 - 1.0) * (k.x < 0.5 ? wa : wb));
    }
    vDir = pc.fwd.xyz + pc.right.xyz * at.x + pc.up.xyz * at.y;
    vPiece = gl_InstanceIndex;
    gl_Position = vec4(at.x / pc.right.w, -at.y / pc.up.w, 0.5, 1.0);
}
