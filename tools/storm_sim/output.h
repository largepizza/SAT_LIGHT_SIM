// Log lines, frames in the exchange format (storms/FORMAT.md), preview pictures.
#pragma once
struct Output {
    Sim& S; string dir, fields; int nf = 0, co = 1, x0 = 0, x1 = 0, y0 = 0, y1 = 0, z1 = 0; bool pics = true; float fps0 = 0;
    double tFirst = -1;
    explicit Output(Sim& s) : S(s) {
        dir = S.c.str("out", "out/run"); fs::create_directories(dir);
        gLog = fopen((dir + "/run.log").c_str(), s.c.kv.count("restart") ? "a" : "w");
        std::ofstream f(dir + "/case.txt"); for (auto& k : S.c.kv) for (auto& v : k.second) { f << k.first; for (auto& w : v) f << ' ' << w; f << '\n'; }
        fields = S.c.str("fields", "qc,qi,qr,u,v,w,ex"); pics = S.c.num("pictures", 1) != 0; co = std::max(1, int(S.c.num("coarsen", 1)));
    }
    void begin() {
        const Grid& g = S.g; const float km = 1000 / g.dx;
        x0 = int(S.c.num("crop", 0, 0) * km) / co * co; x1 = std::min(g.nx, int(S.c.num("crop", 1e6f, 1) * km)); y0 = int(S.c.num("crop", 0, 2) * km) / co * co; y1 = std::min(g.ny, int(S.c.num("crop", 1e6f, 3) * km)); z1 = std::min(g.nz, int(S.c.num("crop", 1e6f, 4) * 1000 / g.dz));
        x1 = x0 + (x1 - x0) / co * co; y1 = y0 + (y1 - y0) / co * co; z1 = z1 / co * co;
        say("grid %d x %d x %d, %.0f m; %d threads; frames %d x %d x %d at %.0f m\n", g.nx, g.ny, g.nz, g.dx, omp_get_max_threads(), (x1 - x0) / co, (y1 - y0) / co, z1 / co, g.dx * co);
        say("   t min   dt    wmax  at km  wmin  top km  base km  ice top  cond Mt  rain Mt  water err  anvil km  heads  thmax  div       wall s\n");
    }
    double water() const { double m = 0; for (int n = QV; n < NS; ++n) m += S.total(n); return m; }
    void log(int64_t n, double wall, double w0) {
        const Grid& g = S.g; float wm = 0, wn = 0, zm = 0, top = 0, base = 1e9f, itop = 0, thm = -99; double cond = 0; int area = 0; const float lev = 0.75f * S.c.num("tropopause", 12500);
        vector<uint8_t> hit(size_t(g.nx) * g.ny);
        for (int k = 0; k < g.nz; ++k) {
            float a = 0, b = 0, cm = 0, im = 0, tp = -99; double q = 0;
#pragma omp parallel for reduction(max : a, cm, im, tp) reduction(min : b) reduction(+ : q)
            for (int j = 0; j < g.ny; ++j) { const size_t o = g.at(0, j, k); for (int i = 0; i < g.nx; ++i) { float W = S.w.p()[o + i], c = S.s[QC].p()[o + i], e = S.s[QI].p()[o + i]; a = std::max(a, W); b = std::min(b, W); cm = std::max(cm, c); im = std::max(im, e); tp = std::max(tp, S.s[TH].p()[o + i] - S.b.th[k]); q += c + e; if (S.b.z[k] > lev && (c + e) * S.b.rho[k] > 2e-5f) hit[size_t(j) * g.nx + i] = 1; } }
            if (a > wm) { wm = a; zm = k * g.dz; } wn = std::min(wn, b); if (cm > 1e-5f && base > 1e8f) base = k * g.dz; if (cm + im > 1e-5f) top = (k + 1) * g.dz; if (im > 1e-5f) itop = (k + 1) * g.dz; thm = std::max(thm, tp);
            cond += q * S.b.rho[k];
        }
        for (auto h : hit) area += h;
        cond *= double(g.dx) * g.dx * g.dz;
        double tot = water() + S.precip, err = (tot - w0 - S.evapIn) / std::max(1.0, w0);
        say("%8.1f %5.2f %6.1f %5.1f %6.1f %6.2f %7.2f %8.2f %8.3f %8.3f %10.2e %8.1f %6s %6.2f %8.1e %8.0f\n", S.t / 60, S.dt, wm, zm / 1000, wn, top / 1000, base > 1e8f ? 0 : base / 1000, itop / 1000, cond / 1e9, S.precip / 1e9, err, 2 * sqrt(area * g.dx * g.dx / 3.14159265) / 1000, "-", thm, S.maxDiv(), wall);
        (void)n;
    }
    template <class F> void write(const string& name, F val) {
        const int nx = (x1 - x0) / co, ny = (y1 - y0) / co, nz = z1 / co; vector<uint16_t> o(size_t(nx) * ny * nz);
#pragma omp parallel for
        for (int k = 0; k < nz; ++k) for (int j = 0; j < ny; ++j) for (int i = 0; i < nx; ++i) {
            float s = 0; for (int c = 0; c < co; ++c) for (int b = 0; b < co; ++b) for (int a = 0; a < co; ++a) s += val(S.g.at(x0 + i * co + a, y0 + j * co + b, k * co + c), k * co + c);
            o[i + size_t(nx) * (j + size_t(ny) * k)] = uint16_t(_mm_cvtsi128_si32(_mm_cvtps_ph(_mm_set_ss(s / (co * co * co)), 0)));
        }
        char p[600]; snprintf(p, sizeof p, "%s/%s_%04d.f16", dir.c_str(), name.c_str(), nf);
        FILE* f = fopen(p, "wb"); if (!f || fwrite(o.data(), 2, o.size(), f) != o.size()) say("cannot write %s\n", p); if (f) fclose(f);
    }
    bool has(const char* n) const { return ("," + fields + ",").find("," + string(n) + ",") != string::npos; }
    void put() {
        const Grid& g = S.g; const size_t sy = g.sx, sz = g.sx * g.sy; const float* r = S.b.rho.data();
        if (has("qc")) write("qc", [&](size_t o, int k) { return r[k] * S.s[QC].p()[o]; });
        if (has("qi")) write("qi", [&](size_t o, int k) { return r[k] * S.s[QI].p()[o]; });
        if (has("qr")) write("qr", [&](size_t o, int k) { return r[k] * (S.s[QR].p()[o] + S.s[QG].p()[o]); });
        if (has("u")) write("u", [&](size_t o, int) { return S.umove + 0.5f * (S.u.p()[o] + S.u.p()[o + 1]); });
        if (has("v")) write("v", [&](size_t o, int) { return S.vmove + 0.5f * (S.v.p()[o] + S.v.p()[o + sy]); });
        if (has("w")) write("w", [&](size_t o, int) { return 0.5f * (S.w.p()[o] + S.w.p()[o + sz]); });
        if (has("ex")) write("ex", [&](size_t o, int k) { return S.excess(o, k); });
        if (has("th")) write("th", [&](size_t o, int k) { return S.s[TH].p()[o] - S.b.th[k]; });
        std::ofstream f(dir + "/storm.json");
        f << "{\"name\":\"" << fs::path(dir).filename().string() << "\",\"source\":\"storm_sim\",\"nx\":" << (x1 - x0) / co << ",\"ny\":" << (y1 - y0) / co << ",\"nz\":" << z1 / co << ",\"dx_m\":" << g.dx * co << ",\"dz_m\":" << g.dz * co
          << ",\"nt\":" << nf + 1 << ",\"dt_s\":" << S.c.num("out_dt", 120) << ",\"t0_s\":" << tFirst << ",\"ground_z_m\":0,\"move\":[" << S.umove << "," << S.vmove << "],\"tropopause_m\":" << S.c.num("tropopause", 12500) << ",\"fields\":[";
        bool first = true; for (const char* n : {"qc", "qi", "qr", "u", "v", "w", "ex", "th"}) if (has(n)) { f << (first ? "" : ",") << '"' << n << '"'; first = false; }
        f << "],\"wind\":["; for (int k = 0; k < z1 / co; ++k) f << (k ? "," : "") << "[" << S.b.u[k * co] + S.umove << "," << S.b.v[k * co] + S.vmove << "]"; f << "]}\n";
    }
    void frame() {
        if (tFirst < 0) tFirst = S.t;
        put();
        if (S.c.num("fine", 0) != 0) {  // the cloud alone at full resolution, in a folder beside this one
            const string d = dir, f = fields; const int c = co, X = x1, Y = y1, Z = z1;
            dir = d + "_fine"; if (nf == 0) { fs::create_directories(dir); system(("compact /c /q \"" + dir + "\" >nul 2>&1").c_str()); }
            fields = "qc,qi,ex"; co = 1; put();
            dir = d; fields = f; co = c; x1 = X; y1 = Y; z1 = Z;
        }
        if (pics) picture();
        ++nf;
    }
    void picture() {
        const Grid& g = S.g; const float rain = S.c.num("show_rain", 0); Vol V; V.nx = g.nx; V.ny = g.ny; V.nz = g.nz; V.dx = g.dx; V.dz = g.dz; V.e.resize(size_t(g.nx) * g.ny * g.nz);
#pragma omp parallel for
        for (int k = 0; k < g.nz; ++k) for (int j = 0; j < g.ny; ++j) { const size_t o = g.at(0, j, k); for (int i = 0; i < g.nx; ++i) {
            float ex = S.excess(o + i, k), wet = S.s[QC].p()[o + i] + S.s[QI].p()[o + i], ice = wet > 1e-7f ? S.s[QI].p()[o + i] / wet : 0;
            V.e[V.at(i, j, k)] = ex * (150 + (41 - 150) * ice) + S.b.rho[k] * rain * (2.0f * S.s[QG].p()[o + i] + 0.7f * S.s[QR].p()[o + i]); } }
        const float az = S.c.num("sun", 215, 0) * 0.0174533f, el = S.c.num("sun", 40, 1) * 0.0174533f; V.light(az, el);
        const float X = g.nx * g.dx, Y = g.ny * g.dx; char p[600]; const float cx = S.c.num("look", X / 2000, 0) * 1000, cy = S.c.num("look", Y / 2000, 1) * 1000, span = S.c.num("look", X / 1000, 2) * 1000;
        const int W = int(S.c.num("pic", 1000)); const float zt = std::min(g.nz * g.dz, 18000.f), ys = std::min(Y, span);
        { float e[3] = {cx, -1000, zt / 2}, a[3] = {cx, cy, zt / 2}; snprintf(p, sizeof p, "%s/side_%04d.ppm", dir.c_str(), nf); V.image(p, e, a, 0, span, W, int(W * zt / span), az, el); }
        { float e[3] = {cx, cy, 30000}, a[3] = {cx, cy, 0}; snprintf(p, sizeof p, "%s/top_%04d.ppm", dir.c_str(), nf); V.image(p, e, a, 0, span, W, int(W * ys / span), az, el); }
    }
};
