// ── Clouds v2: the Sun / sky colour table (cloud_v2_sunlut.comp bakes it, cloud_v2_march.comp reads it) ──
// A 2D array texture, kCv2SunLutW x kCv2SunLutH: layer 0 = the Sun's colour arriving at a point through
// the atmosphere (0 in the Earth's shadow), layer 1 = the zenith sky's radiance there, layers 2 / 3 = the mean
// radiance of the upper / lower hemisphere with multiple scattering (2026-10-26), layer 4 = the multiple-scattering
// function Psi in its first 32 x 32 texels (cloud_v2_sunlut.comp). All are functions of two numbers only: the
// point's height and the cosine of the Sun's zenith angle at it.
//   y: height, one row per kCv2SunLutStepM (0 .. 60 km): linear filtering between two rows is the
//      interpolation between fixed 800 m levels the march used (the sun-colour cache, pass 16).
//   x: the cosine through a cube root, so the rows are finest at the horizon, where the colour changes
//      within a fraction of a degree (0.06 deg per texel there, ~4 deg at the zenith).
#ifndef CV2_SUNLUT_GLSL
#define CV2_SUNLUT_GLSL
const float kCv2SunLutW     = 256.0;
const float kCv2SunLutH     = 76.0;
const float kCv2SunLutStepM = 800.0;
// Layers 5 .. (2026-12-29, issue_20261228_181758 "Light grey edges around clouds"): THE SKY BEHIND A CLOUD, by direction.
// The radiance arriving at kCv2SkyDirH from each direction (x: the Sun as above; y: the direction's elevation,
// cv2SkyDirY; one layer an azimuth from the Sun, 0 .. 180 deg: the sky is mirror-symmetric about the Sun's vertical), as
// it is (kCv2SkyRaw) and blurred by a cloud's phase after about one scattering (kCv2SkyNar, HG kCv2SkyGNar) and
// after several (kCv2SkyWid, HG kCv2SkyGWid): what thin cloud passes on to the eye from the sky behind it.
const int   kCv2SkyRaw = 5,  kCv2SkyRawN = 12;
const int   kCv2SkyNar = 17, kCv2SkyNarN = 8;
const int   kCv2SkyWid = 25, kCv2SkyWidN = 4;
const float kCv2SkyDirH = 2000.0, kCv2SkyGNar = 0.85, kCv2SkyGWid = 0.4;
const int   kCv2SunLutLayers = 29;

float cv2SkyDirY(float z)                      // the row of a direction's sine of elevation (fine at the horizon)
{
    return (0.5 + 0.5 * sign(z) * sqrt(abs(z))) * (1.0 - 1.0 / kCv2SunLutH) + 0.5 / kCv2SunLutH;
}

float cv2SunLutMu(float x)                     // a column's cosine (x: 0..1 across the table)
{
    float s = 2.0 * x - 1.0;
    return s * s * s;
}
vec2 cv2SunLutUV(float mu, float h)
{
    return vec2(0.5 + 0.5 * sign(mu) * pow(abs(mu), 1.0 / 3.0),
                (clamp(h, 0.0, (kCv2SunLutH - 1.0) * kCv2SunLutStepM) / kCv2SunLutStepM + 0.5) / kCv2SunLutH);
}
#endif
