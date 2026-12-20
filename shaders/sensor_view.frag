#version 450
// Photo mode's display: electrons -> (e - black) / (white - black) per band, then the rendering's curve: the asinh
// stretch (auto, manual from auto) or the as-shot sRGB display transfer (camera, manual from it), then the levels'
// midtone gamma on the encoded value (photo-mode.md "Display: as shot, auto, manual"). The sensor target stays
// scene-referred; only this view is display-referred. Opaque: black outside the sensor's rectangle.
layout(set = 0, binding = 0) uniform sampler2D uSensor;
layout(push_constant) uniform PC
{
    vec4 rect;  // x0, y0, x1, y1 of the sensor's rectangle, framebuffer pixels
    vec4 black; // rgb = black point (electrons) per band, a = bands (1 or 3)
    vec4 scale; // rgb = 1 / (white - black) per band, a = asinh softening beta (0 = linear)
    vec4 tex;   // xy = the target's size (texels), zw = texels per framebuffer pixel (z < 0: a held frame, shown 1:1)
    vec4 clip;  // x = a clipped raw sample's electrons; y = 1: alpha = the clipped weight (rgb premultiplied by 1 - it);
                // z = 1: linked stretch (one asinh factor from the bands' mean), 0: each band its own curve
    vec4 curve; // x = 1: as shot (sRGB display transfer, no asinh), 0: asinh; y = 1 / gamma on the encoded value;
                // z = live-view read noise (e- RMS per sensor pixel); w > 0: live-view frame seed (0 = noise off)
} pc;
layout(location = 0) out vec4 outColor;

uint pcgHash(uint v)
{
    uint state = v * 747796405u + 2891336453u;
    uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

float unitNoise(inout uint s)
{
    // Sum of 3 uniforms minus 1.5, x2 -> mean 0, variance 1 (exact unit-sigma Irwin-Hall, no trig/log).
    float u = 0.0;
    s = pcgHash(s); u += float(s) * (1.0 / 4294967296.0);
    s = pcgHash(s); u += float(s) * (1.0 / 4294967296.0);
    s = pcgHash(s); u += float(s) * (1.0 / 4294967296.0);
    return (u - 1.5) * 2.0;
}

vec3 srgbEncode(vec3 l)
{
    l = clamp(l, 0.0, 1.0);
    return mix(12.92 * l, 1.055 * pow(l, vec3(1.0 / 2.4)) - 0.055, step(vec3(0.0031308), l));
}
vec3 srgbDecode(vec3 e)
{
    e = clamp(e, 0.0, 1.0);
    return mix(e / 12.92, pow((e + 0.055) / 1.055, vec3(2.4)), step(vec3(0.04045), e));
}

void main()
{
    vec2 f = gl_FragCoord.xy;
    if (pc.tex.z < 0.0)
    {
        // A held copy of the eye's picture (a swapchain-format image the size of the frame): the texel as it is.
        outColor = vec4(texelFetch(uSensor, ivec2(f), 0).rgb, 1.0);
        return;
    }
    if (f.x < pc.rect.x || f.y < pc.rect.y || f.x >= pc.rect.z || f.y >= pc.rect.w)
    {
        outColor = vec4(0.0, 0.0, 0.0, 1.0);
        return;
    }
    vec2 uv = (f - pc.rect.xy) / (pc.rect.zw - pc.rect.xy);
    vec4 e = vec4(0.0);
    if (max(pc.tex.z, pc.tex.w) <= 1.0)
        e = texelFetch(uSensor, ivec2(clamp(uv * pc.tex.xy, vec2(0.0), pc.tex.xy - 1.0)), 0);
    else
    {
        // Mean + asymmetry-gated peak preservation over the pixel's footprint: a 1-px satellite streak or star
        // crossing a downsampled PiP pixel creates a strong positive outlier ((peak - mean) / (mean - min) >= 3)
        // while smooth gradients and symmetric sky noise sit near ~1.0, so streaks remain visible without lifting
        // background noise or ringing cloud edges.
        vec4 eSum = vec4(0.0), ePeak = vec4(0.0);
        float sumLum = 0.0, peakLum = -1.0, minLum = 1e30;
        for (int j = 0; j < 4; ++j)
            for (int i = 0; i < 4; ++i)
            {
                vec4 s = textureLod(uSensor, uv + ((vec2(i, j) + 0.5) * 0.25 - 0.5) * pc.tex.zw / pc.tex.xy, 0.0);
                eSum += s;
                float lum = dot(s.rgb, vec3(0.2126, 0.7152, 0.0722));
                sumLum += lum;
                minLum = min(minLum, lum);
                if (lum > peakLum)
                {
                    peakLum = lum;
                    ePeak = s;
                }
            }
        e = eSum * (1.0 / 16.0);
        float meanLum = sumLum * (1.0 / 16.0);
        float hiDiff = peakLum - meanLum;
        float loDiff = meanLum - minLum;
        float asym = hiDiff / max(loDiff, 1e-12);
        float down = clamp((max(pc.tex.z, pc.tex.w) - 1.0) * 0.5, 0.0, 1.0);
        float spikeMask = smoothstep(2.0, 3.0, asym) * step(1e-9, hiDiff);
        e.rgb = mix(e.rgb, ePeak.rgb, 0.45 * down * spikeMask);
    }
    if (pc.curve.w > 0.0)
    {
        // Live-view per-frame shot + read noise in electrons (scaled by 1/sqrt(binned area) when downsampled).
        float areaScale = max(1.0, pc.tex.z * pc.tex.w);
        float invSqrtArea = inversesqrt(areaScale);
        float rn2 = pc.curve.z * pc.curve.z;
        uint seed = pcgHash(uint(f.x) + uint(f.y) * 16384u + uint(pc.curve.w) * 104729u);
        vec3 sig = sqrt(max(e.rgb, vec3(0.0)) + vec3(rn2)) * invSqrtArea;
        e.rgb = max(e.rgb + sig * vec3(unitNoise(seed), unitNoise(seed), unitNoise(seed)), vec3(0.0));
    }
    float a = pc.clip.y > 0.5 ? clamp(e.a, 0.0, 1.0) : 0.0;
    vec3 v = (e.rgb - (1.0 - a) * pc.black.rgb) * pc.scale.rgb;
    // A clipped raw sample is neutral at the brightest band's white-balanced clip level (a raw converter's highlight
    // clip), not the hue of the bands that did not clip.
    if (a > 0.0)
    {
        vec3 c = (vec3(pc.clip.x) - pc.black.rgb) * pc.scale.rgb;
        v += a * vec3(max(c.r, max(c.g, c.b)));
    }
    if (pc.black.a < 1.5)
        v = v.rrr;
    v = max(v, vec3(0.0));
    vec3 lin; // what the screen shows, linear (the swapchain encodes sRGB)
    if (pc.curve.x > 0.5)
        lin = clamp(v, 0.0, 1.0); // as shot: white = the clip level, the screen's own sRGB transfer, no asinh
    else
    {
        float beta = pc.scale.a, nb = log(beta + sqrt(beta * beta + 1.0));
        if (pc.clip.z > 0.5)
        {
            // Linked (Lupton et al. 2004): one factor for the three bands from their mean, so hue and saturation follow
            // the linear data; past white the pixel is scaled down by its largest band, keeping its hue.
            float I = (v.r + v.g + v.b) / 3.0;
            if (beta > 0.0)
                v *= I > 1e-9 ? log(beta * I + sqrt(beta * beta * I * I + 1.0)) / (nb * I) : beta / nb;
            float m = max(v.r, max(v.g, v.b));
            if (m > 1.0)
                v /= m;
        }
        else if (beta > 0.0)
            v = log(beta * v + sqrt(beta * beta * v * v + 1.0)) / nb;
        v = clamp(v, 0.0, 1.0);
        // The stretch is the display value: undo the swapchain's sRGB encode so it lands as written (approximately: d^2.2,
        // kept as it was; a saved picture writes what this puts on screen: displayPixel, SatelliteSimPhotoExport.cpp).
        lin = pow(v, vec3(2.2));
    }
    // The levels' midtone (Photoshop's levels gamma): a power on the encoded value; black and white stay put.
    if (abs(pc.curve.y - 1.0) > 1e-4)
        lin = srgbDecode(pow(srgbEncode(lin), vec3(pc.curve.y)));
    outColor = vec4(lin, 1.0);
}
