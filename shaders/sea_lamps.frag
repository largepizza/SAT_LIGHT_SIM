#version 450
// ── sea_lamps.frag — a city lamp's light on the water of this pixel (2027-01-01): docs/subsystems/terrain.md "Lights on water" ──
// The pixel's wave (sea_slopes.comp) mirrors the lamp as far as its lean, and the spread of those too small to see, allow: the path
// breaks where the drawn waves break it, and nothing is a picture of the lamp. Its brightness goes through the points' own display
// curve (point_style.glsl), by the light in the area of one point: on calm water the image is the lamp's.
#include "common.glsl"
#define POINT_STYLE_BINDING 11
#include "point_style.glsl"
#include "cloud_occlusion.glsl"
#include "sea_path.glsl"
layout(set = 0, binding = 5) uniform sampler2D cloudTargetA;
layout(set = 0, binding = 6) uniform sampler2D cloudTargetB;
layout(set = 1, binding = 17) uniform sampler2D seaSlopeTex;   // sea_slopes.comp
layout(set = 1, binding = 18) uniform sampler2D seaDistTex;
#include "sea_lights_pc.glsl"
layout(location = 0) flat in vec4 vP;
layout(location = 1) flat in vec4 vB;
layout(location = 0) out vec4 outColor;

void main()
{
    ivec2 at = ivec2(gl_FragCoord.xy);
    vec4  sv = texelFetch(seaSlopeTex, at, 0);
    if (sv.w <= 0.002) discard;
    vec2  size = vec2(textureSize(seaSlopeTex, 0)), uv = gl_FragCoord.xy / size, nd = uv * 2.0 - 1.0;
    float t = texelFetch(seaDistTex, at, 0).r, pix = pc.camZ.w;
    vec3  d = normalize(pc.camX.xyz * (nd.x * pc.camX.w) - pc.camY.xyz * (nd.y * pc.camY.w) - pc.camZ.xyz), p = d * t, q = vP.xyz - p;
    float r2 = dot(q, q), D2 = dot(vP.xyz, vP.xyz);
    if (r2 < 1.0 || t * t > D2) discard;
    // Both rays over the water's own level there.
    vec3  l = q / sqrt(r2);
    l = normalize(vec3(l.xy, l.z + dot(l.xy, p.xy) / R_EARTH));
    vec3  v = normalize(vec3(d.xy, d.z + dot(d.xy, p.xy) / R_EARTH)), hv = l - v;
    if (l.z <= 0.0 || hv.z <= 1e-4) discard;
    vec2  tt = -hv.xy / hv.z - sv.xy, hz = normalize(d.xy);            // the slope that mirrors it, from the pixel's own
    float c  = dot(l, normalize(hv)), sinV = max(-v.z, 0.01);
    // The slopes' spread: the waves too small to see, and the area of a point (sigma s0), along the view and across it.
    vec4  cc = unpackUnorm4x8(floatBitsToUint(vB.w));                  // w: ripples a calm lake is given (water_points.comp), sd / 0.1
    float sV = sv.z + 0.02 * cc.w * cc.w;
    float s0 = pointStyle.sigmaPx / pointStyle.px.x, e = 0.5 * s0 * pix;
    float va = 0.5 * sV + e * e * (1.0 + t * t / r2), vc = 0.5 * sV + e * e / (sinV * sinV);
    float a  = dot(tt, hz), b = tt.y * hz.x - tt.x * hz.y, z2 = a * a / va + b * b / vc;
    if (z2 > 40.0) discard;
    float dens = (exp(-0.69 * z2) + 0.16 * exp(-0.20 * z2)) / (7.066 * sqrt(va * vc));   // (this sea's: a peaked middle, long tails)
    float s5 = 1.0 - clamp(c, 0.0, 1.0), f = 0.02 + 0.98 * s5 * s5 * s5 * s5 * s5;
    // What the eye sees of the patch: its facets hide each other (Smith).
    float av = sinV / sqrt(max(1.2 * sV * (1.0 - sinV * sinV), 1e-8));
    float gv = av < 1.6 ? (3.535 * av + 2.181 * av * av) / (1.0 + 2.276 * av + 2.577 * av * av) : 1.0;
    float nz2 = 1.0 + dot(hv.xy, hv.xy) / (hv.z * hv.z);
    float w  = f * gv * dens * nz2 * nz2 / (4.0 * max(sinV, c * 0.25)) * (D2 / r2) * pix * pix * 6.2831853 * s0 * s0;
    if (!(w > 1e-12)) discard;
    float k = pointPsf(vP.w - 2.5 * log2(w) * 0.30103).x * sv.w * min(pc.landK, 1.0);
    if (k <= 0.0005) discard;
    k *= cloudPointVisibilityAt(cloudTargetA, cloudTargetB, uv, t, 1.0);
    outColor = vec4(cc.rgb * k, 0.0);
}
