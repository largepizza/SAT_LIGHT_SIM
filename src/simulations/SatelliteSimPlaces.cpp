// Places (2026-12-02): the bottom bar's "Look up" field and its nearest-place label.
//
// One index of named points on the Earth: cities (data/cities.tsv, baked from GeoNames cities15000 by
// tools/make_cities.py, CC BY 4.0), the reflector sites (reflector_targets.json, as loaded), the launch sites
// (launches.json "sites") and ground-based observatories (data/observatories.json, each with aliases: its telescopes,
// surveys, mountain; a look-up stands on the site at its real altitude, not 200 m over the rendered ground). The look-up matches a typed name forgivingly (case, accents and punctuation folded away;
// exact > prefix > a word's prefix; the biggest city wins a tie; "City, Country" / "City, Region" / "City, CC"
// narrow it) and moves the observer there, kLookupAglM above the ground. The label names the nearest entry by
// great-circle distance, a city's distance shortened by its rough radius so the city you stand in beats its suburb.
#include "SatelliteSim.h"
#include "../FrameProfile.h"
#include "../Log.h"
#include "../Paths.h"

#include <nlohmann/json.hpp>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace
{
    enum class PlaceKind : uint8_t { City, Reflector, Launch, Observatory };
    constexpr uint32_t kSitePop = 1000000; // a reflector / launch site's weight against a city's population in a tie
    // An observatory look-up stands this far above max(the rendered ground, the site's real height): eye height on a
    // dome's catwalk. The floor matters: the DEM (~18 km/px, smoothed) sits hundreds of metres under a summit, and the
    // site's altitude is what sets its sky (air mass, aerosol, how far the city glow is below).
    constexpr float kObservatoryAglM = 5.0f;

    struct Place
    {
        std::string label;   // ASCII, shown (the font is ASCII)
        std::string norm[2]; // folded search forms: the ASCII name and the native name (when they differ)
        double lat = 0.0, lon = 0.0;
        glm::dvec3 dir{0.0};
        uint32_t pop = 0;
        int country = -1, admin1 = -1; // indices into PlaceIndex::countries / admin1s (cities)
        PlaceKind kind = PlaceKind::City;
        float elevM = 0.0f;                         // observatories: the site's height above sea level
        std::vector<std::string> alias, aliasNorm;  // observatories: other names (shown, folded)
    };

    // Latin-1 Supplement (U+00C0-U+00FF) and Latin Extended-A (U+0100-U+017F) to their base letters.
    const char *const kFoldC0[64] = {"a", "a", "a", "a", "a", "a", "ae", "c", "e", "e", "e", "e", "i", "i", "i", "i",
                                     "d", "n", "o", "o", "o", "o", "o", " ", "o", "u", "u", "u", "u", "y", "th", "ss",
                                     "a", "a", "a", "a", "a", "a", "ae", "c", "e", "e", "e", "e", "i", "i", "i", "i",
                                     "d", "n", "o", "o", "o", "o", "o", " ", "o", "u", "u", "u", "u", "y", "th", "y"};
    const char kFoldExtA[] = "aaaaaaccccccccddddeeeeeeeeeegggggggghhhhiiiiiiiiiiiijjkkkllllllllllnnnnnnnnnoooooooo"
                             "rrrrrrssssssssttttttuuuuuuuuuuuuwwyyyzzzzzzs";
    static_assert(sizeof(kFoldExtA) - 1 == 128, "one letter per code point U+0100..U+017F");

    // Lower-case ASCII letters and digits, words separated by one space. Accents fold to their letter, apostrophes
    // vanish ("N'Djamena" = "ndjamena"), any other punctuation separates words ("Saint-Etienne" = "saint etienne").
    std::string placeFold(const std::string &s)
    {
        std::string o;
        o.reserve(s.size());
        auto put = [&](const char *t)
        {
            for (; *t; ++t)
            {
                if (*t == ' ')
                {
                    if (!o.empty() && o.back() != ' ')
                        o += ' ';
                }
                else
                    o += *t;
            }
        };
        for (size_t i = 0; i < s.size();)
        {
            const unsigned char c = (unsigned char)s[i];
            if (c < 0x80)
            {
                ++i;
                if (isalnum(c))
                    o += (char)tolower(c);
                else if (c != '\'' && c != '`')
                    put(" ");
                continue;
            }
            // A UTF-8 sequence: decode its code point (malformed bytes are skipped one at a time).
            int n = (c >= 0xF0) ? 4 : (c >= 0xE0) ? 3 : (c >= 0xC0) ? 2 : 1;
            if (n == 1 || i + n > s.size())
            {
                ++i;
                continue;
            }
            uint32_t cp = c & (0x7F >> n);
            for (int k = 1; k < n; ++k)
                cp = (cp << 6) | ((unsigned char)s[i + k] & 0x3F);
            i += n;
            if (cp >= 0xC0 && cp <= 0xFF)
                put(kFoldC0[cp - 0xC0]);
            else if (cp >= 0x100 && cp <= 0x17F)
            {
                if (cp == 0x152 || cp == 0x153)
                    put("oe");
                else
                {
                    const char t[2] = {kFoldExtA[cp - 0x100], 0};
                    put(t);
                }
            }
            else if (cp == 0x2019 || cp == 0x2018 || cp == 0x2BB || cp == 0x2BC)
                ; // typographic apostrophes, the okina: vanish like '
            else if (cp == 0x2010 || cp == 0x2013 || cp == 0x2014)
                put(" ");
            // anything else (other scripts, combining marks) is dropped
        }
        while (!o.empty() && o.back() == ' ')
            o.pop_back();
        // "Mt" is "Mount" ("Mt. Lemmon" = "Mount Lemmon"), on both sides of every match, so nothing that matched before
        // stops matching.
        for (size_t p = 0; (p = o.find("mt", p)) != std::string::npos;)
        {
            if ((p == 0 || o[p - 1] == ' ') && (p + 2 == o.size() || o[p + 2] == ' '))
                o.replace(p, 2, "mount");
            p += 2;
        }
        return o;
    }

    // 3 = the whole name, 2 = the name's start, 1 = a later word's start, 0 = no match.
    int placeTier(const std::string &q, const std::string &n)
    {
        if (q.empty() || n.size() < q.size())
            return 0;
        if (n == q)
            return 3;
        if (n.compare(0, q.size(), q) == 0)
            return 2;
        for (size_t p = n.find(q, 1); p != std::string::npos; p = n.find(q, p + 1))
            if (n[p - 1] == ' ')
                return 1;
        return 0;
    }

    glm::dvec3 placeDir(double latDeg, double lonDeg)
    {
        const double la = glm::radians(latDeg), lo = glm::radians(lonDeg);
        return {std::cos(la) * std::cos(lo), std::cos(la) * std::sin(lo), std::sin(la)};
    }

    // A label: up to its first ", " or " (" ("Kennedy LC-39A, Florida" -> "Kennedy LC-39A"), at most 30 chars.
    std::string placeShortName(const std::string &s)
    {
        size_t n = s.size();
        for (size_t i = 1; i + 1 < s.size(); ++i)
            if ((s[i] == ',' && s[i + 1] == ' ') || (s[i] == ' ' && s[i + 1] == '('))
            {
                n = i;
                break;
            }
        std::string o = s.substr(0, n);
        if (o.size() > 30)
            o = o.substr(0, 27) + "...";
        for (char &ch : o)
            if ((unsigned char)ch >= 0x80)
                ch = '?'; // (ASCII font; the shipped data is ASCII, a modded file may not be)
        return o;
    }
}

struct SatelliteSim::PlaceIndex
{
    std::vector<Place> places;
    std::vector<glm::vec3> dirs; // places[i].dir as floats, packed: the nearest-place scan's first pass reads only these
    struct Region
    {
        std::string name, norm, code; // code: ISO2 (country) / the admin1 code (region), lower case
    };
    std::vector<Region> countries, admin1s;
    int cities = 0, reflectors = 0, launches = 0, observatories = 0;
    float lookupFloorM = 0.0f, lookupAglM = 0.0f; // the last look-up's: placesTick re-bases on the GPU ground with these
    double maxRadiusKm = 2.0; // the largest distance credit (placesTick): a site's 2 km, the biggest city's
};

void SatelliteSim::placesEnsure()
{
    if (places_)
        return;
    FPROF_SCOPE("places.load");
    places_ = std::make_shared<PlaceIndex>();
    PlaceIndex &P = *places_;

    // ── Cities: <exe dir>/cities.tsv (biggest first) ──
    {
        const std::string path = (std::filesystem::path(Paths::exeDir()) / "cities.tsv").string();
        std::ifstream f(path, std::ios::binary);
        if (!f)
            Log::line("places: no cities.tsv next to the exe (Look up finds sites only)");
        std::unordered_map<std::string, int> ccIdx, a1Idx;
        std::string line;
        std::vector<std::string> c;
        auto split = [&](const std::string &s)
        {
            c.clear();
            size_t b = 0;
            for (size_t e; (e = s.find('\t', b)) != std::string::npos; b = e + 1)
                c.push_back(s.substr(b, e - b));
            c.push_back(s.substr(b));
        };
        while (std::getline(f, line))
        {
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            if (line.empty() || line[0] == '#')
                continue;
            split(line);
            if (c.size() == 3 && (c[0] == "C" || c[0] == "A"))
            {
                const bool isC = c[0] == "C";
                auto &list = isC ? P.countries : P.admin1s;
                std::string code = c[1];
                if (!isC)
                    code = code.substr(code.find('.') + 1);
                for (char &ch : code)
                    ch = (char)tolower((unsigned char)ch);
                (isC ? ccIdx : a1Idx)[c[1]] = (int)list.size();
                list.push_back({c[2], placeFold(c[2]), code});
                continue;
            }
            if (c.size() < 7)
                continue;
            Place p;
            p.kind = PlaceKind::City;
            p.label = placeShortName(c[1]);
            p.norm[0] = placeFold(c[1]);
            if (!c[0].empty())
            {
                std::string nat = placeFold(c[0]);
                if (nat != p.norm[0])
                    p.norm[1] = std::move(nat);
            }
            p.lat = std::atof(c[2].c_str());
            p.lon = std::atof(c[3].c_str());
            p.pop = (uint32_t)std::strtoul(c[4].c_str(), nullptr, 10);
            if (auto it = ccIdx.find(c[5]); it != ccIdx.end())
                p.country = it->second;
            if (auto it = a1Idx.find(c[5] + "." + c[6]); it != a1Idx.end())
                p.admin1 = it->second;
            p.dir = placeDir(p.lat, p.lon);
            if (!p.norm[0].empty())
                P.places.push_back(std::move(p));
        }
        P.cities = (int)P.places.size();
    }

    // ── Reflector sites: as loaded (the observer-spawn pin and unnamed entries are not places) ──
    for (int i = 0; i < reflectorTargetCount; ++i)
    {
        if (i == reflectorObserverSpawnIdx || reflectorName[i].empty())
            continue;
        Place p;
        p.kind = PlaceKind::Reflector;
        p.label = placeShortName(reflectorName[i]);
        p.norm[0] = placeFold(reflectorName[i]);
        p.lat = reflectorLatDeg[i];
        p.lon = reflectorLonDeg[i];
        p.dir = placeDir(p.lat, p.lon);
        P.places.push_back(std::move(p));
        ++P.reflectors;
    }

    // ── Launch sites: launches.json "sites" ──
    try
    {
        const std::string path = (std::filesystem::path(Paths::exeDir()) / "launches.json").string();
        std::ifstream f(path);
        if (f)
        {
            const nlohmann::json j = nlohmann::json::parse(f, nullptr, true, true);
            for (const auto &s : j.value("sites", nlohmann::json::array()))
            {
                const std::string name = s.value("name", std::string());
                if (name.empty() || !s.contains("lat") || !s.contains("lon"))
                    continue;
                Place p;
                p.kind = PlaceKind::Launch;
                p.label = placeShortName(name);
                p.norm[0] = placeFold(name);
                p.lat = s.value("lat", 0.0);
                p.lon = s.value("lon", 0.0);
                p.dir = placeDir(p.lat, p.lon);
                P.places.push_back(std::move(p));
                ++P.launches;
            }
        }
    }
    catch (const std::exception &e)
    {
        Log::line(std::string("places: launches.json: ") + e.what());
    }

    // ── Observatories: observatories.json ──
    try
    {
        const std::string path = (std::filesystem::path(Paths::exeDir()) / "observatories.json").string();
        std::ifstream f(path);
        if (f)
        {
            const nlohmann::json j = nlohmann::json::parse(f, nullptr, true, true);
            for (const auto &s : j.value("observatories", nlohmann::json::array()))
            {
                const std::string name = s.value("name", std::string());
                if (name.empty() || !s.contains("lat") || !s.contains("lon"))
                    continue;
                Place p;
                p.kind = PlaceKind::Observatory;
                p.label = placeShortName(name);
                p.norm[0] = placeFold(name);
                p.lat = s.value("lat", 0.0);
                p.lon = s.value("lon", 0.0);
                p.elevM = s.value("elev_m", 0.0f);
                for (const auto &a : s.value("aliases", nlohmann::json::array()))
                    if (a.is_string() && !a.get<std::string>().empty())
                    {
                        p.alias.push_back(placeShortName(a.get<std::string>()));
                        p.aliasNorm.push_back(placeFold(a.get<std::string>()));
                    }
                p.dir = placeDir(p.lat, p.lon);
                P.places.push_back(std::move(p));
                ++P.observatories;
            }
        }
    }
    catch (const std::exception &e)
    {
        Log::line(std::string("places: observatories.json: ") + e.what());
    }
    P.dirs.reserve(P.places.size());
    for (const Place &p : P.places)
    {
        P.dirs.push_back(glm::vec3(p.dir));
        if (p.kind == PlaceKind::City)
            P.maxRadiusKm = std::max(P.maxRadiusKm, 0.01 * std::sqrt((double)p.pop));
    }
    char buf[200];
    snprintf(buf, sizeof(buf), "places: %d cities, %d reflector sites, %d launch sites, %d observatories", P.cities,
             P.reflectors, P.launches, P.observatories);
    Log::line(buf);
}

bool SatelliteSim::lookupPlace(const std::string &query, std::string *went)
{
    std::vector<PlaceHit> hits;
    placeSearch(query, 1, hits);
    if (hits.empty())
        return false;
    placeGo(hits[0]);
    if (went)
        *went = hits[0].name;
    return true;
}

// The best `most` places for a name, best first (the phone's list as one types; Look up takes the first).
void SatelliteSim::placeSearch(const std::string &query, int most, std::vector<PlaceHit> &out)
{
    out.clear();
    placesEnsure();
    PlaceIndex &P = *places_;
    // "City, Region, Country": the first part is the name, the rest narrow it (cities only).
    std::vector<std::string> parts;
    {
        size_t b = 0;
        for (size_t e; (e = query.find(',', b)) != std::string::npos; b = e + 1)
            parts.push_back(placeFold(query.substr(b, e - b)));
        parts.push_back(placeFold(query.substr(b)));
        parts.erase(std::remove(parts.begin() + 1, parts.end(), std::string()), parts.end());
    }
    const std::string whole = placeFold(query); // the commas as spaces: "Starbase, Texas" names a site
    if (parts.empty() || parts[0].empty())
        return;
    const std::string &q = parts[0];
    auto qualifies = [&](const Place &p)
    {
        for (size_t k = 1; k < parts.size(); ++k)
        {
            std::string r = parts[k];
            if (r == "usa")
                r = "us";
            else if (r == "uk")
                r = "gb";
            bool ok = false;
            if (p.country >= 0)
            {
                const auto &C = P.countries[p.country];
                ok = C.code == r || C.norm.compare(0, r.size(), r) == 0;
            }
            if (!ok && p.admin1 >= 0)
            {
                const auto &A = P.admin1s[p.admin1];
                ok = A.code == r || A.norm.compare(0, r.size(), r) == 0;
            }
            if (!ok)
                return false;
        }
        return true;
    };

    struct Hit { int i, tier, alias; uint32_t pop; };
    std::vector<Hit> hits;
    for (int i = 0; i < (int)P.places.size(); ++i)
    {
        const Place &p = P.places[i];
        int t = 0, alias = -1;
        auto siteTier = [&](const std::string &n)
        { return std::max(placeTier(whole, n), parts.size() > 1 ? 0 : placeTier(q, n)); };
        if (p.kind == PlaceKind::City)
        {
            if (qualifies(p))
                t = std::max(placeTier(q, p.norm[0]), placeTier(q, p.norm[1]));
        }
        else
        {
            t = siteTier(p.norm[0]);
            for (int k = 0; k < (int)p.aliasNorm.size(); ++k) // an alias only where it beats the name itself
                if (const int ta = siteTier(p.aliasNorm[k]); ta > t)
                {
                    t = ta;
                    alias = k;
                }
        }
        // Higher tier first; then the bigger place. A site counts as a city of 1M: "kennedy" is the Kennedy pads,
        // not Kennedy Town (Hong Kong), but a prefix shared with a megacity is still the megacity's.
        const uint32_t pop = p.kind == PlaceKind::City ? p.pop : kSitePop;
        if (t <= 0)
            continue;
        const auto at = std::find_if(hits.begin(), hits.end(), [&](const Hit &h) { return t > h.tier || (t == h.tier && pop > h.pop); });
        if (at == hits.end() && (int)hits.size() >= most)
            continue;
        hits.insert(at, {i, t, alias, pop});
        if ((int)hits.size() > most)
            hits.pop_back();
    }
    for (const Hit &h : hits)
    {
        const Place &p = P.places[h.i];
        // "Keck Observatory (Mauna Kea Observatories)"; an alias the name starts with ("Mount Lemmon") adds nothing.
        const bool aliasNews = h.alias >= 0 && p.norm[0].compare(0, p.aliasNorm[h.alias].size(), p.aliasNorm[h.alias]) != 0;
        PlaceHit r;
        r.idx = h.i;
        r.name = aliasNews ? p.alias[h.alias] + " (" + p.label + ")" : p.label;
        if (p.kind == PlaceKind::City)
        {
            if (p.admin1 >= 0 && !P.admin1s[p.admin1].name.empty() && P.admin1s[p.admin1].norm != p.norm[0])
                r.name += ", " + P.admin1s[p.admin1].name;
            if (p.country >= 0)
                r.name += ", " + P.countries[p.country].name;
        }
        out.push_back(std::move(r));
    }
}

void SatelliteSim::placeGo(const PlaceHit &hit)
{
    placesEnsure();
    if (hit.idx < 0 || hit.idx >= (int)places_->places.size())
        return;
    const Place &p = places_->places[hit.idx];
    const bool obs = p.kind == PlaceKind::Observatory;
    placeGoTo(p.lat, p.lon, obs ? p.elevM : 0.0f, obs ? kObservatoryAglM : kLookupAglM);
}

void SatelliteSim::placeGoTo(double lat, double lon, float floorM, float aglM)
{
    placesEnsure();
    PlaceIndex &P = *places_;
    setObserverLatLon(lat, lon);
    // The CPU DEM (nearest texel, ~18 km/px) for now; placesTick re-bases on the GPU's ground a few frames later.
    P.lookupFloorM = floorM;
    P.lookupAglM = aglM;
    obsHeightOffset = std::max(P.lookupFloorM, cpuTerrainHeightM(obsLatDeg, obsLonDeg)) + P.lookupAglM;
    lookupLat_ = obsLatDeg;
    lookupLon_ = obsLonDeg;
    lookupEye_ = obsHeightOffset;
    lookupGroundFrames_ = 4;
    skyTaaHistValid = false; // a cut: nothing temporal may carry the old view into this one
    cv2HistoryValid = false;
    nearestPlaceAge_ = 1e9f; // the label follows at once
    lookupNotFoundT_ = 0.0f;
}

// The place nearest to a point of the ground, by the score below: its index, -1 none; km: how far.
template <class Index>
static int placeNearest(const Index &P, const glm::dvec3 &at, double maxKm, double &bestKm)
{
    // A city's distance is shortened by a rough radius from its population (10 m x sqrt(pop): Lille's 239k ~ 4.9 km,
    // Paris's 2.1M ~ 14.6 km, a 20k suburb ~ 1.4 km), a site's by 2 km: the place you stand in beats the next suburb.
    const double kR = 6371.0;
    // The float pre-test's reach shrinks to (best score + the biggest radius) once something is found (the cities come
    // biggest first, so the bound tightens early); never under 5 km, where a float cosine stops resolving distance.
    auto cosReach = [&](double km)
    { return (float)std::cos(std::clamp(km + 2.0, 5.0, maxKm + 50.0) / kR); };
    float cosCap = cosReach(1e30);
    const glm::vec3 atF(at);
    int best = -1;
    double bestScore = 1e30;
    bestKm = 0.0;
    for (int i = 0; i < (int)P.dirs.size(); ++i)
    {
        if (glm::dot(atF, P.dirs[i]) < cosCap) // (packed floats: ~25k in a few tens of microseconds)
            continue;
        const Place &p = P.places[i];
        const double d = glm::dot(at, p.dir);
        const double km = kR * std::acos(std::min(1.0, d));
        const double score = km - (p.kind == PlaceKind::City ? 0.01 * std::sqrt((double)p.pop) : 2.0);
        if (score < bestScore)
        {
            bestScore = score;
            bestKm = km;
            best = i;
            cosCap = cosReach(bestScore + P.maxRadiusKm);
        }
    }
    return best >= 0 && bestKm <= maxKm ? best : -1;
}

std::string SatelliteSim::placeNameAt(const glm::dvec3 &dirEcef)
{
    placesEnsure();
    const PlaceIndex &P = *places_;
    double km = 0.0;
    const int i = placeNearest(P, dirEcef, kNearestPlaceMaxKm, km);
    if (i < 0)
        return "";
    const Place &p = P.places[i];
    std::string s = p.label;
    if (p.kind == PlaceKind::City)
    {
        if (p.admin1 >= 0 && !P.admin1s[p.admin1].name.empty() && P.admin1s[p.admin1].norm != p.norm[0])
            s += ", " + P.admin1s[p.admin1].name;
        if (p.country >= 0)
            s += ", " + P.countries[p.country].name;
    }
    const bool imperial = unitSystem == UnitSystem::Imperial;
    const double shown = imperial ? km / 1.609344 : km;
    if (shown >= 1.0)
    {
        char d[32];
        snprintf(d, sizeof(d), " (%.0f %s)", shown, imperial ? "mi" : "km");
        s += d;
    }
    return s;
}

// A tile brought the real ground (now) under an eye that still stands where a look-up put it: the height is the look-up's own over
// that ground. (Moved by the difference instead, an observatory's, which comes from its known elevation, would go wrong by it.)
bool SatelliteSim::lookupOnGround(float now)
{
    if (!places_ || obsHeightOffset != lookupEye_ || std::fabs(obsLatDeg - lookupLat_) >= 1e-4 || std::fabs(obsLonDeg - lookupLon_) >= 1e-4)
        return false;
    obsHeightOffset = lookupEye_ = std::max(places_->lookupFloorM, now) + places_->lookupAglM;
    return true;
}

void SatelliteSim::placesTick(float dt)
{
    if (lookupNotFoundT_ > 0.0f)
        lookupNotFoundT_ = std::max(0.0f, lookupNotFoundT_ - dt);

    // A look-up lands on the CPU's coarse ground; once the frames in flight have drawn the new spot, the GPU's
    // ground there (DEM + detail, what the renderer stands on: the harness `observer agl=` does the same) re-bases
    // the altitude. Skipped if the observer moved off in the meantime.
    if (lookupGroundFrames_ > 0 && --lookupGroundFrames_ == 0 && harnessGpuGroundValid() && places_ &&
        std::fabs(obsLatDeg - lookupLat_) < 1e-4 && std::fabs(obsLonDeg - lookupLon_) < 1e-4)
        obsHeightOffset = lookupEye_ = std::max(places_->lookupFloorM, terrainFrameMapped[1]) + places_->lookupAglM;

    // The nearest-place label: at most 4 times a second, and only once the observer moved ~20 m (or jumped).
    nearestPlaceAge_ += dt;
    const float eyeAsl = std::max(obsTerrainH, obsHeightOffset);
    if (eyeAsl >= kNearestPlaceMaxAltM || followActive)
    {
        nearestPlaceName_[0] = nearestPlaceDist_[0] = nearestPlaceTip_[0] = 0;
        nearestPlaceAge_ = 1e9f; // recompute on the way back down
        return;
    }
    const glm::dvec3 at = placeDir(obsLatDeg, obsLonDeg);
    if (nearestPlaceAge_ < 0.25f || (nearestPlaceAge_ < 1e8f && glm::dot(at, nearestPlaceAt_) > std::cos(20.0 / 6371000.0)))
        return;
    nearestPlaceAge_ = 0.0f;
    nearestPlaceAt_ = at;
    placesEnsure();
    const PlaceIndex &P = *places_;
    const auto scanT0 = std::chrono::steady_clock::now();

    double bestKm = 0.0;
    const int best = placeNearest(P, at, kNearestPlaceMaxKm, bestKm);
    nearestPlaceScanUs_ = (float)std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - scanT0).count();
    if (best < 0)
    {
        nearestPlaceName_[0] = nearestPlaceDist_[0] = nearestPlaceTip_[0] = 0;
        return;
    }
    const Place &p = P.places[best];
    snprintf(nearestPlaceName_, sizeof(nearestPlaceName_), "%s", p.label.c_str());
    const bool imperial = unitSystem == UnitSystem::Imperial;
    const double shown = imperial ? bestKm / 1.609344 : bestKm;
    if (shown < 1.0)
        nearestPlaceDist_[0] = 0;
    else
        snprintf(nearestPlaceDist_, sizeof(nearestPlaceDist_), "%.0f %s", shown, imperial ? "mi" : "km");
    std::string where = p.label;
    if (p.kind == PlaceKind::City)
    {
        if (p.admin1 >= 0 && P.admin1s[p.admin1].norm != p.norm[0])
            where += ", " + P.admin1s[p.admin1].name;
        if (p.country >= 0)
            where += ", " + P.countries[p.country].name;
    }
    const char *kind = p.kind == PlaceKind::City        ? tx(Txt::LblPlaceCity)
                       : p.kind == PlaceKind::Reflector ? tx(Txt::LblPlaceReflector)
                       : p.kind == PlaceKind::Launch    ? tx(Txt::LblPlaceLaunch)
                                                        : tx(Txt::LblPlaceObservatory);
    snprintf(nearestPlaceTip_, sizeof(nearestPlaceTip_), tx(Txt::FmtNearestPlaceTip), where.c_str(), kind);
    for (char *ch = nearestPlaceTip_; *ch; ++ch)
        if ((unsigned char)*ch >= 0x80)
            *ch = '?';
}
