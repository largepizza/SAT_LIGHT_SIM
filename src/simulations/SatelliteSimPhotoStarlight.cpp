// SatelliteSimPhotoStarlight.cpp — the starlight an exposure does NOT draw as stars, and what an exposure's light
// adds up to (2026-12-12). docs/subsystems/photo-mode.md "What an exposure's light adds up to".
//
// The rule: the Milky Way's diffuse light in an exposure = the integrated starlight of that direction LESS the stars
// this exposure draws one by one. Both sides come from one table, Gaia's own counts per HEALPix tile per half
// magnitude (assets/stars/deep/star_counts.bin, G 8 to 21: what the fill's stars are drawn from), so the sum of
// resolved and unresolved light does not depend on where an instrument's limit falls:
//
//   unresolved(tile, band) = sum over the bins of count x (electrons / s of a star, over the bin's colours) x the
//                            share of the bin's light that is fainter than the limit
//                          + the tail: what the counts lack past G 18.5 against their own slope (crowding, the end
//                            of the catalogue at G 21)
//                          + the diffuse galactic light: starlight scattered by dust, kStarlightDglFraction of the
//                            direction's integrated starlight (in no star catalogue)
//                          - the galactic poles' tail + DGL (one constant per band): the natural sky the background
//                            model holds (22.0 mag/arcsec^2) is a sky measured BETWEEN the stars of deep images at high
//                            galactic latitude, so it already holds them there (as the zodiacal light gives up its
//                            pole's 77 S10). Never below zero.
//
// The limit is the star provider's own (PhotoState::skyBegin): a star is drawn when G < the list's cut AND its
// electrons pass limitRate in some band; per bin that is one G for the bin's mean colour. Inside a bin the stars
// follow the fill's slope (StarFill::slope, counts ~ 10^(a G)), so the share is an integral, not a count.
//
// It reaches the frame through the scene hook (SatelliteSimPhotoSceneHook.cpp): the render is made WITHOUT the eye's
// Milky Way panorama (a stretched photograph through a magnitude anchor: it holds all of the starlight, the nebulae
// and a floor of 22.5 mag/arcsec^2 at the galactic poles, where Gaia's stars to G 21 give 24.6) and this field is added
// at the render's sky directions, x the atmosphere's extinction, behind terrain and clouds. Continuous across tile
// borders (StarFill::smoothAt, the fill's own density construction); it knows nothing below a tile (0.9 degrees),
// exactly as the fill.
//
// The account (starlightAccount, `sensor state` -> scene.starlight.field): over the list's field, the stars drawn +
// the diffuse light + the poles' constant against the real tier's own stars (drawn or not) + the table's light from
// the tier's end down + tail + DGL. The gate (tools/harness/sensor_light_gate.py) holds it to 5 % per instrument.
#include "SatelliteSimPhoto.h"

#include "photo/StarTiles.h"

using namespace satphoto;

namespace
{
// Starlight scattered by the Galaxy's dust, as a share of the integrated starlight of the same direction. Leinert et
// al. (1998, section 11) put it at 20 to 30 % of the Milky Way's light at low latitudes (as remembered: the paper
// could not be fetched on 2026-12-12); the low end, everywhere.
constexpr double kStarlightDglFraction = 0.20;
constexpr double kStarlightTailFromG = 18.0;   // the bin whose light anchors the tail (G 18 to 18.5)
constexpr double kStarlightTailMaxRatio = 0.8; // light per half magnitude falls at least this fast in the tail
constexpr double kStarlightPoleB = 80.0;       // |b| over which a tile is "the galactic poles" (the natural sky's own)
constexpr double kSkyDeg2 = 41252.96124941928;
// Per tile: 0..2 the diffuse light before the poles' constant, electrons / s / deg^2 per band; 3..5 V in S10: Gaia's
// counts, the unresolved stars, the tail; 6..8 per band the table's light from the real tier's end down + tail + DGL
// (the account's expected side); 9 that in V, S10; 10..12 per band the variance of the fill's light from the tier's end
// down, (electrons / s)^2 / deg^2: a field's drawn stars are one draw of the counts, and its light scatters by that.
constexpr int kComps = 13;
constexpr double kNgpRa = 192.85948, kNgpDec = 27.12825; // the north galactic pole, J2000

double nowMsStarlight()
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// integral of exp(q s) over [a, b]
double expInt(double q, double a, double b)
{
    return std::abs(q) < 1e-9 ? b - a : (std::exp(q * b) - std::exp(q * a)) / q;
}

double galacticLatDeg(double raDeg, double decDeg)
{
    const double d = kRadP;
    const double s = std::sin(decDeg * d) * std::sin(kNgpDec * d) + std::cos(decDeg * d) * std::cos(kNgpDec * d) * std::cos((raDeg - kNgpRa) * d);
    return std::asin(std::clamp(s, -1.0, 1.0)) / d;
}

double s10ToMag(double s10)
{
    return s10 > 0.0 ? 27.78 - 2.5 * std::log10(s10) : 99.0;
}
} // namespace

struct SatelliteSim::PhotoState::Starlight
{
    const photo::StarFill *fill = nullptr;
    bool ready = false, starsDrawn = false;
    std::vector<float> perTile; // npix x kComps
    double uScale[3] = {0, 0, 0}; // electrons / s / deg^2 -> u, per band
    double ePxScale[3] = {0, 0, 0}; // u -> electrons / px / s at the target's binning
    int nb = 1;
    double gCut = 99.0, tierG = 12.0, limitRate[3] = {0, 0, 0};
    std::string key, note;
    double buildMs = 0.0;
    uint32_t builds = 0;
    // The galactic poles' tail + DGL (|b| > kStarlightPoleB): electrons / s / deg^2 per band, and V S10.
    double pole[3] = {0, 0, 0}, poleV = 0.0;
    // The sky's mean (every tile), V, S10.
    double meanCounts = 0.0, meanUnresolved = 0.0, meanTail = 0.0;
    // The account over the last list's field (starlightAccount).
    struct Account
    {
        bool valid = false;
        double fieldDeg2 = 0.0;
        double resolved[3] = {0, 0, 0}, diffuse[3] = {0, 0, 0}, pole[3] = {0, 0, 0}; // electrons / s over the field
        double fillSigma[3] = {0, 0, 0}; // the scatter of the fill's drawn light about its expectation (one draw)
        double realAll[3] = {0, 0, 0}, tableRest[3] = {0, 0, 0};                     // the expected side
        double realV10 = 0.0, tableRestV10 = 0.0;                                     // V, 10th-mag stars
        size_t stars = 0;
        int samples = 0;
    } acc;
};

bool SatelliteSim::PhotoState::starlightReady() const
{
    return starlight && starlight->ready && sceneStarlightCounts;
}

void SatelliteSim::PhotoState::starlightBuild(const photo::StarFill *fill, bool starsDrawn, double gCut, const double limitRate[3],
                                              double tierG)
{
    if (!starlight) starlight = std::make_shared<Starlight>();
    Starlight &L = *starlight;
    L.ready = false;
    L.fill = nullptr;
    L.acc.valid = false;
    L.note.clear();
    if (!sceneStarlightCounts || !sceneMilkyWay || !sceneWanted())
    {
        L.note = "not asked for";
        return;
    }
    if (!fill || !fill->isOpen())
    {
        L.note = "no count table (star_counts.bin): the eye's Milky Way panorama instead, with the stars drawn on top of it";
        return;
    }
    const photo::Instrument &I = cur();
    const int nb = std::min(bands(), 3);
    const int nbins = fill->bins();
    const double mag0 = fill->mag0(), dmag = fill->dmag();
    const uint32_t npix = fill->npix();
    std::string key = I.id + "|" + std::to_string(nb) + "|" + std::to_string(starsDrawn) + "|" + std::to_string(gCut) + "|" + std::to_string(tierG);
    for (int b = 0; b < nb; ++b)
        key += "|" + I.bands[(size_t)b].name + ":" + std::to_string(I.pointElectronsPerSec(0.0, b)) + ":" + std::to_string(limitRate[b] * 1e6);
    L.fill = fill;
    L.nb = nb;
    // u is the render's unit, whose white is the Sun's spectrum: a band's electrons = u x the band's zero-colour rate x
    // the Sun's factor there (sceneAddBatch). So electrons -> u divides by both, and u -> electrons multiplies by both.
    // (Without the Sun's factor the field was added at R / B 2.2x its own: an orange Milky Way,
    // issue_20261214_200333.)
    const bool bayer = I.bayer && I.bands.size() == 3;
    for (int b = 0; b < 3; ++b)
    {
        const double sf = b < nb ? std::max(photo::solarBandFactor(I.bands[(size_t)b].name, bayer), 1e-12) : 1.0;
        L.uScale[b] = b < nb ? 1.0 / (3600.0 * 3600.0 * I.pointElectronsPerSec(SatelliteSim::kPhotoSceneUnitMag, b) * sf) : 0.0;
        L.ePxScale[b] = b < nb ? I.skyElectronsPerPxSec(SatelliteSim::kPhotoSceneUnitMag, b, bin) * sf : 0.0;
    }
    if (key == L.key && L.perTile.size() == (size_t)npix * kComps)
    {
        L.ready = true; // a sequence's later sub: the same instrument and limit
        return;
    }
    const double w0 = nowMsStarlight();
    L.starsDrawn = starsDrawn;
    L.gCut = gCut;
    L.tierG = tierG;
    for (int b = 0; b < 3; ++b) L.limitRate[b] = b < nb ? limitRate[b] : 0.0;

    // Per bin, colour code (the table's BP - RP is a byte) and colour scatter (kSigSteps of kSigStep): the band rates
    // and the V flux (in 10th-magnitude stars) of a star at the bin's bright edge AVERAGED over the bin's colours, and
    // the faintest G a star of the bin's mean colour is drawn at. The fill draws a star's BP - RP as the mean + sigma x
    // a normal deviate (clamped to -0.5 .. 4): the same here, by 7-point Gauss-Hermite. A bin's light at its mean
    // colour alone is redder than its stars' (the bands are exponential in the colour): at G 8-12, against the real
    // tier star by star, B 15 to 23 % low and R 7 % high; with the scatter, within 1.5 % in the three bands at the
    // tile of issue_20261214_200333 (photo-mode.md "What an exposure's light adds up to"). Made when first asked for.
    struct Cell
    {
        double rate[3], v10, gDrawn;
    };
    constexpr int kSigSteps = 52;
    constexpr double kSigStep = 0.05;
    static const double kGhX[7] = {-3.750439717725742, -2.366759410734541, -1.154405394739968, 0.0,
                                   1.154405394739968,  2.366759410734541,  3.750439717725742};
    static const double kGhW[7] = {5.482688559722184e-4, 0.03075712396758654, 0.2401231786050127, 0.4571428571428571,
                                   0.2401231786050127,  0.03075712396758654, 5.482688559722184e-4};
    std::vector<Cell> cells((size_t)nbins * 256 * kSigSteps);
    std::vector<uint8_t> made(cells.size(), 0);
    auto cellOf = [&](int bin, int code, double sigma) -> const Cell & {
        const int sc = std::clamp((int)std::lround(sigma / kSigStep), 0, kSigSteps - 1);
        const size_t k = ((size_t)bin * 256 + code) * kSigSteps + sc;
        Cell &c = cells[k];
        if (made[k]) return c;
        made[k] = 1;
        const double g0 = mag0 + bin * dmag, mean = code * 0.02 - 0.5, sd = sc * kSigStep;
        double v, bv, gl = -99.0;
        photo::gaiaToJohnson(g0, mean, v, bv);
        for (int b = 0; b < nb; ++b)
        {
            const double r = I.pointElectronsPerSec(photo::bandMagFromV(I.bands[(size_t)b].name, v, bv), b);
            gl = std::max(gl, limitRate[b] > 0.0 ? g0 + 2.5 * std::log10(r / limitRate[b]) : 99.0);
        }
        c.gDrawn = starsDrawn ? std::min(gCut, gl) : -99.0;
        c.v10 = 0.0;
        for (int b = 0; b < 3; ++b) c.rate[b] = 0.0;
        for (int i = 0; i < 7; ++i)
        {
            photo::gaiaToJohnson(g0, std::clamp(mean + sd * kGhX[i], -0.5, 4.0), v, bv);
            c.v10 += kGhW[i] * std::pow(10.0, -0.4 * (v - 10.0));
            for (int b = 0; b < nb; ++b) c.rate[b] += kGhW[i] * I.pointElectronsPerSec(photo::bandMagFromV(I.bands[(size_t)b].name, v, bv), b);
        }
        return c;
    };
    const double tileDeg2 = kSkyDeg2 / (double)npix;
    const double cLight = 0.4 * std::log(10.0) * dmag;
    const int binTail = (int)std::lround((kStarlightTailFromG - mag0) / dmag);
    const int binTier = std::clamp((int)std::lround((tierG - mag0) / dmag), 0, nbins);
    const double midV = std::pow(10.0, -0.4 * 0.5 * dmag); // the bin's middle against its bright edge
    L.perTile.assign((size_t)npix * kComps, 0.0f);
    double sumC = 0.0, sumU = 0.0, sumT = 0.0, poleSum[3] = {0, 0, 0}, poleSumV = 0.0;
    size_t poleTiles = 0;
    for (uint32_t t = 0; t < npix; ++t)
    {
        double e[3] = {0, 0, 0}, all[3] = {0, 0, 0}, rest[3] = {0, 0, 0}, var[3] = {0, 0, 0}, vAll = 0.0, vUn = 0.0, vRest = 0.0, past = 0.0, lR = 0.0, lP = 0.0;
        const Cell *cR = nullptr;
        for (int bin = 0; bin < nbins; ++bin)
        {
            const uint32_t n = fill->count(t, bin);
            const int code = std::clamp((int)std::lround((fill->colMean(t, bin) + 0.5) / 0.02), 0, 255);
            const Cell &c = cellOf(bin, code, fill->colSigma(t, bin));
            if (bin == binTail) cR = &c, lR = n * c.v10 * midV;
            if (bin == binTail - 2) lP = n * c.v10 * midV;
            if (bin > binTail) past += n * c.v10 * midV;
            if (n == 0) continue;
            // The fill's own slope inside the bin: counts ~ 10^(a G).
            const double tS = fill->binSlope(t, bin) * dmag * std::log(10.0), q = tS - cLight;
            const double norm = expInt(tS, 0.0, 1.0);
            const double f = std::clamp((c.gDrawn - (mag0 + bin * dmag)) / dmag, 0.0, 1.0);
            const double wAll = expInt(q, 0.0, 1.0) / norm, wUn = f >= 1.0 ? 0.0 : expInt(q, f, 1.0) / norm;
            for (int b = 0; b < nb; ++b)
            {
                e[b] += n * c.rate[b] * wUn, all[b] += n * c.rate[b] * wAll;
                if (bin >= binTier) rest[b] += n * c.rate[b] * wAll, var[b] += n * (c.rate[b] * midV) * (c.rate[b] * midV);
            }
            vAll += n * c.v10 * wAll;
            vUn += n * c.v10 * wUn;
            if (bin >= binTier) vRest += n * c.v10 * wAll;
        }
        // The tail: light per half magnitude past G 18.5 as a geometric series from the bin at G 18 with the ratio
        // the counts show from G 17 to G 18 (never slower than kStarlightTailMaxRatio), less what the table holds.
        double tail = 0.0;
        if (cR && lR > 0.0 && lP > 0.0)
        {
            const double rho = std::clamp(std::sqrt(lR / lP), 0.0, kStarlightTailMaxRatio);
            tail = std::max(0.0, lR * rho / (1.0 - rho) - past);
        }
        float *o = &L.perTile[(size_t)t * kComps];
        double raC, decC;
        photo::healpix::tileToSky(fill->level(), t, 0.5, 0.5, raC, decC);
        const bool isPole = std::abs(galacticLatDeg(raC, decC)) > kStarlightPoleB;
        for (int b = 0; b < nb; ++b)
        {
            const double tb = cR && cR->v10 > 0.0 ? tail * cR->rate[b] / cR->v10 : 0.0;
            const double dgl = kStarlightDglFraction * (all[b] + tb);
            o[b] = (float)((e[b] + tb + dgl) / tileDeg2);
            o[6 + b] = (float)((rest[b] + tb + dgl) / tileDeg2);
            o[10 + b] = (float)(var[b] / tileDeg2);
            if (isPole) poleSum[b] += (tb + dgl) / tileDeg2;
        }
        o[3] = (float)(vAll / tileDeg2);
        o[4] = (float)(vUn / tileDeg2);
        o[5] = (float)(tail / tileDeg2);
        o[9] = (float)((vRest + tail + kStarlightDglFraction * (vAll + tail)) / tileDeg2);
        if (isPole) poleSumV += (tail + kStarlightDglFraction * (vAll + tail)) / tileDeg2, ++poleTiles;
        sumC += o[3], sumU += o[4], sumT += o[5];
    }
    for (int b = 0; b < 3; ++b) L.pole[b] = poleTiles ? poleSum[b] / (double)poleTiles : 0.0;
    L.poleV = poleTiles ? poleSumV / (double)poleTiles : 0.0;
    L.meanCounts = sumC / npix;
    L.meanUnresolved = sumU / npix;
    L.meanTail = sumT / npix;
    L.key = key;
    L.ready = true;
    L.buildMs = nowMsStarlight() - w0;
    ++L.builds;
}

// The diffuse light (comps 0..2 less the poles' constant, never below zero), electrons / s / deg^2, and optionally
// every component as stored (kComps values).
void SatelliteSim::PhotoState::starlightComps(const glm::dvec3 &dirEci, double diffuse[3], double *all) const
{
    const Starlight &L = *starlight;
    const double ra = std::atan2(dirEci.y, dirEci.x) / kRadP, dec = std::asin(std::clamp(dirEci.z, -1.0, 1.0)) / kRadP;
    double tu, tv, e[kComps];
    const uint32_t tile = photo::healpix::skyToTileUv(L.fill->level(), ra < 0.0 ? ra + 360.0 : ra, dec, tu, tv);
    L.fill->smoothAt(L.perTile.data(), kComps, all ? kComps : 3, tile, tu, tv, e);
    for (int b = 0; b < 3; ++b) diffuse[b] = b < L.nb ? std::max(e[b] - L.pole[b], 0.0) : 0.0;
    if (all)
        for (int k = 0; k < kComps; ++k) all[k] = e[k];
}

// Above the atmosphere, in u per band (a mono sensor: the three alike, the hook reads their luminance).
void SatelliteSim::PhotoState::starlightAt(const glm::dvec3 &dirEci, double u[3]) const
{
    u[0] = u[1] = u[2] = 0.0;
    if (!starlight || !starlight->ready) return;
    const Starlight &L = *starlight;
    double d[3];
    starlightComps(dirEci, d);
    for (int b = 0; b < 3; ++b) u[b] = d[b] * L.uScale[b];
    if (L.nb == 1) u[1] = u[2] = u[0];
}

// The account over the star list's field: target pixels [-reach, tw + reach] (the field skyBegin asks the tiles for
// when the target is centred and static on the sky), at mid-exposure, a 32 x 24 grid weighted by its solid angle.
void SatelliteSim::PhotoState::starlightAccount(double fieldDeg2, const double resolved[3], const double realAll[3], double realV10,
                                                size_t stars)
{
    if (!starlight || !starlight->ready) return;
    Starlight &L = *starlight;
    Starlight::Account &A = L.acc;
    A = Starlight::Account();
    const Basis Bm = basisAt(t0 + 0.5 * (tEnd - t0));
    const double f = focalPx(), reach = psfReachPx + 2.0;
    const int nx = 32, ny = 24;
    double wSum = 0.0, dif[3] = {0, 0, 0}, rest[3] = {0, 0, 0}, var[3] = {0, 0, 0}, restV = 0.0;
    for (int gy = 0; gy < ny; ++gy)
        for (int gx = 0; gx < nx; ++gx)
        {
            const double x = -reach + (tw + 2.0 * reach) * (gx + 0.5) / nx, y = -reach + (th + 2.0 * reach) * (gy + 0.5) / ny;
            const double a = (x - centreX()) / f, b = -(y - centreY()) / f;
            const double w = std::pow(1.0 + a * a + b * b, -1.5); // the solid angle of a gnomonic pixel
            const glm::dvec3 d = glm::normalize(Bm.z + Bm.x * a + Bm.y * b);
            double df[3], all[kComps];
            starlightComps(d, df, all);
            for (int k = 0; k < 3; ++k) dif[k] += w * df[k], rest[k] += w * all[6 + k], var[k] += w * all[10 + k];
            restV += w * all[9];
            wSum += w;
        }
    A.fieldDeg2 = fieldDeg2;
    for (int k = 0; k < 3; ++k)
    {
        A.resolved[k] = k < L.nb ? resolved[k] : 0.0;
        A.realAll[k] = k < L.nb ? realAll[k] : 0.0;
        A.diffuse[k] = k < L.nb ? dif[k] / wSum * fieldDeg2 : 0.0;
        A.tableRest[k] = k < L.nb ? rest[k] / wSum * fieldDeg2 : 0.0;
        A.pole[k] = k < L.nb ? L.pole[k] * fieldDeg2 : 0.0;
        A.fillSigma[k] = k < L.nb ? std::sqrt(std::max(var[k], 0.0) / wSum * fieldDeg2) : 0.0;
    }
    A.realV10 = realV10;
    A.tableRestV10 = restV / wSum * fieldDeg2;
    A.stars = stars;
    A.samples = nx * ny;
    A.valid = true;
}

nlohmann::json SatelliteSim::PhotoState::starlightJson() const
{
    nlohmann::json j;
    j["source"] = !sceneMilkyWay ? "off" : starlightReady() ? "counts" : "panorama";
    if (!starlight) return j;
    const Starlight &L = *starlight;
    if (!L.note.empty()) j["note"] = L.note;
    if (!L.ready) return j;
    j["stars_drawn"] = L.starsDrawn;
    j["g_cut"] = L.gCut;
    j["tier_g"] = L.tierG;
    j["dgl_fraction"] = kStarlightDglFraction;
    j["build_ms"] = L.buildMs;
    j["builds"] = L.builds;
    j["all_sky_s10_v"] = {{"counts_g8_21", L.meanCounts}, {"unresolved_stars", L.meanUnresolved}, {"tail", L.meanTail},
                          {"dgl", kStarlightDglFraction * (L.meanCounts + L.meanTail)}};
    // The galactic poles' tail + DGL: in the natural sky already, taken off the diffuse light everywhere.
    j["pole_in_natural_sky"] = {{"s10_v", L.poleV}, {"mag_arcsec2", s10ToMag(L.poleV)},
                                {"e_s_deg2", {L.pole[0], L.pole[1], L.pole[2]}}, {"b_over_deg", kStarlightPoleB}};
    // The boresight at mid-exposure: V, in 10th-magnitude stars per square degree, above the atmosphere.
    const glm::dvec3 d = basisAt(t0 + 0.5 * (tEnd - t0)).z;
    const double ra = std::atan2(d.y, d.x) / kRadP, dec = std::asin(std::clamp(d.z, -1.0, 1.0)) / kRadP;
    double df[3], e[kComps];
    starlightComps(d, df, e);
    const double counts = e[3], unres = e[4], tail = e[5], dgl = kStarlightDglFraction * (counts + tail);
    j["boresight_galactic_lat_deg"] = galacticLatDeg(ra < 0.0 ? ra + 360.0 : ra, dec);
    j["boresight_s10_v"] = {{"counts_g8_21", counts}, {"drawn_as_stars", counts - unres}, {"unresolved_stars", unres},
                            {"tail", tail}, {"dgl", dgl}, {"pole_offset", L.poleV}, {"diffuse", std::max(unres + tail + dgl - L.poleV, 0.0)},
                            {"total_g8_up", counts + tail + dgl}};
    j["boresight_diffuse_mag_arcsec2"] = s10ToMag(std::max(unres + tail + dgl - L.poleV, 0.0));
    j["boresight_total_mag_arcsec2"] = s10ToMag(counts + tail + dgl);
    double u[3];
    starlightAt(d, u);
    j["boresight_u"] = {u[0], u[1], u[2]};
    j["boresight_e_px_s"] = {u[0] * L.ePxScale[0], u[1] * (L.nb > 1 ? L.ePxScale[1] : L.ePxScale[0]), u[2] * (L.nb > 2 ? L.ePxScale[2] : L.ePxScale[0])};
    const Starlight::Account &A = L.acc;
    if (A.valid)
    {
        nlohmann::json fj;
        auto arr = [&](const double *v) { return nlohmann::json::array({v[0], v[1], v[2]}); };
        double sum[3], want[3], ratio[3], sig[3];
        for (int k = 0; k < 3; ++k)
        {
            sum[k] = A.resolved[k] + A.diffuse[k] + A.pole[k];
            want[k] = A.realAll[k] + A.tableRest[k];
            ratio[k] = want[k] > 0.0 ? sum[k] / want[k] : 0.0;
            sig[k] = want[k] > 0.0 ? A.fillSigma[k] / want[k] : 0.0;
        }
        fj["deg2"] = A.fieldDeg2;
        fj["stars_listed"] = A.stars;
        fj["resolved_e_s"] = arr(A.resolved);
        fj["diffuse_e_s"] = arr(A.diffuse);
        fj["pole_offset_e_s"] = arr(A.pole);
        fj["sum_e_s"] = arr(sum);
        fj["real_tier_all_e_s"] = arr(A.realAll);
        fj["table_rest_e_s"] = arr(A.tableRest);
        fj["expected_e_s"] = arr(want);
        fj["ratio"] = arr(ratio);
        fj["ratio_sigma_one_draw"] = arr(sig); // the fill's Poisson scatter: a small field's drawn stars are one draw
        const double totV = (A.realV10 + A.tableRestV10) / std::max(A.fieldDeg2, 1e-12);
        fj["total_s10_v_per_deg2"] = totV;
        fj["total_mag_arcsec2"] = s10ToMag(totV);
        j["field"] = fj;
    }
    return j;
}

// The FITS cards of what an exposure's light is made of, its background and its limit (every sub and stack header;
// SatelliteSimPhotoExport.cpp headerOf). Read from the same state `sensor state` reports, when the frame is delivered.
std::vector<satphoto::HeaderCard> SatelliteSim::PhotoState::lightCards() const
{
    std::vector<satphoto::HeaderCard> c;
    auto str = [&](const char *k, const std::string &v, const char *cm) { c.push_back({k, 0, v.substr(0, 68), 0.0, cm}); };
    auto real = [&](const char *k, double v, const char *cm) {
        if (std::isfinite(v)) c.push_back({k, 1, {}, v, cm});
    };
    auto flag = [&](const char *k, bool v, const char *cm) { c.push_back({k, 2, {}, v ? 1.0 : 0.0, cm}); };
    const bool scene = sceneOwnsSky();
    const nlohmann::json sky = skyJson();
    const bool starsOn = wantStars && (wantDeepStars || wantDso);
    c.push_back({"LIGHTVER", 3, {}, 1.0, "light accounting version (photo-mode.md)"});
    str("LSKYSRC", scene ? "scene render" : (!wantSky ? "none" : (std::isnan(skyMagOverride) ? "model" : "set")),
        "where the background comes from");
    flag("LSCENE", scene, "rendered scene (air, clouds, terrain, city) in frame");
    str("LMILKYWY", !scene || !sceneMilkyWay ? "off" : (starlightReady() ? "counts" : "panorama"),
        "diffuse Milky Way: counts = Gaia less drawn stars");
    if (scene && sceneMilkyWay && starlightReady()) real("LDGLFRAC", kStarlightDglFraction, "diffuse galactic light / starlight");
    flag("LZODI", scene && sceneZodiacal, "zodiacal light + gegenschein in the scene");
    flag("LOCCLUDE", scene && sceneOcclude, "terrain / cloud dim the sources");
    str("LSTARS", !starsOn ? "off" : sky.value("stars_from", std::string("?")), "star catalogue drawn");
    if (sky.contains("limit") && starsOn) real("LSTARCUT", sky["limit"].value("g_cut", 99.0), "[mag] Gaia G the star list is cut at");
    flag("LDSO", wantStars && wantDso, "deep-sky objects (dso_catalog.json)");
    flag("LNEBULA", wantNebulae, "emission-nebula layers");
    flag("LHAUNDER", wantNebulae && nebulaUnderlay, "all-sky H-alpha underlay (Finkbeiner 2003)");
    flag("LPLANETS", wantPlanets, "planets");
    flag("LSATS", wantSats, "satellites");
    c.push_back({"LTESTSRC", 3, {}, (double)tests.size(), "injected test sources"});
    if (sky.contains("limit"))
    {
        const nlohmann::json &L = sky["limit"];
        const bool measured = L.value("sky_from", std::string()).rfind("scene", 0) == 0;
        str("SKYFROM", measured ? "scene render, field median" : "model sky at boresight", "how SKYLEVn / MAGLIMn were taken");
        static const char *kLev[3] = {"SKYLEV0", "SKYLEV1", "SKYLEV2"}, *kLim[3] = {"MAGLIM0", "MAGLIM1", "MAGLIM2"},
                          *kMod[3] = {"MAGLIMM0", "MAGLIMM1", "MAGLIMM2"};
        for (int b = 0; b < bands() && b < 3; ++b)
        {
            if (L.contains("sky_median_e_px_s")) real(kLev[b], L["sky_median_e_px_s"][(size_t)b].get<double>(), "[e-/px/s] background, band b");
            if (L.contains("mag_5sigma")) real(kLim[b], L["mag_5sigma"][(size_t)b].get<double>(), "[mag] 5-sigma point source, band b");
            if (L.contains("mag_5sigma_model")) real(kMod[b], L["mag_5sigma_model"][(size_t)b].get<double>(), "[mag] the same over the model sky");
        }
        real("SKYFRAC", L.value("sky_fraction", 1.0), "share of the field that is sky (not terrain)");
    }
    return c;
}

// The point source's noise-equivalent area in pixels, 1 / sum(p^2) over the pixels of a source centred in its pixel,
// from the pupil PSF's core kernel (its samples are whole-pixel integrals; scaled so the kernel holds coreFraction of
// the light). 0 while the kernels are not built (the Gaussian's 4 pi (sigma^2 + 1/12) is used then). The matched
// filter's S/N of a sky-limited source is F / (sigma_px sqrt(this)): the reported 5-sigma limit uses it.
double SatelliteSim::PhotoState::psfNoiseAreaPx() const
{
    const auto &m = satphoto::psfModel();
    const photo::PsfResult *r = m ? m->kernels() : nullptr;
    if (!r || r->core.size <= 0 || r->core.data.empty() || r->coreFraction <= 0.0) return 0.0;
    const photo::PsfKernel &k = r->core;
    const int os = std::max(k.oversample, 1), c = k.size / 2;
    double s1 = 0.0, s2 = 0.0;
    for (int y = c % os; y < k.size; y += os)
        for (int x = c % os; x < k.size; x += os)
        {
            const double v = k.data[(size_t)y * k.size + x];
            s1 += v, s2 += v * v;
        }
    if (s1 <= 0.0 || s2 <= 0.0) return 0.0;
    const double scale = r->coreFraction / s1;
    return 1.0 / (s2 * scale * scale);
}
