// Photo mode, the sources: everything that produces splat instances (stars, planets, test sources on the CPU in
// double; satellites from the sat_orbit sensor pass). docs/subsystems/photo-mode.md.

#include "SatelliteSimPhoto.h"
#include "../FrameProfile.h"

using namespace satphoto;

// ── Sources ───────────────────────────────────────────────────────────────────────────────────────────────────────
void SatelliteSim::PhotoState::starRates(SatelliteSim &sim)
{
    const size_t n = sim.starInfo_.size();
    if (starRateInst == inst && starRateCount == n) return;
    const photo::Instrument &I = cur();
    starEci.resize(n);
    starRate.resize(n);
    for (size_t i = 0; i < n; ++i)
    {
        starEci[i] = raDecDir((double)sim.starRaDec_[i].x, (double)sim.starRaDec_[i].y);
        for (int b = 0; b < 3; ++b)
            starRate[i][(size_t)b] = b < bands()
                                         ? (float)I.pointElectronsPerSec(
                                               photo::bandMagFromV(I.bands[(size_t)b].name, sim.starInfo_[i].vmag, sim.starInfo_[i].bv), b)
                                         : 0.0f;
    }
    starRateInst = inst;
    starRateCount = n;
}

void SatelliteSim::PhotoState::pushInst(double x0, double y0, double x1, double y1, const double e[3], double dt)
{
    if (pushPsfInst(x0, y0, x1, y1, e, dt)) return; // the pupil PSF: core / wide / far-wing tiers (SatelliteSimPhotoPsf.cpp)
    const double R = psfReachPx; // PsfModel::reachPx: 4 sigma + 2 for the Gaussian
    if (std::max(x0, x1) < -R || std::min(x0, x1) > tw + R || std::max(y0, y1) < -R || std::min(y0, y1) > th + R) return;
    GpuSensorInst g;
    g.seg = glm::vec4((float)x0, (float)y0, (float)x1, (float)y1);
    g.flux = glm::vec4((float)e[0], (float)e[1], (float)e[2], (float)sigmaPx);
    queue.push_back(g);
}

// One source over a batch of sub-steps: a single splat when it does not move on the sensor, else one swept segment
// per sub-step, each carrying rate x that sub-step's time.
void SatelliteSim::PhotoState::emit(const std::vector<Basis> &B, const std::vector<double> &tb, const glm::dvec3 &e,
                                    const double rate[3])
{
    const size_t n = tb.size() - 1;
    double xa, ya, xb, yb;
    if (!pixelOf(B[0], e, xa, ya) || !pixelOf(B[n], e, xb, yb)) return;
    const double total = tb[n] - tb[0];
    if (std::abs(xb - xa) + std::abs(yb - ya) < 0.05 || n == 1)
    {
        const double el[3] = {rate[0] * total, rate[1] * total, rate[2] * total};
        const size_t before = queue.size();
        pushInst(xa, ya, xb, yb, el, total);
        starInstances += queue.size() - before;
        return;
    }
    double x0 = xa, y0 = ya;
    for (size_t j = 0; j < n; ++j)
    {
        double x1, y1;
        if (!pixelOf(B[j + 1], e, x1, y1)) return;
        const double dt = tb[j + 1] - tb[j];
        const double el[3] = {rate[0] * dt, rate[1] * dt, rate[2] * dt};
        const size_t before = queue.size();
        pushInst(x0, y0, x1, y1, el, dt); // the sub-step it covers (pushInst: dt = the time an instance covers)
        starInstances += queue.size() - before;
        x0 = x1;
        y0 = y1;
    }
}

// The satellites of a batch: one dispatch of the sensor pass per boundary, read back two frames later.
void SatelliteSim::PhotoState::dispatchSats(SatelliteSim &sim, VkCommandBuffer cmd, VulkanContext &ctx,
                                            const SatOrbitPC &livePc, const std::vector<double> &tb)
{
    const uint32_t nSlots = (uint32_t)tb.size();
    const uint32_t groups = (sim.poolIdx0() + sim.kPoolGpu + 63u) / 64u;
    if (!satPipe || groups == 0u || nSlots == 0u || nSlots > kSensorSlots) return;
    GpuSatStatsParams sp[kSensorSlots]{};
    GpuSensorParams gp[kSensorSlots]{};
    SatOrbitPC pcs[kSensorSlots]{};
    const double epochT0 = (double)sim.orbitEpochDay * 86400.0 + sim.orbitEpochSec;
    const double kEpoch = sim.kesslerEpoch();
    const double f = focalPx();
    const double halfDiag = std::hypot(0.5 * tw + std::abs(winDx) / bin, 0.5 * th + std::abs(winDy) / bin);
    // The cull cone: the field plus what the fastest satellite crosses in one sub-step (2 deg/s), so a streak that
    // enters during a sub-step has both of its ends.
    double maxDt = 0.0;
    for (size_t j = 0; j + 1 < tb.size(); ++j) maxDt = std::max(maxDt, tb[j + 1] - tb[j]);
    const double cosCull = std::cos(std::min(std::atan(halfDiag / f) + (0.5 + 2.0 * maxDt) * kRadP, 85.0 * kRadP));
    const float minFlare = (float)(0.008 * std::pow(10.0, -0.4 * (satMagLimit - 6.0)));
    mirrorPrepare();
    for (uint32_t s = 0; s < nSlots; ++s)
    {
        const double t = tb[s];
        const ObsFrame fr = obsFrameAt(obsU, obsR, t);
        const Basis b = basisAt(t);
        const glm::dvec3 sunD = glm::normalize(sunDirEciAt(t));
        const glm::dvec3 moonP = moonGeoEciAt(t);
        const glm::dvec3 moonD = glm::length(moonP) > 1.0 ? glm::normalize(moonP) : glm::dvec3(1.0, 0.0, 0.0);
        const double dT = t - epochT0;
        const float dTHi = (float)dT;
        const float dTLo = (float)(dT - (double)dTHi);
        const double lockWin = (double)livePc.reflectorLockWindowS;
        const double winFrac = lockWin > 0.0 ? std::fmod(std::fmod(t / lockWin, 1.0) + 1.0, 1.0) : 0.0;
        SatOrbitPC &pc = pcs[s];
        pc = livePc;
        pc.enuX = glm::vec4(glm::vec3(fr.ex), 0.0f);
        pc.enuY = glm::vec4(glm::vec3(fr.ey), 0.0f);
        pc.enuZ = glm::vec4(glm::vec3(fr.ez), 0.0f);
        pc.sunDirECI = glm::vec3(sunD);
        pc.deltaT = dTHi;
        pc.obsECI = glm::vec3(fr.obsEci);
        pc.padMask0 = s;
        pc.gmstNow = (float)earthRotationAngle(t);
        pc.windowFrac = (float)winFrac;
        sp[s].moonDirECI_light = glm::vec4(glm::vec3(moonD), 0.0f);
        sp[s].skyTerms = glm::vec4(extinction ? sim.extinctionCoeff : 0.0f, 0.0f, 0.0f, dTLo);
        sp[s].meta = glm::ivec4((int32_t)std::clamp(std::floor(t - kEpoch), -2147483000.0, 2147483000.0), 0, 0, 0);
        gp[s].axX = glm::vec4(glm::vec3(b.x), 0.0f);
        gp[s].axY = glm::vec4(glm::vec3(b.y), 0.0f);
        gp[s].axZ = glm::vec4(glm::vec3(b.z), 0.0f);
        gp[s].misc = glm::vec4((float)cosCull, minFlare, (float)mirrorCosCull(halfDiag / f), mirrorS2 > 0.0 ? 1.0f : 0.0f);
    }
    vkCmdUpdateBuffer(cmd, satParamsBuf, 0, sizeof(GpuSatStatsParams) * nSlots, sp);
    vkCmdUpdateBuffer(cmd, satSensorBuf, 0, sizeof(GpuSensorParams) * nSlots, gp);
    vkCmdFillBuffer(cmd, satOutBuf, 0, kSensorOutHeader, 0u);
    VkBufferMemoryBarrier bmb[3] = {};
    const VkBuffer bufs[3] = {satParamsBuf, satSensorBuf, satOutBuf};
    for (int i = 0; i < 3; ++i)
    {
        bmb[i].sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
        bmb[i].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT;
        bmb[i].dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        bmb[i].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        bmb[i].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        bmb[i].buffer = bufs[i];
        bmb[i].size = VK_WHOLE_SIZE;
    }
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 3, bmb, 0, nullptr);
    const VkDescriptorSet sets[2] = {sim.orbitDescSet, satDescSet};
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, satPipe);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, satLayout, 0, 2, sets, 0, nullptr);
    for (uint32_t s = 0; s < nSlots; ++s)
    {
        vkCmdPushConstants(cmd, satLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(SatOrbitPC), &pcs[s]);
        vkCmdDispatch(cmd, groups, 1, 1);
    }
    VkBufferMemoryBarrier ob = bmb[2];
    ob.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    ob.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 1, &ob, 0, nullptr);
    VkBufferCopy region{0, 0, kSensorOutHeader + (VkDeviceSize)nSlots * kSensorCap * sizeof(GpuSensorRec)};
    vkCmdCopyBuffer(cmd, satOutBuf, ctx.readbackBuffer(rbSat), 1, &region);

    Batch &d = dispatched[ctx.frameSlot];
    d.valid = true;
    d.serial = serial;
    d.tb = tb;
    d.f = f;
    d.cx = centreX();
    d.cy = centreY();
    ++batchesInFlight;
}

// The satellite records of the frame this slot held last: pair each satellite at boundary j with itself at j + 1
// into one swept segment carrying the mean of the two physical fluxes x the sub-step's time.
void SatelliteSim::PhotoState::collectSats(SatelliteSim &sim, VulkanContext &ctx)
{
    (void)sim;
    Batch &d = dispatched[ctx.frameSlot];
    if (!d.valid) return;
    d.valid = false;
    FPROF_SCOPE("photo.collectSats");
    if (d.serial != serial || !rbSatMap) return; // a batch of an exposure since restarted
    --batchesInFlight;
    const photo::Instrument &I = cur();
    const int nb = bands();
    const uint32_t *counts = static_cast<const uint32_t *>(rbSatMap);
    const GpuSensorRec *recs = reinterpret_cast<const GpuSensorRec *>(static_cast<const uint8_t *>(rbSatMap) + kSensorOutHeader);
    double magOff[3] = {0, 0, 0}; // a solar spectrum's band magnitude minus V
    for (int b = 0; b < nb; ++b) magOff[b] = photo::bandMagFromV(I.bands[(size_t)b].name, 0.0, photo::kSolarBV);
    std::vector<GpuSensorRec> prev, curv;
    auto loadSlot = [&](uint32_t s, std::vector<GpuSensorRec> &out) {
        const uint32_t c = counts[s];
        if (c > kSensorCap) satOverflow += c - kSensorCap;
        const uint32_t k = std::min(c, kSensorCap);
        satRecords += k;
        out.assign(recs + (size_t)s * kSensorCap, recs + (size_t)s * kSensorCap + k);
        std::sort(out.begin(), out.end(), [](const GpuSensorRec &a, const GpuSensorRec &b) { return a.satIdx < b.satIdx; });
    };
    loadSlot(0, prev);
    for (size_t j = 0; j + 1 < d.tb.size(); ++j)
    {
        loadSlot((uint32_t)(j + 1), curv);
        const double dt = d.tb[j + 1] - d.tb[j];
        const double tSeg = 0.5 * (d.tb[j] + d.tb[j + 1]);
        const Basis Bseg = basisAt(tSeg);
        size_t a = 0;
        for (const GpuSensorRec &r1 : curv)
        {
            while (a < prev.size() && prev[a].satIdx < r1.satIdx) ++a;
            if (a >= prev.size()) break;
            if (prev[a].satIdx != r1.satIdx) continue;
            const GpuSensorRec &r0 = prev[a];
            if (r1.satIdx & kMirrorBit) // the same satellite in the water (SatelliteSimPhotoMirror.cpp)
            {
                mirrorSat(r0, r1, d.tb[j], d.tb[j + 1], (uint32_t)j);
                continue;
            }
            const double x0 = d.cx + d.f * r0.xi, y0 = d.cy - d.f * r0.eta;
            const double x1 = d.cx + d.f * r1.xi, y1 = d.cy - d.f * r1.eta;
            const double flare = 0.5 * ((double)r0.flare + (double)r1.flare);
            const double vmag = 6.0 - 2.5 * std::log10(std::max(flare, 1e-30) / 0.008);
            double e[3] = {0, 0, 0};
            // What the rendered scene lets through at the segment's middle (terrain, clouds): 1 without a scene.
            const double xim = 0.5 * ((double)r0.xi + (double)r1.xi), etam = 0.5 * ((double)r0.eta + (double)r1.eta);
            const double sceneTr = sceneTransmit(glm::normalize(Bseg.z + Bseg.x * xim + Bseg.y * etam), tSeg);
            for (int b = 0; b < nb; ++b) e[b] = I.pointElectronsPerSec(vmag + magOff[b], b) * dt * sceneTr;
            const size_t before = queue.size();
            if (sceneTr > 0.0) pushInst(x0, y0, x1, y1, e, dt); // one segment = this sub-step's time
            satSegments += queue.size() - before;
            double u0, u1;
            if (!videoRun && clipSeg(x0, y0, x1, y1, (double)tw, (double)th, u0, u1) && u1 > u0)
            {
                SatTruth &t = truth[r1.satIdx];
                const double tin = (d.tb[j] - t0) + u0 * dt, tout = (d.tb[j] - t0) + u1 * dt;
                const double xin = x0 + (x1 - x0) * u0, yin = y0 + (y1 - y0) * u0;
                const double xout = x0 + (x1 - x0) * u1, yout = y0 + (y1 - y0) * u1;
                if (t.segs == 0 || tin < t.tIn)
                {
                    t.tIn = tin;
                    t.x0 = xin;
                    t.y0 = yin;
                }
                if (t.segs == 0 || tout > t.tOut)
                {
                    t.tOut = tout;
                    t.x1 = xout;
                    t.y1 = yout;
                }
                const double din = (u1 - u0) * dt;
                t.idx = r1.satIdx;
                t.constIdx = r1.constIdx;
                for (int b = 0; b < nb; ++b) t.e[b] += e[b] * (u1 - u0);
                t.flareDt += flare * din;
                t.omegaDt += 0.5 * ((double)r0.omega + (double)r1.omega) * din;
                t.rangeDt += 0.5 * ((double)r0.rangeM + (double)r1.rangeM) * din;
                t.dtIn += din;
                t.sinEl = r1.sinEl;
                ++t.segs;
            }
        }
        prev.swap(curv);
    }
}

// ── Seam 1: the batch a provider sees, and the built-in providers ─────────────────────────────────────────────────
struct SatelliteSim::PhotoState::BatchImpl final : SourceBatch
{
    PhotoState &P;
    double sinLimb = 0.0; // sine of the horizon's dip at the observer's height
    BatchImpl(PhotoState &p, const std::vector<double> &t, const std::vector<Basis> &b) : SourceBatch(t, b, p.cur()), P(p) {}
    bool pixelOf(const Basis &b, const glm::dvec3 &e, double &x, double &y) const override { return P.pixelOf(b, e, x, y); }
    void addPoint(const glm::dvec3 &e, const double rate0[3]) override
    {
        const size_t n = tb.size() - 1;
        if (glm::dot(e, B[0].z) < cosField && glm::dot(e, B[n].z) < cosField) return;
        if (glm::dot(e, obsMid.ez) < sinLimb) return; // under the horizon (no terrain in phase 1)
        // ... x what the rendered scene lets through there: nothing behind terrain, the clouds' transmittance.
        const double tr = std::pow(10.0, -0.4 * atmExtinctionMag(obsMid.obsEci, e, 0.0, extinctionCoeff)) * P.sceneTransmit(e, tMid);
        if (tr <= 0.0) return;
        const double rate[3] = {rate0[0] * tr, rate0[1] * tr, rate0[2] * tr};
        P.emit(B, tb, e, rate);
    }
    void addSegment(double x0, double y0, double x1, double y1, const double electrons[3]) override { P.pushInst(x0, y0, x1, y1, electrons); }
    void addImage(const float *ePerSec, int x, int y, int w, int h) override { P.addImage(ePerSec, x, y, w, h, total); }
};

struct SatelliteSim::PhotoState::StarSource final : SourceProvider
{
    const char *name() const override { return "stars"; }
    void addBatch(SatelliteSim &sim, SourceBatch &b) override
    {
        PhotoState &P = *sim.photo_;
        if (P.wantStars && !P.deepOwnsStars) // the deep star tiles hold these stars too (SatelliteSimPhotoSky.cpp)
            for (size_t i = 0; i < P.starEci.size(); ++i)
            {
                const double r[3] = {P.starRate[i][0], P.starRate[i][1], P.starRate[i][2]};
                b.addPoint(P.starEci[i], r);
            }
    }
    void truthSources(SatelliteSim &sim, double limitMagV, const TruthAdd &add) override
    {
        const PhotoState &P = *sim.photo_;
        if (!P.wantStars || P.deepOwnsStars) return;
        for (size_t i = 0; i < P.starEci.size() && i < sim.starInfo_.size(); ++i)
            if ((double)sim.starInfo_[i].vmag <= limitMagV) add(0, (int)i, P.starEci[i], sim.starInfo_[i].vmag, sim.starInfo_[i].bv);
    }
};

struct SatelliteSim::PhotoState::PlanetSource final : SourceProvider
{
    const char *name() const override { return "planets"; }
    static glm::dvec3 dirOf(const PlanetState &ps)
    {
        const double len = glm::length(ps.geoEci);
        return len > 0.0 ? ps.geoEci / len : glm::dvec3(ps.eciDir);
    }
    static double magOf(SatelliteSim &sim, int p)
    {
        const PlanetState &ps = sim.planetStates[p];
        return planetApparentMagnitude((PlanetId)p, ps.sunDistAU, ps.distanceAU, ps.phaseAngleDeg, sim.planetView[p].sinRingB);
    }
    void addBatch(SatelliteSim &sim, SourceBatch &b) override
    {
        const PhotoState &P = *sim.photo_;
        const photo::Instrument &I = b.inst;
        if (P.wantPlanets && sim.showPlanets)
            for (int p = 0; p < kPlanetCount; ++p)
            {
                const glm::dvec3 e = dirOf(sim.planetStates[p]);
                const double v = magOf(sim, p);
                double r[3] = {0, 0, 0};
                for (int k = 0; k < b.bands; ++k)
                    r[k] = I.pointElectronsPerSec(photo::bandMagFromV(I.bands[(size_t)k].name, v, 0.85), k);
                b.addPoint(e, r);
            }
    }
    void truthSources(SatelliteSim &sim, double limitMagV, const TruthAdd &add) override
    {
        const PhotoState &P = *sim.photo_;
        if (!(P.wantPlanets && sim.showPlanets)) return;
        for (int p = 0; p < kPlanetCount; ++p)
            if (magOf(sim, p) <= limitMagV) add(1, p, dirOf(sim.planetStates[p]), magOf(sim, p), 0.85);
    }
};

struct SatelliteSim::PhotoState::CometSource final : SourceProvider
{
    const char *name() const override { return "comets"; }
    static glm::dvec3 dirEciOf(const glm::dvec3 &toCometEcl, double t)
    {
        const double eps = (23.439 - 0.0000004 * (t / 86400.0)) * kRadP;
        const double ce = std::cos(eps), se = std::sin(eps);
        return glm::normalize(glm::dvec3(toCometEcl.x, toCometEcl.y * ce - toCometEcl.z * se,
                                         toCometEcl.y * se + toCometEcl.z * ce));
    }
    void addBatch(SatelliteSim &sim, SourceBatch &b) override
    {
        const PhotoState &P = *sim.photo_;
        const photo::Instrument &I = b.inst;
        if (!sim.cometsEnabled || !(P.wantPlanets || P.wantSky)) return;
        for (const CometNow &cn : sim.cometNow_)
        {
            // Where the air lifts it, as its coma, its tail (comet_composite.frag) and the Sun beside it are drawn.
            const ObsFrame fr = obsFrameAt(P.obsU, P.obsR, b.tMid);
            const glm::dvec3 up(cn.headEnuDrawn - cn.headEnu);
            const glm::dvec3 e = glm::normalize(dirEciOf(cn.g.toComet, b.tMid) + fr.ex * up.x + fr.ey * up.y + fr.ez * up.z);
            // Inner-coma point head (tail + outer coma are added in physical u by cometsRecordPhotoDraw).
            const double v = cn.magPoint;
            double r[3] = {0, 0, 0};
            for (int k = 0; k < b.bands; ++k)
                r[k] = I.pointElectronsPerSec(photo::bandMagFromV(I.bands[(size_t)k].name, v, 0.72), k);
            b.addPoint(e, r);
        }
    }
};

struct SatelliteSim::PhotoState::TestSource final : SourceProvider
{
    const char *name() const override { return "test"; }
    void addBatch(SatelliteSim &sim, SourceBatch &b) override
    {
        const PhotoState &P = *sim.photo_;
        const photo::Instrument &I = b.inst;
        for (const TestSrc &ts : P.tests)
        {
            double r[3] = {0, 0, 0};
            for (int k = 0; k < b.bands; ++k)
                r[k] = I.pointElectronsPerSec(photo::bandMagFromV(I.bands[(size_t)k].name, ts.mag, ts.bv), k);
            b.addPoint(raDecDir(ts.ra, ts.dec), r);
        }
    }
    void truthSources(SatelliteSim &sim, double limitMagV, const TruthAdd &add) override
    {
        const PhotoState &P = *sim.photo_;
        for (size_t i = 0; i < P.tests.size(); ++i)
            if (P.tests[i].mag <= limitMagV) add(2, (int)i, raDecDir(P.tests[i].ra, P.tests[i].dec), P.tests[i].mag, P.tests[i].bv);
    }
};

// The satellites: GPU work per batch (dispatchSats), collected two frames later (collectSats) into swept segments
// and the truth list.
struct SatelliteSim::PhotoState::SatSource final : SourceProvider
{
    const char *name() const override { return "satellites"; }
    void recordBatch(SatelliteSim &sim, const std::vector<double> &tb, VkCommandBuffer cmd, VulkanContext &ctx,
                     const SatOrbitPC &livePc) override
    {
        PhotoState &P = *sim.photo_;
        if (P.wantSats && sim.activeSatCount > 0) P.dispatchSats(sim, cmd, ctx, livePc, tb);
    }
    void collect(SatelliteSim &sim, VulkanContext &ctx) override { sim.photo_->collectSats(sim, ctx); }
    bool pending(SatelliteSim &sim) const override { return sim.photo_->batchesInFlight != 0; }
};

// Two satellites colliding (kCollVis, refreshed by each of the eye's frames with a 45-s look ahead: kesslerFillCollisions).
// The projectile as the point of light it is on its approach, and the impact's flash: the smaller body's kinetic energy x
// 1e-3 as light over ~0.2 s, carried with the pair's centre of mass, the same light model and decay as the eye's. The
// fragments are roster / pool satellites (SatSource); the micro-debris glitter and the bodies' shapes are not drawn.
struct SatelliteSim::PhotoState::CollisionSource final : SourceProvider
{
    const char *name() const override { return "collisions"; }
    void addBatch(SatelliteSim &sim, SourceBatch &b) override
    {
        const PhotoState &P = *sim.photo_;
        if (!P.wantSats || sim.kCollVis.empty() || !sim.kesslerEnabled) return;
        const size_t n = b.tb.size() - 1;
        const glm::dvec3 sunD = glm::normalize(glm::dvec3(sim.sunDirECI));
        // The boundary times' axes, between them by the fraction.
        auto basisOf = [&](double t) {
            size_t j = 0;
            while (j + 1 < n && b.tb[j + 1] <= t) ++j;
            const double len = b.tb[j + 1] - b.tb[j], f = len > 0.0 ? std::clamp((t - b.tb[j]) / len, 0.0, 1.0) : 0.0;
            Basis r;
            r.z = glm::normalize(glm::mix(b.B[j].z, b.B[j + 1].z, f));
            r.x = glm::mix(b.B[j].x, b.B[j + 1].x, f);
            r.x = glm::normalize(r.x - r.z * glm::dot(r.x, r.z));
            r.y = glm::cross(r.z, r.x);
            if (glm::dot(r.y, b.B[j].y) < 0.0) r.y = -r.y;
            return r;
        };
        // Light of magnitude v(t) for t in [ta, tb], integrated as `seconds` of it, on the way from pa to pb (ECI).
        auto streak = [&](double ta, const glm::dvec3 &pa, double te, const glm::dvec3 &pb, double v, double bv, double seconds) {
            const ObsFrame fa = obsFrameAt(P.obsU, P.obsR, ta), fb = obsFrameAt(P.obsU, P.obsR, te);
            const glm::dvec3 ea = glm::normalize(pa - fa.obsEci), eb = glm::normalize(pb - fb.obsEci);
            const glm::dvec3 em = glm::normalize(ea + eb);
            const double k = satphot::kEarthRadiusM / std::max(P.obsR, 1.0);
            if (glm::dot(em, b.obsMid.ez) < (k < 1.0 ? -std::sqrt(1.0 - k * k) : 0.0)) return; // behind the Earth
            double x0, y0, x1, y1;
            if (!b.pixelOf(basisOf(ta), ea, x0, y0) || !b.pixelOf(basisOf(te), eb, x1, y1)) return;
            const double m = 200.0;
            if (std::max(x0, x1) < -m || std::max(y0, y1) < -m || std::min(x0, x1) > b.width + m || std::min(y0, y1) > b.height + m) return;
            const double tr = std::pow(10.0, -0.4 * atmExtinctionMag(b.obsMid.obsEci, em, 0.0, b.extinctionCoeff)) * P.sceneTransmit(em, b.tMid);
            double e[3] = {0, 0, 0};
            for (int c = 0; c < b.bands; ++c) e[c] = b.rate(v, bv, c) * seconds * tr;
            if (e[0] + e[1] + e[2] > 0.0) b.addSegment(x0, y0, x1, y1, e);
        };
        for (const KCollVis &c : sim.kCollVis)
        {
            if (c.tgt >= sim.satOrbits.size()) continue;
            // (1) the approach
            if (!c.grid && c.prjType >= 0 && (size_t)c.prjType < sim.satTypes.size() && sim.satTypes[c.prjType].isModel())
                for (size_t j = 0; j < n; ++j)
                {
                    const double ta = b.tb[j], te = std::min(b.tb[j + 1], c.te);
                    if (te <= ta) break;
                    glm::dvec3 pa, pb, pm, va, vb, vm;
                    if (!sim.kesslerCollStandIn(c, ta, pa, va) || !sim.kesslerCollStandIn(c, te, pb, vb)) continue;
                    const double tm = 0.5 * (ta + te);
                    if (!sim.kesslerCollStandIn(c, tm, pm, vm)) continue;
                    const double s = glm::dot(pm, sunD);
                    if (s <= 0.0 && glm::length(pm - s * sunD) <= satphot::kEarthRadiusM) continue; // in the Earth's shadow
                    const SatelliteType &ty = sim.satTypes[c.prjType];
                    SatPhotInputs in;
                    in.sunDirEci = sunD;
                    in.obsEci = b.obsMid.obsEci;
                    in.flareTiltRad = glm::radians((double)sim.flareMitigationTiltDeg);
                    const SatPhotResult r = evalSatPhotometry(ty.groups, ty.lobes, sim.kesslerCollStandInElems(c, tm, pm, vm), tm, in);
                    if (std::isfinite(r.magnitude)) streak(ta, pa, te, pb, r.magnitude, 0.65, te - ta);
                }
            // (2) the flash, 1 s of it (0.85 e^(-age / 0.06 s) + 0.15 e^(-age / 0.18 s) of its peak)
            const double t0 = std::max(b.tb.front(), c.te), t1 = std::min(b.tb.back(), c.te + 1.0);
            if (t1 <= t0) continue;
            auto light = [](double age) { return 0.85 * 0.06 * (1.0 - std::exp(-age / 0.06)) + 0.15 * 0.18 * (1.0 - std::exp(-age / 0.18)); };
            const SatOrbitElems el = sim.orbitElemsOf(sim.satOrbits[c.tgt]);
            const SatOrbitState at = satOrbitStateAt(el, c.te);
            const glm::dvec3 R = glm::normalize(at.posEci), N = glm::normalize(glm::cross(at.posEci, at.velEci)), A = glm::cross(N, R);
            const glm::dvec3 drift = (c.mP / std::max(c.mT + c.mP, 1e-3)) * (R * c.vrelL.x + A * c.vrelL.y + N * c.vrelL.z);
            auto posAt = [&](double t) { return satOrbitStateAt(el, t).posEci + drift * (t - c.te); };
            const double J = 1e-3 * 0.5 * c.massKg * c.vrel * c.vrel / 0.2 / (4.0 * kPiP) / 1361.0;
            constexpr int kPieces = 12;
            for (int i = 0; i < kPieces; ++i)
            {
                const double ta = t0 + (t1 - t0) * i / kPieces, te = t0 + (t1 - t0) * (i + 1) / kPieces;
                const glm::dvec3 pa = posAt(ta), pb = posAt(te);
                const double rng = std::max(glm::length(pa - b.obsMid.obsEci), 1.0);
                streak(ta, pa, te, pb, -26.74 - 2.5 * std::log10(std::max(J / (rng * rng), 1e-300)), 0.9, light(te - c.te) - light(ta - c.te));
            }
        }
    }
};

std::vector<std::shared_ptr<SourceProvider>> &satphoto::sourceProviders()
{
    static std::vector<std::shared_ptr<SourceProvider>> providers;
    return providers;
}

void satphoto::registerSourceProvider(std::shared_ptr<SourceProvider> p)
{
    if (p) sourceProviders().push_back(std::move(p));
}

// The built-in ones, first in the list and in the order their instances have always been queued.
void SatelliteSim::PhotoState::registerBuiltinSources()
{
    static bool registered = false;
    if (registered) return;
    registered = true;
    auto &v = satphoto::sourceProviders();
    registerMirrorSource();
    const std::shared_ptr<SourceProvider> builtin[6] = {std::make_shared<StarSource>(), std::make_shared<PlanetSource>(),
                                                        std::make_shared<CometSource>(), std::make_shared<TestSource>(),
                                                        std::make_shared<SatSource>(), std::make_shared<CollisionSource>()};
    v.insert(v.begin(), std::begin(builtin), std::end(builtin));
}

bool SatelliteSim::PhotoState::sourcesPending(SatelliteSim &sim) const
{
    for (const auto &p : satphoto::sourceProviders())
        if (p->pending(sim)) return true;
    return false;
}

// PhotoState::addImage (SourceBatch::addImage) is in SatelliteSimPhotoSky.cpp: an image layer added on the GPU.

// One batch of sub-steps (boundaries tb[0..n]): every provider's CPU sources (stars, planets, test sources, ...)
// into the instance queue, the sky into the background grid. The caller then lets the providers record GPU work
// for the same boundaries (the satellites).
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
    BatchImpl batch(*this, tb, B);
    batch.bands = nb;
    batch.bin = bin;
    batch.tMid = tMid;
    batch.total = total;
    batch.obsMid = fm;
    batch.basisMid = Bm;
    batch.width = tw;
    batch.height = th;
    batch.focalPx = f;
    batch.centreX = centreX();
    batch.centreY = centreY();
    batch.fieldRadiusRad = std::min(std::atan(halfDiag / f) + 0.5 * kRadP, 87.0 * kRadP);
    batch.cosField = cosCull;
    batch.extinctionCoeff = kExt;
    batch.limitRate = sourceLimitRate;
    batch.sinLimb = sinLimb;
    skyFinish(sim); // the star list, when it waited for a scene render that did not come (failed, or went away)
    batch.limitRate = sourceLimitRate;
    for (const auto &p : satphoto::sourceProviders())
    {
        FPROF_SCOPE(p->name());
        p->addBatch(sim, batch);
    }
    FPROF_SCOPE("photo.sceneSky");
    sceneAddBatch(sim, tb); // the rendered scene's layers (when this exposure has them)
    const bool sceneSky = sceneOwnsSky();

    // The sky: starSkyLum per grid direction (10^(-0.4 B), B in mag/arcsec^2) in each band's colour (skyLumBands: every
    // term its own spectrum) -> electrons per pixel. A pixel's solid angle on a flat sensor falls as cos^3 of the field
    // angle.
    if (wantSky)
    {
        double sky0[3] = {0, 0, 0};
        for (int b = 0; b < nb; ++b) sky0[b] = I.skyElectronsPerPxSec(0.0, b, bin);
        for (int gy = 0; gy <= kBgGy; ++gy)
            for (int gx = 0; gx <= kBgGx; ++gx)
            {
                const double xi = ((double)gx / kBgGx * tw - centreX()) / f;
                const double eta = -((double)gy / kBgGy * th - centreY()) / f;
                const double cos3 = std::pow(1.0 + xi * xi + eta * eta, -1.5);
                const glm::dvec3 d = glm::normalize(Bm.z + Bm.x * xi + Bm.y * eta);
                const glm::dvec3 enu(glm::dot(d, fm.ex), glm::dot(d, fm.ey), glm::dot(d, fm.ez));
                double bearing = std::atan2(enu.x, enu.y);
                if (bearing < 0.0) bearing += 2.0 * kPiP;
                double lumB[3];
                const double lum = skyLumBands(sim, bearing, std::max(enu.z, 0.0), lumB);
                // With the scene in the exposure the model's sky is in the render (sat_sky.frag SKY_SENSOR adds it for
                // sky rays, x the clouds' transmittance): the flat grid is not drawn, only kept as the expected value.
                float *dst = &bgPending[((size_t)gy * (kBgGx + 1) + gx) * 3];
                for (int b = 0; b < nb && !sceneSky; ++b) dst[b] += (float)(sky0[b] * lumB[b] * cos3 * total);
                if (gx == kBgGx / 2 && gy == kBgGy / 2)
                {
                    for (int b = 0; b < nb; ++b) bgCenter[b] += sky0[b] * lumB[b] * cos3 * total;
                    skyMagCenter = lum > 0.0 ? -2.5 * std::log10(lum) : 99.0;
                }
            }
        bgDirty = !sceneSky;
    }
    accS += total;
}

// ── The sky's colour (photo-mode.md "The sky's colour") ──────────────────────────────────────────────────────────────
// starSkyLum term by term. natural, city and the Moon are starSky_'s own; the beams are starSkyLum's beam lines again
// (sat_sky.frag beamSkyRatio is their GPU twin: change one, change all three); twilight is what the sum leaves.
void SatelliteSim::starSkySplit(float bearingRad, float mu, float &total, float terms[5]) const
{
    const StarSkyTerms &k = starSky_;
    total = starSkyLum(bearingRad, mu);
    const float kPsfK = 1.3287712f; // 0.4 * log2(10)
    const float secF = bearingRad * ((float)kNumLightSectors / (2.0f * glm::pi<float>())) - 0.5f;
    const int sec0 = (int)floorf(secF);
    const float secFrac = secF - float(sec0);
    const int s0 = ((sec0 % kNumLightSectors) + kNumLightSectors) % kNumLightSectors, s1 = (s0 + 1) % kNumLightSectors;
    // The sector dome only without the beam light volume (sat_sky.frag beamSkyRatio, issue_20261217_181258).
    const float bRawAz = (cv2BvSites > 0) ? 0.0f : beamGlowDomeRaw[s0] + (beamGlowDomeRaw[s1] - beamGlowDomeRaw[s0]) * secFrac;
    const float bElF = 0.25f / (std::max(mu, 0.0f) + 0.25f);
    const float bRawDir = std::max(bRawAz * (bElF * bElF), k.beamIsoRaw);
    terms[photo::kSkyNatural] = k.Lp;
    terms[photo::kSkyCity] = k.Lp * skyglowRatioAt(bearingRad, mu);
    terms[photo::kSkyMoon] = k.Lmoon;
    terms[photo::kSkyBeam] = k.beamAtmFrac * bRawDir * 4.0f * exp2f(-kPsfK * 18.0f);
    terms[photo::kSkyTwilight] = std::max(total - terms[photo::kSkyNatural] - terms[photo::kSkyCity] - terms[photo::kSkyMoon] -
                                              terms[photo::kSkyBeam], 0.0f);
}

void SatelliteSim::PhotoState::skyColourRefresh(const SatelliteSim &sim) const
{
    const photo::Instrument &I = cur();
    const bool bayer = I.bayer && I.bands.size() == 3;
    // The lamp mix changes over degrees (the styles' soft borders): keyed on a 0.25-degree cell.
    const double lat = std::round((double)sim.obsLatDeg * 4.0) / 4.0, lon = std::round((double)sim.obsLonDeg * 4.0) / 4.0;
    char buf[64];
    std::snprintf(buf, sizeof buf, "|%d|%.2f|%.2f|%.3f", bayer ? 1 : 0, lat, lon, (double)sim.cityLampColour);
    std::string key = buf;
    for (const photo::InstrumentBand &b : I.bands) key += "|" + b.name;
    if (key == skyFacKey) return;
    skyFacKey = key;
    photo::LampMix mix = photo::lampMixAt(lat, lon);
    mix.real = (double)sim.cityLampColour;
    skyLampLed = mix.led, skyLampCool = mix.cool;
    for (int b = 0; b < 3; ++b)
    {
        const bool has = b < (int)I.bands.size();
        sunFac[b] = has ? photo::solarBandFactor(I.bands[(size_t)b].name, bayer) : 1.0;
        for (int t = 0; t < photo::kSkyTermCount; ++t)
            skyFac[t][b] = has ? photo::skyBandFactor(t, I.bands[(size_t)b].name, bayer, mix) : 1.0;
    }
}

double SatelliteSim::PhotoState::skyLumBands(const SatelliteSim &sim, double bearing, double mu, double out[3]) const
{
    if (!std::isnan(skyMagOverride))
    {
        const double l = std::pow(10.0, -0.4 * skyMagOverride);
        out[0] = out[1] = out[2] = l;
        return l;
    }
    skyColourRefresh(sim);
    float total = 0.0f, terms[5];
    sim.starSkySplit((float)bearing, (float)mu, total, terms);
    // total + sum (f - 1) x term: a band whose factors are all 1 (V) gets starSkyLum exactly.
    for (int b = 0; b < 3; ++b)
    {
        double l = (double)total;
        for (int t = 0; t < photo::kSkyTermCount; ++t) l += (skyFac[t][b] - 1.0) * (double)terms[t];
        out[b] = std::max(l, 0.0);
    }
    return (double)total;
}
