// Can a satellite be seen mirrored in water? (sat_view.comp and sat_orbit.comp, a phone's; SatelliteSim::phoneViewWater)
// p: from the eye to it, up: the eye's (unit), h: the eye's height over the lowest water (m). r, u, f: the view's right, up and
// forward; tw, th: how far to the sides the waves can carry an image that counts (water_points.comp leaves out the rest), as tangents.
// A mirror in level water stands as deep under the horizontal as the satellite over it, or deeper the lower the satellite and the higher the
// eye: between a and b below. slack: rad the view may turn, metres: how far the two may move against each other, before it is used.
bool waterMayShow(vec3 p, vec3 up, float h, vec3 r, vec3 u, vec3 f, float tw, float th, float slack, float metres)
{
    float len = length(p), z = dot(p, up);
    vec3  q = p - up * z;
    float D = length(q);
    q = D > 1.0 ? q / D : r;
    float e = atan(z, D), dip = sqrt(2.0 * h / 6371000.0);
    float deep = dip + atan(len * sin(e + dip) + 2.0 * h, len * cos(e + dip));
    vec3  a = q * cos(e) - up * sin(e), b = q * cos(deep) - up * sin(deep);
    // (the arc between the two bulges out of their chord; the eye's own up turns too)
    float room = 1.42 * slack + metres * (1.5 / len + 4.0e-7) + 1.0 - dot(a, b);
    vec4  A = vec4(dot(a, f) * tw + vec2(-1.0, 1.0) * dot(a, r), dot(a, f) * th + vec2(-1.0, 1.0) * dot(a, u));
    vec4  B = vec4(dot(b, f) * tw + vec2(-1.0, 1.0) * dot(b, r), dot(b, f) * th + vec2(-1.0, 1.0) * dot(b, u));
    vec2  c = inversesqrt(1.0 + vec2(tw * tw, th * th));
    return all(greaterThanEqual(max(A, B) * c.xxyy, vec4(-room)));
}
