#ifndef SATLIGHTSIM_POTATO_DRAW_GLSL
#define SATLIGHTSIM_POTATO_DRAW_GLSL
// potato_draw.glsl — what the two small skies share (sat_sky_minimal.frag, Potato; sat_sky_phone.frag, a phone's
// Planetarium): the reads of potato_sky.comp's table, the sea, the Sun, the Moon and the lens flare. Needs
// potato_sky.glsl, `potatoTex`, `noiseTex`, `moonTex`, the CloudParams fields skyScreenH and surgeInfo, `pc`, `enuDir`,
// `sunDirENU`.
const float kOceanWaveScale  = 0.0016; // wave-noise frequency (1/metres)
const float kOceanWaveSlope  = 0.12;   // the waves' slopes (rms) at the size of their noise's texels
const float kOceanS2         = 0.039;  // the glint's slope variance (sat_sky.frag: 0.003 + 0.00512 x 7 m/s)
const float kMoonRadiance    = 1.0;    // lunar surface brightness (vs the sky it competes with)

// The table: a block's rows by v (0 .. 1 from its first row's centre to its last's), a single row, a header texel.
vec4 tabBlock(int row0, int n, float u, float v) { return textureLod(potatoTex, vec2(u, (float(row0) + 0.5 + v * float(n - 1)) / float(kPotatoH)), 0.0); }
vec4 tabRow(int row, float mu) { return textureLod(potatoTex, vec2(potatoUOfMu(mu), (float(kPotatoRowL + row) + 0.5) / float(kPotatoH)), 0.0); }
// (the sky's rows hold roots: where the limb goes dark between two columns, the bright one reached only half as far into the night)
vec4 tabSky(float u, float v) { vec4 s = tabBlock(0, kPotatoSkyN, u, v); return vec4(s.rgb * s.rgb, s.a); }
vec4 tabHdr(int i) { return texelFetch(potatoTex, ivec2(i, kPotatoRowH), 0); }

// (POTATO_LOD: with levels of our own, for a driver that reads wrongly with the automatic ones inside a branch: the S22's)
#ifdef POTATO_LOD
#define POTATO_READ(tex, uv, lod) textureLod(tex, uv, lod)
#else
#define POTATO_READ(tex, uv, lod) texture(tex, uv)
#endif

// The day map's colour c on land, w = the water map there (0.5 = the shore, 0 = 19 km inland). Its texels are 5 km (a phone's
// 10): along a coast they hold land and the map's blue sea mixed, and San Francisco was as blue as the bay. The sea's part is
// taken out again (by how much bluer than land the texel is; not under snow), and where hardly any land is left, a plain
// green-grey stands in.
vec3 potatoLand(vec3 c, float w)
{
    const vec3 kSea = vec3(0.0144, 0.0529, 0.1840), kPlain = vec3(0.091, 0.102, 0.061);
    float lum = max(dot(c, vec3(0.2126, 0.7152, 0.0722)), 0.02);
    float k   = clamp((c.b - 0.4 * (c.r + c.g)) / 0.157, 0.0, 0.8) * smoothstep(0.0, 0.25, (c.b - 0.5 * (c.r + c.g)) / lum)
              * (1.0 - smoothstep(0.15, 0.30, lum)) * smoothstep(0.02, 0.15, w);
    return mix(max((c - k * kSea) / (1.0 - k), vec3(0.0)), kPlain, smoothstep(0.55, 0.8, k));
}

// The noise's channels are 0.2475 +- 0.0735: the waves' slopes from one of its texels, in units of their rms.
vec2 potatoWave(vec4 n) { return (n.xy - 0.2475) * (1.0 / 0.0735); }

float seaFresnel(float c) { float m = 1.0 - clamp(c, 0.0, 1.0), m2 = m * m; return 0.02 + 0.98 * m2 * m2 * m; }

// The sea's own light where its up is `up` (ENU): the mirrored sky and the water's colour (the table's, a flat sea's, over
// `shape`, its third L row at potatoAirMu), the sky's light `sky` on what a wave of that slope mirrors more or less than the
// flat sea does, and the Sun's glint on it (Beckmann, sat_sky.frag's; s2 = the variance of the slopes finer than the pixel).
vec3 potatoSea(vec3 up, vec3 dir, vec3 sunN, vec3 sunLight, vec3 sky, vec3 shape, float mu, float u, float v, vec2 slope, float s2)
{
    vec3 N    = normalize(up + vec3(slope, 0.0));
    vec3 surf = tabBlock(kPotatoRowS, kPotatoGndN, u, v).rgb * shape;
    surf = max(surf + sky * (seaFresnel(dot(N, -dir)) - seaFresnel(dot(up, -dir))), surf * 0.3);
    if (mu > -0.02) {
        vec3  H   = normalize(sunN - dir);
        float nh  = max(dot(N, H), 1e-3), cc = nh * nh;
        float D   = exp(-(1.0 - cc) / (cc * s2)) / (PI * s2 * cc * cc);
        float F   = 0.02 + 0.98 * pow(1.0 - max(dot(H, -dir), 0.0), 5.0);
        // (the waves' own shadowing at a grazing Sun and eye, Beckmann's)
        vec2  cg  = max(vec2(dot(N, -dir), mu), 1e-3), a = cg / sqrt(s2 * max(1.0 - cg * cg, 1e-6));
        vec2  G   = min((3.535 * a + 2.181 * a * a) / (1.0 + 2.276 * a + 2.577 * a * a), 1.0);
        surf += sunLight * min(PI * F * D * G.x * G.y / (4.0 * max(cg.x, 0.05)), 25.0);
    }
    return surf;
}

// The Sun: its disc at the main tier's drawn radius (cloud.surgeInfo.w, the true radius x "Sun size"; 2026-11-18), where
// the air lifts it to, its edge +-3% of it or a pixel, and the glow round it (sat_sky.frag's). The chord, not acos: a
// float's cos near 1 resolves only ~0.0003 rad.
vec3 potatoSun(vec3 dir, vec3 sunN)
{
    vec4  glareH = tabHdr(kPotatoHdrGlare), discH = tabHdr(kPotatoHdrDisc);
    vec3  sunA   = normalize(sunN + vec3(0.0, 0.0, discH.w));
    float sunR   = cloud.surgeInfo.w;
    float sunE   = max(0.03 * sunR, pc.fovYRad / cloud.skyScreenH);
    float sunAng = length(dir - sunA);
    float g      = max(dot(dir, sunA), 0.0);
    return discH.rgb * (1.0 - smoothstep(sunR - sunE, sunR + sunE, sunAng))
         + glareH.rgb * (pow(g, 1800.0) * 0.85 + pow(g, 320.0) * 0.13 + pow(g, 55.0) * 0.03
                         + 0.12 * exp(-sunAng * sunAng / (2.0 * glareH.w * glareH.w)));
}

// The Moon: its glow (the wide halo is in the table) and the textured disc. Ray/sphere against a disc of radius angR;
// orthographic UV on the near face; the Sun's phase + limb darkening + a faint earthshine floor. Stripped from
// sat_sky.frag: no refraction squish, no parallactic rotation beyond the fixed 180° flip (a UV negate, no trig).
// north = ECEF north in ENU, the face's up. By day it goes by CONTRAST, not opacity: the disc's radiance, dimmed by the
// air's column, is ADDED to the sky's own light: a full moon stands out against a blue sky, a thin crescent washes into it.
vec3 potatoMoon(vec3 dir, vec3 moonN, vec3 sunN, float angR, vec3 north, out float cov)
{
    vec4  moonH   = tabHdr(kPotatoHdrMoon);
    float moonAng = length(dir - moonN);
    vec3  c       = vec3(0.92, 0.94, 1.00) * (moonH.w * exp(-moonAng * moonAng / (2.0 * 0.012 * 0.012)));
    float cosM = dot(dir, moonN);
    cov = smoothstep(cos(angR * 1.15), cos(angR * 0.98), cosM);
    if (cov > 0.0) {
        float dm = max(0.0, cosM * cosM - (1.0 - angR * angR));
        vec3  n  = normalize((cosM - sqrt(dm)) * dir - moonN);   // normal on near hemisphere
        vec3  mz = -moonN;
        vec3  mx = normalize(cross(north, mz));
        vec3  my = cross(mz, mx);
        vec2  mUV = 0.5 - vec2(dot(n, mx), dot(n, my)) * 0.5;  // *0.5+0.5 then 180° flip
        float lit  = max(0.0, dot(n, sunN));
        float limb = 0.35 + 0.65 * sqrt(max(0.0, dot(n, mz)));
        c += POTATO_READ(moonTex, mUV, 0.0).rgb * ((lit * limb + 0.0015) * kMoonRadiance * cov) * moonH.rgb;
    }
    return c;
}

#include "lens_flare.glsl"   // lensFlare: the full sky's (noiseTex)
// The Sun's lens flare over everything, a pure camera-optics artifact (sat_sky.frag's "Camera lens flares (post-tonemap)";
// what stands in front of the Sun is not looked at). For a Sun over limbZ - 0.05.
vec3 potatoFlare(float limbZ)
{
    float tanHF = tan(pc.fovYRad * 0.5), invTanHF2 = 1.0 / (tanHF * 2.0);
    vec3  fragCamDir = mat3(pc.skyView) * enuDir, sunCam = mat3(pc.skyView) * normalize(sunDirENU.xyz);
    if (sunCam.z >= -0.01) return vec3(0.0);
    float above  = sunDirENU.w - limbZ;
    vec2  fragUV = vec2(fragCamDir.x, -fragCamDir.y) * invTanHF2;
    vec2  sunUV  = vec2(sunCam.x, -sunCam.y) / (-sunCam.z * tanHF * 2.0);
    // Beyond the frame's edge the Sun counts as hidden where the edge nearest to it shows the ground (sunDiscSeen's rule):
    // from orbit a Sun behind the limb above the frame left red and green ghosts over the night.
    vec2  e = clamp(sunUV, vec2(-0.5 * pc.aspect, -0.5), vec2(0.5 * pc.aspect, 0.5));
    float zE = dot(normalize(vec3(e.x * tanHF * 2.0, -e.y * tanHF * 2.0, -1.0)), pc.skyView[2].xyz);
    above *= clamp((zE - limbZ) * 60.0 + 0.5, 0.0, 1.0);
    return lensFlare(fragUV, sunUV, 10.0 * clamp(above / 0.5, 0.0, 1.0), 2.0)
         * vec3(1.4, 1.2, 0.9) * (clamp(above * 8.0, 0.0, 1.0) * 0.45);
}
#endif
