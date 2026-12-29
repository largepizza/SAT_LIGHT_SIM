// Photo mode: a telescope / camera sensor beside the eye view (docs/subsystems/photo-mode.md).
//
// A second, SCENE-REFERRED output: a float32 target in PHOTOELECTRONS per pixel per band, accumulated over the
// sub-steps of an exposure. Nothing here passes through pointPsf, the eye suppression terms, the exposure mix or the
// tonemap. Phase 1 (this file): the instrument (src/photo/Instrument), the target, stars / planets / satellites as
// flux-conserving swept Gaussian splats (sensor_splat.vert/.frag), the sky background from starSkyLum
// (sensor_bg), tracking (fixed, alt-az, equatorial, satellite-rate), the stepped and live drivers, the display
// stretch (sensor_view) and the harness command `sensor`.
//
// Satellites come from sat_orbit.comp compiled -DSAT_STATS -DSAT_SENSOR (sat_orbit_sensor.comp.spv): one dispatch
// per sub-step boundary appends every lit satellite near the field with its tangent-plane position and its physical
// flux; the CPU pairs two boundaries into a streak segment. Stars and planets are projected on the CPU in double.
//
// The target accumulates by additive blending where the device blends R32G32B32A32_SFLOAT, else by a compute gather
// over CPU-binned tiles (sensor_accum.comp, PhotoState::gpuCompute; forced with `sensor set accum=compute`).
//
// This file: the instrument table, the target's size, tracking, the exposure drivers, levels and state. The types are
// in SatelliteSimPhoto.h; sources, GPU passes and the harness command are in SatelliteSimPhoto{Sources,Draw,Harness}.cpp.

#include "SatelliteSimPhoto.h"
#include "../FrameProfile.h"
#include "SatelliteSimPhotoExport.h"
#include <cstdio>
#include <thread>

using namespace satphoto;

// ── The instrument table ──────────────────────────────────────────────────────────────────────────────────────────
void SatelliteSim::PhotoState::load(SatelliteSim &sim)
{
    if (loaded) return;
    loaded = true;
    registerBuiltinSources();
    registerSkySources();
    registerNebulaSources(); // SatelliteSimPhotoNebula.cpp
    registerCitySources();   // SatelliteSimPhotoCity.cpp
    std::string err;
    const std::string path = (std::filesystem::path(sim.exeDir_) / "instruments.json").string();
    if (!photo::loadInstruments(path, instruments, err))
    {
        loadNote = "instruments.json: " + err + " (the built-in 8-inch SCT only)";
        Log::line("photo: " + loadNote);
        instruments.assign(1, photo::defaultInstrument());
    }
    inst = 0;
    for (size_t i = 0; i < instruments.size(); ++i)
        if (instruments[i].id == "sct8") inst = (int)i;
    sizeTarget();
}

// The target from the instrument: at most kMaxSide on the long side. Window = a crop at native scale; binned = the
// whole sensor at the smallest binning that fits (or the binning asked for).
void SatelliteSim::PhotoState::sizeTarget()
{
    const photo::Instrument &I = cur();
    const auto crop = [&]() {
        if (!(cropAspect > 0.0)) return;
        if ((double)tw > (double)th * cropAspect) tw = (uint32_t)std::max(2.0, std::round((double)th * cropAspect));
        else th = (uint32_t)std::max(2.0, std::round((double)tw / cropAspect));
    };
    if (mode == 1)
    {
        const int need = (int)std::ceil((double)std::max(I.widthPx, I.heightPx) / (double)kMaxSide);
        bin = std::max(bin, std::max(need, 1));
        tw = (uint32_t)std::max(1, I.widthPx / bin);
        th = (uint32_t)std::max(1, I.heightPx / bin);
        crop();
        winDx = winDy = 0.0;
    }
    else
    {
        bin = std::max(windowBin, 1);
        tw = (uint32_t)(std::min(I.widthPx, (int)kMaxSide) / bin);
        th = (uint32_t)(std::min(I.heightPx, (int)kMaxSide) / bin);
        crop();
        const double mx = 0.5 * (I.widthPx - (double)tw * bin), my = 0.5 * (I.heightPx - (double)th * bin);
        winDx = std::clamp(winDx, -mx, mx);
        winDy = std::clamp(winDy, -my, my);
    }
    refreshPsf();
    starRateInst = -1;
}

// The Sun's rotation axis as the app takes it (7 deg off the real one): the ecliptic pole, which the sunspots and the
// corona turn about (fillSunspots, solarCoronaDyn).
static glm::dvec3 sunAxisEci(double t)
{
    const double eps = (23.439 - 0.0000004 * (t / 86400.0)) * kRadP;
    return glm::dvec3(0.0, -std::sin(eps), std::cos(eps));
}

// track=sun's boresight: the Sun's centre + an offset (arcsec to the right and up in its frame, sunOffX / Y).
static glm::dvec3 sunBoresight(double t, double offX, double offY)
{
    const glm::dvec3 s = glm::normalize(sunDirEciAt(t));
    if (offX == 0.0 && offY == 0.0) return s;
    const glm::dvec3 x = glm::normalize(glm::cross(s, sunAxisEci(t))), y = glm::cross(x, s);
    return glm::normalize(s + (x * offX + y * offY) * (kRadP / 3600.0));
}

// The sensor's axes at sim time t: the tracking mode as an orientation over time (photo-mode.md, "Tracking").
Basis SatelliteSim::PhotoState::basisAt(double t) const
{
    const ObsFrame f = obsFrameAt(obsU, obsR, t);
    glm::dvec3 z = zEci, upRef = f.ez;
    switch (trackingRun)
    {
    case 0: z = f.ex * zEnu.x + f.ey * zEnu.y + f.ez * zEnu.z; break; // fixed to the ground
    case 1: break;                                                    // alt-az: holds the target, zenith stays up
    case 2: upRef = glm::dvec3(0.0, 0.0, 1.0); break;                 // equatorial: north stays up, no rotation
    case 4: z = sunBoresight(t, sunOffX, sunOffY), upRef = sunAxisEci(t); break; // the Sun: its centre, its axis up
    default: z = glm::normalize(satOrbitStateAt(trackElems, t).posEci - f.obsEci); break; // satellite-rate
    }
    glm::dvec3 x = glm::cross(z, upRef);
    if (glm::length(x) < 1e-9) x = glm::cross(z, f.ey);
    if (glm::length(x) < 1e-9) x = glm::dvec3(1.0, 0.0, 0.0);
    x = glm::normalize(x);
    const glm::dvec3 y = glm::cross(x, z);
    const double c = std::cos(roll * kRadP), s = std::sin(roll * kRadP);
    return Basis{x * c + y * s, y * c - x * s, z};
}

bool SatelliteSim::PhotoState::pixelOf(const Basis &b, const glm::dvec3 &e, double &x, double &y) const
{
    const double cz = glm::dot(e, b.z);
    if (cz < 0.05) return false;
    const double f = focalPx();
    x = centreX() + f * glm::dot(e, b.x) / cz;
    y = centreY() - f * glm::dot(e, b.y) / cz;
    return true;
}

void SatelliteSim::PhotoState::begin(SatelliteSim &sim, bool liveRun)
{
    obsU = glm::normalize(glm::dvec3(sim.obsDir));
    obsR = sim.followActive ? sim.followRadiusM : (double)sim.obsEyeRadiusM();
    t0 = (double)sim.simDayJ2000 * 86400.0 + sim.simSecInDay;
    tEnd = t0 + exposureS;
    tLast = t0;
    const ObsFrame f = obsFrameAt(obsU, obsR, t0);
    if (pointRaDec)
    {
        zEci = raDecDir(ra, dec);
        zEnu = glm::dvec3(glm::dot(zEci, f.ex), glm::dot(zEci, f.ey), glm::dot(zEci, f.ez));
    }
    else
    {
        const double a = az * kRadP, h = alt * kRadP;
        zEnu = glm::dvec3(std::sin(a) * std::cos(h), std::cos(a) * std::cos(h), std::sin(h));
        zEci = f.ex * zEnu.x + f.ey * zEnu.y + f.ez * zEnu.z;
    }
    trackingRun = tracking;
    if (trackingRun == 4)
    {
        zEci = glm::normalize(sunDirEciAt(t0));
        zEnu = glm::dvec3(glm::dot(zEci, f.ex), glm::dot(zEci, f.ey), glm::dot(zEci, f.ez));
    }
    if (trackingRun == 3)
    {
        if (trackSat >= 0 && (uint32_t)trackSat < sim.activeSatCount)
            trackElems = sim.orbitElemsOf(sim.satOrbits[(size_t)trackSat]);
        else
            trackingRun = 2;
    }
    refreshPsf();
    beginPsf(sim); // waits for the pupil PSF's kernels; the wings' floor from this frame's noise
    starRates(sim);
    nSub = std::max(1, (int)std::ceil(exposureS / std::max(subStepS, 1e-4) - 1e-9));
    mirrorInst = 0;
    nextSub = 0;
    accS = 0.0;
    live = liveRun;
    exposing = true;
    done = false;
    viewOn = true;
    clearPending = true;
    queue.clear();
    queueHead = 0;
    bgPending.assign((size_t)(kBgGx + 1) * (kBgGy + 1) * 3, 0.0f);
    bgDirty = false;
    bgCenter[0] = bgCenter[1] = bgCenter[2] = 0.0;
    truth.clear();
    if (!videoRun) layersReset(); // (a video's exposures keep theirs: videoRun)
    framePending = false;
    for (Batch &b : dispatched) b.valid = false;
    batchesInFlight = 0;
    starInstances = satSegments = satRecords = satOverflow = framesUsed = 0;
    ++serial;
    wallStart = std::chrono::steady_clock::now();
    FPROF_SCOPE("photo.beginContent");
    nebulaBegin(sim); // the emission layers in the field (before the sky: it leaves their objects' models out)
    skyBegin(sim); // the limiting magnitude, the deep stars and the deep-sky objects of this exposure
    sceneBegin(sim); // the rendered scene: the exposure's first batch waits for it (SatelliteSimPhotoSceneHook.cpp)
    cityBegin(sim);  // the far city lights as points, read back after the scene (SatelliteSimPhotoCity.cpp)
}

// ── Per frame (recordCompute, outside any render pass) ────────────────────────────────────────────────────────────
void SatelliteSim::recordPhoto(VkCommandBuffer cmd, VulkanContext &ctx, const SatOrbitPC &livePc)
{
    if (!photo_ || !photo_->img) return;
    PhotoState &P = *photo_;
    const auto &providers = satphoto::sourceProviders();
    for (const auto &p : providers) p->collect(*this, ctx);
    if (P.exposing)
    {
        ++P.framesUsed;
        // Hold new sub-steps back while the instance queue is deep (it drains kInstCap per frame), and while the
        // scene render this exposure's sky comes from is still running (live: time is paused for it).
        const bool room = (P.queue.size() - P.queueHead) < kInstCap / 2 && !P.scenePending();
        std::vector<double> tb;
        if (P.live)
        {
            const double tNow = std::min((double)simDayJ2000 * 86400.0 + simSecInDay, P.tEnd);
            if (room && tNow > P.tLast + 1e-6)
            {
                const int n = std::clamp((int)std::ceil((tNow - P.tLast) / std::max(P.subStepS, 1e-4)), 1, (int)kSensorSlots - 1);
                for (int j = 0; j <= n; ++j) tb.push_back(P.tLast + (tNow - P.tLast) * (double)j / n);
                P.tLast = tNow;
                if (tNow >= P.tEnd - 1e-9) P.nextSub = P.nSub;
            }
        }
        else if (room && P.nextSub < P.nSub)
        {
            const int n = std::min((int)kSensorSlots - 1, P.nSub - P.nextSub);
            for (int j = 0; j <= n; ++j) tb.push_back(std::min(P.t0 + (double)(P.nextSub + j) * P.subStepS, P.tEnd));
            P.nextSub += n;
        }
        if (tb.size() >= 2)
        {
            P.addBatch(*this, tb); // every provider's addBatch, then the sky
            for (const auto &p : providers) p->recordBatch(*this, tb, cmd, ctx, livePc);
        }
        // Every source is in: the smooth wing of the pupil PSF's core tier is added (one image layer, drawn by this
        // frame's draw), and the exposure ends on a later frame.
        const bool allIn = P.nextSub >= P.nSub && !P.sourcesPending(*this) && tb.empty() && !P.scenePending();
        if (allIn && P.psfWingFlush())
        {
        }
        else if (allIn && P.queue.size() == P.queueHead && !P.bgDirty)
        {
            P.exposing = false;
            P.done = true;
            P.framePending = true;
            P.wallMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - P.wallStart).count();
        }
    }
    P.draw(cmd, ctx);
}

void SatelliteSim::destroyPhoto(VkDevice device)
{
    photoVideoDestroy(device);       // SatelliteSimPhotoVideo.cpp: a video being written is closed with what it has
    satphoto::cameraDestroy(device); // SatelliteSimPhotoExport.cpp: its worker and display image
    if (!photo_) return;
    photo_->destroyAll(device, ctx_);
    photo_.reset();
}

// ── Levels and state ──────────────────────────────────────────────────────────────────────────────────────────────
// Black = each band's median (the sky sits at black; its darkest percent when the background varies by more than 10 x
// its shot noise), white = black + 4 x (the 99.9th percentile - black), at least
// 200 x sqrt(black) (200 sigma of the sky's shot noise): one saturated glint does not set the range. A colour frame then
// keeps its sky's colour (photo::colourLevels). From the CPU copy (readTarget first).
void SatelliteSim::PhotoState::autoLevels()
{
    if (!cpuPx) return;
    const size_t n = (size_t)imgW * imgH;
    const size_t step = std::max<size_t>(1, n / 400000);
    std::vector<float> s;
    for (int b = 0; b < bands(); ++b)
    {
        s.clear();
        for (size_t i = 0; i < n; i += step) s.push_back(cpuPx[i * 4 + (size_t)b]);
        if (s.empty()) continue;
        std::nth_element(s.begin(), s.begin() + s.size() / 2, s.end());
        const float med = s[s.size() / 2];
        std::nth_element(s.begin(), s.begin() + s.size() / 100, s.end());
        const float p01 = s[s.size() / 100];
        const size_t hi = std::min(s.size() - 1, (size_t)((double)s.size() * 0.999));
        std::nth_element(s.begin(), s.begin() + hi, s.end());
        const float p = s[hi];
        // A background that varies far beyond its shot noise (twilight, a lit horizon, the ground): black at the darkest
        // percent, so the darker sky and what is on it are not below black (the camera's levelsOf does the same).
        const float base = (med - p01) > 10.0f * std::sqrt(std::max(med, 1.0f)) ? p01 : med;
        black[b] = base;
        white[b] = base + std::max({4.0f * (p - base), 200.0f * std::sqrt(std::max(med, 1.0f)), 1e-6f});
    }
    if (bands() == 3)
    {
        // A colour frame keeps its sky's colour (photo-mode.md "The sky's colour"): black a common fraction of each
        // band's median, one span in daylight-balanced units, not each band's sky subtracted to black.
        const float med[3] = {black[0], black[1], black[2]};
        const float span[3] = {white[0] - black[0], white[1] - black[1], white[2] - black[2]};
        double wb[3];
        photo::daylightBalance(cur(), wb);
        photo::colourLevels(med, span, wb, black, white, neutralSkyLevels().load());
    }
    if (bands() == 1)
    {
        black[1] = black[2] = black[0];
        white[1] = white[2] = white[0];
    }
    levelsSetup = levelsKey();
}

std::string SatelliteSim::PhotoState::levelsKey() const
{
    char k[96];
    std::snprintf(k, sizeof(k), "%d/%d/%d/%.6g/%.5g", inst, mode, bin, exposureS, cur().apertureMm);
    return k;
}

// The levels of an exposure still building (the window's viewfinder, per frame, from recordPhotoView): the target
// cannot be read back every frame, so black is the analytic sky accumulated at the centre so far and white the same
// photon-noise span autoLevels uses. finishExposure's autoLevels replaces them with the image's own.
void SatelliteSim::PhotoState::liveLevels()
{
    if (!autoStretch || !exposing) return;
    for (int b = 0; b < 3; ++b)
    {
        const float sky = (float)std::max(bgCenter[bands() == 1 ? 0 : b], 0.0);
        black[b] = sky;
        white[b] = sky + 200.0f * std::sqrt(std::max(sky, 1.0f));
    }
    if (bands() == 3) // the sky's colour kept, as autoLevels
    {
        const float med[3] = {black[0], black[1], black[2]};
        const float span[3] = {white[0] - black[0], white[1] - black[1], white[2] - black[2]};
        double wb[3];
        photo::daylightBalance(cur(), wb);
        photo::colourLevels(med, span, wb, black, white, neutralSkyLevels().load());
    }
    levelsSetup = levelsKey();
}

nlohmann::json SatelliteSim::PhotoState::stateJson(SatelliteSim &sim) const
{
    (void)sim;
    const photo::Instrument &I = cur();
    static const char *kTrack[5] = {"fixed", "altaz", "equatorial", "sat", "sun"};
    nlohmann::json j;
    nlohmann::json bn = nlohmann::json::array();
    for (int b = 0; b < bands(); ++b)
        bn.push_back({{"name", I.bands[(size_t)b].name}, {"qe", I.bands[(size_t)b].qe},
                      {"zero_photons_m2_s", I.bands[(size_t)b].zeroPhotons},
                      {"e_per_s_mag0", I.pointElectronsPerSec(0.0, b)},
                      {"sky_e_per_px_s_mag0", I.skyElectronsPerPxSec(0.0, b, bin)}});
    {
        // The sky's colour per band (photo-mode.md "The sky's colour"): each term's factor against the band's zero-colour
        // reference, the Sun's, and the place's lamp mix.
        skyColourRefresh(sim);
        nlohmann::json tf = nlohmann::json::object();
        for (int t = 0; t < photo::kSkyTermCount; ++t)
            tf[photo::skyTermName(t)] = std::vector<double>(skyFac[t], skyFac[t] + bands());
        j["sky_colour"] = {{"terms", tf}, {"sun", std::vector<double>(sunFac, sunFac + bands())},
                           {"lamp_led", skyLampLed}, {"lamp_cool", skyLampCool}, {"lamp_real", sim.cityLampColour}};
        // The eye's city dome colour (scattered) and direct lamp mix (unscattered) at the observer, luminance 1.
        const glm::vec3 eg = sim.cityGlowTint();
        const glm::vec3 el = sim.cityLampTint();
        j["sky_colour"]["eye_city_rgb"] = {eg.x, eg.y, eg.z};
        j["sky_colour"]["eye_city_lamp_rgb"] = {el.x, el.y, el.z};
        // The eye's natural and moonlit night sky colours (cloud.nightSkyTint / moonSkyTint, the same lens and balance).
        double en[3], em[3];
        photo::skyTermRgb(photo::kSkyNatural, en);
        photo::skyTermRgb(photo::kSkyMoon, em);
        j["sky_colour"]["eye_natural_rgb"] = {en[0], en[1], en[2]};
        j["sky_colour"]["eye_moon_rgb"] = {em[0], em[1], em[2]};
    }
    j["instrument"] = {{"id", I.id}, {"name", I.name}, {"aperture_mm", I.apertureMm}, {"obstruction", I.obstruction},
                       {"focal_mm", I.focalMm}, {"throughput", I.throughput}, {"area_m2", I.effectiveAreaM2()},
                       {"sensor_px", {I.widthPx, I.heightPx}}, {"pixel_um", I.pixelUm}, {"bands", bn},
                       {"mount", photo::mountName(I.mount)}, {"sub_exposure_s", I.subExposureS}, {"filter", I.filter}, {"solar_nd", I.solarNd},
                       {"f_number", I.focalRatio()}, {"f_number_wide", I.fNumberWide()}, {"f_number_max", I.hasStop() ? I.fNumberMax : I.fNumberWide()}};
    j["target"] = {{"width", tw}, {"height", th}, {"mode", mode == 1 ? "binned" : "window"}, {"bin", bin},
                   {"window_dx", winDx}, {"window_dy", winDy}, {"scale_arcsec_px", I.plateScaleArcsec(bin)},
                   {"field_deg", {I.fieldDeg(tw, bin), I.fieldDeg(th, bin)}}, {"focal_px", focalPx()},
                   {"sigma_px", sigmaPx}, {"format", "R32G32B32A32_SFLOAT"}, {"blend_supported", blendOk}, {"storage_supported", storageOk},
                   {"accum", (forceCompute || (formatChecked && !blendOk)) ? "compute" : "blend"},
                   {"centre_px", {centreX(), centreY()}}};
    if (pointRaDec) j["pointing"] = {{"ra", ra}, {"dec", dec}, {"roll", roll}};
    else j["pointing"] = {{"az", az}, {"alt", alt}, {"roll", roll}};
    j["tracking"] = kTrack[std::clamp(tracking, 0, 4)];
    j["track_sat"] = trackSat;
    j["exposure_s"] = exposureS;
    j["substep_s"] = subStepS;
    j["seeing_arcsec"] = seeing;
    j["extinction"] = extinction;
    j["sky_override_mag"] = std::isnan(skyMagOverride) ? nlohmann::json(nullptr) : nlohmann::json(skyMagOverride);
    j["sources"] = {{"stars", wantStars}, {"planets", wantPlanets}, {"sats", wantSats}, {"sky", wantSky}, {"nebulae", wantNebulae}, {"city", wantCity}, {"test", tests.size()}};
    j["view"] = viewOn;
    j["view_panel"] = viewOn && viewBoxed();
    j["stretch"] = {{"black", {black[0], black[1], black[2]}}, {"white", {white[0], white[1], white[2]}}, {"beta", beta}, {"auto", autoStretch}, {"levels_for", levelsSetup}};
    j["exposing"] = exposing;
    j["done"] = done;
    j["live"] = live;
    j["accumulated_s"] = accS;
    j["substeps"] = {nextSub, nSub};
    j["wall_ms"] = wallMs;
    j["frames"] = framesUsed;
    j["counts"] = {{"star_instances", starInstances}, {"sat_segments", satSegments}, {"sat_records", satRecords},
                   {"sat_overflow", satOverflow}, {"sats_in_frame", truth.size()}};
    j["background_expected_e"] = {bgCenter[0], bgCenter[1], bgCenter[2]};
    j["sky_mag_centre"] = skyMagCenter;
    j["psf"] = psfJson();
    j["sky"] = skyJson();
    j["nebulae"] = nebulaJson();
    j["scene"] = sceneJson();
    j["city"] = cityJson();
    j["live_view"] = liveJson();
    j["sun_flare"] = sunFlareLast.is_null() ? nlohmann::json{{"on", sunFlare}, {"drawn", false}} : sunFlareLast;
    if (!loadNote.empty()) j["note"] = loadNote;
    return j;
}

// ── Seam 2: the PSF in use ────────────────────────────────────────────────────────────────────────────────────────
std::shared_ptr<satphoto::PsfModel> &satphoto::psfModel()
{
    static std::shared_ptr<PsfModel> model = satphoto::defaultPsfModel(); // the pupil PSF (SatelliteSimPhotoPsf.cpp)
    return model;
}

void SatelliteSim::PhotoState::refreshPsf()
{
    PsfModel &m = *satphoto::psfModel();
    m.setRoll(roll); // the tube's spider and masks turn under a rolled sensor
    m.configure(cur(), seeing, bands() == 3 ? 1 : 0, bin);
    syncPsf(false); // a finished kernel build -> textures, sigmaPx, psfReachPx (SatelliteSimPhotoPsf.cpp)
}

// ── Seam 3: frame complete ────────────────────────────────────────────────────────────────────────────────────────
std::vector<satphoto::FrameHook> &satphoto::frameHooks()
{
    static std::vector<FrameHook> hooks;
    return hooks;
}

bool SatelliteSim::PhotoState::deliverFrame(SatelliteSim &sim, VulkanContext &ctx)
{
    const std::vector<FrameHook> &hooks = satphoto::frameHooks();
    if (!framePending || hooks.empty()) return false;
    if (!readTarget(ctx)) return false;
    framePending = false;
    const photo::Instrument &I = cur();
    const int nb = bands();
    const size_t n = (size_t)imgW * imgH;
    // Interleaved RGBA -> planar on the cores (a 4096 x 4096 three-band frame is 200 MB: one thread took tens of ms of
    // the frame it lands in).
    std::vector<float> planar(n * (size_t)nb);
    {
        const size_t nt = std::clamp<size_t>(std::thread::hardware_concurrency(), 1, 8), chunk = (n + nt - 1) / nt;
        auto part = [&](size_t i0, size_t i1) {
            for (int b = 0; b < nb; ++b)
            {
                float *dst = planar.data() + (size_t)b * n;
                for (size_t i = i0; i < i1; ++i) dst[i] = cpuPx[i * 4 + (size_t)b];
            }
        };
        std::vector<std::thread> th;
        for (size_t t = 1; t < nt; ++t) th.emplace_back(part, std::min(n, t * chunk), std::min(n, (t + 1) * chunk));
        part(0, std::min(n, chunk));
        for (std::thread &t : th) t.join();
    }

    ExposureFrame F;
    F.serial = serial;
    F.width = (int)imgW;
    F.height = (int)imgH;
    F.bands = nb;
    F.electrons = planar.data();
    F.instrument = I;
    F.bin = bin;
    F.plateScaleArcsec = I.plateScaleArcsec(bin);
    F.focalPx = focalPx();
    F.boresightX = centreX();
    F.boresightY = centreY();
    const double tStop = t0 + accS;
    const Basis b0 = basisAt(t0), b1 = basisAt(tStop);
    auto pointing = [&](const Basis &b) {
        FramePointing p;
        p.raDeg = std::fmod(std::atan2(b.z.y, b.z.x) / kRadP + 360.0, 360.0);
        p.decDeg = std::asin(std::clamp(b.z.z, -1.0, 1.0)) / kRadP;
        glm::dvec3 east = glm::cross(glm::dvec3(0.0, 0.0, 1.0), b.z);
        east = glm::length(east) > 1e-12 ? glm::normalize(east) : glm::dvec3(0.0, 1.0, 0.0);
        const glm::dvec3 north = glm::cross(b.z, east);
        p.paDeg = std::atan2(glm::dot(b.y, east), glm::dot(b.y, north)) / kRadP;
        return p;
    };
    F.start = pointing(b0);
    F.mid = pointing(basisAt(0.5 * (t0 + tStop)));
    F.end = pointing(b1);
    F.rollDeg = roll;
    F.tracking = trackingRun;
    F.trackSat = trackSat;
    F.exposureS = accS;
    F.t0J2000S = t0;
    F.live = live;
    F.seeingArcsec = seeing;
    F.sigmaPx = sigmaPx;
    F.extinction = extinction;
    F.skyMagCentre = skyMagCenter;
    for (int b = 0; b < 3; ++b) F.skyElectronsCentre[b] = bgCenter[b];
    F.observerDirEcef = obsU;
    F.observerRadiusM = obsR;
    F.lightCards = lightCards(); // what light the frame holds (SatelliteSimPhotoStarlight.cpp)

    for (const auto &kv : truth)
    {
        const SatTruth &t = kv.second;
        const double flare = t.dtIn > 0.0 ? t.flareDt / t.dtIn : 0.0;
        TruthStreak s;
        s.satIdx = t.idx;
        s.constIdx = t.constIdx;
        s.constellation = t.constIdx < sim.constellations.size() ? sim.constellations[t.constIdx].name : std::string();
        s.x0 = t.x0, s.y0 = t.y0, s.x1 = t.x1, s.y1 = t.y1;
        s.tIn = t.tIn, s.tOut = t.tOut;
        for (int b = 0; b < 3; ++b) s.electrons[b] = t.e[b];
        s.magV = 6.0 - 2.5 * std::log10(std::max(flare, 1e-30) / 0.008);
        s.rateArcsecS = t.dtIn > 0.0 ? t.omegaDt / t.dtIn * kArcsecPerRadP : 0.0;
        s.rangeKm = t.dtIn > 0.0 ? t.rangeDt / t.dtIn * 1e-3 : 0.0;
        s.altDeg = std::asin(std::clamp((double)t.sinEl, -1.0, 1.0)) / kRadP;
        s.segments = t.segs;
        F.streaks.push_back(std::move(s));
    }
    std::sort(F.streaks.begin(), F.streaks.end(), [](const TruthStreak &x, const TruthStreak &y) { return x.electrons[0] > y.electrons[0]; });

    // The fixed sources inside the target at either end of the exposure, as the providers list them.
    F.starLimitMagV = truthStarLimitMagV;
    const ObsFrame fm = obsFrameAt(obsU, obsR, 0.5 * (t0 + tStop));
    const double sinLimb = -std::sqrt(std::max(0.0, 1.0 - std::pow(satphot::kEarthRadiusM / std::max(obsR, satphot::kEarthRadiusM), 2.0)));
    const double kExt = extinction ? (double)sim.extinctionCoeff : 0.0;
    const SourceProvider::TruthAdd add = [&](int kind, int index, const glm::dvec3 &e, double vmag, double bv) {
        TruthStar s;
        if (glm::dot(e, fm.ez) < sinLimb || !pixelOf(b0, e, s.x0, s.y0) || !pixelOf(b1, e, s.x1, s.y1)) return;
        const auto inside = [&](double x, double y) { return x >= 0.0 && y >= 0.0 && x <= (double)tw && y <= (double)th; };
        if (!inside(s.x0, s.y0) && !inside(s.x1, s.y1)) return;
        s.kind = kind;
        s.index = index;
        s.raDeg = std::fmod(std::atan2(e.y, e.x) / kRadP + 360.0, 360.0);
        s.decDeg = std::asin(std::clamp(e.z, -1.0, 1.0)) / kRadP;
        s.magV = vmag;
        s.bv = bv;
        const double tr = std::pow(10.0, -0.4 * atmExtinctionMag(fm.obsEci, e, 0.0, kExt));
        for (int b = 0; b < nb; ++b) s.rate[b] = I.pointElectronsPerSec(photo::bandMagFromV(I.bands[(size_t)b].name, vmag, bv), b) * tr;
        F.stars.push_back(s);
    };
    for (const auto &p : satphoto::sourceProviders()) p->truthSources(sim, truthStarLimitMagV, add);

    for (const FrameHook &h : hooks) h(F);
    return true;
}

// ── Seam 4: control (what the harness command `sensor` and a UI window call) ──────────────────────────────────────
SatelliteSim::PhotoState &SatelliteSim::PhotoState::ensure(SatelliteSim &sim)
{
    if (!sim.photo_) sim.photo_ = std::make_shared<PhotoState>();
    sim.photo_->load(sim);
    return *sim.photo_;
}

int SatelliteSim::PhotoState::findInstrument(const std::string &idLower) const
{
    int found = -1;
    for (size_t i = 0; i < instruments.size(); ++i)
        if (lowerP(instruments[i].id) == idLower) found = (int)i;
    return found;
}

void SatelliteSim::PhotoState::useInstrument(int index)
{
    if (index == inst) return;
    inst = index;
    bin = 1;
    winDx = winDy = 0.0;
    exposureS = cur().subExposureS;
    tracking = cur().mount == photo::Mount::Fixed ? 0 : (cur().mount == photo::Mount::AltAz ? 1 : 2);
}

void SatelliteSim::PhotoState::setMode(int m)
{
    mode = m == 1 ? 1 : 0;
    bin = 1;
}

void SatelliteSim::PhotoState::setBin(int b)
{
    bin = std::clamp(b, 1, 64);
    mode = 1;
}

void SatelliteSim::PhotoState::setWindow(double dx, double dy)
{
    winDx = dx;
    winDy = dy;
}

bool SatelliteSim::PhotoState::applyTarget(SatelliteSim &sim, VulkanContext &ctx)
{
    sizeTarget();
    ensureGpu(sim, ctx);
    if (img == VK_NULL_HANDLE) return false;
    clearPending = true;
    layersReset();
    viewOn = true;
    return true;
}

void SatelliteSim::PhotoState::pointAtRaDec(double raDeg, double decDeg)
{
    pointRaDec = true;
    ra = raDeg;
    dec = std::clamp(decDeg, -90.0, 90.0);
}

void SatelliteSim::PhotoState::pointAtAzAlt(double azDeg, double altDeg)
{
    pointRaDec = false;
    az = azDeg;
    alt = std::clamp(altDeg, -90.0, 90.0);
}

double SatelliteSim::PhotoState::pointAtSat(SatelliteSim &sim, int idx, double leadS)
{
    const double tNow = (double)sim.simDayJ2000 * 86400.0 + sim.simSecInDay;
    const double t = tNow + leadS;
    const glm::dvec3 u = glm::normalize(glm::dvec3(sim.obsDir));
    const ObsFrame f = obsFrameAt(u, sim.followActive ? sim.followRadiusM : (double)sim.obsEyeRadiusM(), t);
    const glm::dvec3 d = glm::normalize(satOrbitStateAt(sim.orbitElemsOf(sim.satOrbits[(size_t)idx]), t).posEci - f.obsEci);
    pointRaDec = true;
    dec = std::asin(std::clamp(d.z, -1.0, 1.0)) / kRadP;
    ra = std::fmod(std::atan2(d.y, d.x) / kRadP + 360.0, 360.0);
    return std::asin(std::clamp(glm::dot(d, f.ez), -1.0, 1.0)) / kRadP;
}

// The brightest roster satellite above 30 deg in the last exposure's truth list.
int SatelliteSim::PhotoState::brightestSat(const SatelliteSim &sim) const
{
    int idx = -1;
    double best = 0.0;
    for (const auto &kv : truth)
    {
        const SatTruth &t = kv.second;
        const double fl = t.dtIn > 0.0 ? t.flareDt / t.dtIn : 0.0;
        if (t.idx < sim.activeSatCount && t.sinEl > 0.5f && fl > best) best = fl, idx = (int)t.idx;
    }
    return idx;
}

void SatelliteSim::PhotoState::setRoll(double deg) { roll = deg; }

SatelliteSim::PhotoState::PointingNow SatelliteSim::PhotoState::pointingNow(SatelliteSim &sim) const
{
    const double tNow = (double)sim.simDayJ2000 * 86400.0 + sim.simSecInDay;
    const glm::dvec3 u = glm::normalize(glm::dvec3(sim.obsDir));
    const ObsFrame f = obsFrameAt(u, sim.followActive ? sim.followRadiusM : (double)sim.obsEyeRadiusM(), tNow);
    glm::dvec3 d;
    if (tracking == 4) d = sunBoresight(tNow, sunOffX, sunOffY);
    else if (pointRaDec) d = raDecDir(ra, dec);
    else
    {
        const double a = az * kRadP, h = alt * kRadP;
        d = f.ex * (std::sin(a) * std::cos(h)) + f.ey * (std::cos(a) * std::cos(h)) + f.ez * std::sin(h);
    }
    PointingNow p;
    p.ra = std::fmod(std::atan2(d.y, d.x) / kRadP + 360.0, 360.0);
    p.dec = std::asin(std::clamp(d.z, -1.0, 1.0)) / kRadP;
    p.az = std::fmod(std::atan2(glm::dot(d, f.ex), glm::dot(d, f.ey)) / kRadP + 360.0, 360.0);
    p.alt = std::asin(std::clamp(glm::dot(d, f.ez), -1.0, 1.0)) / kRadP;
    return p;
}

// basisAt for an exposure that has not begun: begin()'s boresight and basisAt()'s up, at the sim's time.
Basis SatelliteSim::PhotoState::basisNow(SatelliteSim &sim) const
{
    const double tNow = (double)sim.simDayJ2000 * 86400.0 + sim.simSecInDay;
    if (exposing) return basisAt(live ? std::clamp(tNow, t0, tEnd) : t0);
    const glm::dvec3 u = glm::normalize(glm::dvec3(sim.obsDir));
    const ObsFrame f = obsFrameAt(u, sim.followActive ? sim.followRadiusM : (double)sim.obsEyeRadiusM(), tNow);
    glm::dvec3 z;
    const bool onSat = tracking == 3 && trackingValid(sim);
    if (onSat) z = glm::normalize(satOrbitStateAt(sim.orbitElemsOf(sim.satOrbits[(size_t)trackSat]), tNow).posEci - f.obsEci);
    else if (tracking == 4) z = sunBoresight(tNow, sunOffX, sunOffY);
    else if (pointRaDec) z = raDecDir(ra, dec);
    else
    {
        const double a = az * kRadP, h = alt * kRadP;
        z = f.ex * (std::sin(a) * std::cos(h)) + f.ey * (std::cos(a) * std::cos(h)) + f.ez * std::sin(h);
    }
    // (satellite-rate without a satellite runs as equatorial: begin)
    const glm::dvec3 upRef = tracking == 4 ? sunAxisEci(tNow) : (tracking == 2 || (tracking == 3 && !onSat)) ? glm::dvec3(0.0, 0.0, 1.0) : f.ez;
    glm::dvec3 x = glm::cross(z, upRef);
    if (glm::length(x) < 1e-9) x = glm::cross(z, f.ey);
    if (glm::length(x) < 1e-9) x = glm::dvec3(1.0, 0.0, 0.0);
    x = glm::normalize(x);
    const glm::dvec3 y = glm::cross(x, z);
    const double c = std::cos(roll * kRadP), s = std::sin(roll * kRadP);
    return Basis{x * c + y * s, y * c - x * s, z};
}

void SatelliteSim::PhotoState::setTracking(int m) { tracking = std::clamp(m, 0, 4); }
void SatelliteSim::PhotoState::setTrackSat(int idx) { trackSat = idx; }
bool SatelliteSim::PhotoState::trackingValid(const SatelliteSim &sim) const
{
    return !(tracking == 3 && (trackSat < 0 || (uint32_t)trackSat >= sim.activeSatCount));
}
void SatelliteSim::PhotoState::setExposure(double seconds) { exposureS = std::clamp(seconds, kMinExposureS, 86400.0); }
bool SatelliteSim::PhotoState::setFNumber(double n, std::string *err)
{
    if (exposing)
    {
        if (err) *err = "an exposure is running";
        return false;
    }
    if (!instruments[(size_t)inst].setFNumber(n, err)) return false;
    starRateInst = -1; // the stars' rates follow the area
    refreshPsf();      // the diffraction and the pupil
    return true;
}
void SatelliteSim::PhotoState::setSubStep(double seconds) { subStepS = std::clamp(seconds, 1e-3, 3600.0); }
void SatelliteSim::PhotoState::setSeeing(double fwhmArcsec) { seeing = std::clamp(fwhmArcsec, 0.0, 60.0); }

// auto = additive blending where the device has it, else compute; compute = the fallback path on any device (its
// test). Everything on the GPU is rebuilt for the other path; the exposure is dropped.
bool SatelliteSim::PhotoState::setAccumCompute(VulkanContext &ctx, bool compute)
{
    if (exposing) return false;
    if (compute != forceCompute)
    {
        forceCompute = compute;
        if (gpuInit && gpuCompute != useCompute())
        {
            ctx.drainFrames();
            destroyAll(ctx.device, &ctx);
            viewOn = false;
            done = false;
        }
    }
    return true;
}

void SatelliteSim::PhotoState::addTestStar(double raDeg, double decDeg, double mag, double bv) { tests.push_back({raDeg, decDeg, mag, bv}); }
void SatelliteSim::PhotoState::clearTestStars() { tests.clear(); }

bool SatelliteSim::PhotoState::startExposure(SatelliteSim &sim, VulkanContext &ctx, bool liveRun)
{
    ensureGpu(sim, ctx);
    if (img == VK_NULL_HANDLE) return false;
    begin(sim, liveRun);
    return true;
}

// recordPhoto starts no further sub-step: a live run's end is now (what it has integrated), a stepped run's last
// sub-step is the last one handed out. The frame then completes as any other (its exposure time is accS).
void SatelliteSim::PhotoState::stopExposure()
{
    if (!exposing) return;
    if (live) tEnd = std::max(t0, std::min(tEnd, tLast));
    else
    {
        nSub = nextSub;
        tEnd = std::min(tEnd, t0 + (double)nextSub * subStepS);
    }
    nextSub = nSub;
}

void SatelliteSim::PhotoState::finishExposure(SatelliteSim &sim, VulkanContext &ctx)
{
    deliverFrame(sim, ctx);
    // The fixed stretch keeps levels made for this setup; on another (a new exposure time, instrument or binning) the
    // frame's own sky seeds them, as the auto stretch would, and auto stays off.
    if ((autoStretch || levelsSetup != levelsKey()) && readTarget(ctx)) autoLevels();
}

bool SatelliteSim::PhotoState::setView(SatelliteSim &sim, VulkanContext &ctx, bool on)
{
    viewOn = on;
    if (!viewOn) return true;
    ensureGpu(sim, ctx);
    return img != VK_NULL_HANDLE;
}

void SatelliteSim::PhotoState::viewOff(VulkanContext &ctx)
{
    viewOn = false;
    freeCpu(ctx.device);
}

bool SatelliteSim::PhotoState::clearExposure(SatelliteSim &sim, VulkanContext &ctx)
{
    ensureGpu(sim, ctx);
    if (img == VK_NULL_HANDLE) return false;
    clearPending = true;
    done = false;
    truth.clear();
    layersReset();
    accS = 0.0;
    bgCenter[0] = bgCenter[1] = bgCenter[2] = 0.0;
    return true;
}

void SatelliteSim::PhotoState::stretchAuto(VulkanContext &ctx)
{
    autoStretch = true;
    if (!exposing && readTarget(ctx)) autoLevels();
}

void SatelliteSim::PhotoState::setStretch(float blackE, float whiteE)
{
    autoStretch = false;
    for (int i = 0; i < 3; ++i) black[i] = blackE, white[i] = whiteE;
    levelsSetup = levelsKey();
}

void SatelliteSim::PhotoState::setBeta(double b) { beta = (float)std::clamp(b, 0.0, 1e6); }
