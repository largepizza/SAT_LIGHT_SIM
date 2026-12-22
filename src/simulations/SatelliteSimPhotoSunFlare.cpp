// SatelliteSimPhotoSunFlare.cpp - photo mode: the Sun's flare for the instrument in use (issue_20261215_203855;
// docs/subsystems/photo-mode.md "The Sun in a frame").
//
// The Sun's disc is the scene render's (sat_sky.frag SKY_SENSOR: limb-darkened, in u, through the air, behind terrain,
// the Moon and the clouds). What the optics make of its light outside the disc is ONE model,
// shaders/include/sensor_sun_flare.glsl, written in the subset GLSL and C++ (glm) share: glslc compiles it into Live
// View's flare pass (sensor_sun_flare.vert / .frag), this file compiles it for the scene render an exposure and the
// meter read back. Here: the model's parameters from the instrument (sunFlareSetup: the iris's blades and stop, the
// spider's vanes, the struts, the roll, the bands' wavelengths), and the CPU pass over a scene render
// (sunFlareAddScene: the Sun's light measured from the disc the render drew, then the model at every pixel).
#include "SatelliteSimPhoto.h"

#include <thread>

using namespace satphoto;

namespace sunflare
{
using namespace glm; // the model's vec2 / vec3 / vec4 and built-ins
#include "../../shaders/include/sensor_sun_flare.glsl"
static_assert(sizeof(SunFlareParams) == sizeof(satphoto::SunFlarePC), "SunFlareParams is SunFlarePC (eight vec4)");
} // namespace sunflare

namespace
{
constexpr double kPiF = 3.14159265358979323846;
constexpr double kRadF = kPiF / 180.0;
// Scatter (sensor_sun_flare.glsl's header): a multi-coated lens's veiling glare 0.5 % (0.3 % a wing of shoulder 1 degree,
// 0.2 % a flat veil over the field); two aluminised mirrors with dust 1 %, shoulder 2 arcmin, no veil.
constexpr double kLensWingShare = 0.003, kLensWingShoulder = 1.0 * kRadF, kLensVeilShare = 0.002;
constexpr double kMirrorWingShare = 0.01, kMirrorWingShoulder = (2.0 / 60.0) * kRadF;
// The barrel is the stop wide open: the blades' polygon takes over within a third of a stop (N / N wide 1 .. 1.12).
constexpr double kBarrelToBlades = 1.12;
// The hood (a lens's own, a telescope's tube): the Sun's light reaches the optics whole while any of its disc is in the
// instrument's frame and not at all once its limb is 1.4 half fields out (representative: no hood is in the table).
constexpr double kOffFrameReach = 1.4;

double smooth01(double a, double b, double x)
{
    const double t = std::clamp((x - a) / (b - a), 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}
} // namespace

std::string SatelliteSim::PhotoState::sunFlareKey() const
{
    const photo::Instrument &I = cur();
    return I.id + '|' + std::to_string(I.apertureMm) + '|' + std::to_string(roll) + '|' + (sunFlare ? '1' : '0') + '|' + std::to_string(bin);
}

glm::dvec3 SatelliteSim::PhotoState::sunApparentEnu(const SatelliteSim &sim)
{
    // (sat_sky.frag SKY_SENSOR draws the disc through the same table: refrInfo.x > 1.5, z on; sun.x = its centre's refraction)
    const glm::dvec3 s = glm::normalize(glm::dvec3(sim.sunDirENU.x, sim.sunDirENU.y, sim.sunDirENU.z));
    const GpuRefraction &g = sim.refrGpu;
    if (g.info.x < 1.5f || g.info.z < 0.5f || !(std::abs(g.sun.x) < 0.1f)) return s;
    const glm::dvec3 up(0.0, 0.0, 1.0);
    const glm::dvec3 p = up - s * s.z;
    if (glm::length(p) < 1e-9) return s;
    const double r = g.sun.x;
    return glm::normalize(s * std::cos(r) + glm::normalize(p) * std::sin(r));
}

bool SatelliteSim::PhotoState::sunFlareSetup(const SatelliteSim &sim, const glm::dvec3 &sunCam, double tanX, double tanY, double pixAngle,
                                             double rotRad, SunFlarePC &out) const
{
    out = SunFlarePC{};
    if (!sunFlare || !(sunCam.z > 0.02) || !(tanX > 0.0) || !(tanY > 0.0)) return false;
    const double sx = sunCam.x / sunCam.z, sy = -sunCam.y / sunCam.z; // the tangent plane: x right, y down
    const double rS = (double)sim.sunAngRTrue;
    const photo::Instrument &I = cur();
    // The instrument's own frame (the whole sensor, tan of its half field along the sensor's axes): what a lens's veil
    // is spread over and what the hood / the tube is cut for, whatever part of it the image at hand holds (a crop, Live
    // View's target, a scene render with the window's margins). The Sun's limb nearest the axis, in half fields:
    const double fX = std::max(0.5 * (double)I.widthPx * I.pixelUm * 1e-3 / std::max(I.focalMm, 1e-6), 1e-9);
    const double fY = std::max(0.5 * (double)I.heightPx * I.pixelUm * 1e-3 / std::max(I.focalMm, 1e-6), 1e-9);
    const double cr = std::cos(rotRad), sr = std::sin(rotRad);
    const double ux = sx * cr + sy * sr, uy = -sx * sr + sy * cr; // the Sun along the sensor's axes
    const double edge = std::max((std::abs(ux) - rS) / fX, (std::abs(uy) - rS) / fY);
    // Past the reach the hood has all of the Sun's light: no pass.
    if (edge >= kOffFrameReach) return false;

    const int nb = std::clamp(bands(), 1, 3);
    double lam[3];
    for (int b = 0; b < 3; ++b) lam[b] = I.bands[(size_t)std::min(b, nb - 1)].lambdaNm * 1e-9;
    if (nb < 3) lam[1] = lam[2] = lam[0];
    const double D = std::max(I.apertureMm, 1e-3) * 1e-3, eps = std::clamp(I.obstruction, 0.0, 0.95);
    const double N = I.focalRatio(), Nw = I.fNumberWide();
    const bool lens = I.irisBlades > 2;

    // ── The straight edges and their arms: (angle in degrees from image +x towards +y, L / (4 pi^2 A) per arm) ──
    struct Arm
    {
        double deg, c;
    };
    std::vector<Arm> arms;
    auto addArm = [&](double deg, double c) {
        deg = std::fmod(std::fmod(deg, 360.0) + 360.0, 360.0);
        for (Arm &a : arms)
        {
            const double d = std::abs(std::remainder(a.deg - deg, 360.0));
            if (d < 0.05)
            {
                a.c += c;
                return;
            }
        }
        arms.push_back({deg, c});
    };
    double areaM2 = kPiF / 4.0 * D * D * (1.0 - eps * eps), edgeM = 0.0, ringPerimM = 0.0, blades = 0.0, spread = 0.0, bladeShare = 1.0;
    const double rotDeg = rotRad / kRadF;
    if (lens)
    {
        // A regular polygon inscribed in the aperture circle, a vertex at iris_rotation_deg (Instrument::psfOptics): the
        // iris belongs to the camera body, its star keeps its angle on the sensor whatever the roll.
        const int n = I.irisBlades;
        blades = n;
        edgeM = D * std::sin(kPiF / n);
        areaM2 = n / 8.0 * D * D * std::sin(2.0 * kPiF / n);
        for (int k = 0; k < n; ++k)
        {
            const double a = I.irisRotationDeg + (k + 0.5) * 360.0 / n + rotDeg;
            addArm(a, edgeM / (4.0 * kPiF * kPiF * areaM2));
            addArm(a + 180.0, edgeM / (4.0 * kPiF * kPiF * areaM2));
        }
        // The normals along one arc-shaped edge fan out over (2 pi / n) (N wide / N) / kSunFlareBladeArc (a box: its sigma).
        spread = (2.0 * kPiF / n) * std::min(Nw / std::max(N, 1e-6), 1.0) / (double)sunflare::kSunFlareBladeArc / std::sqrt(12.0);
        bladeShare = smooth01(1.0, kBarrelToBlades, N / std::max(Nw, 1e-6));
    }
    else
    {
        // A telescope: the spider's vanes and the struts belong to the tube, the sensor turns under them (+roll, as the
        // pupil PSF's kernels: SatelliteSimPhotoPsf.cpp). A vane or strut is two edges; its arms are across it.
        ringPerimM = kPiF * D * (1.0 + eps);
        const double rollDeg = roll + rotDeg;
        if (I.spiderVanes > 0)
        {
            const double Lv = 0.5 * D * (1.0 - eps);
            for (int k = 0; k < I.spiderVanes; ++k)
            {
                const double a = I.vaneRotationDeg + k * 360.0 / I.spiderVanes + rollDeg;
                addArm(a + 90.0, 2.0 * Lv / (4.0 * kPiF * kPiF * areaM2));
                addArm(a - 90.0, 2.0 * Lv / (4.0 * kPiF * kPiF * areaM2));
            }
            edgeM = std::max(edgeM, Lv);
        }
        for (const photo::PsfStrut &st : I.struts)
        {
            const double R = 0.5 * D, off = std::abs(st.offsetMm) * 1e-3, Ro = eps * R;
            double Ls = off < R ? 2.0 * std::sqrt(R * R - off * off) : 0.0;
            if (off < Ro) Ls -= 2.0 * std::sqrt(Ro * Ro - off * off);
            if (Ls <= 0.0) continue;
            addArm(st.normalDeg + rollDeg, 2.0 * Ls / (4.0 * kPiF * kPiF * areaM2));
            addArm(st.normalDeg + 180.0 + rollDeg, 2.0 * Ls / (4.0 * kPiF * kPiF * areaM2));
            edgeM = std::max(edgeM, Ls);
        }
    }
    // The presets' arms are evenly spaced (9 blades: 18 at 20 degrees; 8 blades, 4 vanes, Rubin's struts: pairs that
    // coincide); the model takes a count, the first arm's angle and one coefficient (their mean).
    double armC = 0.0, arm0 = 0.0;
    if (!arms.empty())
    {
        std::sort(arms.begin(), arms.end(), [](const Arm &a, const Arm &b) { return a.deg < b.deg; });
        arm0 = arms.front().deg;
        for (const Arm &a : arms) armC += a.c;
        armC /= (double)arms.size();
    }
    const double m = (double)arms.size();

    sunflare::SunFlareParams P{};
    P.sun = glm::vec4((float)sx, (float)sy, (float)rS, (float)pixAngle);
    const double omega = 4.0 * std::atan(fX * fY / std::sqrt(1.0 + fX * fX + fY * fY));
    // The hood: all of the Sun's light with any of the disc in the instrument's frame, none from kOffFrameReach half
    // fields out (the same in Live View and in an exposure, wherever the image at hand ends).
    const double offFade = 1.0 - smooth01(1.0, kOffFrameReach, edge);
    P.field = glm::vec4((float)tanX, (float)tanY, (float)(1.0 / std::max(omega, 1e-9)), (float)offFade);
    P.fan = glm::vec4((float)m, (float)(arm0 * kRadF), (float)spread, edgeM > 0.0 ? (float)(0.42 * 550e-9 / edgeM) : 0.0f);
    // Wide open the barrel's round edge throws the same light evenly: the arms' share (1 - bladeShare) goes to the ring.
    const double ringOfArms = (1.0 - bladeShare) * m * armC / (2.0 * kPiF);
    for (int b = 0; b < 3; ++b)
    {
        P.fanC[b] = (float)(bladeShare * armC * lam[b]);
        P.ringC[b] = (float)((ringPerimM / (4.0 * kPiF * kPiF * kPiF * areaM2) + ringOfArms) * lam[b]);
    }
    P.scatter = lens ? glm::vec4((float)kLensWingShare, (float)kLensWingShoulder, (float)kLensVeilShare, 0.0f)
                     : glm::vec4((float)kMirrorWingShare, (float)kMirrorWingShoulder, 0.0f, 0.0f);
    P.ghost = glm::vec4(lens ? 1.0f : 0.0f, (float)(1.0 / std::max(N, 1e-6)), (float)blades, (float)((I.irisRotationDeg + rotDeg) * kRadF));

    // The CPU's estimate of the Sun's light, for the part of the disc outside the frame (u sr; the whole Sun above the
    // air is pi): the Earth's limb, the Moon (a solar eclipse), the eye's Sun-line cloud (the scene pass's own cut: the
    // march stops at a transmittance of 0.01), the air as the stars' extinction. Terrain is not in it.
    double est = 0.0;
    if (offFade > 0.0)
    {
        const double obsR = sim.followActive ? sim.followRadiusM : (double)sim.obsEyeRadiusM();
        const double q = satphot::kEarthRadiusM / std::max(obsR, satphot::kEarthRadiusM);
        const double limbZ = obsR > satphot::kEarthRadiusM ? -std::sqrt(std::max(0.0, 1.0 - q * q)) : 0.0;
        const glm::dvec3 sunE = sunApparentEnu(sim);
        const double geom = smooth01(limbZ - rS, limbZ + rS, sunE.z);
        const double cloudT = std::clamp((double)sim.sunCloudTEased, 0.0, 1.0);
        const double cloud = cloudT * smooth01(0.02, 0.10, cloudT);
        double air = 1.0;
        if (geom > 0.0)
        {
            const double mag = atmExtinctionMag(glm::dvec3(0.0, 0.0, obsR), sunE, 0.0, extinction ? (double)sim.extinctionCoeff : 0.0);
            air = std::isfinite(mag) ? std::pow(10.0, -0.4 * mag) : 0.0;
        }
        est = kPiF * geom * std::clamp((double)sim.moonEclipseSolarObs, 0.0, 1.0) * cloud * air;
    }
    P.fallE = glm::vec4((float)est, (float)est, (float)est, (float)bladeShare);
    std::memcpy(&out, &P, sizeof(out));
    return true;
}

void SatelliteSim::PhotoState::sunFlareAddScene(const SatelliteSim &sim, float *rgba, uint32_t W, uint32_t H, const glm::dmat3 &V, double tanX,
                                                double tanY, const glm::dvec3 &sensorXEnu, std::vector<float> *added) const
{
    if (added) added->clear();
    sunFlareLast = nlohmann::json{{"on", sunFlare}, {"drawn", false}};
    if (!rgba || W < 2 || H < 2) return;
    const glm::dvec3 sE = sunApparentEnu(sim);
    const glm::dvec3 c = V * sE, cx = V * sensorXEnu;
    const double rot = (std::abs(cx.x) + std::abs(cx.y) > 1e-9) ? std::atan2(-cx.y, cx.x) : 0.0;
    SunFlarePC pc;
    if (!sunFlareSetup(sim, glm::dvec3(c.x, c.y, -c.z), tanX, tanY, 2.0 * tanY / (double)H, rot, pc)) return;
    sunflare::SunFlareParams P;
    std::memcpy(&P, &pc, sizeof(P));

    // ── The Sun's light as the render drew it: sum of (radiance - floor) x the pixel's solid angle over the disc ──
    const double sx = P.sun.x, sy = P.sun.y, rS = P.sun.z;
    const double tx = 2.0 * tanX / (double)W, ty = 2.0 * tanY / (double)H; // a pixel on the tangent plane
    const double half = rS * (1.0 + sx * sx + sy * sy);
    const int x0 = (int)std::floor(((sx - half) / tanX * 0.5 + 0.5) * W - 1.5), x1 = (int)std::ceil(((sx + half) / tanX * 0.5 + 0.5) * W + 1.5);
    const int y0 = (int)std::floor(((sy - half) / tanY * 0.5 + 0.5) * H - 1.5), y1 = (int)std::ceil(((sy + half) / tanY * 0.5 + 0.5) * H + 1.5);
    const glm::dvec3 dS = glm::normalize(glm::dvec3(sx, sy, 1.0));
    double E[3] = {0, 0, 0}, peak = 0.0;
    // An eclipsed Sun is a crescent: near it the wings are those of its lit parts, not of a full disc about the Sun's centre
    // (that put the glare's peak in the middle of the Moon's face). The parts: a grid over the disc, each with its own light,
    // centroid and size. (Live View's shader keeps the one source.)
    constexpr int kParts = 9;
    struct Part
    {
        double e[3] = {0, 0, 0}, w = 0, x = 0, y = 0, rr = 0;
    };
    std::vector<Part> parts;
    const double partsK = smooth01(0.0, 0.3, 1.0 - std::clamp((double)sim.moonEclipseSolarObs, 0.0, 1.0));
    if (partsK > 0.0) parts.resize(kParts * kParts);
    size_t nDisc = 0, nIn = 0;
    // (A disc far larger than the frame is sampled on at most ~512 steps a side: the sum's weight follows the step.)
    const int step = std::max(1, std::max(x1 - x0, y1 - y0) / 512);
    for (int y = y0; y < y1; y += step)
        for (int x = x0; x < x1; x += step)
        {
            const double px = ((x + 0.5) / W * 2.0 - 1.0) * tanX, py = ((y + 0.5) / H * 2.0 - 1.0) * tanY;
            const bool onDisc = glm::length(glm::normalize(glm::dvec3(px, py, 1.0)) - dS) < rS;
            if (onDisc) ++nDisc;
            if (x < 0 || y < 0 || x >= (int)W || y >= (int)H) continue;
            if (onDisc) ++nIn;
            const float *p = &rgba[((size_t)y * W + x) * 4];
            const double q = 1.0 + px * px + py * py, dOm = tx * ty * step * step / (q * std::sqrt(q));
            Part *part = nullptr;
            if (!parts.empty())
            {
                const int gx = std::clamp((int)(((px - sx) / half * 0.5 + 0.5) * kParts), 0, kParts - 1);
                const int gy = std::clamp((int)(((py - sy) / half * 0.5 + 0.5) * kParts), 0, kParts - 1);
                part = &parts[(size_t)(gy * kParts + gx)];
            }
            for (int k = 0; k < 3; ++k)
            {
                const double L = std::isfinite(p[k]) ? std::max((double)p[k] - (double)sunflare::kSunFlareFloorU, 0.0) : 0.0;
                E[k] += L * dOm;
                peak = std::max(peak, L);
                if (!part) continue;
                const double e = L * dOm;
                part->e[k] += e;
                part->w += e;
                part->x += e * px;
                part->y += e * py;
                part->rr += e * (px * px + py * py);
            }
        }
    const double outShare = nDisc > 0 ? 1.0 - (double)nIn / (double)nDisc : 1.0;
    const double measured[3] = {E[0], E[1], E[2]};
    for (int k = 0; k < 3; ++k) E[k] = (E[k] + (double)P.fallE[k] * outShare) * (double)P.field.w;
    const glm::vec3 Ev((float)E[0], (float)E[1], (float)E[2]);
    sunFlareLast = nlohmann::json{{"on", true},
                                  {"drawn", false},
                                  {"sun_px", {(sx / tanX * 0.5 + 0.5) * W, (sy / tanY * 0.5 + 0.5) * H}},
                                  {"sun_radius_px", rS / ty},
                                  {"disc_peak_u", peak > 0.0 ? peak + (double)sunflare::kSunFlareFloorU : 0.0},
                                  {"measured_u_sr", {measured[0], measured[1], measured[2]}},
                                  {"measured_over_clear_sun", {measured[0] / kPiF, measured[1] / kPiF, measured[2] / kPiF}},
                                  {"disc_in_frame", 1.0 - outShare},
                                  {"estimate_u_sr", (double)P.fallE.x},
                                  {"hood_share", (double)P.field.w},
                                  {"sun_line_cloud_t", (double)sim.sunCloudTEased},
                                  {"light_u_sr", {E[0], E[1], E[2]}},
                                  {"parts", parts.empty() ? 0 : (int)std::count_if(parts.begin(), parts.end(), [](const Part &q) { return q.w > 0.0; })},
                                  {"arms", (int)std::lround(P.fan.x)},
                                  {"arm0_deg", (double)P.fan.y / kRadF},
                                  {"arm_spread_sigma_deg", (double)P.fan.z / kRadF},
                                  {"blade_share", (double)P.fallE.w},
                                  {"ghosts", P.ghost.x > 0.5f},
                                  {"f_number", cur().focalRatio()}};
    if (!(std::max(E[0], std::max(E[1], E[2])) > 0.0)) return;

    // The parts as sources of the same model: a uniform disc's radius is sqrt(2) x its rms, and a part is never sharper than
    // its own pixels. The ghosts stay the whole Sun's (they are images of the stop).
    std::vector<std::pair<sunflare::SunFlareParams, glm::vec3>> lit;
    sunflare::SunFlareParams ghostsOnly = P;
    ghostsOnly.ringC = glm::vec4(0.0f);
    ghostsOnly.fan.x = 0.0f;
    ghostsOnly.scatter = glm::vec4(0.0f);
    for (const Part &q : parts)
    {
        if (!(q.w > 0.0)) continue;
        const double cxp = q.x / q.w, cyp = q.y / q.w, var = std::max(q.rr / q.w - cxp * cxp - cyp * cyp, 0.0);
        sunflare::SunFlareParams Q = P;
        Q.sun.x = (float)cxp;
        Q.sun.y = (float)cyp;
        Q.sun.z = (float)std::sqrt(std::max(2.0 * var, 0.05 * rS * rS) + tx * tx); // (0.22 rS = a cell: with less the arms of neighbours show as stripes)
        Q.ghost.x = 0.0f;
        lit.push_back({Q, glm::vec3((float)(q.e[0] * P.field.w), (float)(q.e[1] * P.field.w), (float)(q.e[2] * P.field.w))});
    }
    const bool useParts = !lit.empty() && outShare <= 0.0;

    // ── The model at every pixel (the same code as sensor_sun_flare.frag) ──
    if (added) added->assign((size_t)W * H * 3, 0.0f);
    const size_t nt = std::clamp<size_t>(std::thread::hardware_concurrency(), 1, 8);
    std::vector<double> sums(nt, 0.0);
    auto rows = [&](size_t t, uint32_t ya, uint32_t yb) {
        double s = 0.0;
        for (uint32_t y = ya; y < yb; ++y)
            for (uint32_t x = 0; x < W; ++x)
            {
                const glm::vec2 p((float)(((x + 0.5) / W * 2.0 - 1.0) * tanX), (float)(((y + 0.5) / H * 2.0 - 1.0) * tanY));
                glm::vec3 u = sunflare::sunFlareU(p, Ev, P);
                if (useParts)
                {
                    const double d = std::hypot((double)p.x - sx, (double)p.y - sy) / rS;
                    const float k = (float)(partsK * (1.0 - smooth01(5.0, 9.0, d)));
                    if (k > 0.0f)
                    {
                        glm::vec3 v = sunflare::sunFlareU(p, Ev, ghostsOnly);
                        for (const auto &q : lit) v += sunflare::sunFlareU(p, q.second, q.first);
                        u = glm::mix(u, v, k);
                    }
                }
                float *o = &rgba[((size_t)y * W + x) * 4];
                for (int k = 0; k < 3; ++k)
                {
                    const float v = std::isfinite(u[k]) ? std::max(u[k], 0.0f) : 0.0f;
                    o[k] += v;
                    if (added) (*added)[((size_t)y * W + x) * 3 + k] = v;
                }
                s += (double)u.y * (double)sunflare::sunFlareCos3(p);
            }
        sums[t] = s;
    };
    {
        std::vector<std::thread> th;
        const uint32_t chunk = (H + (uint32_t)nt - 1) / (uint32_t)nt;
        for (size_t t = 0; t < nt; ++t)
        {
            const uint32_t ya = std::min(H, (uint32_t)t * chunk), yb = std::min(H, ya + chunk);
            if (ya < yb) th.emplace_back(rows, t, ya, yb);
        }
        for (std::thread &t : th) t.join();
    }
    double inFrame = 0.0;
    for (double s : sums) inFrame += s;
    sunFlareLast["drawn"] = true;
    // The flare's light inside the frame over the Sun's own (band 1): what the optics took out of the disc and kept in view.
    sunFlareLast["flare_over_sun_in_frame"] = E[1] > 0.0 ? inFrame * tx * ty / E[1] : 0.0;
}
