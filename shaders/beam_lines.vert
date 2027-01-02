#version 450
// The beams' faint lines into the half-size composite as quads (a phone, SatelliteSim::recordPhoneBeams). The same line as
// cloud_march.comp's beam loop, which walks a list of beams in every texel: here each covers only the texels it can reach.
// In one shader with the aurora that loop took 100 ms of an Adreno 730's frame, apart the two take a tenth.
#extension GL_GOOGLE_include_directive : require
#include "beam_lines.glsl"

layout(location = 0) flat out vec3  vSat;
layout(location = 1) flat out vec4  vDir;     // w: how far it reaches (m)
layout(location = 2) flat out vec3  vK;       // the brightness, and what clouds take of it: from which height, how much

void main() {
    gl_Position = vec4(2.0, 2.0, 0.0, 1.0);
    vSat = vec3(0.0); vDir = vec4(0.0); vK = vec3(0.0);
    uint i = uint(gl_InstanceIndex);
    if (i >= min(beamCount, BEAM_MAX_ACTIVE)) return;
    ReflectBeam b = beams[i];
    float x    = clamp((length(b.targetENU) - (pc.rangeM - kSkyBeamFadeM)) / kSkyBeamFadeM, 0.0, 1.0);
    float fade = (1.0 - x * x * (3.0 - 2.0 * x)) * (1.0 - smoothstep(0.0, kLineAimMaxRad, b.aimErrorRad)) * lineShare(b.debugPad) * pc.crowd;
    if (b.intensity <= 0.0 || fade <= 0.0) return;

    // The piece of it in the air that shows: under 20 km (50 with the shafts off), and 2 km for single precision.
    // It ends on its target's ground (the target stands 75 m over it: computeReflectorTargetElevationRadius), not at the sea's level
    // under it: from there a low beam went on for kilometres beyond a high site, and its foot stood inside the hills.
    vec3  eye = vec3(0.0, 0.0, R_EARTH + pc.obsEffH + 2.0);
    float rG  = max(length(eye + b.targetENU) - 75.0, R_EARTH);
    vec2  g   = raySphere(eye + b.satENU, b.reflectDirENU, rG);
    float len = g.x > 0.0 ? min(g.x, kLineMaxLenM) : kLineMaxLenM;
    vec2  top = raySphere(eye + b.satENU, b.reflectDirENU, R_EARTH + lineTopM() + 2000.0);
    float s0  = max(top.x, 0.0), s1 = min(len, top.y);
    if (top.y <= 0.0 || s0 >= s1) return;
    vSat = b.satENU;
    vDir = vec4(b.reflectDirENU, len);
    vK   = vec3(b.intensity * fade, b.blockAltM, b.blockOpacity);

    const vec2 kQuad[6] = vec2[6](vec2(-1, -1), vec2(1, -1), vec2(1, 1), vec2(-1, -1), vec2(1, 1), vec2(-1, 1));   // along, across
    vec2  q  = kQuad[gl_VertexIndex % 6];
    vec2  tn = vec2(pc.tanHalf * pc.aspect, pc.tanHalf);
    float s  = clamp(-dot(b.reflectDirENU, b.satENU), s0, s1);
    float near = length(b.satENU + b.reflectDirENU * s);     // the nearest it comes to the eye
    if (near < 12000.0 || dot(tn, tn) > 6.0) {      // its width fills a good part of the view: all of the image
        gl_Position = vec4(q, 0.0, 1.0);
        return;
    }
    // Its two ends in the camera's axes (z ahead), cut where they stand beside the eye: there nothing of it is in view.
    vec3 a = mat3(pc.view) * (b.satENU + b.reflectDirENU * s0), c = mat3(pc.view) * (b.satENU + b.reflectDirENU * s1);
    a.z = -a.z; c.z = -c.z;
    float zc = 0.1 * near;
    if (a.z < zc && c.z < zc) return;
    if (a.z < zc) a = mix(a, c, (zc - a.z) / (c.z - a.z));
    if (c.z < zc) c = mix(c, a, (zc - c.z) / (a.z - c.z));
    vec2  pa = a.xy / a.z, pc_ = c.xy / c.z, along = pc_ - pa;
    along = dot(along, along) > 1e-10 ? normalize(along) : vec2(1.0, 0.0);
    // Half its width there: where the loop stops (4 radii), as the picture's plane stretches it, and a texel and a half.
    vec3  p  = q.x < 0.0 ? a : c;
    float d  = length(p), w = 4.0 * max(kLineRadiusM / d, kLineMinAngRad) * (d / p.z) * (d / p.z) * 1.2 + 3.0 * pc.tanHalf / pc.height;
    vec2  at = p.xy / p.z + w * (along * q.x + vec2(-along.y, along.x) * q.y);
    gl_Position = vec4(at.x / tn.x, -at.y / tn.y, 0.0, 1.0);
}
