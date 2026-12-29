#version 450
// The turbulence warp on a phone: the picture read where turb_warp_grid.vert's field moves it, and blurred by what is finer than
// that field. turb_warp.frag without its noise and without the clouds' distance (a phone's lie in no image it could read).

layout(set = 0, binding = 0) uniform TurbWarp {
    vec4  camR;      // camera right / up / forward in ECEF (xyz)
    vec4  camU;
    vec4  camF;
    vec4  up;        // the eye's up in ECEF
    vec4  screen;    // x W, y H (px), z tan(fov/2) x aspect, w tan(fov/2)
    vec4  params;    // x the pixel's angle (rad / px), y gain (the altitude fade), z 1 / (the field's rms), w 1 / (table n - 1)
    vec4  aniso;     // x horizontal amplitude, y vertical amplitude, z table eLo (rad), w table span (rad)
    vec4  band;      // x log2(aperture m x cell size), y log2(cell size), z log2(rad) where the octaves take over, w eye height (m)
    vec4  outer;     // the outer scale: x per metre of height, y min (m), z max (m)
    ivec4 anc[6];    // per octave: lattice anchor (mod 4096) xyz, seed w
    vec4  frac[6];   // xyz the anchor's fraction, w cells / rad
    vec4  oct[6];    // x log2(cell rad), y on-screen fade, z cell (px)
    vec4  tab[64];   // x aoa rms (rad), y aoaS (m)
} u;


layout(set = 0, binding = 1) uniform sampler2D frameTex;   // the composed frame (copy of the swapchain image)
layout(set = 0, binding = 4) uniform sampler2D sceneDepth; // R32F metres to the first terrain / sea / mesh surface

layout(location = 0) in vec4 warp;
layout(location = 0) out vec4 outColor;

// Catmull-Rom with 5 bilinear taps (the sky TAA's form): sharper than one bilinear tap, so a resampled star stays a star.
vec3 sampleCR(vec2 px)
{
    vec2 texSize = u.screen.xy;
    vec2 pos = px - 0.5;
    vec2 tp1 = floor(pos);
    vec2 f = pos - tp1;
    vec2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
    vec2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
    vec2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
    vec2 w3 = f * f * (-0.5 + 0.5 * f);
    vec2 w12 = w1 + w2;
    vec2 tc12 = (tp1 + 0.5 + w2 / w12) / texSize;
    vec2 tc0 = (tp1 - 0.5) / texSize;
    vec2 tc3 = (tp1 + 2.5) / texSize;
    vec3 r = textureLod(frameTex, vec2(tc12.x, tc0.y), 0.0).rgb * (w12.x * w0.y)
           + textureLod(frameTex, vec2(tc0.x, tc12.y), 0.0).rgb * (w0.x * w12.y)
           + textureLod(frameTex, tc12, 0.0).rgb * (w12.x * w12.y)
           + textureLod(frameTex, vec2(tc3.x, tc12.y), 0.0).rgb * (w3.x * w12.y)
           + textureLod(frameTex, vec2(tc12.x, tc3.y), 0.0).rgb * (w12.x * w3.y);
    float wsum = w12.x * w0.y + w0.x * w12.y + w12.x * w12.y + w3.x * w12.y + w12.x * w3.y;
    return max(r / wsum, vec3(0.0));
}

void main()
{
    // The part of the air in front of what the pixel shows.
    ivec2 ds = textureSize(sceneDepth, 0);
    float d  = texelFetch(sceneDepth, clamp(ivec2(gl_FragCoord.xy / u.screen.xy * vec2(ds)), ivec2(0), ds - 1), 0).r;
    float share = 1.0;
    if (d < 1e29 && warp.w > 1.0) share = sqrt(1.0 - exp(-d / warp.w));
    vec2  src = gl_FragCoord.xy + warp.xy * share;
    vec3  col = sampleCR(src);
    float blur = warp.z * share;
    if (blur > u.outer.w) {              // (as fine to the eye as 0.3 of a monitor's pixels)
        float r = 1.528 * min(blur, 1.5 / 0.3 * u.outer.w);
        vec3 acc = col;
        for (int k = 0; k < 6; ++k) {
            float an = 1.0471976 * float(k) + 0.2617994;
            acc += textureLod(frameTex, (src + r * vec2(cos(an), sin(an))) / u.screen.xy, 0.0).rgb;
        }
        col = acc / 7.0;
    }
    outColor = vec4(col, 1.0);
}
