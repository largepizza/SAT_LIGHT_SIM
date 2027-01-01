// Photo mode's target lookup (docs/subsystems/photo-mode.md, "Target lookup"; issue_20261213_014255): find a deep-sky
// object, a nebula field, a named star, a planet, the Moon, the Sun or a comet in view by name, and point the camera
// at it.
//
//   - The index: data/dso_catalog.json (id, names, kind, RA / Dec, V or the nebula's visual magnitude, size), the
//     nebula fields of assets/dso/nebulae/manifest.json whose name no catalogue object carries, and the stars of the
//     star catalogue with an IAU proper name. Built by the first search (the popup's first open or the first
//     `sensor target`), never at start-up. The bodies that move (planets, the Moon, the Sun, the comets the sky
//     shows now) are not in it: each search resolves them at the sim's time, as the photo path sees them
//     (SatelliteSimPhotoSources.cpp: a planet's PlanetState::geoEci, the Moon topocentric from moonGeoEciAt).
//   - The search: case, spaces and punctuation ignored, "Messier" / "Caldwell" read as M / C and the zeros of a
//     catalogue number dropped ("M 31" = "m31" = "M031", "ngc224" = "NGC 224" = NGC0224). An exact id or name ranks
//     above a name's beginning, which ranks above a name's middle; brighter first within a rank; at most kMaxHits.
//   - The go-to: the camera's pointing in its tracking's own frame (a tripod an azimuth and an altitude, a tracking
//     mount RA / Dec; satellite-rate tracking goes back to the mount's own), the frame locked, the eye turned to it.
//     A target below the horizon is not pointed at: the go-to says so instead.
//   - The widget: SatelliteSim::buildPhotoTargetLookup, one row at the top of the photo window's Pointing group
//     ("Target: <name>" and the magnifier), opening the bottom bar's Look up panel (the user's design, 2026-12-02:
//     an entry box with a rightward arrow, Enter or the arrow commits, a click outside drops what was typed) with the
//     live hits under it. Ids: PhotoTargetBtn:0, PhotoTargetField, PhotoTargetGo:0, PhotoTargetHit:<i>.
//   - The harness: `sensor target [find|goto] <text> [force=1]` (SatelliteSimPhotoHarness.cpp sends it here).

#include "SatelliteSimPhoto.h"
#include "SatelliteSimPhotoExport.h"

#include "../UIRenderer.h"
#include "UIKitTypes.h"
#include "UIPalette.h"
#include "clay.h"

#include <GLFW/glfw3.h>

using namespace satphoto;

// The Moon's apparent magnitude as the selection panel shows it (SatelliteSimMoonBases.cpp: Allen's phase law at the
// observer's phase angle and distance).
double moonApparentMagnitude(const glm::vec3 &moonDirEnu, const glm::vec3 &sunDirEnu, double moonDistM, double *phaseAngleDeg = nullptr);

namespace
{
constexpr int kIconSearchT = 46;     // the UI icon atlas' magnifier (SatelliteSimUI.cpp kIconSearch, the bottom bar's Look up)
constexpr int kIconAngleRightT = 1;  // ... and its rightward arrow (kIconAngleRight)
constexpr size_t kMaxHits = 8;

double nowMsT()
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

Clay_String tcs(const std::string &s) { return Clay_String{false, (int32_t)s.size(), s.c_str()}; }

// The search key of a name: lower case, letters and digits only, "messier" -> "m", "caldwell" -> "c", and the leading
// zeros of a number that follows a letter dropped ("NGC 0224" -> "ngc224", "Mel022" -> "mel22", "C009" -> "c9").
std::string targetKey(const std::string &in)
{
    std::string s;
    s.reserve(in.size());
    for (unsigned char ch : in)
        if (std::isalnum(ch)) s.push_back((char)std::tolower(ch));
    auto swapPrefix = [&](const char *from, const char *to) {
        const size_t n = std::strlen(from);
        if (s.size() > n && s.compare(0, n, from) == 0 && std::isdigit((unsigned char)s[n])) s = to + s.substr(n);
    };
    swapPrefix("messier", "m");
    swapPrefix("caldwell", "c");
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i)
    {
        const bool zeroLead = s[i] == '0' && i > 0 && std::isalpha((unsigned char)s[i - 1]) && i + 1 < s.size() &&
                              std::isdigit((unsigned char)s[i + 1]);
        if (zeroLead)
        {
            size_t j = i;
            while (j + 1 < s.size() && s[j] == '0' && std::isdigit((unsigned char)s[j + 1])) ++j;
            i = j - 1; // (the loop's ++i lands on the first significant digit)
            continue;
        }
        out.push_back(s[i]);
    }
    return out;
}

bool hasDigit(const std::string &s)
{
    for (unsigned char c : s)
        if (std::isdigit(c)) return true;
    return false;
}
} // namespace

struct SatelliteSim::PhotoTargets
{
    // What a target is (the kind's label: kindText).
    enum Kind : uint8_t
    {
        Galaxy,
        Globular,
        OpenCluster,
        Planetary,
        Nebula,
        NebulaField,
        Star,
        Planet,
        Moon,
        Sun,
        Comet,
    };
    struct Entry
    {
        std::string name;              // shown
        std::vector<std::string> keys; // targetKey of the id and of every name
        Kind kind = Galaxy;
        double ra = 0.0, dec = 0.0;    // deg, J2000 (a body that moves: at the search's time)
        double mag = std::numeric_limits<double>::quiet_NaN();
        double majArcmin = 0.0, minArcmin = 0.0; // 0 = not known
        int body = -1;                 // Planet: the PlanetId; Comet: the index into cometNow_
    };
    // A hit: the entry as found at the search's time, with where it is at the observer.
    struct Hit
    {
        Entry e;
        int rank = 0; // 0 exact, 1 a name's beginning, 2 within a name
        double az = 0.0, alt = 0.0;
        glm::dvec3 dir{0.0, 0.0, 1.0}; // ECI, unit, from the observer
        std::string line1, line2, where; // the popup's text (Clay reads it after buildUI: kept here)
    };

    bool built = false;
    double buildMs = 0.0;
    size_t bytes = 0;
    int dsoCount = 0, fieldCount = 0, starCount = 0;
    std::string note; // a file the index could not read
    std::vector<Entry> fixed;

    // The popup.
    bool open = false;
    std::string query; // what the hits are for (the field's live text)
    std::vector<Hit> hits;
    float notFoundT = 0.0f;
    std::string message; // one line under the row: the last go-to's refusal (below the horizon, a run going)
    double messageWall = -1e300;
    bool hovBtn = false, hovGo = false;
    // The go-to's pointing, so the row can tell when the camera has been pointed elsewhere since.
    bool marked = false, markRaDec = false;
    double markA = 0.0, markB = 0.0;
    std::string markName;

    void build(SatelliteSim &sim);
    // The hits for `text` at the sim's time, best first (at most kMaxHits). Builds the index on its first call.
    static std::vector<Hit> find(SatelliteSim &sim, const std::string &text);
    static bool gotoHit(SatelliteSim &sim, const Hit &h, bool force, std::string &msg);
    static nlohmann::json json(const Hit &h);
    static const char *kindText(Kind k);
    static const char *kindKey(Kind k);
};

void SatelliteSim::PhotoTargets::build(SatelliteSim &sim)
{
    if (built) return;
    built = true;
    const double t0 = nowMsT();
    const std::filesystem::path exe(sim.exeDir_);
    std::vector<std::string> catalogueNameKeys; // (a nebula field whose name an object already has is that object)
    // The deep-sky objects.
    {
        std::ifstream f(exe / "dso_catalog.json", std::ios::binary);
        nlohmann::json j = f ? nlohmann::json::parse(f, nullptr, false) : nlohmann::json();
        if (!j.is_object() || !j.contains("objects") || !j["objects"].is_array())
            note = "dso_catalog.json: not read (no deep-sky objects)";
        else
            for (const nlohmann::json &o : j["objects"])
            {
                if (!o.is_object() || !o.contains("id") || !o["id"].is_string() || !o.contains("ra") || !o.contains("dec")) continue;
                Entry e;
                const std::string kind = o.value("kind", std::string());
                e.kind = kind == "gal" ? Galaxy : kind == "gc" ? Globular : kind == "oc" ? OpenCluster : kind == "pn" ? Planetary : Nebula;
                e.ra = o["ra"].get<double>();
                e.dec = o["dec"].get<double>();
                const std::string id = o["id"].get<std::string>();
                e.keys.push_back(targetKey(id));
                std::string desig, proper;
                if (o.contains("names") && o["names"].is_array())
                    for (const nlohmann::json &n : o["names"])
                        if (n.is_string())
                        {
                            const std::string s = n.get<std::string>();
                            e.keys.push_back(targetKey(s));
                            if (hasDigit(s) ? desig.empty() : proper.empty()) (hasDigit(s) ? desig : proper) = s;
                            if (!hasDigit(s)) catalogueNameKeys.push_back(e.keys.back());
                        }
                if (desig.empty()) desig = id;
                e.name = proper.empty() ? desig : proper + " (" + desig + ")";
                if (o.contains("v") && o["v"].is_number()) e.mag = o["v"].get<double>();
                const nlohmann::json empty = nlohmann::json::object();
                const nlohmann::json &k = o.contains(kind) && o[kind].is_object() ? o[kind] : empty;
                if (std::isnan(e.mag) && k.contains("v_visual") && k["v_visual"].is_number()) e.mag = k["v_visual"].get<double>();
                if (e.kind == OpenCluster) e.majArcmin = e.minArcmin = k.value("diam", 0.0);
                else if (e.kind != Globular)
                {
                    e.majArcmin = k.value("maj", 0.0);
                    e.minArcmin = k.value("min", e.majArcmin);
                }
                fixed.push_back(std::move(e));
                ++dsoCount;
            }
    }
    // The nebula fields (an emission layer named for a region: "Orion: M42, M43, ...", "Veil Nebula (Cygnus Loop)").
    {
        std::ifstream f(exe / "assets" / "dso" / "nebulae" / "manifest.json", std::ios::binary);
        nlohmann::json j = f ? nlohmann::json::parse(f, nullptr, false) : nlohmann::json();
        if (j.is_object() && j.contains("layers") && j["layers"].is_array())
            for (const nlohmann::json &L : j["layers"])
            {
                if (!L.is_object() || !L.contains("name") || !L["name"].is_string() || !L.contains("ra") || !L.contains("dec")) continue;
                Entry e;
                e.kind = NebulaField;
                e.name = L["name"].get<std::string>();
                const std::string nk = targetKey(e.name);
                if (std::find(catalogueNameKeys.begin(), catalogueNameKeys.end(), nk) != catalogueNameKeys.end()) continue;
                e.keys.push_back(nk);
                // (not the layer's id: "orion", "m16", "m8" would rank as an exact name above the objects themselves)
                e.ra = L["ra"].get<double>();
                e.dec = L["dec"].get<double>();
                const double side = L.value("width", 0.0) * L.value("scale_arcsec", 0.0) / 60.0;
                e.majArcmin = e.minArcmin = side;
                fixed.push_back(std::move(e));
                ++fieldCount;
            }
    }
    // The named stars (the star catalogue's IAU proper names).
    for (size_t i = 0; i < sim.starInfo_.size() && i < sim.starRaDec_.size(); ++i)
    {
        const StarInfo &s = sim.starInfo_[i];
        if (!s.name) continue;
        Entry e;
        e.kind = Star;
        e.name = sim.starStr(s.name);
        e.keys.push_back(targetKey(e.name));
        e.ra = sim.starRaDec_[i].x;
        e.dec = sim.starRaDec_[i].y;
        e.mag = s.vmag;
        fixed.push_back(std::move(e));
        ++starCount;
    }
    bytes = fixed.capacity() * sizeof(Entry);
    for (const Entry &e : fixed)
    {
        bytes += e.name.capacity() + e.keys.capacity() * sizeof(std::string);
        for (const std::string &k : e.keys) bytes += k.capacity() > 15 ? k.capacity() + 1 : 0;
    }
    buildMs = nowMsT() - t0;
    Log::line("photo: target index built in " + std::to_string(buildMs).substr(0, 5) + " ms: " + std::to_string(dsoCount) + " deep-sky objects, " +
              std::to_string(fieldCount) + " nebula fields, " + std::to_string(starCount) + " named stars, " +
              std::to_string(bytes / 1024) + " KB" + (note.empty() ? "" : " (" + note + ")"));
}

const char *SatelliteSim::PhotoTargets::kindText(Kind k)
{
    using K = PhotoTargets;
    switch (k)
    {
    case K::Galaxy: return tx(Txt::ValPhotoTgtGalaxy);
    case K::Globular: return tx(Txt::ValPhotoTgtGlobular);
    case K::OpenCluster: return tx(Txt::ValPhotoTgtOpenCluster);
    case K::Planetary: return tx(Txt::ValPhotoTgtPlanetary);
    case K::Nebula: return tx(Txt::ValPhotoTgtNebula);
    case K::NebulaField: return tx(Txt::ValPhotoTgtNebulaField);
    case K::Star: return tx(Txt::ValPhotoTgtStar);
    case K::Planet: return tx(Txt::ValPhotoTgtPlanet);
    case K::Moon: return tx(Txt::ValPhotoTgtMoon);
    case K::Sun: return tx(Txt::ValPhotoTgtSun);
    case K::Comet: return tx(Txt::ValPhotoTgtComet);
    }
    return "";
}
const char *SatelliteSim::PhotoTargets::kindKey(Kind k)
{
    static const char *const keys[] = {"galaxy", "globular", "open_cluster", "planetary_nebula", "nebula", "nebula_field",
                                       "star", "planet", "moon", "sun", "comet"};
    return keys[(int)k];
}

// ── The search ────────────────────────────────────────────────────────────────────────────────────────────────────
std::vector<SatelliteSim::PhotoTargets::Hit> SatelliteSim::PhotoTargets::find(SatelliteSim &sim, const std::string &text)
{
    if (!sim.photoTargets_) sim.photoTargets_ = std::make_shared<PhotoTargets>();
    PhotoTargets &T = *sim.photoTargets_;
    T.build(sim);
    std::vector<Hit> out;
    const std::string q = targetKey(text);
    if (q.empty()) return out;

    // Where the observer is (PhotoState::pointingNow's frame: the eye's place, or the satellite it follows).
    const double t = (double)sim.simDayJ2000 * 86400.0 + sim.simSecInDay;
    const ObsFrame f = obsFrameAt(glm::normalize(glm::dvec3(sim.obsDir)), sim.followActive ? sim.followRadiusM : (double)sim.obsEyeRadiusM(), t);
    auto dirToRaDec = [](const glm::dvec3 &d, double &ra, double &dec) {
        ra = std::fmod(std::atan2(d.y, d.x) / kRadP + 360.0, 360.0);
        dec = std::asin(std::clamp(d.z, -1.0, 1.0)) / kRadP;
    };

    // The bodies that move, at time t.
    std::vector<Entry> moving;
    for (int p = 0; p < kPlanetCount; ++p)
    {
        Entry e;
        e.kind = PhotoTargets::Planet;
        e.name = kPlanetNames[p];
        e.keys.push_back(targetKey(e.name));
        e.body = p;
        const PlanetState &ps = sim.planetStates[p];
        const double len = glm::length(ps.geoEci);
        dirToRaDec(len > 0.0 ? ps.geoEci / len : glm::dvec3(ps.eciDir), e.ra, e.dec);
        e.mag = planetApparentMagnitude((PlanetId)p, ps.sunDistAU, ps.distanceAU, ps.phaseAngleDeg, sim.planetView[p].sinRingB);
        moving.push_back(std::move(e));
    }
    {
        Entry e;
        e.kind = PhotoTargets::Moon;
        e.name = tx(Txt::ValPhotoTgtMoonName);
        e.keys = {targetKey(e.name), "luna"};
        dirToRaDec(glm::normalize(moonGeoEciAt(t) - f.obsEci), e.ra, e.dec); // (topocentric: up to ~1 deg from the geocentric)
        // The selection panel's own function (not from sim.moonDirENU.w: that is the Moon's light relative to full).
        e.mag = moonApparentMagnitude(glm::vec3(sim.moonDirENU), glm::vec3(sim.sunDirENU), sim.moonDistM);
        e.majArcmin = e.minArcmin = 31.0;
        moving.push_back(std::move(e));
    }
    {
        Entry e;
        e.kind = PhotoTargets::Sun;
        e.name = tx(Txt::ValPhotoTgtSunName);
        e.keys = {targetKey(e.name), "sol"};
        dirToRaDec(glm::normalize(sunDirEciAt(t)), e.ra, e.dec);
        e.mag = -26.74;
        e.majArcmin = e.minArcmin = 32.0;
        moving.push_back(std::move(e));
    }
    for (size_t i = 0; i < sim.cometNow_.size(); ++i)
    {
        const CometNow &cn = sim.cometNow_[i];
        if (cn.idx < 0 || cn.idx >= (int)sim.comets_.size()) continue;
        Entry e;
        e.kind = PhotoTargets::Comet;
        e.name = sim.comets_[(size_t)cn.idx].name;
        e.keys.push_back(targetKey(e.name));
        e.body = (int)i;
        const glm::dvec3 h(cn.headEnu);
        dirToRaDec(glm::normalize(glm::dvec3(sim.eci2enuX) * h.x + glm::dvec3(sim.eci2enuY) * h.y + glm::dvec3(sim.eci2enuZ) * h.z), e.ra, e.dec);
        e.mag = cn.g.mag;
        moving.push_back(std::move(e));
    }

    auto rankOf = [&](const Entry &e) {
        int best = 3;
        for (const std::string &k : e.keys)
        {
            if (k == q) return 0;
            if (k.compare(0, q.size(), q) == 0) best = std::min(best, 1);
            else if (k.find(q) != std::string::npos) best = std::min(best, 2);
        }
        return best;
    };
    struct Cand
    {
        const Entry *e;
        int rank;
    };
    std::vector<Cand> cands;
    for (const Entry &e : moving)
        if (const int r = rankOf(e); r < 3) cands.push_back({&e, r});
    for (const Entry &e : T.fixed)
        if (const int r = rankOf(e); r < 3) cands.push_back({&e, r});
    auto magKey = [](const Entry *e) { return std::isnan(e->mag) ? 99.0 : e->mag; };
    std::stable_sort(cands.begin(), cands.end(), [&](const Cand &a, const Cand &b) {
        if (a.rank != b.rank) return a.rank < b.rank;
        return magKey(a.e) < magKey(b.e);
    });
    for (size_t i = 0; i < cands.size() && out.size() < kMaxHits; ++i)
    {
        Hit h;
        h.e = *cands[i].e;
        h.rank = cands[i].rank;
        h.dir = h.e.kind == PhotoTargets::Moon ? glm::normalize(moonGeoEciAt(t) - f.obsEci) : raDecDir(h.e.ra, h.e.dec);
        h.az = std::fmod(std::atan2(glm::dot(h.dir, f.ex), glm::dot(h.dir, f.ey)) / kRadP + 360.0, 360.0);
        h.alt = std::asin(std::clamp(glm::dot(h.dir, f.ez), -1.0, 1.0)) / kRadP;
        out.push_back(std::move(h));
    }
    return out;
}

nlohmann::json SatelliteSim::PhotoTargets::json(const Hit &h)
{
    nlohmann::json j = {{"name", h.e.name}, {"kind", kindKey(h.e.kind)}, {"rank", h.rank}, {"ra", h.e.ra}, {"dec", h.e.dec},
                        {"az", h.az}, {"alt", h.alt}, {"above_horizon", h.alt > 0.0}};
    j["mag"] = std::isnan(h.e.mag) ? nlohmann::json() : nlohmann::json(h.e.mag);
    if (h.e.majArcmin > 0.0) j["size_arcmin"] = {h.e.majArcmin, h.e.minArcmin};
    return j;
}

// ── The go-to ─────────────────────────────────────────────────────────────────────────────────────────────────────
// Points the camera at a hit in its tracking's own frame, locks the frame and turns the eye to it. False (and `msg`
// says why) for a target below the horizon (unless `force`) or while a run holds the pointing.
bool SatelliteSim::PhotoTargets::gotoHit(SatelliteSim &sim, const Hit &h, bool force, std::string &msg)
{
    PhotoState &P = PhotoState::ensure(sim);
    if (P.exposing || satphoto::camera().status().sequenceActive)
    {
        msg = tx(Txt::NotePhotoTgtBusy);
        return false;
    }
    if (h.alt <= 0.0 && !force)
    {
        char b[200];
        std::snprintf(b, sizeof(b), tx(Txt::FmtPhotoTgtBelow), h.e.name.c_str(), h.alt);
        msg = b;
        return false;
    }
    // Resolved now (a planet at the go-to's moment, not the search's).
    const double t = (double)sim.simDayJ2000 * 86400.0 + sim.simSecInDay;
    const ObsFrame f = obsFrameAt(glm::normalize(glm::dvec3(sim.obsDir)), sim.followActive ? sim.followRadiusM : (double)sim.obsEyeRadiusM(), t);
    glm::dvec3 d = h.dir;
    if (h.e.kind == PhotoTargets::Planet && h.e.body >= 0)
    {
        const PlanetState &ps = sim.planetStates[h.e.body];
        const double len = glm::length(ps.geoEci);
        d = len > 0.0 ? ps.geoEci / len : glm::dvec3(ps.eciDir);
    }
    else if (h.e.kind == PhotoTargets::Moon)
        d = glm::normalize(moonGeoEciAt(t) - f.obsEci);
    else if (h.e.kind == PhotoTargets::Sun)
        d = glm::normalize(sunDirEciAt(t));
    if (P.tracking == 3 || (P.tracking == 4 && h.e.kind != PhotoTargets::Sun)) P.setTracking(P.cur().mount == photo::Mount::Fixed ? 0 : (P.cur().mount == photo::Mount::AltAz ? 1 : 2));
    if (P.tracking == 0)
        P.pointAtAzAlt(std::fmod(std::atan2(glm::dot(d, f.ex), glm::dot(d, f.ey)) / kRadP + 360.0, 360.0),
                       std::asin(std::clamp(glm::dot(d, f.ez), -1.0, 1.0)) / kRadP);
    else
        P.pointAtRaDec(std::fmod(std::atan2(d.y, d.x) / kRadP + 360.0, 360.0), std::asin(std::clamp(d.z, -1.0, 1.0)) / kRadP);
    // The frame lock (the window's, when it has been opened: a patch's frame_locked re-marks the pointing it holds).
    if (sim.photoWin_) sim.photoPrefsLoad(nlohmann::json{{"frame_locked", true}}, true);
    // The eye turns to it, so the field's frame is in front of the player (the Sky events Watch's aim).
    const glm::dvec3 enu(glm::dot(d, glm::dvec3(sim.eci2enuX)), glm::dot(d, glm::dvec3(sim.eci2enuY)), glm::dot(d, glm::dvec3(sim.eci2enuZ)));
    sim.aimCameraAzEl((float)(std::atan2(enu.x, enu.y) / kRadP), (float)(std::asin(std::clamp(enu.z, -1.0, 1.0)) / kRadP));
    sim.photoTargetName_ = h.e.name;
    if (!sim.photoTargets_) sim.photoTargets_ = std::make_shared<PhotoTargets>();
    PhotoTargets &T = *sim.photoTargets_;
    T.marked = true;
    T.markName = h.e.name;
    T.markRaDec = P.pointRaDec;
    T.markA = P.pointRaDec ? P.ra : P.az;
    T.markB = P.pointRaDec ? P.dec : P.alt;
    msg.clear();
    Log::line("photo: target " + h.e.name + (P.pointRaDec ? " (RA / Dec)" : " (az / alt)"));
    return true;
}

// ── The widget: "Target: <name>" and the magnifier; its popup ─────────────────────────────────────────────────────
void SatelliteSim::buildPhotoTargetLookup(const UIInput &inp, UIRenderer &ui)
{
    if (!photo_) return;
    if (!photoTargets_) photoTargets_ = std::make_shared<PhotoTargets>(); // (the state only: the index waits for a search)
    PhotoTargets &T = *photoTargets_;
    PhotoState &P = *photo_;
    // The camera pointed elsewhere since the go-to (the frame unlocked, a typed coordinate, another target): no target.
    if (!photoTargetName_.empty())
    {
        if (!T.marked || T.markName != photoTargetName_)
        {
            // (from the settings or a report: the pointing it was saved with is the target's)
            T.marked = true;
            T.markName = photoTargetName_;
            T.markRaDec = P.pointRaDec;
            T.markA = P.pointRaDec ? P.ra : P.az;
            T.markB = P.pointRaDec ? P.dec : P.alt;
        }
        else if (P.pointRaDec != T.markRaDec || (P.pointRaDec ? P.ra : P.az) != T.markA || (P.pointRaDec ? P.dec : P.alt) != T.markB)
        {
            photoTargetName_.clear();
            T.marked = false;
        }
    }
    const Clay_ElementId btnId = CLAY_IDI("PhotoTargetBtn", 0);
    const Clay_ElementId fieldId = CLAY_ID("PhotoTargetField");
    const Clay_ElementId panelId = CLAY_ID("PhotoTargetPanel");
    auto focusField = [&](const std::string &text) {
        textEditFocus(fieldId.id, text);
        textEdit_.blurCancels = true;
        textEdit_.drawn = textEdit_.hovered = true; // the click that focused it is not a click elsewhere
    };
    auto close = [&]() {
        if (textEdit_.id == fieldId.id) textEditCancel();
        T.open = false;
        T.hits.clear();
        T.query.clear();
    };
    auto setMessage = [&](const std::string &m) {
        T.message = m;
        T.messageWall = glfwGetTime();
    };
    // A go-to from the popup: closes it, or keeps it open with the reason it did not point.
    auto go = [&](const PhotoTargets::Hit &h) {
        std::string msg;
        if (PhotoTargets::gotoHit(*this, h, false, msg))
        {
            close();
            setMessage(std::string());
        }
        else
            setMessage(msg);
    };

    // ── The row ──
    CLAY(CLAY_ID("PhotoTargetRow"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT((float)fs(20) + 6.0f)},
                                                .padding = {2, 2, 2, 2},
                                                .childGap = 6,
                                                .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                                .layoutDirection = CLAY_LEFT_TO_RIGHT}})
    {
        CLAY(CLAY_ID("PhotoTargetLbl"), {.layout = {.sizing = {CLAY_SIZING_FIT(0), CLAY_SIZING_FIT(0)}}})
        {
            const char *l = tx(Txt::LblPhotoTarget);
            CLAY_TEXT((Clay_String{false, (int32_t)std::strlen(l), l}),
                      CLAY_TEXT_CONFIG({.textColor = Pal::volLabel, .fontSize = fs(12), .wrapMode = CLAY_TEXT_WRAP_NONE}));
        }
        CLAY(CLAY_ID("PhotoTargetName"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)}}})
        {
            const bool none = photoTargetName_.empty();
            const char *s = none ? tx(Txt::ValPhotoTgtNone) : photoTargetName_.c_str();
            CLAY_TEXT((Clay_String{false, (int32_t)std::strlen(s), s}),
                      CLAY_TEXT_CONFIG({.textColor = none ? Pal::textHint : Pal::volValue, .fontSize = fs(12), .wrapMode = CLAY_TEXT_WRAP_WORDS}));
        }
        const float sz = (float)fs(20);
        const bool hovPrev = Clay_PointerOver(btnId);
        CLAY(btnId, {.layout = {.sizing = {CLAY_SIZING_FIXED(sz), CLAY_SIZING_FIXED(sz)},
                                .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER}},
                     .backgroundColor = T.open ? Pal::btnAccent : (hovPrev ? Pal::btnHover : Pal::panelBgFade),
                     .cornerRadius = CLAY_CORNER_RADIUS(4)})
        {
            const bool n = Clay_Hovered();
            sndRollover(n, T.hovBtn);
            sndClick(n, inp.lmbPressed);
            T.hovBtn = n;
            if (!T.open) ui.tooltip(inp, n, tx(Txt::TipPhotoTgtBtn), fs(11));
            if (n && inp.lmbPressed)
            {
                if (T.open)
                    close();
                else
                {
                    T.open = true;
                    T.notFoundT = 0.0f;
                    T.message.clear();
                    focusField(std::string());
                }
            }
            const float isz = std::max(10.0f, sz - 6.0f);
            CLAY(CLAY_ID("PhotoTargetIcon"), {.layout = {.sizing = {CLAY_SIZING_FIXED(isz), CLAY_SIZING_FIXED(isz)}},
                                              .image = {.imageData = (void *)(intptr_t)(kIconSearchT + 1)}}) {}
        }
    }
    // The last go-to's refusal, for a while.
    if (!T.open && !T.message.empty() && glfwGetTime() - T.messageWall < 6.0)
        CLAY(CLAY_ID("PhotoTargetMsg"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)}, .padding = {2, 2, 0, 2}}})
        {
            CLAY_TEXT(tcs(T.message), CLAY_TEXT_CONFIG({.textColor = Pal::textWarn, .fontSize = fs(11), .wrapMode = CLAY_TEXT_WRAP_WORDS}));
        }

    // ── The popup ──
    // A commit (Enter, or the arrow) lands in doneId; anything else that ends the edit (a click outside, Tab) closes it.
    if (T.open && textEdit_.doneId == fieldId.id)
    {
        std::string typed = textEdit_.doneBuf;
        textEdit_.doneId = 0;
        const std::vector<PhotoTargets::Hit> hits = PhotoTargets::find(*this, typed);
        if (typed.find_first_not_of(" \t") == std::string::npos)
            focusField(std::string());
        else if (hits.empty())
        {
            T.notFoundT = 3.0f;
            focusField(typed); // stays open with the name selected: the next key retypes it
        }
        else
        {
            go(hits.front());
            if (T.open) focusField(typed); // (not pointed: the reason shows, the text stays)
        }
    }
    else if (T.open && textEdit_.id != fieldId.id)
        close();
    if (!T.open) return;
    textEdit_.blurCancels = true;
    T.notFoundT = std::max(0.0f, T.notFoundT - inp.dt);
    // The live hits follow the text being typed.
    if (textEdit_.id == fieldId.id && textEdit_.buf != T.query)
    {
        T.query = textEdit_.buf;
        T.hits = PhotoTargets::find(*this, T.query);
        T.notFoundT = 0.0f;
    }
    for (PhotoTargets::Hit &h : T.hits)
    {
        h.line1 = h.e.name;
        h.line2 = PhotoTargets::kindText(h.e.kind);
        char b[96];
        if (!std::isnan(h.e.mag))
        {
            std::snprintf(b, sizeof(b), tx(Txt::FmtPhotoTgtMag), h.e.mag);
            h.line2 += "  ";
            h.line2 += b;
        }
        if (h.e.majArcmin > 0.0)
        {
            if (h.e.minArcmin > 0.0 && std::abs(h.e.minArcmin - h.e.majArcmin) > 0.05 * h.e.majArcmin)
                std::snprintf(b, sizeof(b), tx(Txt::FmtPhotoTgtSize2), h.e.majArcmin, h.e.minArcmin);
            else
                std::snprintf(b, sizeof(b), tx(Txt::FmtPhotoTgtSize1), h.e.majArcmin);
            h.line2 += "  ";
            h.line2 += b;
        }
        if (h.alt > 0.0)
        {
            std::snprintf(b, sizeof(b), tx(Txt::FmtPhotoTgtAlt), h.alt);
            h.where = b;
        }
        else
            h.where = tx(Txt::ValPhotoTgtBelow);
    }

    // Under the magnifier, its right edge on the magnifier's, kept on screen (last frame's layout, like the HUD popups).
    const Clay_ElementData bd = Clay_GetElementData(btnId);
    const Clay_ElementData pd = Clay_GetElementData(panelId);
    const float pw = pd.found ? pd.boundingBox.width : (float)fs(12) * 22.0f;
    const float ph = pd.found ? pd.boundingBox.height : (float)fs(12) + 24.0f;
    const float bx = bd.found ? bd.boundingBox.x + bd.boundingBox.width : inp.screenW * 0.5f;
    const float byTop = bd.found ? bd.boundingBox.y : inp.screenH * 0.3f;
    const float byBot = bd.found ? bd.boundingBox.y + bd.boundingBox.height : inp.screenH * 0.3f;
    float py = byBot + 6.0f;
    if (py + ph > inp.screenH - 8.0f) py = std::max(8.0f, byTop - ph - 6.0f); // (no room below: above it)
    Clay_FloatingElementConfig fl = {};
    fl.offset = {std::clamp(bx - pw, 8.0f, std::max(8.0f, inp.screenW - pw - 8.0f)), py};
    fl.zIndex = 20; // (over the windows, 10, and the frame's panel)
    fl.attachPoints = {.element = CLAY_ATTACH_POINT_LEFT_TOP, .parent = CLAY_ATTACH_POINT_LEFT_TOP};
    fl.pointerCaptureMode = CLAY_POINTER_CAPTURE_MODE_CAPTURE;
    fl.attachTo = CLAY_ATTACH_TO_ROOT;
    const float rowW = (float)fs(12) * 20.0f;
    // Opaque, with the windows' border: it opens over the window's own rows (the HUD panel's translucent black let them
    // show through).
    Clay_ElementDeclaration panel = uiHudPanel(fl, 4);
    panel.backgroundColor = Pal::panelSolid;
    panel.backgroundColor.a = 255.0f; // (panelSolid's 245 still let the rows under it read through)
    panel.border = {.color = Style::borderColor, .width = CLAY_BORDER_ALL(Style::borderWidthPx)};
    CLAY(panelId, panel)
    {
        CLAY(CLAY_ID("PhotoTargetEntry"), {.layout = {.sizing = {CLAY_SIZING_FIT(0), CLAY_SIZING_FIT(0)},
                                                      .childGap = 6,
                                                      .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                                      .layoutDirection = CLAY_LEFT_TO_RIGHT}})
        {
            std::string none; // the box shows the live edit; a commit is read above, not here
            textField(inp, ui, fieldId, none, rowW - (float)fs(12) - 14.0f, 12, nullptr, 64);
            const Clay_ElementId goId = CLAY_IDI("PhotoTargetGo", 0);
            const float gsz = (float)fs(12) + 8.0f;
            const bool goHovPrev = Clay_PointerOver(goId);
            CLAY(goId, {.layout = {.sizing = {CLAY_SIZING_FIXED(gsz), CLAY_SIZING_FIXED(gsz)},
                                   .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER}},
                        .backgroundColor = goHovPrev ? Pal::btnAccentHv : Pal::btnAccent,
                        .cornerRadius = CLAY_CORNER_RADIUS(3)})
            {
                const bool n = Clay_Hovered();
                sndClick(n, inp.lmbPressed);
                ui.tooltip(inp, n, tx(Txt::TipPhotoTgtGo), fs(11));
                if (n && inp.lmbPressed && textEdit_.id == fieldId.id) textEditCommit(); // read above next frame, like Enter
                CLAY(CLAY_ID("PhotoTargetGoIcon"), {.layout = {.sizing = {CLAY_SIZING_FIXED(gsz - 6.0f), CLAY_SIZING_FIXED(gsz - 6.0f)}},
                                                    .image = {.imageData = (void *)(intptr_t)(kIconAngleRightT + 1)}}) {}
            }
        }
        if (T.notFoundT > 0.0f || (!T.query.empty() && T.hits.empty() && targetKey(T.query).size() >= 2))
        {
            const char *nf = tx(Txt::LblPhotoTgtNotFound);
            CLAY_TEXT((Clay_String{false, (int32_t)std::strlen(nf), nf}),
                      CLAY_TEXT_CONFIG({.textColor = Pal::textWarn, .fontSize = fs(11), .wrapMode = CLAY_TEXT_WRAP_NONE}));
        }
        if (!T.message.empty())
            CLAY(CLAY_ID("PhotoTargetPanelMsg"), {.layout = {.sizing = {CLAY_SIZING_FIXED(rowW), CLAY_SIZING_FIT(0)}}})
            {
                CLAY_TEXT(tcs(T.message), CLAY_TEXT_CONFIG({.textColor = Pal::textWarn, .fontSize = fs(11), .wrapMode = CLAY_TEXT_WRAP_WORDS}));
            }
        int picked = -1;
        for (size_t i = 0; i < T.hits.size(); ++i)
        {
            const PhotoTargets::Hit &h = T.hits[i];
            const Clay_ElementId hid = CLAY_IDI("PhotoTargetHit", (uint32_t)i);
            const bool hov = Clay_PointerOver(hid);
            CLAY(hid, {.layout = {.sizing = {CLAY_SIZING_FIXED(rowW), CLAY_SIZING_FIT(0)},
                                  .padding = {6, 6, 3, 3},
                                  .childGap = 1,
                                  .layoutDirection = CLAY_TOP_TO_BOTTOM},
                       .backgroundColor = hov ? Pal::btnHover : Clay_Color{0, 0, 0, 0},
                       .cornerRadius = CLAY_CORNER_RADIUS(3)})
            {
                const bool n = Clay_Hovered();
                sndClick(n, inp.lmbPressed);
                if (n && inp.lmbPressed) picked = (int)i;
                CLAY(CLAY_IDI("PhotoTargetHitTop", (uint32_t)i), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                                                             .childGap = 6,
                                                                             .layoutDirection = CLAY_LEFT_TO_RIGHT}})
                {
                    CLAY(CLAY_IDI("PhotoTargetHitName", (uint32_t)i), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)}}})
                    {
                        // (wrapped: a nebula field's name runs to 70 characters)
                        CLAY_TEXT(tcs(h.line1), CLAY_TEXT_CONFIG({.textColor = Pal::textPrimary, .fontSize = fs(12), .wrapMode = CLAY_TEXT_WRAP_WORDS}));
                    }
                    CLAY_TEXT(tcs(h.where), CLAY_TEXT_CONFIG({.textColor = h.alt > 0.0 ? Pal::volValue : Pal::textWarn, .fontSize = fs(11),
                                                              .wrapMode = CLAY_TEXT_WRAP_NONE}));
                }
                CLAY_TEXT(tcs(h.line2), CLAY_TEXT_CONFIG({.textColor = Pal::textDim, .fontSize = fs(11), .wrapMode = CLAY_TEXT_WRAP_NONE}));
            }
        }
        // A click on the panel's own padding or a hit is not "elsewhere": only outside it drops the edit.
        if (textEdit_.id == fieldId.id && Clay_Hovered()) textEdit_.hovered = true;
        if (picked >= 0)
        {
            const PhotoTargets::Hit h = T.hits[(size_t)picked];
            go(h);
            if (T.open && textEdit_.id != fieldId.id) focusField(T.query);
        }
    }
    if (pd.found) ui.addMouseCaptureRect(pd.boundingBox.x, pd.boundingBox.y, pd.boundingBox.width, pd.boundingBox.height);
}

// ── "Point at selected" (2026-12-15, issue_20261215_203855): the sky's selection as a target ──────────────────────────
// The Moon, a planet (or a Galilean moon), a comet or a star picked in the sky goes to the go-to above as a hit of its
// kind, so the pointing, the frame lock, the eye's turn and the Target row are the lookup's own. (A satellite has the
// window's "Follow selected satellite": satellite-rate tracking.)
bool SatelliteSim::photoSelectionIsBody() const
{
    return selectedSatIndex < 0 &&
           (selectedMoon || selectedPlanetIndex >= 0 || selectedCometIndex >= 0 || selectedStarIndex >= 0);
}

bool SatelliteSim::photoGotoSelected(std::string &msg)
{
    msg.clear();
    if (!photoSelectionIsBody()) return false;
    const double t = (double)simDayJ2000 * 86400.0 + simSecInDay;
    const ObsFrame f = obsFrameAt(glm::normalize(glm::dvec3(obsDir)), followActive ? followRadiusM : (double)obsEyeRadiusM(), t);
    auto enuToEci = [&](const glm::vec3 &v) {
        return glm::normalize(glm::dvec3(eci2enuX) * (double)v.x + glm::dvec3(eci2enuY) * (double)v.y + glm::dvec3(eci2enuZ) * (double)v.z);
    };
    PhotoTargets::Hit h;
    glm::dvec3 d(0.0, 0.0, 1.0);
    if (selectedMoon)
    {
        h.e.kind = PhotoTargets::Moon;
        h.e.name = tx(Txt::ValPhotoTgtMoonName);
        d = glm::normalize(moonGeoEciAt(t) - f.obsEci);
    }
    else if (selectedPlanetIndex >= 0 && selectedPlanetIndex < kPlanetCount)
    {
        h.e.kind = PhotoTargets::Planet;
        h.e.body = selectedPlanetIndex;
        h.e.name = kPlanetNames[selectedPlanetIndex];
        const PlanetState &ps = planetStates[selectedPlanetIndex];
        const double len = glm::length(ps.geoEci);
        d = len > 0.0 ? ps.geoEci / len : glm::dvec3(ps.eciDir);
    }
    else if (selectedPlanetIndex >= kPlanetCount && selectedPlanetIndex < kPlanetBodyCount)
    {
        if (!planetMapped) return false;
        h.e.kind = PhotoTargets::Star; // (a fixed direction for the go-to: the moon's drawn place now, beside Jupiter)
        h.e.name = planetBodyName(selectedPlanetIndex);
        d = enuToEci(static_cast<const GpuSatVisible *>(planetMapped)[selectedPlanetIndex].skyDir);
    }
    else if (selectedCometIndex >= 0)
    {
        if (selectedCometIndex >= (int)comets_.size()) return false;
        const CometNow *cn = nullptr;
        for (const CometNow &c : cometNow_)
            if (c.idx == selectedCometIndex) cn = &c;
        if (!cn) return false;
        h.e.kind = PhotoTargets::Comet;
        h.e.name = comets_[(size_t)selectedCometIndex].name;
        d = enuToEci(cn->headEnu);
    }
    else if (selectedStarIndex >= 0 && selectedStarIndex < (int)starRecords.size())
    {
        h.e.kind = PhotoTargets::Star;
        h.e.name = starDisplayName(selectedStarIndex);
        d = glm::normalize(glm::dvec3(starRecords[(size_t)selectedStarIndex].eciDir));
    }
    else
        return false;
    h.dir = d;
    h.az = std::fmod(std::atan2(glm::dot(d, f.ex), glm::dot(d, f.ey)) / kRadP + 360.0, 360.0);
    h.alt = std::asin(std::clamp(glm::dot(d, f.ez), -1.0, 1.0)) / kRadP;
    const bool ok = PhotoTargets::gotoHit(*this, h, false, msg);
    // The refusal shows under the Target row, as a go-to's from the popup does.
    if (!photoTargets_) photoTargets_ = std::make_shared<PhotoTargets>();
    photoTargets_->message = ok ? std::string() : msg;
    photoTargets_->messageWall = glfwGetTime();
    return ok;
}

// ── Harness: sensor target [find|goto] <text> [force=1] ───────────────────────────────────────────────────────────
harness::Status SatelliteSim::harnessPhotoTarget(harness::Active &a)
{
    using harness::Status;
    const harness::Command &c = a.cmd;
    nlohmann::json &r = a.result;
    std::string verb = c.pos.size() >= 2 ? lowerP(c.pos[1]) : std::string("state");
    std::string text;
    for (size_t i = 2; i < c.pos.size(); ++i) text += (text.empty() ? "" : " ") + c.pos[i];
    if (verb == "state")
    {
        r["target"] = photoTargetName_;
        r["index_built"] = photoTargets_ && photoTargets_->built;
        if (photoTargets_ && photoTargets_->built)
        {
            const PhotoTargets &T = *photoTargets_;
            r["index"] = {{"build_ms", T.buildMs}, {"bytes", T.bytes}, {"deep_sky_objects", T.dsoCount}, {"nebula_fields", T.fieldCount},
                          {"named_stars", T.starCount}, {"note", T.note}};
        }
        r["popup_open"] = photoTargets_ && photoTargets_->open;
        return Status::Done;
    }
    if (verb != "find" && verb != "goto")
    {
        a.error = "sensor target: find <text> | goto <text> [force=1] | state";
        return Status::Error;
    }
    const bool wasBuilt = photoTargets_ && photoTargets_->built;
    const std::vector<PhotoTargets::Hit> hits = PhotoTargets::find(*this, text);
    const PhotoTargets &T = *photoTargets_;
    r["query"] = text;
    r["key"] = targetKey(text);
    nlohmann::json arr = nlohmann::json::array();
    for (const PhotoTargets::Hit &h : hits) arr.push_back(PhotoTargets::json(h));
    r["hits"] = arr;
    r["index"] = {{"built_now", !wasBuilt}, {"build_ms", T.buildMs}, {"bytes", T.bytes}, {"deep_sky_objects", T.dsoCount},
                  {"nebula_fields", T.fieldCount}, {"named_stars", T.starCount}};
    if (!T.note.empty()) r["index"]["note"] = T.note;
    if (verb == "find") return Status::Done;
    if (hits.empty())
    {
        a.error = "sensor target goto: nothing found for \"" + text + "\"";
        return Status::Error;
    }
    std::string msg;
    const bool ok = PhotoTargets::gotoHit(*this, hits.front(), c.flag("force", false), msg);
    r["went"] = ok;
    r["target"] = photoTargetName_;
    if (!ok) r["note"] = msg;
    const PhotoState &P = *photo_;
    const PhotoState::PointingNow now = P.pointingNow(*this);
    r["pointing"] = {{"frame", P.pointRaDec ? "radec" : "azalt"}, {"ra", now.ra}, {"dec", now.dec}, {"az", now.az}, {"alt", now.alt},
                     {"tracking", P.tracking}};
    r["frame_locked"] = photoWin_ ? nlohmann::json(photoPrefsJson().value("frame_locked", false)) : nlohmann::json();
    return Status::Done;
}
