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

using namespace satphoto;

// ── The instrument table ──────────────────────────────────────────────────────────────────────────────────────────
void SatelliteSim::PhotoState::load(SatelliteSim &sim)
{
    if (loaded) return;
    loaded = true;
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
    if (mode == 1)
    {
        const int need = (int)std::ceil((double)std::max(I.widthPx, I.heightPx) / (double)kMaxSide);
        bin = std::max(bin, std::max(need, 1));
        tw = (uint32_t)std::max(1, I.widthPx / bin);
        th = (uint32_t)std::max(1, I.heightPx / bin);
        winDx = winDy = 0.0;
    }
    else
    {
        bin = 1;
        tw = (uint32_t)std::min(I.widthPx, (int)kMaxSide);
        th = (uint32_t)std::min(I.heightPx, (int)kMaxSide);
        const double mx = 0.5 * (I.widthPx - (double)tw), my = 0.5 * (I.heightPx - (double)th);
        winDx = std::clamp(winDx, -mx, mx);
        winDy = std::clamp(winDy, -my, my);
    }
    sigmaPx = I.psfSigmaPx(seeing, bands() == 3 ? 1 : 0, bin);
    starRateInst = -1;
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
    if (trackingRun == 3)
    {
        if (trackSat >= 0 && (uint32_t)trackSat < sim.activeSatCount)
            trackElems = sim.orbitElemsOf(sim.satOrbits[(size_t)trackSat]);
        else
            trackingRun = 2;
    }
    sigmaPx = cur().psfSigmaPx(seeing, bands() == 3 ? 1 : 0, bin);
    starRates(sim);
    nSub = std::max(1, (int)std::ceil(exposureS / std::max(subStepS, 1e-4) - 1e-9));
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
    for (Batch &b : dispatched) b.valid = false;
    batchesInFlight = 0;
    starInstances = satSegments = satRecords = satOverflow = framesUsed = 0;
    ++serial;
    wallStart = std::chrono::steady_clock::now();
}

// One batch of sub-steps (boundaries tb[0..n]): stars, planets and test sources into the instance queue, the sky
// into the background grid. The satellites of the same boundaries are dispatched by the caller.
void SatelliteSim::PhotoState::addBatch(SatelliteSim &sim, const std::vector<double> &tb)
{
    const size_t n = tb.size() - 1;
    const photo::Instrument &I = cur();
    std::vector<Basis> B(n + 1);
    for (size_t j = 0; j <= n; ++j) B[j] = basisAt(tb[j]);
    const double tMid = 0.5 * (tb[0] + tb[n]), total = tb[n] - tb[0];
    const ObsFrame fm = obsFrameAt(obsU, obsR, tMid);
    const Basis Bm = basisAt(tMid);
    const double f = focalPx();
    const double halfDiag = std::hypot(0.5 * tw + std::abs(winDx) / bin, 0.5 * th + std::abs(winDy) / bin);
    const double cosCull = std::cos(std::min(std::atan(halfDiag / f) + 0.5 * kRadP, 87.0 * kRadP));
    const double sinLimb = -std::sqrt(std::max(0.0, 1.0 - std::pow(satphot::kEarthRadiusM / std::max(obsR, satphot::kEarthRadiusM), 2.0)));
    const double kExt = extinction ? (double)sim.extinctionCoeff : 0.0;
    const int nb = bands();
    auto source = [&](const glm::dvec3 &e, const double rate0[3]) {
        if (glm::dot(e, B[0].z) < cosCull && glm::dot(e, B[n].z) < cosCull) return;
        if (glm::dot(e, fm.ez) < sinLimb) return; // under the horizon (no terrain in phase 1)
        const double tr = std::pow(10.0, -0.4 * atmExtinctionMag(fm.obsEci, e, 0.0, kExt));
        const double rate[3] = {rate0[0] * tr, rate0[1] * tr, rate0[2] * tr};
        emit(B, tb, e, rate);
    };
    if (wantStars)
        for (size_t i = 0; i < starEci.size(); ++i)
        {
            const double r[3] = {starRate[i][0], starRate[i][1], starRate[i][2]};
            source(starEci[i], r);
        }
    if (wantPlanets && sim.showPlanets)
        for (int p = 0; p < kPlanetCount; ++p)
        {
            const PlanetState &ps = sim.planetStates[p];
            const double len = glm::length(ps.geoEci);
            const glm::dvec3 e = len > 0.0 ? ps.geoEci / len : glm::dvec3(ps.eciDir);
            const double v = planetApparentMagnitude((PlanetId)p, ps.sunDistAU, ps.distanceAU, ps.phaseAngleDeg, sim.planetView[p].sinRingB);
            double r[3] = {0, 0, 0};
            for (int b = 0; b < nb; ++b)
                r[b] = I.pointElectronsPerSec(photo::bandMagFromV(I.bands[(size_t)b].name, v, 0.85), b);
            source(e, r);
        }
    for (const TestSrc &ts : tests)
    {
        double r[3] = {0, 0, 0};
        for (int b = 0; b < nb; ++b)
            r[b] = I.pointElectronsPerSec(photo::bandMagFromV(I.bands[(size_t)b].name, ts.mag, ts.bv), b);
        source(raDecDir(ts.ra, ts.dec), r);
    }

    // The sky: starSkyLum per grid direction (10^(-0.4 B), B in mag/arcsec^2) -> electrons per pixel. A pixel's solid
    // angle on a flat sensor falls as cos^3 of the field angle.
    if (wantSky)
    {
        double sky0[3] = {0, 0, 0};
        for (int b = 0; b < nb; ++b) sky0[b] = I.skyElectronsPerPxSec(0.0, b, bin);
        const bool over = !std::isnan(skyMagOverride);
        const double lumOver = over ? std::pow(10.0, -0.4 * skyMagOverride) : 0.0;
        for (int gy = 0; gy <= kBgGy; ++gy)
            for (int gx = 0; gx <= kBgGx; ++gx)
            {
                const double xi = ((double)gx / kBgGx * tw - centreX()) / f;
                const double eta = -((double)gy / kBgGy * th - centreY()) / f;
                const double cos3 = std::pow(1.0 + xi * xi + eta * eta, -1.5);
                double lum = lumOver;
                if (!over)
                {
                    const glm::dvec3 d = glm::normalize(Bm.z + Bm.x * xi + Bm.y * eta);
                    const glm::dvec3 enu(glm::dot(d, fm.ex), glm::dot(d, fm.ey), glm::dot(d, fm.ez));
                    double bearing = std::atan2(enu.x, enu.y);
                    if (bearing < 0.0) bearing += 2.0 * kPiP;
                    lum = (double)sim.starSkyLum((float)bearing, (float)std::max(enu.z, 0.0));
                }
                float *dst = &bgPending[((size_t)gy * (kBgGx + 1) + gx) * 3];
                for (int b = 0; b < nb; ++b) dst[b] += (float)(sky0[b] * lum * cos3 * total);
                if (gx == kBgGx / 2 && gy == kBgGy / 2)
                {
                    for (int b = 0; b < nb; ++b) bgCenter[b] += sky0[b] * lum * cos3 * total;
                    skyMagCenter = lum > 0.0 ? -2.5 * std::log10(lum) : 99.0;
                }
            }
        bgDirty = true;
    }
    accS += total;
}

// ── Per frame (recordCompute, outside any render pass) ────────────────────────────────────────────────────────────
void SatelliteSim::recordPhoto(VkCommandBuffer cmd, VulkanContext &ctx, const SatOrbitPC &livePc)
{
    if (!photo_ || !photo_->img) return;
    PhotoState &P = *photo_;
    P.collectSats(*this, ctx);
    if (P.exposing)
    {
        ++P.framesUsed;
        // Hold new sub-steps back while the instance queue is deep (it drains kInstCap per frame).
        const bool room = (P.queue.size() - P.queueHead) < kInstCap / 2;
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
            P.addBatch(*this, tb);
            if (P.wantSats && activeSatCount > 0) P.dispatchSats(*this, cmd, ctx, livePc, tb);
        }
        if (P.nextSub >= P.nSub && P.batchesInFlight == 0 && P.queue.size() == P.queueHead && !P.bgDirty && tb.empty())
        {
            P.exposing = false;
            P.done = true;
            P.wallMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - P.wallStart).count();
        }
    }
    P.draw(cmd, ctx);
}

void SatelliteSim::destroyPhoto(VkDevice device)
{
    if (!photo_) return;
    photo_->destroyAll(device, ctx_);
    photo_.reset();
}

// ── Levels and state ──────────────────────────────────────────────────────────────────────────────────────────────
// Black = each band's median (the sky sits at black), white = black + 4 x (the 99.9th percentile - black), at least
// 200 x sqrt(black) (200 sigma of the sky's shot noise): one saturated glint does not set the range. From the CPU
// copy (readTarget first).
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
        const size_t hi = std::min(s.size() - 1, (size_t)((double)s.size() * 0.999));
        std::nth_element(s.begin(), s.begin() + hi, s.end());
        const float p = s[hi];
        black[b] = med;
        white[b] = med + std::max({4.0f * (p - med), 200.0f * std::sqrt(std::max(med, 1.0f)), 1e-6f});
    }
    if (bands() == 1)
    {
        black[1] = black[2] = black[0];
        white[1] = white[2] = white[0];
    }
}

nlohmann::json SatelliteSim::PhotoState::stateJson(SatelliteSim &sim) const
{
    (void)sim;
    const photo::Instrument &I = cur();
    static const char *kTrack[4] = {"fixed", "altaz", "equatorial", "sat"};
    nlohmann::json j;
    nlohmann::json bn = nlohmann::json::array();
    for (int b = 0; b < bands(); ++b)
        bn.push_back({{"name", I.bands[(size_t)b].name}, {"qe", I.bands[(size_t)b].qe},
                      {"zero_photons_m2_s", I.bands[(size_t)b].zeroPhotons},
                      {"e_per_s_mag0", I.pointElectronsPerSec(0.0, b)},
                      {"sky_e_per_px_s_mag0", I.skyElectronsPerPxSec(0.0, b, bin)}});
    j["instrument"] = {{"id", I.id}, {"name", I.name}, {"aperture_mm", I.apertureMm}, {"obstruction", I.obstruction},
                       {"focal_mm", I.focalMm}, {"throughput", I.throughput}, {"area_m2", I.effectiveAreaM2()},
                       {"sensor_px", {I.widthPx, I.heightPx}}, {"pixel_um", I.pixelUm}, {"bands", bn},
                       {"mount", photo::mountName(I.mount)}, {"sub_exposure_s", I.subExposureS}};
    j["target"] = {{"width", tw}, {"height", th}, {"mode", mode == 1 ? "binned" : "window"}, {"bin", bin},
                   {"window_dx", winDx}, {"window_dy", winDy}, {"scale_arcsec_px", I.plateScaleArcsec(bin)},
                   {"field_deg", {I.fieldDeg(tw, bin), I.fieldDeg(th, bin)}}, {"focal_px", focalPx()},
                   {"sigma_px", sigmaPx}, {"format", "R32G32B32A32_SFLOAT"}, {"blend_supported", blendOk}, {"storage_supported", storageOk},
                   {"accum", (forceCompute || (formatChecked && !blendOk)) ? "compute" : "blend"},
                   {"centre_px", {centreX(), centreY()}}};
    if (pointRaDec) j["pointing"] = {{"ra", ra}, {"dec", dec}, {"roll", roll}};
    else j["pointing"] = {{"az", az}, {"alt", alt}, {"roll", roll}};
    j["tracking"] = kTrack[std::clamp(tracking, 0, 3)];
    j["track_sat"] = trackSat;
    j["exposure_s"] = exposureS;
    j["substep_s"] = subStepS;
    j["seeing_arcsec"] = seeing;
    j["extinction"] = extinction;
    j["sky_override_mag"] = std::isnan(skyMagOverride) ? nlohmann::json(nullptr) : nlohmann::json(skyMagOverride);
    j["sources"] = {{"stars", wantStars}, {"planets", wantPlanets}, {"sats", wantSats}, {"sky", wantSky}, {"test", tests.size()}};
    j["view"] = viewOn;
    j["stretch"] = {{"black", {black[0], black[1], black[2]}}, {"white", {white[0], white[1], white[2]}}, {"beta", beta}, {"auto", autoStretch}};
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
    if (!loadNote.empty()) j["note"] = loadNote;
    return j;
}
