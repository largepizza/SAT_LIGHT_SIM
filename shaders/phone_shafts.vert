#version 450
// The mirrors' beams as shafts of lit air into the half-size composite: a quad round each cylinder (SatelliteSim::recordPhoneShafts).
#extension GL_GOOGLE_include_directive : require
#include "phone_shafts.glsl"
#include "phone_beam_cloud.glsl"

layout(location = 0) flat out vec4 vG;
layout(location = 1) flat out vec4 vS;

void main() {
    gl_Position = vec4(2.0, 2.0, 0.0, 1.0);
    Shaft b = shafts[gl_InstanceIndex % SHAFT_MAX];
    vG = b.g;
    vS = vec4(b.s.xyz, b.s.w * phoneBeamCloud(b.g.xyz + vec3(0.0, 0.0, pc.eyeH), b.s.xyz));
    if (vS.w <= 0.0) return;

    const vec2 kQuad[6] = vec2[6](vec2(-1, -1), vec2(1, -1), vec2(1, 1), vec2(-1, -1), vec2(1, 1), vec2(-1, 1));   // along, across
    vec2  q  = kQuad[gl_VertexIndex % 6];
    vec2  tn = vec2(pc.tanHalf * pc.aspect, pc.tanHalf);
    float R  = 1.1 * b.g.w;
    if (b.g.w < 0.0) R = 1.62 * -b.g.w;             // (several beams together: out to its soft edge)
    float s1 = kShaftTopM / max(b.s.z, 0.08);
    float sN = clamp(-dot(b.g.xyz, b.s.xyz), 0.0, s1);
    float near = length(b.g.xyz + b.s.xyz * sN);
    if (near < 2.5 * R || dot(tn, tn) > 6.0) {      // in it or beside it: all of the image
        gl_Position = vec4(q, 0.0, 1.0);
        return;
    }
    // Its two ends in the camera's axes (z ahead), cut where they stand beside the eye.
    vec3 a = mat3(pc.view) * (b.g.xyz - b.s.xyz * R), c = mat3(pc.view) * (b.g.xyz + b.s.xyz * s1);
    a.z = -a.z; c.z = -c.z;
    float zc = 0.3 * near;
    if (a.z < -R && c.z < -R) return;
    if (a.z < zc || c.z < zc) {                     // (an end beside or behind the eye: all of the image is the safe quad)
        gl_Position = vec4(q, 0.0, 1.0);
        return;
    }
    vec2  pa = a.xy / a.z, pb = c.xy / c.z, along = pb - pa;
    along = dot(along, along) > 1e-10 ? normalize(along) : vec2(1.0, 0.0);
    vec3  p  = q.x < 0.0 ? a : c;
    float d  = length(p), w = R / d * (d / p.z) * (d / p.z) * 1.25 + 3.0 * pc.tanHalf / pc.height;
    vec2  at = p.xy / p.z + w * (along * q.x + vec2(-along.y, along.x) * q.y);
    gl_Position = vec4(at.x / tn.x, -at.y / tn.y, 0.0, 1.0);
}
