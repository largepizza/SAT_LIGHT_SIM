// Photo mode, the harness command `sensor` (docs/HARNESS.md; kHelp in SatelliteSimHarness.cpp): a parser over
// PhotoState's control methods (SatelliteSimPhoto.h, "Seam 4"), plus the read-outs (state, sats, stats, dump, png).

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
    PhotoState &P = PhotoState::ensure(*this);
    if (!ctx_) return fail("sensor: no Vulkan context");
    VulkanContext &ctx = *ctx_;
    const std::string sub = c.pos.empty() ? std::string("state") : lowerP(c.pos[0]);
    if (sub == "video") return harnessSensorVideo(a); // the video export (SatelliteSimPhotoVideo.cpp)
    if (photoVideoBusy() && a.frame == 0 && sub != "state" && sub != "list")
        return fail("sensor: a video is being made (sensor video wait | stop)");
    if (sub == "cam") return harnessSensorCam(a); // frames, sequences, stacks, FITS (SatelliteSimPhotoExport.cpp)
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
                           {"f_ratio", I.focalRatio()}, {"f_stops", I.fStops()}, {"sensor_px", {I.widthPx, I.heightPx}}, {"bands", I.bands.size()},
                           {"mount", photo::mountName(I.mount)}, {"sub_exposure_s", I.subExposureS}});
        r["instruments"] = arr;
        if (!P.loadNote.empty()) r["note"] = P.loadNote;
        return Status::Done;
    }
    if (P.exposing && a.frame == 0 && sub != "expose" && sub != "view" && sub != "stretch")
        return fail("sensor: an exposure is running (sensor expose wait=1 waits for it)");

    if (sub == "psf") return P.harnessPsf(*this, a); // the pupil PSF: model, focus, mask, spider (SatelliteSimPhotoPsf.cpp)
    if (sub == "sky") return P.harnessSky(*this, a); // SatelliteSimPhotoSky.cpp
    if (sub == "nebula") return P.harnessNebula(*this, a); // the emission layers (SatelliteSimPhotoNebula.cpp)
    if (sub == "target") return harnessPhotoTarget(a); // find / goto a deep-sky object or a body (SatelliteSimPhotoTargets.cpp)
    if (sub == "meter") return P.harnessMeter(*this, a);   // the light meter and auto exposure (SatelliteSimPhotoMeter.cpp)
    if (sub == "live")
    {
        if (c.pos.size() >= 2)
        {
            const std::string arg = lowerP(c.pos[1]);
            if (arg == "on" || arg == "1" || arg == "true")
                P.liveSet(*this, ctx, true);
            else if (arg == "off" || arg == "0" || arg == "false")
                P.liveSet(*this, ctx, false);
            else
                return fail("sensor live: expected on|off|1|0");
        }
        else if (c.has("on"))
        {
            P.liveSet(*this, ctx, c.flag("on", true));
        }
        r["live_view"] = P.liveJson(c.flag("grid", false));
        r["sensor"] = P.stateJson(*this);
        return Status::Done;
    }
    if (sub == "use")
    {
        if (c.pos.size() >= 2)
        {
            const std::string id = lowerP(c.pos[1]);
            const int found = P.findInstrument(id);
            if (found < 0) return fail("sensor use: no instrument \"" + id + "\" (sensor list)");
            P.useInstrument(found);
        }
        if (c.has("mode"))
        {
            const std::string m = lowerP(c.str("mode"));
            if (m != "window" && m != "binned") return fail("sensor use: mode=window|binned");
            P.setMode(m == "binned" ? 1 : 0);
        }
        if (c.has("bin")) P.setBin((int)c.num("bin", 1));
        if (c.has("dx")) P.setWindow(c.num("dx", 0.0), P.winDy);
        if (c.has("dy")) P.setWindow(P.winDx, c.num("dy", 0.0));
        if (c.has("filter"))
        {
            std::string ferr;
            if (!P.setFilter(c.str("filter"), &ferr)) return fail("sensor use: filter: " + ferr);
        }
        if (c.has("solar"))
        {
            const double nd = PhotoState::solarNdFrom(c.str("solar"));
            std::string ferr = "solar=nd5|nd3.8|none (or a density)";
            if (nd < 0.0 || !P.setSolar(nd, &ferr)) return fail("sensor use: " + ferr);
        }
        if (!P.applyTarget(*this, ctx)) return fail(kNoBlend);
        r["sensor"] = P.stateJson(*this);
        return Status::Done;
    }
    if (sub == "point")
    {
        if (c.has("sat"))
        {
            // Where satellite <sat> will be `lead` seconds from now: a streak through the centre mid-exposure.
            int idx = -1;
            if (lowerP(c.str("sat")) == "best")
            {
                idx = P.brightestSat(*this);
                if (idx < 0) return fail("sensor point: sat=best found no satellite above 30 deg in the last exposure");
            }
            else
                idx = (int)c.num("sat", -1);
            if (idx < 0 || (uint32_t)idx >= activeSatCount) return fail("sensor point: sat out of range");
            r["sat"] = idx;
            r["alt"] = P.pointAtSat(*this, idx, c.num("lead", 0.0));
        }
        else if (c.has("ra") || c.has("dec"))
            P.pointAtRaDec(c.num("ra", P.ra), c.num("dec", P.dec));
        else if (c.has("az") || c.has("alt"))
            P.pointAtAzAlt(c.num("az", P.az), c.num("alt", P.alt));
        if (c.has("roll")) P.setRoll(c.num("roll", 0.0));
        // The pointing both ways, now.
        {
            const PhotoState::PointingNow now = P.pointingNow(*this);
            r["ra"] = now.ra;
            r["dec"] = now.dec;
            r["az"] = now.az;
            if (!r.contains("alt") || !c.has("lead")) r["alt_now"] = now.alt;
        }
        r["roll"] = P.roll;
        return Status::Done;
    }
    if (sub == "set")
    {
        if (c.has("track"))
        {
            const std::string t = lowerP(c.str("track"));
            if (t == "fixed") P.setTracking(0);
            else if (t == "altaz" || t == "alt-az") P.setTracking(1);
            else if (t == "equatorial" || t == "eq" || t == "sidereal") P.setTracking(2);
            else if (t == "sat" || t == "satellite") P.setTracking(3);
            else if (t == "sun" || t == "solar") P.setTracking(4);
            else return fail("sensor set: track=fixed|altaz|equatorial|sat|sun");
        }
        if (c.has("sat")) P.setTrackSat((int)c.num("sat", -1));
        if (c.has("sunoff"))
        {
            double ox = 0.0, oy = 0.0;
            if (std::sscanf(c.str("sunoff").c_str(), "%lf,%lf", &ox, &oy) != 2) return fail("sensor set: sunoff=<right>,<up> in arcsec from the Sun's centre (track=sun)");
            P.sunOffX = std::clamp(ox, -36000.0, 36000.0), P.sunOffY = std::clamp(oy, -36000.0, 36000.0);
        }
        if (!P.trackingValid(*this)) return fail("sensor set: track=sat needs sat=<index> in the roster");
        if (c.has("t")) P.setExposure(c.num("t", 30.0));
        if (c.has("fnum"))
        {
            // The lens's stop: f/N, or wide = wide open (camera lenses only: f_number_max in instruments.json).
            std::string ferr;
            const std::string fs = lowerP(c.str("fnum"));
            if (!P.setFNumber(fs == "wide" || fs == "open" ? 0.0 : c.num("fnum", 0.0), &ferr)) return fail("sensor set: fnum: " + ferr);
        }
        if (c.has("substep")) P.setSubStep(c.num("substep", 0.5));
        if (c.has("seeing")) P.setSeeing(c.num("seeing", 2.0));
        if (c.has("accum"))
        {
            const std::string m = lowerP(c.str("accum"));
            if (m != "auto" && m != "compute") return fail("sensor set: accum=auto|compute");
            if (!P.setAccumCompute(ctx, m == "compute")) return fail("sensor set: accum cannot change during an exposure");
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
        // The rendered scene in the exposure (SatelliteSimPhotoSceneHook.cpp).
        if (c.has("scene")) P.wantScene = c.flag("scene", true);
        if (c.has("scenemw"))
        {
            // counts = Gaia's counts less the stars drawn (the default source); panorama = the eye's skybox (an A/B:
            // it double counts the stars); 0 | 1 = off / on with the source as it stands.
            const std::string s = lowerP(c.str("scenemw"));
            if (s == "counts" || s == "panorama") P.sceneMilkyWay = true, P.sceneStarlightCounts = s == "counts";
            else P.sceneMilkyWay = c.flag("scenemw", true);
        }
        if (c.has("scenezod")) P.sceneZodiacal = c.flag("scenezod", true);
        if (c.has("mirror")) P.wantMirror = c.flag("mirror", true);
        if (c.has("occlude")) P.sceneOcclude = c.flag("occlude", true);
        if (c.has("scenesplit"))
        {
            const std::string s = lowerP(c.str("scenesplit"));
            P.sceneSplit = s == "auto" ? -1 : (c.flag("scenesplit", true) ? 1 : 0);
        }
        if (c.has("sceneframes")) P.sceneSettleFrames = std::clamp((int)c.num("sceneframes", 48), 1, 600);
        if (c.has("sceneage")) P.sceneMaxAgeS = std::max(c.num("sceneage", 120.0), 0.0);
        if (c.has("satlimit")) P.satMagLimit = c.num("satlimit", 20.0);
        if (c.has("nebulae")) P.wantNebulae = c.flag("nebulae", true);
        if (c.has("city")) P.wantCity = c.flag("city", true);
        if (c.has("sunflare")) P.sunFlare = c.flag("sunflare", true);
        if (c.has("underlay")) P.nebulaUnderlay = c.flag("underlay", true);
        if (c.has("filter"))
        {
            std::string ferr;
            if (!P.setFilter(c.str("filter"), &ferr)) return fail("sensor set: filter: " + ferr);
        }
        if (c.has("solar"))
        {
            // A solar filter over the front of any instrument: 10^-ND of all the light.
            const double nd = PhotoState::solarNdFrom(c.str("solar"));
            std::string ferr = "solar=nd5|nd3.8|none (or a density)";
            if (nd < 0.0 || !P.setSolar(nd, &ferr)) return fail("sensor set: " + ferr);
        }
        P.refreshPsf();
        r["sensor"] = P.stateJson(*this);
        return Status::Done;
    }
    if (sub == "star")
    {
        if (c.pos.size() >= 2 && lowerP(c.pos[1]) == "clear") P.clearTestStars();
        else
        {
            const bool here = c.pos.size() >= 2 && lowerP(c.pos[1]) == "here";
            if (!(c.has("mag") || c.has("maglim")) || (!here && (!c.has("ra") || !c.has("dec"))))
                return fail("sensor star: ra=<deg> dec=<deg> mag=<V>|maglim=<offset> [bv=] | here mag=<V>|maglim= [bv=] | clear");
            // maglim = an offset from the last exposure's reported 5-sigma limit (sky.limit.mag_5sigma, band 0).
            double mag = c.num("mag", 10.0);
            if (c.has("maglim"))
            {
                const nlohmann::json sj = P.skyJson();
                if (!sj.contains("limit") || !sj["limit"].contains("mag_5sigma"))
                    return fail("sensor star maglim=: no exposure has reported a limit yet (sensor expose first)");
                mag = sj["limit"]["mag_5sigma"][0].get<double>() + c.num("maglim", 0.0);
                r["mag"] = mag;
            }
            double sra = c.num("ra", 0.0), sdec = c.num("dec", 0.0);
            if (here)
            {
                // At the boresight, as it points now.
                const PhotoState::PointingNow now = P.pointingNow(*this);
                sra = now.ra;
                sdec = now.dec;
            }
            P.addTestStar(sra, sdec, mag, c.num("bv", 0.0));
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
                if (c.has("t")) P.setExposure(c.num("t", 30.0));
                if (!P.startExposure(*this, ctx, c.flag("live", false))) return fail(kNoBlend);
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
        P.finishExposure(*this, ctx); // the frame-complete hooks, then the auto levels
        r["sensor"] = P.stateJson(*this);
        return Status::Done;
    }
    if (sub == "view")
    {
        const std::string v = c.pos.size() >= 2 ? lowerP(c.pos[1]) : std::string("on");
        if (!P.setView(*this, ctx, !(v == "off" || v == "0"))) return fail(kNoBlend);
        r["view"] = P.viewOn;
        return Status::Done;
    }
    if (sub == "off")
    {
        P.viewOff(ctx);
        r["view"] = false;
        return Status::Done;
    }
    if (sub == "clear")
    {
        if (!P.clearExposure(*this, ctx)) return fail(kNoBlend);
        return Status::Done;
    }
    if (sub == "stretch")
    {
        if (c.pos.size() >= 2 && lowerP(c.pos[1]) == "auto")
            P.stretchAuto(ctx);
        if (c.has("black") || c.has("white")) P.setStretch((float)c.num("black", P.black[0]), (float)c.num("white", P.white[0]));
        if (c.has("beta")) P.setBeta(c.num("beta", 50.0));
        if (c.has("linked")) P.stretchLinked = c.flag("linked", true);
        if (c.has("neutral"))
        {
            neutralSkyLevels() = c.flag("neutral", false);
            if (P.autoStretch) P.stretchAuto(ctx);
        }
        r["stretch"] = {{"black", {P.black[0], P.black[1], P.black[2]}}, {"white", {P.white[0], P.white[1], P.white[2]}}, {"beta", P.beta},
                        {"linked", P.stretchLinked}, {"neutral", neutralSkyLevels().load()}};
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
        if (P.parked) P.ensureGpu(*this, ctx); // photo mode closed: the frame back from host memory (re-parked next tick)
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
        const bool linked = c.has("linked") ? c.flag("linked", true) : P.stretchLinked;
        std::vector<uint8_t> out((size_t)W * H * 3);
        for (size_t i = 0; i < (size_t)W * H; ++i)
        {
            double v[3];
            for (int ch = 0; ch < 3; ++ch)
            {
                const int b = nb == 3 ? ch : 0;
                v[ch] = ((double)px[i * 4 + (size_t)b] - bl[b]) / std::max((double)wh[b] - bl[b], 1e-12);
            }
            displayStretch(v, beta, linked);
            for (int ch = 0; ch < 3; ++ch) out[i * 3 + (size_t)ch] = (uint8_t)std::lround(255.0 * v[ch]);
        }
        const std::string path = dir + name + ".png";
        stbi_write_png_compression_level = 4;
        if (!stbi_write_png(path.c_str(), (int)W, (int)H, 3, out.data(), (int)W * 3)) return fail("sensor png: cannot write " + path);
        r["file"] = "captures/" + name + ".png";
        r["width"] = W;
        r["height"] = H;
        r["stretch"] = {{"black", {bl[0], bl[1], bl[2]}}, {"white", {wh[0], wh[1], wh[2]}}, {"beta", beta}, {"linked", linked}};
        return Status::Done;
    }
    return fail("sensor: state | list | use <id> [mode= bin= dx= dy= filter=] | nebula [on|off|list] [underlay=0|1] | point [az= alt=|ra= dec=|sat= lead=] [roll=] | set ... | "
                "star ra= dec= mag=|maglim= | expose [t=] [live=1] [wait=1] | stats [x= y=|ra= dec=] [r=] | sats [n=] | dump [file=] | "
                "png [file=] | stretch [auto] [black= white= beta=] [linked=0|1] [neutral=0|1] | view on|off | clear | off");
}
