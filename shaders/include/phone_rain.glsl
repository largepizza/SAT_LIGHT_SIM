// phone_rain.glsl — how hard it rains at a point on a phone, 0..1 (R = 60 rate^1.5 mm/h, as the desktop's). One place for the curtain
// under a storm, the drops at the eye and the sound (web/MOBILE.md "The rain"). After phone_storms.glsl and, for phoneRainMap(), clouds_v2.glsl.
#ifndef PHONE_RAIN_GLSL
#define PHONE_RAIN_GLSL
#ifdef PHONE_STORMS_GLSL
// Under tower i: zeta and lat as pstTower() gives them. Nothing over its base.
float phoneRainIn(int i, float zeta, float lat)
{
    float R = pst.ta[i].w;
    return pst.te[i].x * (1.0 - smoothstep(0.35, 0.9, (lat + R) / R)) * (1.0 - smoothstep(-0.05, 0.05, zeta));
}
// The most any of the frame's towers gives at p (ENU from the sea level under the eye).
float phoneRainStorms(vec3 p)
{
    float r = 0.0, zeta, lat;
    for (int i = 0; i < pst.n.x; ++i) {
        if (pst.te[i].x <= 0.0) continue;
        pstTower(i, p, zeta, lat);
        r = max(r, phoneRainIn(i, zeta, lat));
    }
    return r;
}
#endif
#ifdef CV2_WEATHER_BINDING
// Under an ordinary cloud: w the weather map there, c the cloud map's column (pclCol), h the height over the sea (m). The desktop's rule
// (cv2FieldLow's shafts, at their mean): where the map has rain, or its cover is whole; from the strong cells of a broken field alone.
float phoneRainWet(vec4 w)     // (what the weather map alone gives: nothing under most of the sky)
{
    float cov = clamp((w.r * cv2.look.x - cv2.cover.x) / max(cv2.cover.y - cv2.cover.x, 1e-3), 0.0, 1.0);
    return max(w.b, smoothstep(0.75, 1.0, cov) * (0.3 + 0.7 * smoothstep(0.55, 0.9, w.g))) * cv2.rain.x;
}
float phoneRainMap(vec4 w, vec4 c, float h)
{
    float amt = phoneRainWet(w);
    if (amt < 0.02 || c.x <= 0.0) return 0.0;
    float cell = smoothstep(0.2, 0.7, c.x) * mix(1.0, smoothstep(0.4, 0.9, c.x), clamp(cv2.cu4.w, 0.0, 1.0) * c.w);
    return clamp(amt * cell * mix(0.4, 1.0, c.w) * 0.5, 0.0, 1.0) * (1.0 - smoothstep(0.0, 400.0, h - 1000.0 * c.y));
}
#endif
#endif
