// Photo mode, the harness command `sensor` (docs/HARNESS.md; kHelp in SatelliteSimHarness.cpp).

#include "SatelliteSimPhoto.h"

#include "stb_image_write.h" // the implementation lives in UIRenderer.cpp

using namespace satphoto;

// ── Harness: sensor <state|list|use|point|set|star|expose|stats|sats|dump|png|stretch|view|clear|off> ─────────────
harness::Status SatelliteSim::harnessSensor(harness::Active &a)
{
    using harness::Status;
    const harness::Command &c = a.cmd;
    nlohmann::json &r = a.result;
    auto fail = [&](const std::string &m) {
        a.error = m;
        return Status::Error;
    };
    if (!photo_) photo_ = std::make_shared<PhotoState>();
    PhotoState &P = *photo_;
    P.load(*this);
    if (!ctx_) return fail("sensor: no Vulkan context");
    VulkanContext &ctx = *ctx_;
    const std::string sub = c.pos.empty() ? std::string("state") : lowerP(c.pos[0]);
    auto needTarget = [&]() -> bool {
        P.ensureGpu(*this, ctx);
        return P.img != VK_NULL_HANDLE;
    };
    const char *kNoBlend = "sensor: this device has neither additive blending nor storage-image support on R32G32B32A32_SFLOAT";

    if (sub == "state")
    {
        r["sensor"] = P.stateJson(*this);
        return Status::Done;
    }
    if (sub == "list")
    {
        nlohmann::json arr = nlohmann::json::array();
        for (const photo::Instrument &I : P.instruments)
            arr.push_back({{"id", I.id}, {"name", I.name}, {"scale_arcsec_px", I.plateScaleArcsec()},
                           {"field_deg", {I.fieldDeg(I.widthPx), I.fieldDeg(I.heightPx)}}, {"area_m2", I.effectiveAreaM2()},
                           {"f_ratio", I.focalRatio()}, {"sensor_px", {I.widthPx, I.heightPx}}, {"bands", I.bands.size()},
                           {"mount", photo::mountName(I.mount)}, {"sub_exposure_s", I.subExposureS}});
        r["instruments"] = arr;
        if (!P.loadNote.empty()) r["note"] = P.loadNote;
        return Status::Done;
    }
    if (P.exposing && a.frame == 0 && sub != "expose" && sub != "view" && sub != "stretch")
        return fail("sensor: an exposure is running (sensor expose wait=1 waits for it)");

    if (sub == "use")
    {
        if (c.pos.size() >= 2)
        {
            const std::string id = lowerP(c.pos[1]);
            int found = -1;
            for (size_t i = 0; i < P.instruments.size(); ++i)
                if (lowerP(P.instruments[i].id) == id) found = (int)i;
            if (found < 0) return fail("sensor use: no instrument \"" + id + "\" (sensor list)");
            if (found != P.inst)
            {
                P.inst = found;
                P.bin = 1;
                P.winDx = P.winDy = 0.0;
                P.exposureS = P.cur().subExposureS;
                P.tracking = P.cur().mount == photo::Mount::Fixed ? 0 : (P.cur().mount == photo::Mount::AltAz ? 1 : 2);
            }
        }
        if (c.has("mode"))
        {
            const std::string m = lowerP(c.str("mode"));
            if (m != "window" && m != "binned") return fail("sensor use: mode=window|binned");
            P.mode = m == "binned" ? 1 : 0;
            P.bin = 1;
        }
        if (c.has("bin")) P.bin = std::clamp((int)c.num("bin", 1), 1, 64), P.mode = 1;
        if (c.has("dx")) P.winDx = c.num("dx", 0.0);
        if (c.has("dy")) P.winDy = c.num("dy", 0.0);
        P.sizeTarget();
        if (!needTarget()) return fail(kNoBlend);
        P.clearPending = true;
        P.viewOn = true;
        r["sensor"] = P.stateJson(*this);
        return Status::Done;
    }
    if (sub == "point")
    {
        const double tNow = (double)simDayJ2000 * 86400.0 + simSecInDay;
        if (c.has("sat"))
        {
            // Where satellite <sat> will be `lead` seconds from now: a streak through the centre mid-exposure.
            int idx = -1;
            if (lowerP(c.str("sat")) == "best")
            {
                // The brightest roster satellite above 30 deg in the last exposure's truth list.
                double best = 0.0;
                for (const auto &kv : P.truth)
                {
                    const PhotoState::SatTruth &t = kv.second;
                    const double fl = t.dtIn > 0.0 ? t.flareDt / t.dtIn : 0.0;
                    if (t.idx < activeSatCount && t.sinEl > 0.5f && fl > best) best = fl, idx = (int)t.idx;
                }
                if (idx < 0) return fail("sensor point: sat=best found no satellite above 30 deg in the last exposure");
            }
            else
                idx = (int)c.num("sat", -1);
            if (idx < 0 || (uint32_t)idx >= activeSatCount) return fail("sensor point: sat out of range");
            r["sat"] = idx;
            const double t = tNow + c.num("lead", 0.0);
            const glm::dvec3 u = glm::normalize(glm::dvec3(obsDir));
            const ObsFrame f = obsFrameAt(u, followActive ? followRadiusM : (double)obsEyeRadiusM(), t);
            const glm::dvec3 d = glm::normalize(satOrbitStateAt(orbitElemsOf(satOrbits[(size_t)idx]), t).posEci - f.obsEci);
            P.pointRaDec = true;
            P.dec = std::asin(std::clamp(d.z, -1.0, 1.0)) / kRadP;
            P.ra = std::fmod(std::atan2(d.y, d.x) / kRadP + 360.0, 360.0);
            r["alt"] = std::asin(std::clamp(glm::dot(d, f.ez), -1.0, 1.0)) / kRadP;
        }
        else if (c.has("ra") || c.has("dec"))
        {
            P.pointRaDec = true;
            P.ra = c.num("ra", P.ra);
            P.dec = std::clamp(c.num("dec", P.dec), -90.0, 90.0);
        }
        else if (c.has("az") || c.has("alt"))
        {
            P.pointRaDec = false;
            P.az = c.num("az", P.az);
            P.alt = std::clamp(c.num("alt", P.alt), -90.0, 90.0);
        }
        if (c.has("roll")) P.roll = c.num("roll", 0.0);
        // The pointing both ways, now.
        {
            const glm::dvec3 u = glm::normalize(glm::dvec3(obsDir));
            const ObsFrame f = obsFrameAt(u, followActive ? followRadiusM : (double)obsEyeRadiusM(), tNow);
            glm::dvec3 d;
            if (P.pointRaDec) d = raDecDir(P.ra, P.dec);
            else
            {
                const double az = P.az * kRadP, h = P.alt * kRadP;
                d = f.ex * (std::sin(az) * std::cos(h)) + f.ey * (std::cos(az) * std::cos(h)) + f.ez * std::sin(h);
            }
            r["ra"] = std::fmod(std::atan2(d.y, d.x) / kRadP + 360.0, 360.0);
            r["dec"] = std::asin(std::clamp(d.z, -1.0, 1.0)) / kRadP;
            r["az"] = std::fmod(std::atan2(glm::dot(d, f.ex), glm::dot(d, f.ey)) / kRadP + 360.0, 360.0);
            if (!r.contains("alt") || !c.has("lead")) r["alt_now"] = std::asin(std::clamp(glm::dot(d, f.ez), -1.0, 1.0)) / kRadP;
        }
        r["roll"] = P.roll;
        return Status::Done;
    }
    if (sub == "set")
    {
        if (c.has("track"))
        {
            const std::string t = lowerP(c.str("track"));
            if (t == "fixed") P.tracking = 0;
            else if (t == "altaz" || t == "alt-az") P.tracking = 1;
            else if (t == "equatorial" || t == "eq" || t == "sidereal") P.tracking = 2;
            else if (t == "sat" || t == "satellite") P.tracking = 3;
            else return fail("sensor set: track=fixed|altaz|equatorial|sat");
        }
        if (c.has("sat")) P.trackSat = (int)c.num("sat", -1);
        if (P.tracking == 3 && (P.trackSat < 0 || (uint32_t)P.trackSat >= activeSatCount))
            return fail("sensor set: track=sat needs sat=<index> in the roster");
        if (c.has("t")) P.exposureS = std::clamp(c.num("t", 30.0), 1e-3, 86400.0);
        if (c.has("substep")) P.subStepS = std::clamp(c.num("substep", 0.5), 1e-3, 3600.0);
        if (c.has("seeing")) P.seeing = std::clamp(c.num("seeing", 2.0), 0.0, 60.0);
        if (c.has("accum"))
        {
            // auto = additive blending where the device has it, else compute; compute = the fallback path on any
            // device (its test). Everything on the GPU is rebuilt for the other path; the exposure is dropped.
            const std::string m = lowerP(c.str("accum"));
            if (m != "auto" && m != "compute") return fail("sensor set: accum=auto|compute");
            if (P.exposing) return fail("sensor set: accum cannot change during an exposure");
            const bool want = m == "compute";
            if (want != P.forceCompute)
            {
                P.forceCompute = want;
                if (P.gpuInit && P.gpuCompute != P.useCompute())
                {
                    ctx.drainFrames();
                    P.destroyAll(ctx.device, &ctx);
                    P.viewOn = false;
                    P.done = false;
                }
            }
        }
        if (c.has("extinction")) P.extinction = c.flag("extinction", true);
        if (c.has("sky"))
        {
            const std::string s = lowerP(c.str("sky"));
            P.skyMagOverride = (s == "model" || s == "auto") ? std::numeric_limits<double>::quiet_NaN() : c.num("sky", 21.8);
        }
        if (c.has("stars")) P.wantStars = c.flag("stars", true);
        if (c.has("planets")) P.wantPlanets = c.flag("planets", true);
        if (c.has("sats")) P.wantSats = c.flag("sats", true);
        if (c.has("bg")) P.wantSky = c.flag("bg", true);
        if (c.has("satlimit")) P.satMagLimit = c.num("satlimit", 20.0);
        P.sigmaPx = P.cur().psfSigmaPx(P.seeing, P.bands() == 3 ? 1 : 0, P.bin);
        r["sensor"] = P.stateJson(*this);
        return Status::Done;
    }
    if (sub == "star")
    {
        if (c.pos.size() >= 2 && lowerP(c.pos[1]) == "clear") P.tests.clear();
        else
        {
            const bool here = c.pos.size() >= 2 && lowerP(c.pos[1]) == "here";
            if (!c.has("mag") || (!here && (!c.has("ra") || !c.has("dec"))))
                return fail("sensor star: ra=<deg> dec=<deg> mag=<V> [bv=] | here mag=<V> [bv=] | clear");
            double sra = c.num("ra", 0.0), sdec = c.num("dec", 0.0);
            if (here)
            {
                // At the boresight, as it points now.
                glm::dvec3 d;
                if (P.pointRaDec) d = raDecDir(P.ra, P.dec);
                else
                {
                    const double tNow = (double)simDayJ2000 * 86400.0 + simSecInDay;
                    const ObsFrame f = obsFrameAt(glm::normalize(glm::dvec3(obsDir)), followActive ? followRadiusM : (double)obsEyeRadiusM(), tNow);
                    const double az = P.az * kRadP, h = P.alt * kRadP;
                    d = f.ex * (std::sin(az) * std::cos(h)) + f.ey * (std::cos(az) * std::cos(h)) + f.ez * std::sin(h);
                }
                sra = std::fmod(std::atan2(d.y, d.x) / kRadP + 360.0, 360.0);
                sdec = std::asin(std::clamp(d.z, -1.0, 1.0)) / kRadP;
            }
            P.tests.push_back({sra, sdec, c.num("mag", 10.0), c.num("bv", 0.0)});
            r["ra"] = sra;
            r["dec"] = sdec;
        }
        r["test_sources"] = P.tests.size();
        return Status::Done;
    }
    if (sub == "expose")
    {
        if (a.frame == 0)
        {
            const bool waitOnly = P.exposing;
            if (!waitOnly)
            {
                if (c.has("t")) P.exposureS = std::clamp(c.num("t", 30.0), 1e-3, 86400.0);
                if (!needTarget()) return fail(kNoBlend);
                P.begin(*this, c.flag("live", false));
            }
            if (P.live && !c.flag("wait", false))
            {
                r["started"] = true;
                r["live"] = true;
                return Status::Done;
            }
        }
        if (P.exposing)
        {
            a.scratch["progress"] = "sub-step " + std::to_string(P.nextSub) + "/" + std::to_string(P.nSub) + ", " +
                                    std::to_string(P.queue.size() - P.queueHead) + " instances queued";
            return Status::Pending;
        }
        if (P.autoStretch && P.readTarget(ctx)) P.autoLevels();
        r["sensor"] = P.stateJson(*this);
        return Status::Done;
    }
    if (sub == "view")
    {
        const std::string v = c.pos.size() >= 2 ? lowerP(c.pos[1]) : std::string("on");
        P.viewOn = !(v == "off" || v == "0");
        if (P.viewOn && !needTarget()) return fail(kNoBlend);
        r["view"] = P.viewOn;
        return Status::Done;
    }
    if (sub == "off")
    {
        P.viewOn = false;
        P.freeCpu(ctx.device);
        r["view"] = false;
        return Status::Done;
    }
    if (sub == "clear")
    {
        if (!needTarget()) return fail(kNoBlend);
        P.clearPending = true;
        P.done = false;
        P.truth.clear();
        P.accS = 0.0;
        P.bgCenter[0] = P.bgCenter[1] = P.bgCenter[2] = 0.0;
        return Status::Done;
    }
    if (sub == "stretch")
    {
        if (c.pos.size() >= 2 && lowerP(c.pos[1]) == "auto")
        {
            P.autoStretch = true;
            if (!P.exposing && P.readTarget(ctx)) P.autoLevels();
        }
        if (c.has("black") || c.has("white"))
        {
            P.autoStretch = false;
            const float b = (float)c.num("black", P.black[0]), w = (float)c.num("white", P.white[0]);
            for (int i = 0; i < 3; ++i) P.black[i] = b, P.white[i] = w;
        }
        if (c.has("beta")) P.beta = (float)std::clamp(c.num("beta", 50.0), 0.0, 1e6);
        r["stretch"] = {{"black", {P.black[0], P.black[1], P.black[2]}}, {"white", {P.white[0], P.white[1], P.white[2]}}, {"beta", P.beta}};
        return Status::Done;
    }
    if (sub == "sats")
    {
        // The truth list: every satellite streak that crossed the target, brightest first.
        std::vector<const PhotoState::SatTruth *> v;
        for (const auto &kv : P.truth) v.push_back(&kv.second);
        std::sort(v.begin(), v.end(), [](const PhotoState::SatTruth *x, const PhotoState::SatTruth *y) { return x->e[0] > y->e[0]; });
        const size_t n = std::min(v.size(), (size_t)std::max(1.0, c.num("n", 20.0)));
        nlohmann::json arr = nlohmann::json::array();
        for (size_t i = 0; i < n; ++i)
        {
            const PhotoState::SatTruth &t = *v[i];
            const double flare = t.dtIn > 0.0 ? t.flareDt / t.dtIn : 0.0;
            arr.push_back({{"sat", t.idx}, {"constellation", t.constIdx < constellations.size() ? constellations[t.constIdx].name : std::string("?")},
                           {"x0", t.x0}, {"y0", t.y0}, {"x1", t.x1}, {"y1", t.y1}, {"t_in", t.tIn}, {"t_out", t.tOut},
                           {"electrons", {t.e[0], t.e[1], t.e[2]}}, {"mag_v", 6.0 - 2.5 * std::log10(std::max(flare, 1e-30) / 0.008)},
                           {"omega_arcsec_s", t.dtIn > 0.0 ? t.omegaDt / t.dtIn * kArcsecPerRadP : 0.0},
                           {"range_km", t.dtIn > 0.0 ? t.rangeDt / t.dtIn * 1e-3 : 0.0},
                           {"alt_deg", std::asin(std::clamp((double)t.sinEl, -1.0, 1.0)) / kRadP}, {"segments", t.segs}});
        }
        r["sats"] = arr;
        r["count"] = v.size();
        r["overflow"] = P.satOverflow;
        return Status::Done;
    }
    if (sub == "stats" || sub == "dump" || sub == "png")
    {
        if (!P.img) return fail("sensor " + sub + ": no exposure yet (sensor expose)");
        if (!P.readTarget(ctx)) return fail("sensor " + sub + ": could not read the target back");
        const float *px = P.cpuPx;
        const uint32_t W = P.imgW, H = P.imgH;
        const int nb = P.bands();
        const std::string dir = harnessRunner_ ? harnessRunner_->runDir() + "/captures/" : std::string();
        if (sub == "stats")
        {
            // The background: the median over a subsample (band 0 first), then the aperture at a pixel or RA/Dec.
            const size_t n = (size_t)W * H, step = std::max<size_t>(1, n / 1000000);
            nlohmann::json med = nlohmann::json::array(), tot = nlohmann::json::array(), mxj = nlohmann::json::array();
            double medv[3] = {0, 0, 0};
            std::vector<float> s;
            for (int b = 0; b < nb; ++b)
            {
                s.clear();
                double sum = 0.0;
                float mx = -1e30f;
                size_t mxi = 0;
                for (size_t i = 0; i < n; ++i)
                {
                    const float v = px[i * 4 + (size_t)b];
                    sum += v;
                    if (v > mx) mx = v, mxi = i;
                    if (i % step == 0) s.push_back(v);
                }
                std::nth_element(s.begin(), s.begin() + s.size() / 2, s.end());
                medv[b] = s[s.size() / 2];
                med.push_back(medv[b]);
                tot.push_back(sum);
                mxj.push_back({{"e", mx}, {"x", mxi % W}, {"y", mxi / W}});
            }
            r["background_median_e"] = med;
            r["background_expected_e"] = {P.bgCenter[0], P.bgCenter[1], P.bgCenter[2]};
            r["total_e"] = tot;
            r["max"] = mxj;
            r["exposure_s"] = P.accS;
            r["sky_mag_centre"] = P.skyMagCenter;
            double ax = c.num("x", P.centreX()), ay = c.num("y", P.centreY());
            if (c.has("ra") && c.has("dec"))
            {
                if (!P.pixelOf(P.basisAt(P.t0), raDecDir(c.num("ra", 0.0), c.num("dec", 0.0)), ax, ay))
                    return fail("sensor stats: that RA/Dec is behind the sensor");
            }
            if (c.has("x") || c.has("ra") || c.has("r"))
            {
                const double rad = std::max(c.num("r", 4.0 * P.sigmaPx + 3.0), 0.5);
                const int x0 = std::max(0, (int)std::floor(ax - rad)), x1 = std::min((int)W - 1, (int)std::ceil(ax + rad));
                const int y0 = std::max(0, (int)std::floor(ay - rad)), y1 = std::min((int)H - 1, (int)std::ceil(ay + rad));
                double sum[3] = {0, 0, 0}, cxs = 0, cys = 0;
                size_t np = 0;
                for (int y = y0; y <= y1; ++y)
                    for (int x = x0; x <= x1; ++x)
                    {
                        const double dx = x + 0.5 - ax, dy = y + 0.5 - ay;
                        if (dx * dx + dy * dy > rad * rad) continue;
                        ++np;
                        for (int b = 0; b < nb; ++b) sum[b] += (double)px[((size_t)y * W + x) * 4 + (size_t)b] - medv[b];
                        const double v0 = (double)px[((size_t)y * W + x) * 4] - medv[0];
                        cxs += v0 * (x + 0.5);
                        cys += v0 * (y + 0.5);
                    }
                r["aperture"] = {{"x", ax}, {"y", ay}, {"r", rad}, {"pixels", np}, {"electrons", {sum[0], sum[1], sum[2]}},
                                 {"centroid", {sum[0] != 0.0 ? cxs / sum[0] : ax, sum[0] != 0.0 ? cys / sum[0] : ay}}};
            }
            return Status::Done;
        }
        if (dir.empty()) return fail("sensor " + sub + ": no run folder");
        std::string name = c.str("file", "sensor");
        for (char &ch : name)
            if (!(std::isalnum((unsigned char)ch) || ch == '_' || ch == '-')) ch = '_';
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        if (sub == "dump")
        {
            // The raw target: <name>.f32 = height x width x bands little-endian float32 electrons, row 0 at the top,
            // and <name>.sensor.json = the state (instrument, scale, pointing, exposure, truth counts).
            const std::string path = dir + name + ".f32";
            std::ofstream f(path, std::ios::binary);
            if (!f) return fail("sensor dump: cannot write " + path);
            std::vector<float> row((size_t)W * nb);
            for (uint32_t y = 0; y < H; ++y)
            {
                for (uint32_t x = 0; x < W; ++x)
                    for (int b = 0; b < nb; ++b) row[(size_t)x * nb + b] = px[((size_t)y * W + x) * 4 + (size_t)b];
                f.write(reinterpret_cast<const char *>(row.data()), (std::streamsize)(row.size() * sizeof(float)));
            }
            nlohmann::json side = P.stateJson(*this);
            side["schema"] = "sat-light-sim-sensor-dump/1";
            side["file"] = name + ".f32";
            side["width"] = W;
            side["height"] = H;
            side["bands"] = nb;
            side["dtype"] = "<f4";
            side["t0_j2000_s"] = P.t0;
            std::ofstream(dir + name + ".sensor.json") << side.dump(1);
            r["file"] = "captures/" + name + ".f32";
            r["sidecar"] = "captures/" + name + ".sensor.json";
            r["width"] = W;
            r["height"] = H;
            r["bands"] = nb;
            return Status::Done;
        }
        // png: the stretched view at the target's own resolution (the viewfinder's levels unless given).
        float bl[3], wh[3];
        for (int b = 0; b < 3; ++b) bl[b] = (float)c.num("black", P.black[b]), wh[b] = (float)c.num("white", P.white[b]);
        const double beta = c.num("beta", P.beta);
        std::vector<uint8_t> out((size_t)W * H * 3);
        for (size_t i = 0; i < (size_t)W * H; ++i)
            for (int ch = 0; ch < 3; ++ch)
            {
                const int b = nb == 3 ? ch : 0;
                const double v = ((double)px[i * 4 + (size_t)b] - bl[b]) / std::max((double)wh[b] - bl[b], 1e-12);
                out[i * 3 + (size_t)ch] = (uint8_t)std::lround(255.0 * asinhStretch(v, beta));
            }
        const std::string path = dir + name + ".png";
        stbi_write_png_compression_level = 4;
        if (!stbi_write_png(path.c_str(), (int)W, (int)H, 3, out.data(), (int)W * 3)) return fail("sensor png: cannot write " + path);
        r["file"] = "captures/" + name + ".png";
        r["width"] = W;
        r["height"] = H;
        r["stretch"] = {{"black", {bl[0], bl[1], bl[2]}}, {"white", {wh[0], wh[1], wh[2]}}, {"beta", beta}};
        return Status::Done;
    }
    return fail("sensor: state | list | use <id> [mode= bin= dx= dy=] | point [az= alt=|ra= dec=|sat= lead=] [roll=] | set ... | "
                "star ra= dec= mag= | expose [t=] [live=1] [wait=1] | stats [x= y=|ra= dec=] [r=] | sats [n=] | dump [file=] | "
                "png [file=] | stretch [auto] [black= white= beta=] | view on|off | clear | off");
}
