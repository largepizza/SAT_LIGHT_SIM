// The grain that hides an 8-bit target's steps. `lin` is a linear colour on its way to an sRGB 8-bit target; the
// result is moved by up to half a step of that target, a different amount at every pixel, so a slow gradient (a night
// or dusk sky) keeps its mean instead of turning into rings one step apart. Only for the draw that writes the 8-bit
// target: ahead of the sky TAA's resolve it is averaged away. Black stays black.
vec3 ditherSrgb8(vec3 lin, vec2 px) {
    float d = fract(52.9829189 * fract(dot(floor(px), vec2(0.06711056, 0.00583715)))) - 0.5;
    // d(linear) / d(encoded): the curve's straight foot, then its power.
    return max(lin + (d / 255.0) * max(vec3(1.0 / 12.92), 2.275 * pow(max(lin, vec3(0.0)), vec3(0.58333))), vec3(0.0));
}
