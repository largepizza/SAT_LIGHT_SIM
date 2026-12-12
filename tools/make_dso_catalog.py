#!/usr/bin/env python3
"""
make_dso_catalog.py - builds data/dso_catalog.json, the parametric deep-sky table of the photo mode (2026-12-11).

Deep-sky objects are stored as PHYSICAL emission, never as pictures: each entry is a profile model whose integral
is the catalogue magnitude. The reference renderer is tools/photo/dso_render.py; a shader is checked against it.

    python tools/make_dso_catalog.py            # downloads the sources into build/dso_cache/ on first use

Sources (see THIRD_PARTY_NOTICES.txt, "Deep-sky object catalogue"):
  OpenNGC (Mattia Verga, https://github.com/mattiaverga/OpenNGC, CC BY-SA 4.0): NGC.csv + addendum.csv. Positions,
    types, sizes, B / V magnitudes, the B-band mean surface brightness inside the 25 mag/arcsec^2 isophote (galaxies,
    from HyperLEDA), Hubble types, Messier / common names.
  Harris, W.E. 1996, AJ 112, 1487 (2010 edition), https://physics.mcmaster.ca/~harris/mwgc.dat: the Milky Way
    globular clusters. Supplied free of charge; a redistributor must name the original source and charge no fee.
  Dias, W.S. et al. 2002, A&A 389, 871 (catalogue B/ocl, version 3.5, through VizieR): open-cluster distances,
    ages, reddenings and member counts. VizieR's licence page: https://cds.unistra.fr/vizier-org/licences_vizier.html

SELECTION (what is kept, and why):
  gc    every Harris cluster that has V_t, a core radius and a concentration (the King model needs all three).
        OpenNGC "GCl" rows that Harris does not list are other galaxies' clusters (LMC, SMC, M31, Fornax): dropped.
  gal   OpenNGC type G with B <= GAL_B_LIMIT (or V <= GAL_B_LIMIT - 0.7 when B is missing), a major axis, plus every
        Messier galaxy. Pairs / triplets / groups are dropped (their members are listed on their own).
  oc    OpenNGC OCl with a size and a V or B magnitude, plus every Messier open cluster.
  pn    every OpenNGC planetary nebula with a size and a V or B magnitude.
  neb   HII / EmN / RfN / SNR / Cl+N / Neb / DrkN with a size: kept as POSITION + EXTENT ONLY ("layer": true). Their
        catalogue magnitudes are visual estimates of unclear aperture, so nothing is rendered from them; the
        showpieces get calibrated emission layers (tools/photo/make_nebula_layer.py).
  Dropped: stars, doubles, asterisms, duplicates, non-existent entries, novae, "Other".

MODELS (all sizes in arcmin unless a key says arcsec; every profile integrates to the entry's V magnitude):
  gc    King (1962, AJ 67, 471) surface density  S(r) = k [ (1+(r/rc)^2)^-1/2 - (1+(rt/rc)^2)^-1/2 ]^2,  rt = rc 10^c.
        Harris' rc and c belong to King (1966) dynamical models, whose profile is not this analytic one: fed straight
        in they miss Harris' own half-light radius and central surface brightness (47 Tuc: r_h 1.97' against 3.17',
        mu_V(0) 0.45 mag too bright). So "rc" / "c" / "rt" are the ANALYTIC profile's parameters, solved per cluster
        to reproduce Harris' r_h and mu_V(0) at the catalogue V_t ("fit": "rh+mu0"); Harris' own values are kept as
        "rc_h" / "c_h". Without r_h or mu_V(0), or without a root, Harris' rc and c are used as they are
        ("fit": "harris"). Where that fit would put rt past 3 x Harris' own rc 10^c (19 clusters whose V_t, r_h
        and mu_V(0) disagree: Terzan 1 asks for 335'), rt is held there and c solved for r_h alone
        ("fit": "rh+rt"; mu_V(0) is then not reproduced). The cluster resolves into stars through "gc_lf" (below) and the apparent V distance
        modulus "dm".
  gal   Sersic bulge + exponential disc. Bulge-to-total from the Hubble stage T by Simien & de Vaucouleurs (1986,
        ApJ 302, 564, eq. 4):  dm = 0.324 x - 0.054 x^2 + 0.0047 x^3, x = T + 5, B/T = 10^(-0.4 dm). Bulge Sersic
        index by stage after Graham & Worley (2008, MNRAS 388, 1708) medians: E 4, S0 3, Sa-Sab 2.5, Sb-Sbc 2,
        Sc-Scd 1.5, later 1; bulge Re = 0.2 x disc scale length h (same paper, median Re/h). Ellipticals are one
        n = 4 Sersic. The one free scale (h, or Re for an E) is solved so that the model's B surface brightness on the
        major axis at the catalogue radius is 25 mag/arcsec^2 - the catalogue size IS the D25 isophote. No root
        ("fit": "fallback"): h = R25 / 3.2 (a Freeman disc), Re = R25 / 3.
        The disc takes the catalogue axis ratio; the bulge is rounder, q_b = (1 + q) / 2 (an assumption).
        Missing V: V = B - <B-V>(T), the stage means of Roberts & Haynes (1994, ARA&A 32, 115).
  oc    N stars with fluxes f_i = f_1 i^-p (i = 1..N) in a Plummer cloud whose half-number radius is 0.3 x the
        catalogue diameter; p is solved so the fluxes sum to the catalogue V. OpenNGC carries neither a member count
        nor a brightest star, so "v1" (brightest member's V) and "n" come from, in this order ("src"):
          "lit"   a short hand table of well-known clusters (values approximate);
          "dias"  the Dias catalogue, matched by name or position: n = its member count Nc when Nc >= 30 (Nc is
                  heterogeneous - it follows each source study's depth - so smaller values fall back to 100), and
                  v1 = M_V,brightest(age) + 5 log10(d / 10 pc) + 3.1 E(B-V), with M_V,brightest by log age:
                  6.6 -6.0, 7.0 -5.0, 7.5 -3.6, 8.0 -2.4, 8.5 -1.2, 8.9 -0.1, 9.5 -0.2, 10 -0.5 (the turn-off, then
                  the red giants; good to about 1 mag), kept inside V + 0.4 .. V + 2.5 log10(n) - 0.3;
          "est"   v1 = V + 2.0, n = 100.
        Distance (pc), log age and E(B-V) are carried when Dias has them.
  pn    "shell": an optically thin spherical shell seen in projection (inner radius 0.6 R), or "disc" (uniform)
        when the nebula is under 10 arcsec. The central star's V is carried separately and is NOT in the V magnitude.

gc_lf (the globular-cluster luminosity function; stars per bin per L_V,sun of cluster light, M_V,sun = 4.83):
  Post-main-sequence counts follow the fuel-consumption theorem N_j = B L_bol t_j (Renzini & Buzzoni 1986) with
  B = 2.0e-11 stars / L_sun / yr and L_bol / L_V = 1.4 for an old population:
    RGB   cumulative N(< M_V) = B L t0 10^(0.32 (M_V - 0.6)), t0 = 7e7 yr brighter than the HB level, tip M_V = -2.5
    HB    N = B L 1e8 yr, a Gaussian (sigma 0.15 mag) at the cluster's own M_V(HB) = V_HB - (m-M)_V from Harris
    AGB   0.12 N_HB, spread over M_V -2.0 .. 0.3
    MS    dN/dm = (B L / |dm_TO/dt|) (0.8/m)^1.0, dm_TO/dt = 1.9e-11 Msun/yr, with a metal-poor 12 Gyr mass - M_V
          relation (4.0: 0.80 Msun ... 13: 0.12 Msun), joined to the RGB across the subgiant branch (M_V 3.3 - 4.3).
  The pieces sum to RAW_LIGHT L_V,sun per L_V,sun before normalisation (printed by this tool; 1.0 would be perfect
  self-consistency); the table is then scaled to exactly 1. Not modelled: mass segregation, blue-HB tails, the
  metallicity dependence of the RGB tip in V, crowding.

Output: JSON, UTF-8, one object per line inside "objects" (diffable). Under 2 MB, so no binary form is needed.
"""
import csv
import json
import math
import os
import sys
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
CACHE = os.path.join(ROOT, "build", "dso_cache")
OUT = os.path.join(ROOT, "data", "dso_catalog.json")
UA = {"User-Agent": "dso-catalog-tool/1.0"}
SOURCES = {
    os.path.join("openngc", "NGC.csv"):
        "https://raw.githubusercontent.com/mattiaverga/OpenNGC/master/database_files/NGC.csv",
    os.path.join("openngc", "addendum.csv"):
        "https://raw.githubusercontent.com/mattiaverga/OpenNGC/master/database_files/addendum.csv",
    os.path.join("harris", "mwgc.dat"): "https://physics.mcmaster.ca/~harris/mwgc.dat",
    # VizieR: the CDS host first, then the CfA mirror (the CDS host answered "page unavailable" on 2026-12-11)
    os.path.join("dias", "clusters.tsv"): [
        "https://vizier.cds.unistra.fr/viz-bin/asu-tsv?-source=B/ocl/clusters&-out.max=unlimited"
        "&-out=Cluster,_RAJ2000,_DEJ2000,Diam,Dist,E(B-V),Age,Nc,TrType",
        "https://vizier.cfa.harvard.edu/viz-bin/asu-tsv?-source=B/ocl/clusters&-out.max=unlimited"
        "&-out=Cluster,_RAJ2000,_DEJ2000,Diam,Dist,E(B-V),Age,Nc,TrType"],
}
OC_MV1_BY_AGE = [(6.6, -6.0), (7.0, -5.0), (7.5, -3.6), (8.0, -2.4), (8.5, -1.2), (8.9, -0.1), (9.5, -0.2),
                 (10.0, -0.5)]

GAL_B_LIMIT = 13.5
MV_SUN = 4.83

# Hubble stage T from OpenNGC's (HyperLEDA) type strings.
HUBBLE_T = {"E": -5, "E?": -5, "E-S0": -3, "S0": -2, "S0-a": 0, "Sa": 1, "Sab": 2, "Sb": 3, "Sbc": 4, "Sc": 5,
            "Scd": 6, "Sd": 7, "Sdm": 8, "Sm": 9, "I": 10, "S?": 3}
# Mean B-V by stage (Roberts & Haynes 1994, table 1 medians, rounded): used only when V is missing.
BV_BY_T = [(-5, 0.90), (-2, 0.86), (0, 0.80), (1, 0.75), (3, 0.66), (5, 0.52), (7, 0.47), (10, 0.42)]

# Brightest member V and approximate member count for well-known open clusters (standard observing references;
# approximate, flagged "lit"). Everything else is an estimate.
OC_HAND = {
    "Mel022": (2.87, 1000),    # Pleiades: Alcyone
    "NGC2632": (6.30, 1000),   # Praesepe: eps Cnc
    "C041": (3.40, 700),       # Hyades (Mel 25): theta2 Tau
    "NGC6475": (5.60, 700),    # M7
    "NGC6405": (6.00, 300),    # M6: BM Sco (variable)
    "IC2602": (2.74, 150),     # theta Car
    "NGC4755": (5.75, 300),    # Jewel Box
    "NGC2287": (6.90, 250),    # M41
    "NGC2422": (5.70, 400),    # M47
    "NGC2682": (9.70, 1000),   # M67 (red giants)
    "NGC2099": (9.20, 1500),   # M37
    "NGC6705": (8.00, 2500),   # M11
}


# Integrated V for showpiece clusters that OpenNGC lists without a magnitude (standard observing-handbook
# values: M35, the Hyades, IC 2602, the Jewel Box).
V_OVERRIDE = {"NGC2168": 5.1, "C041": 0.5, "IC2602": 1.9, "NGC4755": 4.2}


def fetch():
    for rel, urls in SOURCES.items():
        p = os.path.join(CACHE, rel)
        if os.path.isfile(p):
            continue
        os.makedirs(os.path.dirname(p), exist_ok=True)
        err = None
        for url in ([urls] if isinstance(urls, str) else urls):
            print("downloading " + url.split("?")[0])
            try:
                with urllib.request.urlopen(urllib.request.Request(url, headers=UA), timeout=120) as r:
                    body = r.read()
                if rel.endswith(".tsv") and b"Berkeley" not in body:
                    raise IOError("not the catalogue")
                with open(p, "wb") as f:
                    f.write(body)
                err = None
                break
            except Exception as e:              # try the next mirror
                err = e
        if err:
            raise SystemExit("could not download %s: %s" % (rel, err))


def read_dias(path):
    """B/ocl -> list of dicts (name, ra, dec, diam, dist, ebv, age, nc)."""
    out = []
    with open(path, encoding="latin-1") as f:
        for line in f:
            t = line.rstrip("\n").split("\t")
            if line.startswith("#") or len(t) < 8 or fnum(t[1]) is None:
                continue
            out.append({"name": " ".join(t[0].split()), "ra": float(t[1]), "dec": float(t[2]), "diam": fnum(t[3]),
                        "dist": fnum(t[4]), "ebv": fnum(t[5]), "age": fnum(t[6]), "nc": fnum(t[7])})
    assert len(out) > 2000, "Dias catalogue: only %d rows" % len(out)
    return out


def dias_match(dias, by_dias_name, name, ra, dec, diam):
    for pre, full in (("NGC", "NGC"), ("IC", "IC"), ("Mel", "Melotte"), ("Cr", "Collinder")):
        if name.startswith(pre) and name[len(pre):].strip().isdigit():
            hit = by_dias_name.get("%s %d" % (full, int(name[len(pre):])))
            if hit:
                return hit
    best, best_d = None, max(6.0, 0.3 * diam) / 60.0
    for d in dias:
        dd = abs(d["dec"] - dec)
        if dd > best_d:
            continue
        sep = math.hypot((d["ra"] - ra) * math.cos(math.radians(dec)), dd)
        if sep < best_d:
            best, best_d = d, sep
    return best


def oc_v1_from_age(age, dist_pc, ebv):
    tab = OC_MV1_BY_AGE
    mv = tab[-1][1]
    for i in range(len(tab) - 1):
        (a0, m0), (a1, m1) = tab[i], tab[i + 1]
        if age <= a1:
            mv = m0 + (m1 - m0) * max(0.0, min(1.0, (age - a0) / (a1 - a0)))
            break
    return mv + 5.0 * math.log10(dist_pc / 10.0) + 3.1 * (ebv or 0.0)


def sex2deg(s, hours):
    s = s.strip()
    sign = -1.0 if s.startswith("-") else 1.0
    p = s.lstrip("+-").replace(":", " ").split()
    v = float(p[0]) + (float(p[1]) if len(p) > 1 else 0.0) / 60.0 + (float(p[2]) if len(p) > 2 else 0.0) / 3600.0
    return sign * v * (15.0 if hours else 1.0)


def fnum(s):
    s = (s or "").strip()
    try:
        return float(s)
    except ValueError:
        return None


def r_(x, n):
    return None if x is None else round(x, n)


# ------------------------------------------------------------------------------------------------ profiles (shared)
def sersic_b(n):
    """Ciotti & Bertin (1999) expansion of b_n (half-light condition)."""
    return 2.0 * n - 1.0 / 3.0 + 4.0 / (405.0 * n) + 46.0 / (25515.0 * n * n)


def sersic_ie(flux, re, n, q):
    """Intensity at Re of a Sersic profile of total flux `flux` (re in arcsec -> flux / arcsec^2)."""
    b = sersic_b(n)
    return flux / (2.0 * math.pi * n * re * re * q * math.exp(b) * b ** (-2.0 * n) * math.gamma(2.0 * n))


def gal_major_axis_sb(flux, bt, n, re_over_h, q_b, q_d, h, r):
    """Surface brightness (flux / arcsec^2) on the major axis at radius r (arcsec) of the bulge + disc model.
    bt = 1 is a single Sersic of effective radius h."""
    out = 0.0
    if bt > 0.0:
        re = h if bt >= 1.0 else re_over_h * h
        b = sersic_b(n)
        out += sersic_ie(flux * bt, re, n, q_b) * math.exp(-b * ((r / re) ** (1.0 / n) - 1.0))
    if bt < 1.0:
        out += flux * (1.0 - bt) / (2.0 * math.pi * h * h * q_d) * math.exp(-r / h)
    return out


def bulge_fraction(t):
    """Simien & de Vaucouleurs (1986) eq. 4; ellipticals (T <= -4) are all bulge, T >= 9 has none."""
    if t <= -4:
        return 1.0
    if t >= 9:
        return 0.0
    x = t + 5.0
    return 10.0 ** (-0.4 * (0.324 * x - 0.054 * x * x + 0.0047 * x ** 3))


def bulge_n(t):
    if t <= -4:
        return 4.0
    if t <= 0:
        return 3.0
    if t <= 2:
        return 2.5
    if t <= 4:
        return 2.0
    if t <= 6:
        return 1.5
    return 1.0


def bv_for_t(t):
    for i in range(len(BV_BY_T) - 1):
        (t0, c0), (t1, c1) = BV_BY_T[i], BV_BY_T[i + 1]
        if t <= t1:
            return c0 + (c1 - c0) * max(0.0, min(1.0, (t - t0) / (t1 - t0)))
    return BV_BY_T[-1][1]


def solve_scale(bmag, bt, n, q_b, q_d, r25):
    """Scale (arcsec) at which the model's B surface brightness on the major axis at r25 (arcsec) is 25."""
    flux = 10.0 ** (-0.4 * bmag)
    target = 10.0 ** (-0.4 * 25.0)

    def f(h):
        return gal_major_axis_sb(flux, bt, n, 0.2, q_b, q_d, h, r25) - target

    lo, hi = r25 / 40.0, (r25 * 2.0 if bt >= 1.0 else r25 / 2.0)
    steps = 60
    prev_h, prev_f = lo, f(lo)
    for i in range(1, steps + 1):
        h = lo * (hi / lo) ** (i / steps)
        fh = f(h)
        if prev_f < 0.0 <= fh:
            a, b = prev_h, h
            for _ in range(60):
                m = 0.5 * (a + b)
                if f(m) < 0.0:
                    a = m
                else:
                    b = m
            return 0.5 * (a + b), "d25"
        prev_h, prev_f = h, fh
    return (r25 / 3.0 if bt >= 1.0 else r25 / 3.2), "fallback"


# ------------------------------------------------------------------------------------------------ King (1962)
def king_norm(rc, rt):
    x = (rt / rc) ** 2
    return math.pi * rc * rc * (math.log(1.0 + x) - 4.0 * (math.sqrt(1.0 + x) - 1.0) / math.sqrt(1.0 + x)
                                + x / (1.0 + x))


def king_enclosed(r, rc, rt):
    x, xt = (min(r, rt) / rc) ** 2, (rt / rc) ** 2
    return math.pi * rc * rc * (math.log(1.0 + x) - 4.0 * (math.sqrt(1.0 + x) - 1.0) / math.sqrt(1.0 + xt)
                                + x / (1.0 + xt)) / king_norm(rc, rt)


def king_rh_over_rc(c):
    rt = 10.0 ** c
    lo, hi = 0.0, rt
    for _ in range(60):
        m = 0.5 * (lo + hi)
        if king_enclosed(m, 1.0, rt) < 0.5:
            lo = m
        else:
            hi = m
    return 0.5 * (lo + hi)


def king_mu0(vt, rc_arcmin, c):
    """Central surface brightness (mag/arcsec^2) of the analytic King profile of total magnitude vt."""
    rc = rc_arcmin * 60.0
    rt = rc * 10.0 ** c
    return vt + 2.5 * math.log10(king_norm(rc, rt) / (1.0 - 1.0 / math.sqrt(1.0 + (rt / rc) ** 2)) ** 2)


def king_fit(vt, rh, mu0):
    """(rc arcmin, c) of the analytic profile with half-light radius rh (arcmin) and central brightness mu0."""
    def f(c):
        return king_mu0(vt, rh / king_rh_over_rc(c), c) - mu0      # falls as c grows (smaller core, brighter)
    lo, hi = 0.3, 3.5
    if not (f(lo) > 0.0 > f(hi)):
        return None
    for _ in range(50):
        m = 0.5 * (lo + hi)
        if f(m) > 0.0:
            lo = m
        else:
            hi = m
    c = 0.5 * (lo + hi)
    return rh / king_rh_over_rc(c), c


RT_CAP = 3.0             # the fitted tidal radius may reach this many times Harris' own (rc 10^c), no more


def king_fit_rt(rh, rt):
    """(rc arcmin, c) of the analytic profile with half-light radius rh and tidal radius rt (both arcmin):
    rt / rh = 10^c / (rh/rc)(c) grows with c. None when rt is too close to rh for a King profile."""
    def f(c):
        return 10.0 ** c / king_rh_over_rc(c) - rt / rh
    lo, hi = 0.3, 3.5
    if not (f(lo) < 0.0 < f(hi)):
        return None
    for _ in range(50):
        m = 0.5 * (lo + hi)
        if f(m) < 0.0:
            lo = m
        else:
            hi = m
    c = 0.5 * (lo + hi)
    return rh / king_rh_over_rc(c), c


# ------------------------------------------------------------------------------------------------ globular LF
def gc_lf_table():
    """Stars per bin per L_V,sun (RGB + subgiants + main sequence), HB and AGB counts, and the raw light sum."""
    bfc, lbol_lv = 2.0e-11, 1.4
    k_rgb = bfc * lbol_lv * 7.0e7          # stars brighter than M_V = 0.6 on the RGB (per L_V,sun), untruncated
    n_hb = bfc * lbol_lv * 1.0e8
    n_agb = 0.12 * n_hb
    mass_tab = [(4.0, 0.80), (4.5, 0.77), (5.0, 0.73), (6.0, 0.65), (7.0, 0.57), (8.0, 0.48), (9.0, 0.38),
                (10.0, 0.28), (11.0, 0.20), (12.0, 0.15), (13.0, 0.12)]

    def mass(mv):
        for i in range(len(mass_tab) - 1):
            (m0, a0), (m1, a1) = mass_tab[i], mass_tab[i + 1]
            if mv <= m1:
                return a0 + (a1 - a0) * (mv - m0) / (m1 - m0)
        return mass_tab[-1][1]

    def phi_rgb(mv):                        # per mag
        return k_rgb * math.log(10.0) * 0.32 * 10.0 ** (0.32 * (mv - 0.6)) if mv >= -2.5 else 0.0

    def phi_ms(mv):
        dm = (mass(mv - 0.05) - mass(mv + 0.05)) / 0.1
        return bfc * lbol_lv / 1.9e-11 * (0.8 / mass(mv)) ** 1.0 * dm

    def phi(mv):
        if mv <= 3.3:
            return phi_rgb(mv)
        if mv >= 4.3:
            return phi_ms(mv)
        a, b = math.log(phi_rgb(3.3)), math.log(phi_ms(4.3))
        return math.exp(a + (b - a) * (mv - 3.3) / 1.0)

    mv0, dmv, nb = -3.0, 0.25, 64
    tab = []
    for i in range(nb):
        # 5-point mean across the bin
        tab.append(sum(phi(mv0 + (i + (j + 0.5) / 5.0) * dmv) for j in range(5)) / 5.0 * dmv)
    light = sum(t * 10.0 ** (-0.4 * (mv0 + (i + 0.5) * dmv - MV_SUN)) for i, t in enumerate(tab))
    hb_ref = 0.6
    light += n_hb * 10.0 ** (-0.4 * (hb_ref - MV_SUN))
    agb_lo, agb_hi = -2.0, 0.3
    agb_light = sum(10.0 ** (-0.4 * (agb_lo + (j + 0.5) / 20.0 * (agb_hi - agb_lo) - MV_SUN)) for j in range(20)) / 20.0
    light += n_agb * agb_light
    s = 1.0 / light
    return {
        "mv0": mv0, "dmv": dmv,
        "phi": [float("%.4g" % (t * s)) for t in tab],
        "hb_n": float("%.4g" % (n_hb * s)), "hb_sigma": 0.15, "hb_mv_ref": hb_ref,
        "agb_n": float("%.4g" % (n_agb * s)), "agb_mv": [agb_lo, agb_hi],
        "mv_sun": MV_SUN,
        "units": "stars per bin (phi) or in total (hb_n, agb_n) per L_V,sun of cluster light; bin i spans "
                 "mv0 + i*dmv .. mv0 + (i+1)*dmv; HB at V_HB - (m-M)_V. The renderer renormalises to unit light "
                 "per cluster after placing the HB.",
    }, light


# ------------------------------------------------------------------------------------------------ Harris
def read_harris(path):
    with open(path, encoding="latin-1") as f:
        lines = f.read().splitlines()
    heads = [i for i, l in enumerate(lines) if l.strip().startswith("ID ")]
    assert len(heads) == 3, "Harris layout changed: %d ID headers" % len(heads)
    parts = []
    for k, h in enumerate(heads):
        end = heads[k + 1] if k + 1 < 3 else len(lines)
        rows = []
        for l in lines[h + 1:end]:
            if len(l) > 13 and l[0] == " " and l[1] != " " and not l.strip().startswith(("Part", "Key", "(", "_")):
                rows.append(l)
            elif rows and l.startswith("___"):
                break
        parts.append(rows)
    gcs = {}
    for l in parts[0]:
        cid = l[1:12].strip()
        t = l[25:].split()
        if len(t) < 9:
            continue
        gcs[cid] = {"hid": cid, "alt": l[12:25].strip(),
                    "ra": sex2deg(" ".join(t[0:3]), True), "dec": sex2deg(" ".join(t[3:6]), False),
                    "d_kpc": fnum(t[8])}
    for l in parts[1]:
        cid = l[1:12].strip()
        if cid not in gcs:
            continue
        l = l.ljust(95)
        gcs[cid].update(feh=fnum(l[12:18]), ebv=fnum(l[21:28]), vhb=fnum(l[28:34]), dm=fnum(l[34:40]),
                        vt=fnum(l[40:46]), bv=fnum(l[60:66]), ell=fnum(l[85:91]))
    for l in parts[2]:
        cid = l[1:12].strip()
        if cid not in gcs:
            continue
        l = l.ljust(100)
        gcs[cid].update(c=fnum(l[48:54]), cc=("c" in l[54:59]), rc=fnum(l[59:64]), rh=fnum(l[64:70]),
                        mu0=fnum(l[70:78]))
    m13 = gcs["NGC 6205"]
    assert abs(m13["vt"] - 5.78) < 1e-6 and abs(m13["c"] - 1.53) < 1e-6 and abs(m13["rc"] - 0.62) < 1e-6 and \
        abs(m13["rh"] - 1.69) < 1e-6 and abs(m13["mu0"] - 16.59) < 1e-6 and abs(m13["dm"] - 14.33) < 1e-6, m13
    return gcs


# ------------------------------------------------------------------------------------------------ main
def names_of(row):
    out = []
    if row.get("M"):
        out.append("M %d" % int(row["M"]))
    n = row["Name"]
    for pre in ("NGC", "IC"):
        if n.startswith(pre) and n[len(pre):len(pre) + 4].isdigit():
            out.append("%s %d%s" % (pre, int(n[len(pre):len(pre) + 4]), n[len(pre) + 4:].strip()))
            break
    else:
        out.append(n)
    for c in (row.get("Common names") or "").split(","):
        if c.strip():
            out.append(c.strip())
    return out


def main():
    fetch()
    rows = []
    for rel in (os.path.join("openngc", "NGC.csv"), os.path.join("openngc", "addendum.csv")):
        with open(os.path.join(CACHE, rel), encoding="utf-8") as f:
            rows += list(csv.DictReader(f, delimiter=";"))
    by_name = {r["Name"]: r for r in rows}
    harris = read_harris(os.path.join(CACHE, "harris", "mwgc.dat"))
    lf, raw_light = gc_lf_table()
    dias = read_dias(os.path.join(CACHE, "dias", "clusters.tsv"))
    by_dias_name = {d["name"]: d for d in dias}

    objs, counts, dropped = [], {}, {}

    def drop(why):
        dropped[why] = dropped.get(why, 0) + 1

    def base(row, kind):
        o = {"id": row["Name"], "kind": kind}
        if row.get("M"):
            o["m"] = int(row["M"])
        o["names"] = names_of(row)
        o["ra"] = round(sex2deg(row["RA"], True), 5)
        o["dec"] = round(sex2deg(row["Dec"], False), 5)
        return o

    # ---- globular clusters (Harris)
    harris_ngc = set()
    for cid, g in harris.items():
        key = None
        t = cid.split()
        if len(t) == 2 and t[0] in ("NGC", "IC") and t[1].isdigit():
            key = "%s%04d" % (t[0], int(t[1]))
        row = by_name.get(key) if key else None
        if key:
            harris_ngc.add(key)
        if g.get("vt") is None or not g.get("rc") or g.get("c") is None:
            drop("gc: Harris has no V_t / r_c / c")
            continue
        o = {"id": key if row else cid.replace(" ", ""), "kind": "gc"}
        if row and row.get("M"):
            o["m"] = int(row["M"])
        nm = names_of(row) if row else [cid]
        if g["alt"] and g["alt"] not in nm and g["alt"].replace("M ", "M ") not in nm:
            nm.append(g["alt"])
        o["names"] = nm
        o["ra"], o["dec"] = round(g["ra"], 5), round(g["dec"], 5)
        o["v"] = g["vt"]
        if g.get("bv") is not None:
            o["bv"] = g["bv"]
        rc_m, c_m, fit = g["rc"], g["c"], "harris"
        if g.get("rh") and g.get("mu0") is not None:
            kf = king_fit(g["vt"], g["rh"], g["mu0"])
            if kf:
                rc_m, c_m, fit = round(kf[0], 4), round(kf[1], 3), "rh+mu0"
                # V_t, r_h and mu_V(0) of a reddened or core-collapsed cluster can disagree so far that the
                # two-parameter fit pays with the tidal radius (Terzan 1: c 3.25, rt 335'; its mean brightness
                # inside r_h is 4.6 mag below mu_V(0)). rt is the object's extent, so it is bounded by Harris'
                # own: past RT_CAP x (rc 10^c) the profile keeps r_h, takes the capped rt, and lets mu_V(0) go.
                rt_cap = RT_CAP * g["rc"] * 10.0 ** g["c"]
                if kf[0] * 10.0 ** kf[1] > rt_cap:
                    kr = king_fit_rt(g["rh"], rt_cap)
                    if kr:
                        rc_m, c_m, fit = round(kr[0], 4), round(kr[1], 3), "rh+rt"
        o["gc"] = {k: v for k, v in (
            ("rc", rc_m), ("c", c_m), ("rt", round(rc_m * 10.0 ** c_m, 3)), ("fit", fit),
            ("rc_h", g["rc"]), ("c_h", g["c"]), ("rh", g.get("rh")),
            ("mu0", g.get("mu0")), ("d_kpc", g.get("d_kpc")), ("feh", g.get("feh")), ("ebv", g.get("ebv")),
            ("dm", g.get("dm")), ("vhb", g.get("vhb")), ("ell", g.get("ell")), ("cc", 1 if g.get("cc") else None))
            if v is not None}
        objs.append(o)

    for row in rows:
        typ, name = row["Type"], row["Name"]
        v, b = fnum(row["V-Mag"]), fnum(row["B-Mag"])
        if v is None and name in V_OVERRIDE:
            v = V_OVERRIDE[name]
        maj, mnr, pa = fnum(row["MajAx"]), fnum(row["MinAx"]), fnum(row["PosAng"])
        messier = bool(row.get("M"))
        if typ == "GCl":
            if name not in harris_ngc:
                drop("gc: OpenNGC GCl not in Harris (extragalactic)")
            continue
        if typ == "G":
            if not maj:
                drop("gal: no size")
                continue
            if not messier and not ((b is not None and b <= GAL_B_LIMIT) or
                                    (b is None and v is not None and v <= GAL_B_LIMIT - 0.7)):
                drop("gal: fainter than B %.1f" % GAL_B_LIMIT)
                continue
            hub = (row["Hubble"] or "").strip()
            core = hub.replace("SAB", "S").replace("SB", "S").replace("IAB", "I").replace("IB", "I")
            t = HUBBLE_T.get(core, 3)
            bar = 2 if ("SB" in hub or hub.startswith("IB")) else (1 if "AB" in hub else 0)
            if b is not None and v is not None and -0.3 <= b - v <= 1.6:
                bv, vsrc = b - v, None
            else:
                bv, vsrc = bv_for_t(t), "type"
            if v is None and b is None:
                drop("gal: no magnitude")
                continue
            if v is None:
                v = b - bv
            if b is None:
                b = v + bv
            if vsrc == "type" and fnum(row["V-Mag"]) is not None and fnum(row["B-Mag"]) is not None:
                b = v + bv                   # an implausible catalogue colour: keep V, re-derive B
            q = max(0.1, min(1.0, (mnr / maj) if mnr else 1.0))
            bt, n = bulge_fraction(t), bulge_n(t)
            q_b = 0.5 * (1.0 + q) if bt < 1.0 else q
            r25 = maj * 30.0                # arcsec, semi-major
            h, fit = solve_scale(b, bt, n, q_b, q, r25)
            o = base(row, "gal")
            o["v"], o["bv"] = round(v, 2), round(bv, 2)
            gal = {"maj": maj, "min": mnr if mnr else maj, "pa": pa if pa is not None else 0.0,
                   "hubble": hub, "t": t, "bt": round(bt, 3)}
            if bar:
                gal["bar"] = bar
            if bt >= 1.0:
                gal.update(n_b=n, re_b=round(h, 2), q_b=round(q, 3))
            else:
                if bt > 0.0:
                    gal.update(n_b=n, re_b=round(0.2 * h, 2), q_b=round(q_b, 3))
                gal.update(h_d=round(h, 2), q_d=round(q, 3))
            gal["fit"] = fit
            if vsrc:
                gal["bv_src"] = vsrc
            sb = fnum(row["SurfBr"])
            if sb is not None:
                gal["sb25"] = sb
            o["gal"] = gal
            objs.append(o)
            continue
        if typ == "OCl":
            if not maj or (v is None and b is None):
                if not messier:
                    drop("oc: no size or no magnitude")
                    continue
            if v is None:
                v = (b - 0.3) if b is not None else None
            if v is None or not maj:
                drop("oc: no size or no magnitude")
                continue
            o = base(row, "oc")
            o["v"] = round(v, 2)
            if b is not None and fnum(row["V-Mag"]) is not None and -0.3 <= b - v <= 1.6:
                o["bv"] = round(b - v, 2)
            dm = dias_match(dias, by_dias_name, name, o["ra"], o["dec"], maj)
            v1, n, src = round(v + 2.0, 2), 100, "est"
            if dm and dm["dist"] and dm["age"]:
                n = int(dm["nc"]) if (dm["nc"] and dm["nc"] >= 30) else 100
                n = min(n, 5000)
                v1 = oc_v1_from_age(dm["age"], dm["dist"], dm["ebv"])
                v1 = round(min(max(v1, v + 0.4), v + 2.5 * math.log10(n) - 0.3), 2)
                src = "dias"
            if name in OC_HAND:
                v1, n = OC_HAND[name]
                src = "lit"
            o["oc"] = {"diam": maj, "v1": v1, "n": n, "src": src}
            if dm:
                for key, dk, nd in (("d_pc", "dist", 0), ("age", "age", 2), ("ebv", "ebv", 2)):
                    if dm[dk] is not None:
                        o["oc"][key] = round(dm[dk], nd) if nd else int(dm[dk])
            objs.append(o)
            continue
        if typ == "PN":
            if not maj or (v is None and b is None):
                drop("pn: no size or no magnitude")
                continue
            if v is None:
                v = b
            o = base(row, "pn")
            o["v"] = round(v, 2)
            pn = {"maj": maj, "min": mnr if mnr else maj, "pa": pa if pa is not None else 0.0,
                  "model": "shell" if maj * 60.0 >= 10.0 else "disc"}
            cs = fnum(row.get("Cstar V-Mag"))
            if cs is not None:
                pn["cstar_v"] = cs
            o["pn"] = pn
            objs.append(o)
            continue
        if typ in ("HII", "EmN", "RfN", "SNR", "Cl+N", "Neb", "DrkN"):
            if not maj:
                drop("neb: no size")
                continue
            o = base(row, "neb")
            neb = {"type": typ, "maj": maj, "min": mnr if mnr else maj, "pa": pa if pa is not None else 0.0,
                   "layer": True}
            if v is not None:
                neb["v_visual"] = v          # a visual estimate; NOT used for rendering
            o["neb"] = neb
            objs.append(o)
            continue
        drop("type " + typ)

    order = {"gc": 0, "gal": 1, "oc": 2, "pn": 3, "neb": 4}
    objs.sort(key=lambda o: (order[o["kind"]], o.get("v", 99.0), o["id"]))
    for o in objs:
        counts[o["kind"]] = counts.get(o["kind"], 0) + 1

    head = {
        "format": "sat-light-sim dso catalogue", "version": 1,
        "generated_by": "tools/make_dso_catalog.py",
        "license": "CC BY-SA 4.0 (derived from OpenNGC); globular-cluster parameters from Harris 1996 (2010 "
                   "edition), supplied free of charge - name the source, charge no fee",
        "sources": [
            "OpenNGC, Mattia Verga, https://github.com/mattiaverga/OpenNGC (CC BY-SA 4.0)",
            "Harris, W.E. 1996, AJ 112, 1487 (2010 edition), https://physics.mcmaster.ca/~harris/mwgc.dat",
            "Dias, W.S. et al. 2002, A&A 389, 871 (B/ocl v3.5, via VizieR)",
        ],
        "units": "ra/dec deg J2000; v = integrated V mag (Vega); sizes arcmin (maj/min = full axes, diam); "
                 "re_b/h_d arcsec; pa deg east of north; gc rc/rh/rt arcmin, mu0 V mag/arcsec^2, dm = apparent "
                 "V distance modulus",
        "selection": {"gal_b_limit": GAL_B_LIMIT},
        "counts": counts,
        "gc_lf": lf,
    }
    os.makedirs(os.path.dirname(OUT), exist_ok=True)
    with open(OUT, "w", encoding="utf-8", newline="\n") as f:
        f.write("{\n")
        for k, v in head.items():
            f.write(" %s: %s,\n" % (json.dumps(k), json.dumps(v, separators=(",", ":"))))
        f.write(' "objects": [\n')
        f.write(",\n".join("  " + json.dumps(o, separators=(",", ":"), ensure_ascii=False) for o in objs))
        f.write("\n ]\n}\n")
    size = os.path.getsize(OUT)
    print("wrote %s: %d objects, %.0f KB" % (os.path.relpath(OUT, ROOT), len(objs), size / 1024.0))
    print("counts: " + ", ".join("%s %d" % kv for kv in sorted(counts.items())))
    print("globular LF: raw light sum %.3f L_V,sun per L_V,sun (scaled to 1)" % raw_light)
    fits = {}
    for o in objs:
        if o["kind"] == "gal":
            fits[o["gal"]["fit"]] = fits.get(o["gal"]["fit"], 0) + 1
    print("galaxy scale fits: " + ", ".join("%s %d" % kv for kv in sorted(fits.items())))
    gfit = {}
    for o in objs:
        if o["kind"] == "gc":
            gfit[o["gc"]["fit"]] = gfit.get(o["gc"]["fit"], 0) + 1
    print("globular King fits: " + ", ".join("%s %d" % kv for kv in sorted(gfit.items())))
    osrc = {}
    for o in objs:
        if o["kind"] == "oc":
            osrc[o["oc"]["src"]] = osrc.get(o["oc"]["src"], 0) + 1
    print("open-cluster v1 / n sources: " + ", ".join("%s %d" % kv for kv in sorted(osrc.items())))
    print("dropped:")
    for k, v in sorted(dropped.items(), key=lambda kv: -kv[1]):
        print("  %6d  %s" % (v, k))
    return 0


if __name__ == "__main__":
    sys.exit(main())
