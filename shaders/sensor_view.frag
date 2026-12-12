#version 450
// Photo mode's display stretch: electrons -> (e - black) / (white - black) per band, then asinh. The sensor target
// stays scene-referred; only this view is display-referred. Opaque: black outside the sensor's rectangle.
layout(set = 0, binding = 0) uniform sampler2D uSensor;
layout(push_constant) uniform PC
{
    vec4 rect;  // x0, y0, x1, y1 of the sensor's rectangle, framebuffer pixels
    vec4 black; // rgb = black point (electrons) per band, a = bands (1 or 3)
    vec4 scale; // rgb = 1 / (white - black) per band, a = asinh softening beta (0 = linear)
    vec4 tex;   // xy = the target's size (texels), zw = texels per framebuffer pixel (z < 0: a held frame, shown 1:1)
} pc;
layout(location = 0) out vec4 outColor;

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
    vec3 e = vec3(0.0);
    if (max(pc.tex.z, pc.tex.w) <= 1.0)
        e = texelFetch(uSensor, ivec2(clamp(uv * pc.tex.xy, vec2(0.0), pc.tex.xy - 1.0)), 0).rgb;
    else
    {
        // The mean over this pixel's footprint (a star one texel wide must not fall between taps).
        for (int j = 0; j < 4; ++j)
            for (int i = 0; i < 4; ++i)
                e += textureLod(uSensor, uv + ((vec2(i, j) + 0.5) * 0.25 - 0.5) * pc.tex.zw / pc.tex.xy, 0.0).rgb;
        e *= 1.0 / 16.0;
    }
    vec3 v = (e - pc.black.rgb) * pc.scale.rgb;
    if (pc.black.a < 1.5)
        v = v.rrr;
    v = max(v, vec3(0.0));
    if (pc.scale.a > 0.0)
        v = log(pc.scale.a * v + sqrt(pc.scale.a * pc.scale.a * v * v + 1.0)) / log(pc.scale.a + sqrt(pc.scale.a * pc.scale.a + 1.0));
    v = clamp(v, 0.0, 1.0);
    // The stretch is the display value: undo the swapchain's sRGB encode so it lands as written.
    outColor = vec4(pow(v, vec3(2.2)), 1.0);
}
