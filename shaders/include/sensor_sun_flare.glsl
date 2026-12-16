// sensor_sun_flare.glsl - photo mode: what an instrument's optics make of the Sun's light outside its disc
// (issue_20261215_203855; docs/subsystems/photo-mode.md "The Sun in a frame").
//
// ONE model, compiled twice: by glslc into sensor_sun_flare.frag (Live View) and by the C++ compiler into
// SatelliteSimPhotoSunFlare.cpp (the scene render an exposure and the meter read), so the two cannot drift apart.
// It is therefore written in the subset GLSL 4.50 and C++ with glm share: every float literal carries an `f`, no
// swizzles, no out / inout parameters, no arrays, no built-in variables. The C++ side includes this file inside a
// namespace that has `using namespace glm`.
//
// Unit. The caller hands in E, the Sun's light that reaches the lens per band, in u sr (1 u = E_sun / pi, so the
// whole Sun above the air is pi u sr): the radiance the scene render drew in the Sun's disc, summed over the disc.
// The model returns radiance in u: E x (the share of the light the optics send to this direction, per steradian).
// Nothing here is a look gain: every term is a share of the disc's own light.
//
//  - Edge diffraction (Fraunhofer, far from the core; Babinet for a vane or strut). A straight edge of length L in a
//    pupil of area A sends, into EACH of its two arms (along its normal), L lambda / (4 pi^2 A theta^2) of the light per
//    radian of distance theta. A round edge spreads the same over all azimuths: perimeter P gives
//    P lambda / (4 pi^3 A theta^3) per steradian (a clear circle: lambda / (pi^3 D theta^3), the Airy envelope's mean).
//    An arm is as wide as the Sun (0.53 degrees: every point of the disc throws its own), so a telescope's spider
//    spikes are broad bands a few per cent of its scatter halo, while a stopped-down lens's are the sunstar.
//  - A lens's iris: blades whose edges are arcs (kSunFlareBladeArc x the barrel's radius), so the normals along one
//    edge fan out over (2 pi / blades) x (N wide open / N) / kSunFlareBladeArc: wide open the barrel is the stop and
//    the light is an even halo; stopped down each fan narrows and the same light gathers into 2 x blades arms (which
//    coincide in pairs for an even count), while the diffracted share itself grows as 1 / D.
//  - Scatter (surface roughness, dust): a Harvey-Shack wing f / (2 pi l^2) (1 + theta^2 / l^2)^-3/2 holding the share f,
//    and for a lens a flat veil over its field. Lens: 0.5 % in all (the veiling glare index of a modern multi-coated
//    prime, ISO 9358: 0.3 - 1 %), 0.3 % in the wing (l = 1 degree) + 0.2 % in the veil. Mirrors: 1 % (two aluminised
//    surfaces with dust), l = 2 arcmin, no veil (a baffled tube).
//  - Ghosts, refracting lenses only: a ghost is the light reflected by two coated air-glass surfaces (0.25 - 0.45 %
//    each: 0.6 - 2.0e-5 of the light), an out-of-focus image of the stop on the line through the image centre. Their
//    energy is that product; their places and sizes are representative (no prescription exists for these lenses),
//    their size scales with the stop (1 / N) and their outline follows the iris. A reflector has none.
#ifndef SENSOR_SUN_FLARE_GLSL
#define SENSOR_SUN_FLARE_GLSL

const float kSunFlareTwoPi    = 6.2831853f;
const float kSunFlareBladeArc = 3.0f;   // a blade edge's radius of curvature over the barrel's (representative, as the blade count is)
const float kSunFlareFloorU   = 8.0f;   // radiance above this is the Sun's own disc (a sunlit cloud beside it is ~1 u)

// Eight vec4 = 128 bytes: the fragment shader's push constants, and the C++ SunFlarePC.
struct SunFlareParams
{
    vec4 sun;     // xy = the Sun's centre on the tangent plane (x right, y down, in tan), z = its radius (rad), w = a pixel's angle on the axis (rad)
    vec4 field;   // x, y = tan of this image's half field, z = 1 / the solid angle of the instrument's whole frame (1 / sr: the veil's spread), w = the hood: the share of the Sun's light that reaches the optics (1 with the disc in that frame, 0 from 1.4 half fields out)
    vec4 fan;     // x = arms (0: none), y = the first arm's angle (rad, from image +x towards +y, down), z = an arm's spread in angle, sigma (rad), w = its width across from diffraction, sigma (rad)
    vec4 fanC;    // rgb = per arm and band: the light's share per radian of distance x theta^2 (edges x L lambda / (4 pi^2 A)); a = Live View: e- per u, band 0 (not read here)
    vec4 ringC;   // rgb = round edges, per band: share per steradian x theta^3 (P lambda / (4 pi^3 A)); a = Live View: e- per u, band 1
    vec4 scatter; // x = the scatter wing's share, y = its shoulder l (rad), z = the veil's share, w = Live View: e- per u, band 2
    vec4 ghost;   // x = 1 a refracting lens (ghosts), 0 none; y = 1 / N; z = blades; w = the iris's angle (rad): a vertex
    vec4 fallE;   // rgb = the Sun's light by the CPU's estimate (u sr), a = the stop's share of polygon in a ghost's outline (0 round .. 1)
};

// m arms a period 2 pi / m apart, each a Gaussian of sigma sg in angle about its direction: mean 1 over the circle.
float sunFlareArms(float dphi, float m, float sg)
{
    float s = kSunFlareTwoPi / m;
    float d = dphi - s * floor(dphi / s + 0.5f);
    if (sg > 0.6f * s)
    {
        // Nearly even: the first term of the series (the next is under 1e-12 of it).
        float k = kSunFlareTwoPi * sg / s;
        return 1.0f + 2.0f * exp(-0.5f * k * k) * cos(kSunFlareTwoPi * d / s);
    }
    float a = 0.0f;
    for (int i = -2; i <= 2; ++i)
    {
        float x = (d + float(i) * s) / sg;
        a += exp(-0.5f * x * x);
    }
    return a * s / (sg * 2.5066283f);
}

// One ghost: share of the light per steradian at tangent-plane point p. c = its centre, r = its radius (rad).
float sunFlareGhost(vec2 p, vec2 c, float r, float blades, float rot, float poly)
{
    vec2  q  = vec2((p.x - c.x) / r, (p.y - c.y) / r);
    float rr = length(q);
    if (rr > 1.6f) return 0.0f;
    float d = rr;
    if (blades > 2.5f && poly > 0.001f && rr > 1e-6f)
    {
        // The iris's outline: vertices at rot + k x sector on the unit circle, so an edge's normal is half a sector on.
        float sec = kSunFlareTwoPi / blades;
        float a   = atan(q.y, q.x) - rot - 0.5f * sec;
        a = a - sec * floor(a / sec + 0.5f);
        d = mix(rr, rr * cos(a) / cos(0.5f * sec), poly);
    }
    float fill = 1.0f - smoothstep(0.9f, 1.1f, d);
    return fill / (3.14159265f * r * r);
}

// The six ghosts of a lens: (k, a, e): centre at -k x the Sun's place (k < 0: on the Sun's side), radius a / N, the
// light's share e x 1e-5 = the two coatings' reflectances multiplied; t = the pair's colour (mean 1).
vec3 sunFlareGhostTerm(vec2 p, vec2 s, float rS, SunFlareParams P, float k, float a, float e, vec3 t)
{
    float r = sqrt(a * a * P.ghost.y * P.ghost.y + rS * rS);   // never smaller than the Sun's own image
    vec2  c = vec2(-k * s.x, -k * s.y);
    return t * (e * 1.0e-5f * sunFlareGhost(p, c, r, P.ghost.z, P.ghost.w, P.fallE.w));
}

// The flare at tangent-plane point p (x right, y down, in tan of the field angle; (0, 0) = the image centre), as
// radiance in u, for the Sun's light E (u sr per band).
vec3 sunFlareU(vec2 p, vec3 E, SunFlareParams P)
{
    vec2  s  = vec2(P.sun.x, P.sun.y);
    float rS = P.sun.z;
    // The angle between the pixel's direction and the Sun's centre (the pattern lives in angle, the image in tan).
    vec3  dp = normalize(vec3(p.x, p.y, 1.0f));
    vec3  ds = normalize(vec3(s.x, s.y, 1.0f));
    float th = 2.0f * asin(min(0.5f * length(dp - ds), 1.0f));
    // The disc is not a point: the wings of every point of it, summed, are the point's wing with the disc's radius
    // added in quadrature (finite inside the disc, the point's own law a few radii out).
    float th2 = th * th + rS * rS;
    float th1 = sqrt(th2);
    vec3  I   = vec3(0.0f);   // the light's share per steradian, per band

    // Round edges (a telescope's aperture and its secondary; a lens's are in the arms, even when wide open).
    I += vec3(P.ringC.x, P.ringC.y, P.ringC.z) * (1.0f / (th2 * th1));

    // The arms: straight edges (iris blades, vanes, struts).
    if (P.fan.x > 0.5f)
    {
        vec2  d   = vec2(p.x - s.x, p.y - s.y);
        float phi = (abs(d.x) + abs(d.y) > 1e-12f) ? atan(d.y, d.x) : 0.0f;
        // Across an arm (rad, sigma): diffraction by the edge's length, the Sun's disc (rms radius / 2), half a pixel.
        float w2  = P.fan.w * P.fan.w + 0.25f * rS * rS + 0.25f * P.sun.w * P.sun.w;
        float sg  = sqrt(P.fan.z * P.fan.z + w2 / th2);
        float arm = sunFlareArms(phi - P.fan.y, P.fan.x, sg);
        I += vec3(P.fanC.x, P.fanC.y, P.fanC.z) * (P.fan.x * arm / (kSunFlareTwoPi * th2 * th1));
    }

    // Scatter: the wing about the Sun (its shoulder joined with the disc's size) and a lens's flat veil.
    {
        float l2 = P.scatter.y * P.scatter.y + 0.5f * rS * rS;
        float q  = 1.0f + th * th / l2;
        I += vec3(P.scatter.x / (kSunFlareTwoPi * l2 * q * sqrt(q)) + P.scatter.z * P.field.z);
    }

    // Ghosts (a refracting lens).
    if (P.ghost.x > 0.5f)
    {
        I += sunFlareGhostTerm(p, s, rS, P, -0.40f, 0.10f, 2.0f, vec3(0.70f, 1.40f, 0.90f));
        I += sunFlareGhostTerm(p, s, rS, P,  0.30f, 0.06f, 1.2f, vec3(1.30f, 0.60f, 1.10f));
        I += sunFlareGhostTerm(p, s, rS, P,  0.70f, 0.16f, 1.6f, vec3(1.20f, 1.00f, 0.80f));
        I += sunFlareGhostTerm(p, s, rS, P,  1.10f, 0.04f, 0.8f, vec3(0.60f, 1.00f, 1.40f));
        I += sunFlareGhostTerm(p, s, rS, P,  1.60f, 0.25f, 1.0f, vec3(0.90f, 1.30f, 0.80f));
        I += sunFlareGhostTerm(p, s, rS, P,  2.20f, 0.40f, 0.6f, vec3(1.25f, 0.75f, 1.00f));
    }
    return E * I;
}

// A pixel's solid angle over its tangent-plane area: cos^3 of the field angle.
float sunFlareCos3(vec2 p)
{
    float c = inversesqrt(1.0f + p.x * p.x + p.y * p.y);
    return c * c * c;
}

#endif
