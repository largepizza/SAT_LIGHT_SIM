// SatelliteSimPhotoSceneHook.cpp — the rendered scene inside a photo-mode exposure (2026-12-12).
// docs/subsystems/photo-mode.md "The scene in an exposure".
//
// An exposure's smooth light is the scene render of SatelliteSimPhotoScene.cpp (linear radiance in u), resampled onto
// the target and added through the image layers (PhotoState::layerCreate / layerAddRect), so the viewfinder, `sensor
// stats`, the frame hooks and the exports all hold it. The flat sensor_bg background is not drawn on top: the render
// carries the same model (sat_sky.frag SKY_SENSOR) for sky rays, behind the clouds' transmittance.
//
// One exposure takes one render, or two when the ground and the sky move against each other on the sensor by more
// than kSceneSplitPx over the exposure: the second leaves the Milky Way and the zodiacal light out, and the
// difference of the two is the light that is fixed to the SKY; the rest is fixed to the GROUND (air, clouds, terrain,
// sea, city lights, aurora, the model background). Each part is rastered through the sensor's axes at up to
// kSceneMaxKeys instants of the exposure and added per batch as whole-pixel stamps along its own drift: under a fixed
// mount the ground's part is one add and the sky's is smeared, under equatorial tracking the other way round.
//
// The render's alpha (terrain / sea distance, or minus the clouds' transmittance) is the point sources' occlusion
// mask: PhotoState::sceneTransmit, asked by direction, so it holds under any tracking mode.
#include "SatelliteSimPhoto.h"

#include <thread>

using namespace satphoto;

namespace
{
constexpr int kSceneMaxKeys = 8;                // rasters of one part per exposure
constexpr double kSceneKeyTolPx = 3.0;          // a key is remade when a corner is this far from where its stamps put it
constexpr double kSceneSplitPx = 24.0;          // ground against sky at the target's centre, over the exposure
constexpr double kSceneStampPixels = 1.2e9;     // target pixels one part's stamps may write per exposure
constexpr uint32_t kSceneSkyFlags = 4u | 8u;    // SatelliteSim::kPhotoSceneNoMilkyWay | kPhotoSceneNoZodiacal (private there)

double hookNowMs()
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
glm::dvec3 toEnu(const ObsFrame &f, const glm::dvec3 &d) { return glm::dvec3(glm::dot(d, f.ex), glm::dot(d, f.ey), glm::dot(d, f.ez)); }
glm::dvec3 fromEnu(const ObsFrame &f, const glm::dvec3 &e) { return f.ex * e.x + f.ey * e.y + f.ez * e.z; }
// ENU-from-ECI as a matrix (rows = the observer's east, north, up).
glm::dmat3 enuRows(const ObsFrame &f) { return glm::transpose(glm::dmat3(f.ex, f.ey, f.ez)); }
} // namespace

struct SatelliteSim::PhotoState::SceneHook
{
    enum class Phase { Off, Want, Render, Ready, Failed };
    Phase phase = Phase::Off;
    std::string status = "off", note;

    // The plan and the renders
    bool split = false, reused = false;
    bool mwCounts = false;     // the Milky Way is the counts' unresolved starlight (added below), not the render's panorama
    double starlightMs = 0.0;
    SatelliteSim::PhotoSceneRequest rq;
    uint32_t baseFlags = 0;
    int pass = 0, waited = 0, renders = 0;
    double tWant = 0.0, renderMs = 0.0, rasterMs = 0.0, msPerFrame = 0.0;
    int frames = 0;
    float preGain = 1.0f;
    uint32_t W = 0, H = 0;
    std::vector<float> ground; // W x H x 4: rgb in u (all the light, or the ground's part when split), a = the mask
    std::vector<float> skyPx;  // split: W x H x 4, rgb = the light fixed to the sky BEFORE terrain and clouds (a unused)
    // The Sun's flare as it was added to `ground` (W x H x 3, u; SatelliteSimPhotoSunFlare.cpp) and what it was made for
    // (sunFlareKey): a kept render whose instrument, stop or roll changed gets it taken out and made again.
    std::vector<float> flareU;
    std::string flareKey;
    glm::dmat3 V{1.0};         // ENU -> the render camera's axes
    double tanX = 1.0, tanY = 1.0;
    double tRender = 0.0;      // sim time of the render: its sky directions are ENU at this instant
    ObsFrame fRender;
    glm::dvec3 obsU{0.0, 0.0, 1.0};
    double obsR = 0.0;
    double coverage = 1.0;     // of the target's sample points over the exposure, the share inside the render
    double relDriftPx = 0.0;   // ground against sky at the centre over the exposure
    double centreRate[3] = {0, 0, 0}, centreU = 0.0, centreMag = 99.0;

    struct Tile
    {
        int id = -1, x0 = 0, y0 = 0, w = 0, h = 0; // in the padded raster
    };
    struct Part
    {
        bool sky = false, isStatic = false, addedOnce = false;
        glm::dvec3 anchor{0.0};  // the direction at the target's centre at mid-exposure: ENU (ground) or ECI (sky)
        int keys = 1, curKey = -1, pad = 0;
        double keyX = 0.0, keyY = 0.0;
        double pathPx = 0.0, residualPx = 0.0, clipPx = 0.0;
        std::vector<Tile> tiles;
        uint32_t rasters = 0, stamps = 0;
    };
    std::vector<Part> parts;
    uint32_t partsGen = 0;       // PhotoState::layersGen of `parts`
    std::vector<Part> keptParts; // a video: the last exposure's still layers (videoRun), taken by makeReady when they hold
    mutable uint64_t occluded = 0, dimmed = 0, hazed = 0;
    double waterFrac = 0.0, waterS2 = 0.0, waterH = 0.0; // the share of the render that is water; medians: its slope variance,
                                                         // the eye's height over it (m) (scanWater)
    void scanWater();
    // The clearest sky pixel's transmittance: the clouds-v2 fog / dust layer alone where any of the field is clear of
    // cloud (it is in the march's transmittance at coverage 0: 0.990 from Mauna Kea, 0.947 over Phoenix). 1 = no sky.
    double clearT = 1.0;
    mutable double maskT = std::numeric_limits<double>::quiet_NaN();
    mutable glm::dmat3 maskM{1.0};

    // The render's pixel of a camera-space direction; false behind the camera.
    bool pixel(const glm::dvec3 &c, double &x, double &y) const
    {
        if (c.z >= -1e-9) return false;
        x = ((c.x / -c.z) / tanX * 0.5 + 0.5) * W;
        y = ((-c.y / -c.z) / tanY * 0.5 + 0.5) * H;
        return true;
    }
    bool inside(double x, double y) const { return x >= 0.0 && y >= 0.0 && x <= (double)W && y <= (double)H; }
    // Bilinear rgb at a render pixel (centre of pixel i = i + 0.5); zero outside.
    void sampleRgb(const float *src, double x, double y, float out[3]) const
    {
        out[0] = out[1] = out[2] = 0.0f;
        if (!inside(x, y)) return;
        const double fx = x - 0.5, fy = y - 0.5;
        const int x0 = std::clamp((int)std::floor(fx), 0, (int)W - 1), y0 = std::clamp((int)std::floor(fy), 0, (int)H - 1);
        const int x1 = std::min(x0 + 1, (int)W - 1), y1 = std::min(y0 + 1, (int)H - 1);
        const float tx = (float)std::clamp(fx - x0, 0.0, 1.0), ty = (float)std::clamp(fy - y0, 0.0, 1.0);
        const float *a = &src[((size_t)y0 * W + x0) * 4], *b = &src[((size_t)y0 * W + x1) * 4];
        const float *c = &src[((size_t)y1 * W + x0) * 4], *d = &src[((size_t)y1 * W + x1) * 4];
        for (int k = 0; k < 3; ++k)
        {
            const float v = (a[k] * (1 - tx) + b[k] * tx) * (1 - ty) + (c[k] * (1 - tx) + d[k] * tx) * ty;
            out[k] = std::isfinite(v) ? v : 0.0f;
        }
    }
    const float *srcOf(const Part &p) const { return p.sky ? skyPx.data() : ground.data(); }
};

bool SatelliteSim::PhotoState::scenePending() const
{
    return scene && (scene->phase == SceneHook::Phase::Want || scene->phase == SceneHook::Phase::Render);
}

bool SatelliteSim::PhotoState::sceneReused() const
{
    return scene && scene->phase == SceneHook::Phase::Ready && scene->reused;
}

double SatelliteSim::PhotoState::sceneAgeS(double t) const
{
    return scene && scene->W > 0 && !scene->ground.empty() ? t - scene->tRender : 1e30;
}

bool SatelliteSim::PhotoState::sceneOwnsSky() const
{
    return scene && scene->phase == SceneHook::Phase::Ready;
}

// begin(): every layer is gone (layersReset). This exposure waits for a render when the scene is wanted.
void SatelliteSim::PhotoState::sceneBegin(SatelliteSim &sim)
{
    if (!scene) scene = std::make_shared<SceneHook>();
    SceneHook &S = *scene;
    if (S.phase == SceneHook::Phase::Render && sim.photoSceneBusy()) sim.photoSceneFinish(); // an exposure restarted mid-render
    for (SceneHook::Part &p : S.keptParts)
        for (SceneHook::Tile &t : p.tiles) layerRelease(t.id);
    S.keptParts.clear();
    if (videoKeep(S.partsGen)) S.keptParts.swap(S.parts); // (begin() left the layers)
    S.parts.clear();
    S.partsGen = layersGen;
    S.note.clear();
    S.reused = false;
    S.renders = 0;
    S.renderMs = S.rasterMs = 0.0;
    S.occluded = S.dimmed = S.hazed = 0;
    S.maskT = std::numeric_limits<double>::quiet_NaN();
    S.coverage = 1.0;
    S.centreRate[0] = S.centreRate[1] = S.centreRate[2] = 0.0;
    S.centreU = 0.0;
    S.centreMag = 99.0;
    if (sceneWanted())
    {
        S.phase = SceneHook::Phase::Want;
        S.status = "waiting";
    }
    else
    {
        S.phase = SceneHook::Phase::Off;
        S.status = !wantScene ? "off" : !wantSky ? "off (bg=0)" : "off (a set sky brightness)";
    }
}

// The render's u is in the Sun's colour (1 u = a white diffuser under the Sun above the air) and the hook turns a band's
// u into electrons with the Sun's factor in that band (sceneAddBatch, the centre's rate). The background's terms get
// their own colour over the Sun's here, so each lands its band's level: (f_term / f_sun) per band; a mono sensor's one
// band in all three channels (the hook takes the luminance, which is then that ratio).
void SatelliteSim::photoSceneSkyTint(glm::vec4 out[4]) const
{
    for (int i = 0; i < 4; ++i) out[i] = glm::vec4(1.0f);
    if (!photo_) return;
    const PhotoState &P = *photo_;
    P.skyColourRefresh(*this);
    static const int kTerm[4] = {photo::kSkyNatural, photo::kSkyCity, photo::kSkyMoon, photo::kSkyBeam};
    const int nb = P.bands();
    for (int i = 0; i < 4; ++i)
        for (int c = 0; c < 3; ++c)
        {
            const int b = nb >= 3 ? c : 0;
            out[i][c] = (float)(P.skyFac[kTerm[i]][b] / std::max(P.sunFac[b], 1e-9));
        }
}

glm::vec3 SatelliteSim::cityGlowTint() const
{
    const glm::vec2 cell(std::round(obsLatDeg * 4.0f) / 4.0f, std::round(obsLonDeg * 4.0f) / 4.0f);
    if (cell != cityGlowCell_ || cityLampColour != cityGlowReal_)
    {
        cityGlowCell_ = cell;
        cityGlowReal_ = cityLampColour;
        double rgb[3], lrgb[3];
        photo::LampMix mix = photo::lampMixAt((double)cell.x, (double)cell.y);
        mix.real = (double)cityLampColour;
        photo::cityGlowRgb(mix, rgb);
        photo::cityLampMixRgb(mix, lrgb);
        cityGlowTint_ = glm::vec3((float)rgb[0], (float)rgb[1], (float)rgb[2]);
        cityLampTint_ = glm::vec3((float)lrgb[0], (float)lrgb[1], (float)lrgb[2]);
        cityLampMix_ = glm::vec2((float)mix.led, (float)mix.cool);
    }
    return cityGlowTint_;
}

glm::vec3 SatelliteSim::cityLampTint() const
{
    (void)cityGlowTint(); // the same cell and cache
    return cityLampTint_;
}

glm::vec2 SatelliteSim::cityLampMix() const
{
    (void)cityGlowTint(); // the same cell and cache
    return cityLampMix_;
}

void SatelliteSim::photoScenePoll(VulkanContext &ctx)
{
    if (!photo_) return;
    photo_->livePoll(*this, ctx);  // GPU Live View 32x24 meter -> satphoto::meter() + live aperture/ISO AE
    photo_->meterPoll(*this, ctx); // the light meter (SatelliteSimPhotoMeter.cpp): first, so it yields to an exposure's render
    photo_->scenePoll(*this, ctx);
    photo_->eyeHoldTick(photo_->scenePending() || photo_->meterPending()); // the held copy goes when nothing is awaited
}

void SatelliteSim::PhotoState::scenePoll(SatelliteSim &sim, VulkanContext &ctx)
{
    if (!scene) return;
    SceneHook &S = *scene;
    using Phase = SceneHook::Phase;
    if (S.phase != Phase::Want && S.phase != Phase::Render) return;
    if (!exposing)
    {
        // The exposure went away (a clear, a resize) while a render ran: give the view back.
        if (S.phase == Phase::Render && sim.photoSceneBusy()) sim.photoSceneFinish();
        S.phase = Phase::Off;
        S.status = "off";
        return;
    }
    const double T = tEnd - t0, tm = t0 + 0.5 * T;
    const double f = focalPx(), cx = centreX(), cy = centreY();
    auto dirOf = [&](const Basis &B, double x, double y) {
        return glm::normalize(B.z + B.x * ((x - cx) / f) - B.y * ((y - cy) / f));
    };
    // The target's sample points over the exposure, as ENU directions: the ground's part sees ENU at each time,
    // the sky's part ENU at the render's instant.
    auto samples = [&](bool withSky, const ObsFrame &fR, std::vector<glm::dvec3> &out) {
        out.clear();
        for (int it = 0; it <= 4; ++it)
        {
            const double t = t0 + T * it / 4.0;
            const Basis B = basisAt(t);
            const ObsFrame F = obsFrameAt(obsU, obsR, t);
            for (int gy = 0; gy <= 4; ++gy)
                for (int gx = 0; gx <= 6; ++gx)
                {
                    const glm::dvec3 d = dirOf(B, tw * gx / 6.0, th * gy / 4.0);
                    out.push_back(toEnu(F, d));
                    if (withSky) out.push_back(toEnu(fR, d));
                }
        }
    };
    auto coverageOf = [&](const std::vector<glm::dvec3> &pts) {
        size_t in = 0;
        for (const glm::dvec3 &e : pts)
        {
            double x, y;
            if (S.pixel(S.V * e, x, y) && S.inside(x, y)) ++in;
        }
        return pts.empty() ? 1.0 : (double)in / (double)pts.size();
    };
    // Once the render(s) are in: the two parts' plans, the centre's rate, the coverage.
    auto makeReady = [&]() {
        // The Sun's flare for the instrument as it is set (issue_20261215_203855): the optics' share of the light of the
        // disc the render drew, added to the part that rides with the ground (the Sun is in no exposure long enough to
        // drift). The meter adds the same to the render it reads.
        {
            const std::string key = sunFlareKey();
            if (!S.reused || key != S.flareKey)
            {
                if (S.reused && S.flareU.size() == (size_t)S.W * S.H * 3)
                    for (size_t i = 0, n = (size_t)S.W * S.H; i < n; ++i)
                        for (int k = 0; k < 3; ++k) S.ground[i * 4 + k] -= S.flareU[i * 3 + k];
                sunFlareAddScene(sim, S.ground.data(), S.W, S.H, S.V, S.tanX, S.tanY, toEnu(obsFrameAt(obsU, obsR, tm), basisAt(tm).x), &S.flareU);
                S.flareKey = key;
            }
        }
        S.parts.clear();
        S.parts.resize(S.split ? 2 : 1);
        if (S.split) S.parts[1].sky = true;
        const Basis Bm = basisAt(tm);
        const glm::dvec3 dC = dirOf(Bm, 0.5 * tw, 0.5 * th);
        const double padMax = std::floor(0.25 * std::min(tw, th));
        for (SceneHook::Part &p : S.parts)
        {
            p.anchor = p.sky ? dC : toEnu(obsFrameAt(obsU, obsR, tm), dC);
            auto pos = [&](const glm::dvec3 &a, double t, double &x, double &y) {
                const glm::dvec3 e = p.sky ? a : fromEnu(obsFrameAt(obsU, obsR, t), a);
                return pixelOf(basisAt(t), e, x, y);
            };
            double xm = 0, ym = 0, xp = 0, yp = 0, maxDev = 0.0;
            bool ok = pos(p.anchor, tm, xm, ym);
            p.pathPx = 0.0;
            for (int i = 0; i <= 32 && ok; ++i)
            {
                double x, y;
                ok = pos(p.anchor, t0 + T * i / 32.0, x, y);
                if (i > 0) p.pathPx += std::hypot(x - xp, y - yp);
                maxDev = std::max(maxDev, std::max(std::abs(x - xm), std::abs(y - ym)));
                xp = x, yp = y;
            }
            // What a pure shift leaves at the corners (the field's turn about the centre) over the exposure.
            double E = 0.0, xa = 0, ya = 0, xb = 0, yb = 0;
            ok = ok && pos(p.anchor, t0, xa, ya) && pos(p.anchor, tEnd, xb, yb);
            for (int c = 0; c < 4 && ok; ++c)
            {
                const glm::dvec3 dc = dirOf(Bm, (c & 1) ? (double)tw : 0.0, (c & 2) ? (double)th : 0.0);
                const glm::dvec3 a = p.sky ? dc : toEnu(obsFrameAt(obsU, obsR, tm), dc);
                double x0, y0, x1, y1;
                if (!pos(a, t0, x0, y0) || !pos(a, tEnd, x1, y1)) continue;
                E = std::max(E, std::hypot((x1 - x0) - (xb - xa), (y1 - y0) - (yb - ya)));
            }
            if (!ok)
            {
                // The part leaves the sensor's front half during the exposure (a satellite-rate sweep): the most keys.
                p.isStatic = false;
                p.keys = kSceneMaxKeys;
                p.pathPx = std::max(p.pathPx, 1.0);
                p.residualPx = -1.0;
                continue;
            }
            p.isStatic = maxDev < 0.5 && E < 0.5;
            p.keys = p.isStatic ? 1
                                : std::clamp((int)std::ceil(std::max(E / (2.0 * kSceneKeyTolPx), p.pathPx / (2.0 * padMax))), 1, kSceneMaxKeys);
            p.residualPx = p.isStatic ? E : E / (2.0 * p.keys);
        }
        // A video's next exposure from the same render: a part still on the sensor (a fixed mount) keeps the layer it was
        // rastered into (the raster and its upload were most of a one-second exposure's cost).
        if (S.reused && S.keptParts.size() == S.parts.size())
            for (size_t i = 0; i < S.parts.size(); ++i)
            {
                SceneHook::Part &p = S.parts[i], &q = S.keptParts[i];
                if (!p.isStatic || !q.isStatic || p.sky != q.sky || q.tiles.empty() || p.sky || glm::length(p.anchor - q.anchor) > 1e-7) continue;
                p.tiles.swap(q.tiles);
                p.curKey = 0;
                p.pad = q.pad;
                p.keyX = q.keyX;
                p.keyY = q.keyY;
            }
        for (SceneHook::Part &p : S.keptParts)
            for (SceneHook::Tile &t : p.tiles) layerRelease(t.id);
        S.keptParts.clear();
        // The centre: electrons per pixel per second of both parts at mid-exposure (a 5 x 5 render-pixel mean).
        const photo::Instrument &I = cur();
        const int nb = bands();
        const ObsFrame Fm = obsFrameAt(obsU, obsR, tm);
        double rgb[3] = {0, 0, 0};
        for (const SceneHook::Part &p : S.parts)
        {
            double x, y;
            if (!S.pixel(S.V * toEnu(p.sky ? S.fRender : Fm, dC), x, y)) continue;
            for (int dy = -2; dy <= 2; ++dy)
                for (int dx = -2; dx <= 2; ++dx)
                {
                    float v[3];
                    S.sampleRgb(S.srcOf(p), x + dx, y + dy, v);
                    for (int k = 0; k < 3; ++k) rgb[k] += v[k] / 25.0; // (the sky's part before terrain and clouds)
                }
        }
        S.centreU = 0.2126 * rgb[0] + 0.7152 * rgb[1] + 0.0722 * rgb[2];
        S.centreMag = S.centreU > 0.0 ? SatelliteSim::kPhotoSceneUnitMag - 2.5 * std::log10(S.centreU) : 99.0;
        skyColourRefresh(sim);
        for (int b = 0; b < nb; ++b) // u is the Sun's colour: x the Sun's factor in the band (photoSceneSkyTint)
            S.centreRate[b] = (nb >= 3 ? rgb[b] : S.centreU) * I.skyElectronsPerPxSec(SatelliteSim::kPhotoSceneUnitMag, b, bin) * sunFac[b];
        std::vector<glm::dvec3> pts;
        samples(S.split, S.fRender, pts);
        S.coverage = coverageOf(pts);
        if (!S.reused)
        {
            S.scanWater();
            sceneWaterLand = sim.waterLandNow_ >= 0.5f;
        }
        S.phase = Phase::Ready;
        S.status = S.reused ? "ready (the last render again)" : "ready";
        S.renderMs = hookNowMs() - S.tWant;
    };

    // The background the exposure will have, over the target's field at mid-exposure (9 x 7 points): the render's
    // light (+ the starlight not yet added to it), in electrons per pixel per second. Its sky points' lowest tenth
    // and median go to the star provider's limit (skyBg*), and the deferred star list is built (skyFinish): the
    // limit, the cut and the starlight table are then the frame's own, before the starlight is added below.
    auto refineLimit = [&](bool starlightInImage) {
        const photo::Instrument &I = cur();
        const int nb = bands();
        const Basis Bm = basisAt(tm);
        const ObsFrame Fm = obsFrameAt(obsU, obsR, tm);
        const double kExt = extinction ? (double)sim.extinctionCoeff : 0.0;
        skyColourRefresh(sim);
        std::vector<double> skyV[3], allV[3];
        size_t nIn = 0, nSky = 0;
        for (int gy = 0; gy < 7; ++gy)
            for (int gx = 0; gx < 9; ++gx)
            {
                const glm::dvec3 d = dirOf(Bm, tw * (gx + 0.5) / 9.0, th * (gy + 0.5) / 7.0);
                double x, y;
                if (!S.pixel(S.V * toEnu(Fm, d), x, y) || !S.inside(x, y)) continue;
                ++nIn;
                const int xi = std::clamp((int)std::floor(x), 0, (int)S.W - 1), yi = std::clamp((int)std::floor(y), 0, (int)S.H - 1);
                const float a = S.ground[((size_t)yi * S.W + xi) * 4 + 3];
                const double Tm = a > 0.0f ? 0.0 : std::clamp(-(double)a, 0.0, 1.0);
                float v[3];
                S.sampleRgb(S.ground.data(), x, y, v);
                double rgb[3] = {v[0], v[1], v[2]};
                if (S.split && !S.skyPx.empty())
                {
                    double xs, ys;
                    if (S.pixel(S.V * toEnu(S.fRender, d), xs, ys))
                    {
                        S.sampleRgb(S.skyPx.data(), xs, ys, v);
                        for (int k = 0; k < 3; ++k) rgb[k] += v[k] * Tm;
                    }
                }
                if (S.mwCounts && !starlightInImage && Tm > 0.0)
                {
                    double u[3];
                    starlightAt(d, u);
                    const double ext = std::pow(10.0, -0.4 * atmExtinctionMag(Fm.obsEci, d, 0.0, kExt));
                    for (int k = 0; k < 3; ++k) rgb[k] += u[k] * ext * Tm;
                }
                const double lumU = 0.2126 * rgb[0] + 0.7152 * rgb[1] + 0.0722 * rgb[2];
                for (int b = 0; b < nb && b < 3; ++b)
                {
                    // u is the Sun's colour: x the Sun's factor, as the exposure (sceneAddBatch) and centreRate take it.
                    const double r = std::max(nb >= 3 ? rgb[b] : lumU, 0.0) * I.skyElectronsPerPxSec(SatelliteSim::kPhotoSceneUnitMag, b, bin) * sunFac[b];
                    allV[b].push_back(r);
                    if (a <= 0.0f) skyV[b].push_back(r);
                }
                if (a <= 0.0f) ++nSky;
            }
        if (nIn < 8) return; // (the render does not hold the field: the model stays)
        for (int b = 0; b < nb && b < 3; ++b)
        {
            std::vector<double> &w = nSky >= 5 ? skyV[b] : allV[b];
            std::sort(w.begin(), w.end());
            skyBgLow[b] = w[(size_t)(0.1 * (w.size() - 1))];
            skyBgMedian[b] = w[w.size() / 2];
        }
        skyBgSkyFraction = (double)nSky / (double)nIn;
        skyBgValid = true;
        skyBegin(sim, true);
    };

    if (S.phase == Phase::Want)
    {
        // With the viewfinder off the eye's picture is held over the render: this frame's is copied first (one frame).
        if (eyeHoldRequest(ctx)) return;
        S.tWant = hookNowMs();
        const bool reuse = sceneReuseNext;
        sceneReuseNext = false;
        const double tNow = (double)sim.simDayJ2000 * 86400.0 + sim.simSecInDay;
        const ObsFrame fNow = obsFrameAt(obsU, obsR, tNow);
        // Ground against sky at the target's centre over the exposure.
        const Basis B0 = basisAt(t0), Bm = basisAt(tm), B1 = basisAt(tEnd);
        const glm::dvec3 dC = dirOf(Bm, 0.5 * tw, 0.5 * th);
        const glm::dvec3 gC = toEnu(obsFrameAt(obsU, obsR, tm), dC);
        double sx0, sy0, sx1, sy1, gx0, gy0, gx1, gy1;
        const bool okD = pixelOf(B0, dC, sx0, sy0) && pixelOf(B1, dC, sx1, sy1) &&
                         pixelOf(B0, fromEnu(obsFrameAt(obsU, obsR, t0), gC), gx0, gy0) &&
                         pixelOf(B1, fromEnu(obsFrameAt(obsU, obsR, tEnd), gC), gx1, gy1);
        S.relDriftPx = okD ? std::hypot((gx1 - gx0) - (sx1 - sx0), (gy1 - gy0) - (sy1 - sy0)) : 1e9;
        // The Milky Way: the starlight the exposure does not draw as stars (starlightAt, added to the render below),
        // and then the render leaves the eye's panorama out; without the count table, the panorama.
        const bool mwCounts = sceneMilkyWay && starlightReady();
        S.baseFlags = (sceneMilkyWay ? SatelliteSim::kPhotoSceneMirrorSky : 0u) |
                      ((sceneMilkyWay && !mwCounts) ? 0u : SatelliteSim::kPhotoSceneNoMilkyWay) | (sceneZodiacal ? 0u : SatelliteSim::kPhotoSceneNoZodiacal);
        const bool skyLight = mwCounts || (S.baseFlags & kSceneSkyFlags) != kSceneSkyFlags;
        const bool wantSplit = skyLight && (sceneSplit == 1 || (sceneSplit < 0 && S.relDriftPx > kSceneSplitPx));

        // A sequence's later sub: the last render again, when it is young, was made for the same switches and
        // still covers what this sub sees.
        if (reuse && S.W > 0 && !S.ground.empty() && glm::length(S.obsU - obsU) < 1e-9 && std::abs(S.obsR - obsR) < 1.0 &&
            tNow - S.tRender >= -1e-6 && tNow - S.tRender <= sceneMaxAgeS && S.rq.flags == (S.baseFlags | (S.split ? kSceneSkyFlags : 0u)) &&
            S.mwCounts == mwCounts && (S.split || !wantSplit))
        {
            std::vector<glm::dvec3> pts;
            samples(S.split, S.fRender, pts);
            if (coverageOf(pts) >= 0.999)
            {
                S.reused = true;
                refineLimit(true); // (the kept render already holds its starlight)
                makeReady();
                return;
            }
        }
        S.split = wantSplit;
        S.mwCounts = mwCounts;
        S.tRender = tNow;
        S.fRender = fNow;
        S.obsU = obsU;
        S.obsR = obsR;
        // The aim: the middle of everything the target sees; the roll that puts the sensor's up (at mid-exposure) up.
        std::vector<glm::dvec3> pts;
        samples(S.split, fNow, pts);
        glm::dvec3 aim(0.0);
        for (const glm::dvec3 &e : pts) aim += e;
        aim = glm::length(aim) > 1e-9 ? glm::normalize(aim) : glm::dvec3(0.0, 0.0, 1.0);
        const glm::dvec3 up(0.0, 0.0, 1.0);
        glm::dvec3 xz = glm::cross(aim, up);
        const bool nearZenith = glm::length(xz) < 0.05;
        SatelliteSim::PhotoSceneRequest rq;
        rq.azDeg = std::atan2(aim.x, aim.y) / kRadP;
        if (rq.azDeg < 0.0) rq.azDeg += 360.0;
        rq.altDeg = std::asin(std::clamp(aim.z, -1.0, 1.0)) / kRadP;
        double maxXi = 0.0, maxEta = 0.0, maxR = 0.0;
        if (!nearZenith)
        {
            xz = glm::normalize(xz);
            const glm::dvec3 yz = glm::cross(xz, aim);
            const glm::dvec3 bx = toEnu(obsFrameAt(obsU, obsR, tm), Bm.x);
            const double roll = std::atan2(glm::dot(bx, yz), glm::dot(bx, xz));
            rq.rollDeg = roll / kRadP;
            const double c = std::cos(roll), s = std::sin(roll);
            const glm::dvec3 xr = xz * c + yz * s, yr = yz * c - xz * s;
            for (const glm::dvec3 &e : pts)
            {
                const double cz = std::max(glm::dot(e, aim), 0.1);
                maxXi = std::max(maxXi, std::abs(glm::dot(e, xr)) / cz);
                maxEta = std::max(maxEta, std::abs(glm::dot(e, yr)) / cz);
            }
        }
        else
        {
            // At the zenith the camera's up has no zenith side to be turned from: a square that holds the circle.
            for (const glm::dvec3 &e : pts)
            {
                const double cz = std::max(glm::dot(e, aim), 0.1);
                maxR = std::max(maxR, std::sqrt(std::max(0.0, 1.0 - cz * cz)) / cz);
            }
            maxXi = maxEta = maxR;
        }
        rq.fieldWDeg = std::clamp(2.0 * std::atan(maxXi * 1.03) / kRadP, 1e-3, 170.0);
        rq.fieldHDeg = std::clamp(2.0 * std::atan(maxEta * 1.03) / kRadP, 1e-3, 170.0);
        rq.settleFrames = std::clamp(sceneSettleFrames, 1, 600);
        rq.flags = S.baseFlags;
        S.rq = rq;
        S.pass = 0;
        S.waited = 0;
        std::string e;
        if (!sim.photoSceneBegin(rq, &e))
        {
            S.phase = Phase::Failed;
            S.status = "failed (the model background instead)";
            S.note = e;
            return;
        }
        S.phase = Phase::Render;
        S.status = "rendering";
        return;
    }

    // Phase::Render
    ++S.waited;
    if (sim.photoSceneFramesDone() < S.rq.settleFrames)
    {
        if (S.waited > S.rq.settleFrames + 240)
        {
            sim.photoSceneFinish();
            S.phase = Phase::Failed;
            S.status = "failed (the model background instead)";
            S.note = "the sensor pass did not draw (sky TAA / render scale still on?)";
        }
        return;
    }
    std::string e;
    SatelliteSim::PhotoSceneImage im;
    if (!sim.photoSceneFinish(&e) || !sim.photoSceneImage(im) || im.width == 0)
    {
        S.phase = Phase::Failed;
        S.status = "failed (the model background instead)";
        S.note = e.empty() ? "no render came back" : e;
        return;
    }
    ++S.renders;
    if (S.pass == 0)
    {
        S.W = im.width;
        S.H = im.height;
        S.V = glm::dmat3(glm::mat3(im.skyView));
        S.tanY = std::tan(0.5 * (double)im.fovYRad);
        S.tanX = S.tanY * (double)im.aspect;
        S.preGain = im.preGain;
        S.frames = im.frames;
        S.msPerFrame = im.msPerFrame;
        S.ground.swap(im.rgba);
        S.skyPx.clear();
        {
            float mx = -1.0f;
            for (size_t i = 3, n = S.ground.size(); i < n; i += 4)
                if (S.ground[i] <= 0.0f) mx = std::max(mx, -S.ground[i]);
            S.clearT = mx >= 0.0f ? std::min((double)mx, 1.0) : 1.0;
        }
        if (S.split)
        {
            S.rq.flags = S.baseFlags | kSceneSkyFlags;
            S.pass = 1;
            S.waited = 0;
            if (sim.photoSceneBegin(S.rq, &e)) return;
            S.split = false; // (one render after all: everything rides with the ground)
            S.note = "the second render did not start: " + e;
            S.rq.flags = S.baseFlags;
        }
    }
    else if (im.width == S.W && im.height == S.H)
    {
        // Pass 1 has no Milky Way and no zodiacal light: the difference is the light fixed to the sky, behind the
        // terrain and the clouds as they stood. What is kept is that light BEFORE the terrain and the clouds (the
        // difference / the clouds' transmittance; behind terrain or thick cloud, the nearest value up or down the
        // column: it is smooth), because the mask is fixed to the ground and moves across it during the exposure
        // (sceneAddBatch multiplies by the mask's time average). The clouds' dither differs between the two renders,
        // so where a cloud is in the way the value is the 7 x 7 mean. The ground's part is the first render less
        // sky x mask, so the two sum to the first render at the render's instant.
        const size_t n = (size_t)S.W * S.H;
        std::vector<float> diff(n * 4, 0.0f);
        std::vector<uint8_t> known(n, 0);
        auto maskOf = [&](size_t i) {
            const float a = S.ground[i * 4 + 3];
            return a > 0.0f ? 0.0f : std::clamp(-a, 0.0f, 1.0f);
        };
        for (size_t i = 0; i < n; ++i)
        {
            const float T = maskOf(i);
            if (T < 0.25f) continue;
            for (int k = 0; k < 3; ++k)
            {
                const float v = (S.ground[i * 4 + k] - im.rgba[i * 4 + k]) / T;
                diff[i * 4 + k] = std::isfinite(v) ? std::max(v, 0.0f) : 0.0f;
            }
            known[i] = 1;
        }
        S.skyPx = diff;
        for (uint32_t y = 0; y < S.H; ++y)
            for (uint32_t x = 0; x < S.W; ++x)
            {
                const size_t i = (size_t)y * S.W + x;
                if (!known[i] || maskOf(i) >= 0.999f) continue; // (a clear line of sight keeps its own value)
                double sum[3] = {0, 0, 0};
                int cnt = 0;
                for (int dy = -3; dy <= 3; ++dy)
                    for (int dx = -3; dx <= 3; ++dx)
                    {
                        const int xx = (int)x + dx, yy = (int)y + dy;
                        if (xx < 0 || yy < 0 || xx >= (int)S.W || yy >= (int)S.H) continue;
                        const size_t j = (size_t)yy * S.W + xx;
                        if (!known[j]) continue;
                        for (int k = 0; k < 3; ++k) sum[k] += diff[j * 4 + k];
                        ++cnt;
                    }
                for (int k = 0; k < 3; ++k) S.skyPx[i * 4 + k] = cnt ? (float)(sum[k] / cnt) : 0.0f;
            }
        for (uint32_t x = 0; x < S.W; ++x)
        {
            long last = -1;
            for (uint32_t y = 0; y < S.H; ++y) // down the column: the sky's value continues behind the terrain below it
            {
                const size_t i = (size_t)y * S.W + x;
                if (known[i]) last = (long)i;
                else if (last >= 0)
                {
                    for (int k = 0; k < 3; ++k) S.skyPx[i * 4 + k] = S.skyPx[(size_t)last * 4 + k];
                    known[i] = 2;
                }
            }
            last = -1;
            for (int y = (int)S.H - 1; y >= 0; --y)
            {
                const size_t i = (size_t)y * S.W + x;
                if (known[i]) last = (long)i;
                else if (last >= 0)
                    for (int k = 0; k < 3; ++k) S.skyPx[i * 4 + k] = S.skyPx[(size_t)last * 4 + k];
            }
        }
        for (size_t i = 0; i < n; ++i)
        {
            const float T = maskOf(i);
            for (int k = 0; k < 3; ++k) S.ground[i * 4 + k] -= S.skyPx[i * 4 + k] * T;
        }
        S.frames += im.frames;
    }
    else
    {
        S.split = false;
        S.note = "the second render came back at another size";
    }
    // The unresolved starlight (SatelliteSimPhotoStarlight.cpp) at the render's sky directions, x the atmosphere's
    // extinction: into the sky's part as it is (before terrain and clouds), or into the one part behind the mask.
    // On a 4-pixel grid of the render (the field is smooth at a HEALPix tile, 0.9 degrees), bilinear between.
    S.starlightMs = 0.0;
    refineLimit(false);
    if (S.mwCounts && starlightReady() && S.W > 1 && S.H > 1)
    {
        const double w0 = hookNowMs();
        const double kExt = extinction ? (double)sim.extinctionCoeff : 0.0;
        const glm::dmat3 Vt = glm::transpose(S.V);
        const int step = 4, gw = ((int)S.W + step - 1) / step + 1, gh = ((int)S.H + step - 1) / step + 1;
        std::vector<float> grid((size_t)gw * gh * 3);
        for (int gy = 0; gy < gh; ++gy)
            for (int gx = 0; gx < gw; ++gx)
            {
                const double px = gx * step, py = gy * step; // pixel-edge coordinates, as SceneHook::pixel
                const glm::dvec3 c((px / S.W * 2.0 - 1.0) * S.tanX, -(py / S.H * 2.0 - 1.0) * S.tanY, -1.0);
                const glm::dvec3 d = fromEnu(S.fRender, glm::normalize(Vt * c));
                double u[3];
                starlightAt(d, u);
                const double ext = std::pow(10.0, -0.4 * atmExtinctionMag(S.fRender.obsEci, d, 0.0, kExt));
                for (int k = 0; k < 3; ++k) grid[((size_t)gy * gw + gx) * 3 + k] = std::isfinite(ext) ? (float)(u[k] * ext) : 0.0f;
            }
        std::vector<float> &dst = S.split ? S.skyPx : S.ground;
        for (uint32_t y = 0; y < S.H; ++y)
        {
            const double fy = (y + 0.5) / step;
            const int y0 = std::min((int)fy, gh - 2);
            const float ty = (float)(fy - y0);
            for (uint32_t x = 0; x < S.W; ++x)
            {
                const size_t i = (size_t)y * S.W + x;
                float T = 1.0f;
                if (!S.split)
                {
                    const float a = S.ground[i * 4 + 3];
                    if (a > 0.0f) continue; // terrain, sea
                    T = std::clamp(-a, 0.0f, 1.0f);
                }
                const double fx = (x + 0.5) / step;
                const int x0 = std::min((int)fx, gw - 2);
                const float tx = (float)(fx - x0);
                const float *g00 = &grid[((size_t)y0 * gw + x0) * 3], *g10 = g00 + 3, *g01 = g00 + (size_t)gw * 3, *g11 = g01 + 3;
                for (int k = 0; k < 3; ++k)
                    dst[i * 4 + k] += ((g00[k] * (1 - tx) + g10[k] * tx) * (1 - ty) + (g01[k] * (1 - tx) + g11[k] * tx) * ty) * T;
            }
        }
        S.starlightMs = hookNowMs() - w0;
    }
    makeReady();
}

// One batch: each part's layers, rastered at its key instant, added as whole-pixel stamps along its drift.
void SatelliteSim::PhotoState::sceneAddBatch(SatelliteSim &sim, const std::vector<double> &tb)
{
    if (!sceneOwnsSky() || tb.size() < 2) return;
    SceneHook &S = *scene;
    const double w0 = hookNowMs();
    const size_t n = tb.size() - 1;
    const double total = tb[n] - tb[0], tMidB = 0.5 * (tb[0] + tb[n]);
    const double T = std::max(tEnd - t0, 1e-9), tm = t0 + 0.5 * T;
    const photo::Instrument &I = cur();
    const int nb = bands();
    const double f = focalPx(), cx = centreX(), cy = centreY();
    double rate[3] = {0, 0, 0};
    skyColourRefresh(sim);
    // u -> electrons: the render's white is the Sun's spectrum, so a band's zero-colour rate x the Sun's factor there.
    for (int b = 0; b < nb; ++b) rate[b] = I.skyElectronsPerPxSec(SatelliteSim::kPhotoSceneUnitMag, b, bin) * sunFac[b];
    const int padMax = (int)std::floor(0.25 * std::min(tw, th));
    const double stampBudget = std::clamp(kSceneStampPixels / ((double)tw * th), 16.0, 256.0);

    for (SceneHook::Part &p : S.parts)
    {
        auto pos = [&](double t, double &x, double &y) {
            const glm::dvec3 e = p.sky ? p.anchor : fromEnu(obsFrameAt(obsU, obsR, t), p.anchor);
            return pixelOf(basisAt(t), e, x, y);
        };
        const int k = p.isStatic ? 0 : std::clamp((int)((tMidB - t0) / T * p.keys), 0, p.keys - 1);
        if (k != p.curKey)
        {
            // A new key: the part through the sensor's axes at the key's instant, with a margin for its stamps.
            for (SceneHook::Tile &t : p.tiles) layerRelease(t.id);
            p.tiles.clear();
            p.curKey = k;
            const double span = T / p.keys, tk = p.isStatic ? tm : t0 + (k + 0.5) * span;
            const Basis Bk = basisAt(tk);
            double dev = 0.0;
            if (!pos(tk, p.keyX, p.keyY)) p.keyX = 0.5 * tw, p.keyY = 0.5 * th;
            if (!p.isStatic)
                for (int i = 0; i <= 8; ++i)
                {
                    double x, y;
                    const double t = std::clamp(tk + (i / 8.0 - 0.5) * 1.1 * span, t0, tEnd);
                    if (pos(t, x, y)) dev = std::max(dev, std::max(std::abs(x - p.keyX), std::abs(y - p.keyY)));
                    else dev = 1e9;
                }
            p.pad = p.isStatic ? 0 : (int)std::min((double)padMax, std::ceil(dev) + 2.0);
            if (!p.isStatic) p.clipPx = std::max(p.clipPx, dev > 1e8 ? (double)padMax : std::max(0.0, std::ceil(dev) + 2.0 - p.pad));
            // The sky's part is kept without the ground's mask (terrain, clouds): here it gets the mask's average over
            // the time this raster stands for, at each pixel's own sky direction: the whole exposure when the part is
            // still on the sensor (the landscape drifting across a tracked sky), the key's instant when it is stamped.
            std::vector<glm::dmat3> maskM;
            if (p.sky)
            {
                const double perRender = std::max(2.0 * S.tanY / std::max(S.H, 1u) * f, 1.0); // target px per render px
                const int nm = p.isStatic ? std::clamp((int)std::ceil(S.relDriftPx / perRender) + 1, 1, 32) : 1;
                for (int i = 0; i < nm; ++i)
                {
                    const double t = nm == 1 ? tk : t0 + T * (i + 0.5) / nm;
                    maskM.push_back(S.V * enuRows(obsFrameAt(obsU, obsR, t)) * glm::dmat3(Bk.x, Bk.y, Bk.z));
                }
            }
            const glm::dmat3 M = S.V * enuRows(p.sky ? S.fRender : obsFrameAt(obsU, obsR, tk)) * glm::dmat3(Bk.x, Bk.y, Bk.z);
            const float *src = S.srcOf(p);
            const int Wp = (int)tw + 2 * p.pad, Hp = (int)th + 2 * p.pad;
            const int nx = Wp > (int)tw ? 2 : 1, ny = Hp > (int)th ? 2 : 1;
            std::vector<float> planes;
            for (int ty = 0; ty < ny; ++ty)
                for (int tx = 0; tx < nx; ++tx)
                {
                    SceneHook::Tile tile;
                    tile.x0 = tx * (Wp / nx);
                    tile.y0 = ty * (Hp / ny);
                    tile.w = (tx == nx - 1) ? Wp - tile.x0 : Wp / nx;
                    tile.h = (ty == ny - 1) ? Hp - tile.y0 : Hp / ny;
                    const size_t area = (size_t)tile.w * tile.h;
                    planes.assign(area * nb, 0.0f);
                    auto rows = [&](int ja, int jb) {
                        for (int j = ja; j < jb; ++j)
                        {
                            const double eta = -((tile.y0 - p.pad + j + 0.5) - cy) / f;
                            const glm::dvec3 cRow = M[1] * eta + M[2];
                            for (int i = 0; i < tile.w; ++i)
                            {
                                const double xi = ((tile.x0 - p.pad + i + 0.5) - cx) / f;
                                double x, y;
                                if (!S.pixel(M[0] * xi + cRow, x, y)) continue;
                                float v[3];
                                S.sampleRgb(src, x, y, v);
                                const double q = 1.0 + xi * xi + eta * eta;
                                double cos3 = 1.0 / (q * std::sqrt(q)); // a flat sensor's pixel off the axis
                                if (!maskM.empty())
                                {
                                    double m = 0.0;
                                    for (const glm::dmat3 &Mi : maskM)
                                    {
                                        double mx, my;
                                        if (!S.pixel(Mi[0] * xi + Mi[1] * eta + Mi[2], mx, my) || !S.inside(mx, my))
                                        {
                                            m += 1.0;
                                            continue;
                                        }
                                        const float a = S.ground[((size_t)std::min((int)my, (int)S.H - 1) * S.W + std::min((int)mx, (int)S.W - 1)) * 4 + 3];
                                        m += a > 0.0f ? 0.0 : std::clamp(-(double)a, 0.0, 1.0);
                                    }
                                    cos3 *= m / (double)maskM.size();
                                }
                                const size_t o = (size_t)j * tile.w + i;
                                if (nb >= 3)
                                    for (int b = 0; b < 3; ++b) planes[(size_t)b * area + o] = (float)(v[b] * rate[b] * cos3);
                                else
                                    planes[o] = (float)((0.2126 * v[0] + 0.7152 * v[1] + 0.0722 * v[2]) * rate[0] * cos3);
                            }
                        }
                    };
                    const int nt = std::clamp((int)std::thread::hardware_concurrency() - 1, 1, 12);
                    if (nt > 1 && area > 200000)
                    {
                        std::vector<std::thread> th2;
                        for (int q = 0; q < nt; ++q)
                            th2.emplace_back(rows, tile.h * q / nt, tile.h * (q + 1) / nt);
                        for (std::thread &t : th2) t.join();
                    }
                    else
                        rows(0, tile.h);
                    tile.id = layerCreate(planes.data(), 0, 0, tile.w, tile.h);
                    if (tile.id >= 0) p.tiles.push_back(tile);
                }
            ++p.rasters;
        }
        if (p.tiles.empty()) continue;
        auto stamp = [&](double seconds, int ox, int oy) {
            for (const SceneHook::Tile &t : p.tiles)
                layerAddRect(t.id, seconds, 0, 0, t.w, t.h, t.x0 - p.pad + ox, t.y0 - p.pad + oy);
            ++p.stamps;
        };
        if (p.isStatic)
        {
            // Still on the sensor: once x the whole exposure (stepped), or x each batch's time (live).
            if (live) stamp(total, 0, 0);
            else if (!p.addedOnce) stamp(tEnd - t0, 0, 0);
            p.addedOnce = true;
            continue;
        }
        double xa, ya, xb, yb;
        if (!pos(tb[0], xa, ya) || !pos(tb[n], xb, yb))
        {
            stamp(total, 0, 0);
            continue;
        }
        const double density = std::min(1.0, stampBudget / std::max(p.pathPx, 1.0));
        const int m = (int)std::clamp(std::ceil(std::max(std::abs(xb - xa), std::abs(yb - ya)) * density), 1.0, 64.0);
        for (int j = 0; j < m; ++j)
        {
            const double u = (j + 0.5) / m;
            stamp(total / m, (int)std::lround(xa + (xb - xa) * u - p.keyX), (int)std::lround(ya + (yb - ya) * u - p.keyY));
        }
    }
    S.rasterMs += hookNowMs() - w0;
}

double SatelliteSim::PhotoState::sceneTransmit(const glm::dvec3 &dirEci, double t) const
{
    if (!sceneOcclude || !sceneOwnsSky()) return 1.0;
    const SceneHook &S = *scene;
    if (!(t == S.maskT))
    {
        S.maskM = S.V * enuRows(obsFrameAt(obsU, obsR, t));
        S.maskT = t;
    }
    int cls = 0;
    const double tr = sceneTransmitM(S.maskM, dirEci, &cls);
    if (cls == 1) ++S.occluded;
    else if (cls == 2) ++S.dimmed;
    else if (cls == 3) ++S.hazed;
    return tr;
}

// The rotation sceneTransmitM takes for time t (a caller that looks up many directions at a few times keeps one per
// time instead of letting sceneTransmit's one-entry cache thrash).
glm::dmat3 SatelliteSim::PhotoState::sceneMaskAt(double t) const
{
    if (!sceneOcclude || !sceneOwnsSky()) return glm::dmat3(1.0);
    return scene->V * enuRows(obsFrameAt(obsU, obsR, t));
}

// sceneTransmit through a given mask rotation; touches nothing (safe on several threads). cls: 0 clear, 1 behind
// terrain, 2 behind cloud, 3 through haze (what sceneTransmit counts).
double SatelliteSim::PhotoState::sceneTransmitM(const glm::dmat3 &M, const glm::dvec3 &dirEci, int *cls) const
{
    if (cls) *cls = 0;
    if (!sceneOcclude || !sceneOwnsSky()) return 1.0;
    const SceneHook &S = *scene;
    double x, y;
    if (!S.pixel(M * dirEci, x, y) || !S.inside(x, y)) return 1.0;
    const int xi = std::clamp((int)std::floor(x), 0, (int)S.W - 1), yi = std::clamp((int)std::floor(y), 0, (int)S.H - 1);
    const float a = S.ground[((size_t)yi * S.W + xi) * 4 + 3];
    if (a > 0.0f)
    {
        if (cls) *cls = 1;
        return 0.0;
    }
    const double tr = std::clamp(-(double)a, 0.0, 1.0);
    // Cloud = clearly below the field's clearest sky; the rest of the dimming is the fog / dust layer's extinction.
    if (cls) *cls = tr < 0.9 * S.clearT ? 2 : (tr < 0.999 ? 3 : 0);
    return tr;
}

bool SatelliteSim::PhotoState::sceneRenderingForExposure() const
{
    return scene && scene->phase == SceneHook::Phase::Render;
}

double SatelliteSim::PhotoState::sceneGroundPixAng() const
{
    if (!sceneOwnsSky() || scene->H == 0) return 0.0;
    return 2.0 * std::atan(scene->tanY) / (double)scene->H; // sat_sky.frag pixelAngle = fovY / the render's height
}

// The clouds' transmittance at a render pixel: a sky pixel's alpha is minus it; a surface's distance carries it in its 6
// lowest mantissa bits (sat_sky.frag's SKY_SENSOR output: bit 6 = water, bits 7-11 its slope variance, sceneWater).
static double sceneSurfaceCloudT(float a)
{
    if (!(a > 0.0f)) return std::clamp(-(double)a, 0.0, 1.0);
    uint32_t b;
    std::memcpy(&b, &a, 4);
    return (double)(b & 63u) / 63.0;
}

// A ground-fixed light (city lights: ENU from the eye, the render's own frame): the farthest surface of the 3 x 3 render
// pixels round it against its range, soft over 0.92..1 (the eye's sprite depth test, sat_point.vert). A sky pixel among
// them (the render does not resolve the horizon there) or a light outside the render lets it through. cloudT: the clouds'
// transmittance in front of it, the mean of the same 3 x 3 (the cloud composite is half-size and dithered;
// issue_20261219_193137: lights shone through thick cloud, as only the surface's distance was looked up).
double SatelliteSim::PhotoState::sceneGroundVisible(const glm::dvec3 &enuDir, double rangeM, double *cloudT) const
{
    if (cloudT) *cloudT = 1.0;
    if (!sceneOcclude || !sceneOwnsSky() || rangeM <= 0.0) return 1.0;
    const SceneHook &S = *scene;
    double x, y;
    if (!S.pixel(S.V * enuDir, x, y) || !S.inside(x, y)) return 1.0;
    const int xi = std::clamp((int)std::floor(x), 0, (int)S.W - 1), yi = std::clamp((int)std::floor(y), 0, (int)S.H - 1);
    double farM = 0.0, sumT = 0.0;
    bool sky = false;
    for (int dy = -1; dy <= 1; ++dy)
        for (int dx = -1; dx <= 1; ++dx)
        {
            const int px = std::clamp(xi + dx, 0, (int)S.W - 1), py = std::clamp(yi + dy, 0, (int)S.H - 1);
            const float a = S.ground[((size_t)py * S.W + px) * 4 + 3];
            sumT += sceneSurfaceCloudT(a);
            if (!(a > 0.0f)) sky = true; // sky beside it
            else farM = std::max(farM, (double)a);
        }
    if (cloudT) *cloudT = sumT / 9.0;
    if (sky) return 1.0;
    const double t = std::clamp((farM / rangeM - 0.92) / 0.08, 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

// The render's water (sat_sky.frag's tap: bit 6 of a surface's distance, its slope variance in bits 7-11, the mirrored
// land's skyline in 12-17: sceneWater).
static bool sceneWaterBits(float a, double &s2)
{
    if (!(a > 0.0f)) return false;
    uint32_t b;
    std::memcpy(&b, &a, 4);
    if (!(b & 64u)) return false;
    s2 = 1e-6 * std::exp((double)((b >> 7) & 31u) * (12.611538 / 31.0));
    return true;
}

void SatelliteSim::PhotoState::SceneHook::scanWater()
{
    size_t n = 0, water = 0, hist[32] = {};
    std::vector<float> hs;
    for (size_t y = 1; y < H; y += 3)
        for (size_t x = 1; x < W; x += 3)
        {
            const float a = ground[(y * W + x) * 4 + 3];
            uint32_t b;
            std::memcpy(&b, &a, 4);
            ++n;
            if (!(a > 0.0f) || !(b & 64u)) continue;
            ++water, ++hist[(b >> 7) & 31u];
            const glm::dvec3 c(((x + 0.5) / W * 2.0 - 1.0) * tanX, -((y + 0.5) / H * 2.0 - 1.0) * tanY, -1.0);
            const double z = (glm::transpose(V) * glm::normalize(c)).z, t = a;
            hs.push_back((float)(-t * z - t * t * (1.0 - z * z) / (2.0 * satphot::kEarthRadiusM)));
        }
    waterFrac = n ? (double)water / (double)n : 0.0;
    size_t acc = 0;
    int k = 0;
    while (k < 31 && (acc += hist[k]) * 2 < water) ++k;
    waterS2 = 1e-6 * std::exp(k * (12.611538 / 31.0));
    if (!hs.empty())
    {
        std::nth_element(hs.begin(), hs.begin() + hs.size() / 2, hs.end());
        waterH = std::max((double)hs[hs.size() / 2], 0.5);
    }
}

bool SatelliteSim::PhotoState::sceneHasWater(double &s2, double &h) const
{
    if (!sceneOcclude || !sceneOwnsSky() || scene->waterFrac < 2e-4) return false; // (sceneMaskAt is the identity without sceneOcclude)
    s2 = scene->waterS2;
    h = scene->waterH;
    return true;
}

double SatelliteSim::PhotoState::sceneWater(const glm::dmat3 &M, const glm::dvec3 &dirEci, double *landE) const
{
    if (landE) *landE = 0.0;
    if (!sceneOwnsSky()) return 0.0;
    const SceneHook &S = *scene;
    double x, y, s2;
    if (!S.pixel(M * dirEci, x, y) || !S.inside(x, y)) return 0.0;
    const int xi = std::clamp((int)std::floor(x), 0, (int)S.W - 1), yi = std::clamp((int)std::floor(y), 0, (int)S.H - 1);
    const float a = S.ground[((size_t)yi * S.W + xi) * 4 + 3];
    if (!sceneWaterBits(a, s2)) return 0.0;
    if (landE)
    {
        uint32_t b;
        std::memcpy(&b, &a, 4);
        *landE = ((b >> 12) & 63u) * (0.8 / 63.0);
    }
    return sceneSurfaceCloudT(a);
}

void SatelliteSim::PhotoState::sceneCount(uint64_t occluded, uint64_t dimmed, uint64_t hazed) const
{
    if (!scene) return;
    scene->occluded += occluded;
    scene->dimmed += dimmed;
    scene->hazed += hazed;
}

nlohmann::json SatelliteSim::PhotoState::sceneJson() const
{
    nlohmann::json j;
    j["want"] = wantScene;
    j["milky_way"] = sceneMilkyWay;
    j["starlight"] = starlightJson();
    j["zodiacal"] = sceneZodiacal;
    j["occlude"] = sceneOcclude;
    j["split"] = sceneSplit < 0 ? nlohmann::json("auto") : nlohmann::json(sceneSplit);
    j["settle_frames"] = sceneSettleFrames;
    j["max_age_s"] = sceneMaxAgeS;
    j["status"] = scene ? scene->status : std::string(sceneWanted() ? "no exposure yet" : "off");
    j["in_exposure"] = sceneOwnsSky();
    j["mirror"] = {{"want", wantMirror}, {"slope_var", mirrorS2}, {"eye_over_water_m", mirrorH}, {"images", mirrorInst},
                   {"water_frac", scene ? scene->waterFrac : 0.0}};
    if (!scene) return j;
    const SceneHook &S = *scene;
    if (!S.note.empty()) j["note"] = S.note;
    if (S.phase != SceneHook::Phase::Ready) return j;
    j["renders"] = S.renders;
    j["reused"] = S.reused;
    j["two_parts"] = S.split;
    j["drift_ground_vs_sky_px"] = S.relDriftPx;
    j["render_ms"] = S.renderMs;
    j["raster_ms"] = S.rasterMs;
    j["starlight_in_render"] = S.mwCounts;
    j["starlight_ms"] = S.starlightMs;
    j["frames"] = S.frames;
    j["ms_per_frame"] = S.msPerFrame;
    j["pre_gain"] = S.preGain;
    j["flags"] = S.rq.flags;
    j["aim"] = {{"az_deg", S.rq.azDeg}, {"alt_deg", S.rq.altDeg}, {"roll_deg", S.rq.rollDeg},
                {"field_deg", {S.rq.fieldWDeg, S.rq.fieldHDeg}}};
    j["render_px"] = {S.W, S.H};
    const double arcsecPerPx = 2.0 * S.tanY / std::max(S.H, 1u) * kArcsecPerRadP;
    j["render_arcsec_px"] = arcsecPerPx;
    j["target_px_per_render_px"] = arcsecPerPx / std::max(cur().plateScaleArcsec(bin), 1e-12);
    j["coverage"] = S.coverage;
    j["centre_e_per_px_s"] = {S.centreRate[0], S.centreRate[1], S.centreRate[2]};
    j["centre_u"] = S.centreU;
    j["centre_mag_arcsec2"] = S.centreMag;
    nlohmann::json parts = nlohmann::json::array();
    for (const SceneHook::Part &p : S.parts)
        parts.push_back({{"fixed_to", p.sky ? "sky" : (S.split ? "ground" : "ground (all the light)")},
                         {"static", p.isStatic}, {"keys", p.keys}, {"rasters", p.rasters}, {"stamps", p.stamps},
                         {"path_px", p.pathPx}, {"pad_px", p.pad}, {"residual_px", p.residualPx}, {"clipped_px", p.clipPx}});
    j["parts"] = parts;
    j["sources_behind_terrain"] = S.occluded; // lookups, per batch: a moving star counts once per batch
    j["sources_behind_cloud"] = S.dimmed;     // transmittance under 0.9 x the field's clearest sky
    j["sources_through_haze"] = S.hazed;      // dimmed by less than that: the fog / dust layer, not cloud
    // Extinction, not cloud: the clouds-v2 fog / dust / ice-fog layer (cv2FogDust; clouds_v2.fog_amount, dust_amount,
    // ice_fog_amount) is part of the march's transmittance whatever the cloud cover.
    j["extinction"] = {{"clear_sky_transmittance", S.clearT},
                       {"clear_sky_mag", S.clearT > 0.0 ? -2.5 * std::log10(S.clearT) : 99.0},
                       {"layer", "fog / dust (clouds v2), in the scene's transmittance at any cloud cover"}};
    return j;
}
