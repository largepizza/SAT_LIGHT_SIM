// Photo mode, the sources: everything that produces splat instances (stars, planets, test sources on the CPU in
// double; satellites from the sat_orbit sensor pass). docs/subsystems/photo-mode.md.

#include "SatelliteSimPhoto.h"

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

void SatelliteSim::PhotoState::pushInst(double x0, double y0, double x1, double y1, const double e[3])
{
    const double R = 4.0 * sigmaPx + 2.0;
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
        pushInst(xa, ya, xb, yb, el);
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
        pushInst(x0, y0, x1, y1, el);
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
        gp[s].misc = glm::vec4((float)cosCull, minFlare, 0.0f, 0.0f);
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
        size_t a = 0;
        for (const GpuSensorRec &r1 : curv)
        {
            while (a < prev.size() && prev[a].satIdx < r1.satIdx) ++a;
            if (a >= prev.size()) break;
            if (prev[a].satIdx != r1.satIdx) continue;
            const GpuSensorRec &r0 = prev[a];
            const double x0 = d.cx + d.f * r0.xi, y0 = d.cy - d.f * r0.eta;
            const double x1 = d.cx + d.f * r1.xi, y1 = d.cy - d.f * r1.eta;
            const double flare = 0.5 * ((double)r0.flare + (double)r1.flare);
            const double vmag = 6.0 - 2.5 * std::log10(std::max(flare, 1e-30) / 0.008);
            double e[3] = {0, 0, 0};
            for (int b = 0; b < nb; ++b) e[b] = I.pointElectronsPerSec(vmag + magOff[b], b) * dt;
            const size_t before = queue.size();
            pushInst(x0, y0, x1, y1, e);
            satSegments += queue.size() - before;
            double u0, u1;
            if (clipSeg(x0, y0, x1, y1, (double)tw, (double)th, u0, u1) && u1 > u0)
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
