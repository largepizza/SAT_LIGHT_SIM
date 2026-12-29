// potato_sky.glsl — the layout of Potato's sky tables: potato_sky.comp writes them, sat_sky_minimal.frag reads them.
// One RGBA16F picture, kPotatoW x kPotatoH (== SatelliteSim.h kPotatoSkyW / H). Needs common.glsl (R_EARTH).
//   columns  the azimuth from the Sun's, both ways round, finest at the Sun (potatoUOfAz; the sampler repeats in U);
//            the L rows: the Sun's (Moon's) zenith cosine at the point, finest at the terminator (potatoUOfMu)
//   sky      (w what the Milky Way keeps there: sat_sky_phone.frag)
//            kPotatoSkyN rows from the Earth's limb up to the zenith (from space: to well over the air), finest at both
//            ends: the root of the colour on the screen
//   A, G     kPotatoGndN rows each by the distance of the ground, from straight down to the horizon: the air's light in
//            front of it (after the exposure, over L's third row at potatoAirMu; w the air's share of the moonlit
//            veil) and what the air lets through
//   S        the same for the sea's own light (after the exposure, before the air in front of it, over the same row)
//   L        5 single rows: flat land's light (w the cities'), the Sun on the sea (w the orbit's grade), what A and S
//            are divided by, the Moon's and the night sky's light, the Sun's own part of the first (slopes:
//            sat_sky_phone.frag)
//   D        kPotatoDeckN rows each: the flat cloud deck's light under the Sun and under the Moon, by the angle to it (potatoVOfCos)
//   H        single texels: the Sun's and the Moon's colour at the eye
const int kPotatoW    = 64;
const int kPotatoSkyN = 64;
const int kPotatoGndN = 32;
const int kPotatoRowA = kPotatoSkyN;
const int kPotatoRowG = kPotatoRowA + kPotatoGndN;
const int kPotatoRowS = kPotatoRowG + kPotatoGndN;
const int kPotatoRowL = kPotatoRowS + kPotatoGndN;
const int kPotatoRowD = kPotatoRowL + 5;
const int kPotatoDeckN = 16;
const int kPotatoRowH = kPotatoRowD + 2 * kPotatoDeckN;
const int kPotatoH    = kPotatoRowH + 1;   // 198
const int kPotatoHdrGlare = 0;   // the Sun's glow, w its wide glow's width (rad)
const int kPotatoHdrDisc  = 1;   // the Sun's disc, w how far the air lifts it (rad)
const int kPotatoHdrMoon  = 2;   // what the air leaves of the Moon, w its glow
const int kPotatoHdrExpo  = 4;   // x the night's additions over the tonemap: the exposure
const int kPotatoHdrNight = 3;   // the moonlit veil x 16, w the night floor's share

// 0 .. 1 with square-root spacing at both ends, and back.
float potatoVOfS(float s) { float a = sqrt(max(s, 0.0)), b = sqrt(max(1.0 - s, 0.0)); return a / (a + b); }
float potatoSOfV(float v) { float a = v * v, b = (1.0 - v) * (1.0 - v); return a / (a + b); }
float potatoVOfAB(float a, float b) { a = sqrt(max(a, 0.0)); b = sqrt(max(b, 0.0)); return a / max(a + b, 1e-20); }

// The angle a to the light, finest at it: v = sqrt(sin(a / 2)), and the cosine back.
float potatoVOfCos(float c) { return sqrt(sqrt(clamp(0.5 - 0.5 * c, 0.0, 1.0))); }
float potatoCosOfV(float v) { float s = v * v; return 1.0 - 2.0 * s * s; }

// The azimuth: (cos, sin) of the angle from the Sun's, by the diamond's edge (no arc functions), square root at the Sun.
float potatoUOfAz(vec2 cs)
{
    float q = 0.5 - 0.5 * cs.x / max(abs(cs.x) + abs(cs.y), 1e-12);
    return 0.5 + (cs.y < 0.0 ? -0.5 : 0.5) * sqrt(max(q, 0.0));
}
vec2 potatoAzOfU(float u)
{
    float q = (2.0 * u - 1.0) * (2.0 * u - 1.0), c = 1.0 - 2.0 * q, s = 1.0 - abs(c);
    return normalize(vec2(c, u < 0.5 ? -s : s));
}
vec2 potatoSunAz(vec3 sunDir) { return dot(sunDir.xy, sunDir.xy) > 1e-10 ? normalize(sunDir.xy) : vec2(0.0, 1.0); }

float potatoUOfMu(float mu)
{
    return clamp(0.5 + 0.5 * sign(mu) * sqrt(abs(mu)), 0.5 / float(kPotatoW), 1.0 - 0.5 / float(kPotatoW));
}
// The Sun's zenith cosine for the air in front of the ground along dir (its light is the air's 18 km up, short of the ground on
// a slanting ray; from below 36 km that of half the eye's height): what A and S are stored over. In the bake and the skies.
float potatoAirMu(vec3 dir, float h, vec3 sunN)
{
    float hA = min(18000.0, 0.5 * h), b = (R_EARTH + h) * min(dir.z, 0.0), c = h * (2.0 * R_EARTH + h) - hA * (2.0 * R_EARTH + hA);
    float t  = min(c / max(-b + sqrt(max(b * b - c, 0.0)), 1.0), sqrt(h * (2.0 * R_EARTH + h)));
    return dot(normalize(vec3(dir.xy * t, R_EARTH + h + dir.z * t)), sunN);
}
float potatoMuOfU(float u) { float s = 2.0 * u - 1.0; return s * abs(s); }

// sin(elevation) of the sky rows' top: the zenith; from above the air, six times the air's own band over the limb (the
// red airglow's height; past it the last row holds).
float potatoSkyTop(float h, float limbZ, float rTop)
{
    float d = h - (rTop - R_EARTH);
    return d > 0.0 ? min(limbZ + 6.0 * (-sqrt(d * (rTop + R_EARTH + h)) / (R_EARTH + h) - limbZ), 1.0) : 1.0;
}

// The orbit's colour grade (sat_sky.frag, cloud.taaJitter.z).
vec3 potatoGrade(vec3 c, float k)
{
    vec3 g = min(1.16 * pow(max(c, vec3(0.0)), vec3(2.2)), vec3(1.0));
    return mix(c, mix(vec3(dot(g, vec3(0.2126, 0.7152, 0.0722))), g, 0.7), k);
}
