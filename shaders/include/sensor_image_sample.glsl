// Photo mode's image layers (sensor_image.frag / .comp; docs/subsystems/photo-mode.md "Image layers"): the value a
// layer gives target pixel t (counted from the layer's origin, t >= 0). s = 1: its texel. s > 1: nodes s pixels apart,
// node 0 at continuous coordinate ph (pixel centres at k + 0.5): u = (t + 0.5 - ph) / s, node i = floor(u) kept to
// [0, n - 2], the four around blended bilinearly with weight u - i (PhotoState::layerScaledSum sums the same on the CPU).
vec3 sensorImageSample(sampler2D tex, ivec2 t, int s, vec2 ph)
{
    if (s <= 1) return texelFetch(tex, t, 0).rgb;
    ivec2 n = textureSize(tex, 0);
    vec2 u = (vec2(t) + 0.5 - ph) / float(s);
    ivec2 a = clamp(ivec2(floor(u)), ivec2(0), max(n - 2, ivec2(0)));
    vec2 f = u - vec2(a);
    ivec2 b = min(a + 1, n - 1);
    vec3 v00 = texelFetch(tex, ivec2(a.x, a.y), 0).rgb, v10 = texelFetch(tex, ivec2(b.x, a.y), 0).rgb;
    vec3 v01 = texelFetch(tex, ivec2(a.x, b.y), 0).rgb, v11 = texelFetch(tex, ivec2(b.x, b.y), 0).rgb;
    return mix(mix(v00, v10, f.x), mix(v01, v11, f.x), f.y);
}
