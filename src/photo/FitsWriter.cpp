#include "FitsWriter.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>

namespace photo
{

namespace
{

constexpr size_t kBlock = 2880;
constexpr size_t kCard = 80;

std::string normKey(const std::string &key)
{
    std::string k;
    for (char c : key)
    {
        if (k.size() == 8)
            break;
        if (c >= 'a' && c <= 'z')
            c = static_cast<char>(c - 'a' + 'A');
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
        k.push_back(ok ? c : '_');
    }
    return k;
}

bool reservedKey(const std::string &k)
{
    return k == "SIMPLE" || k == "BITPIX" || k == "NAXIS" || k == "NAXIS1" || k == "NAXIS2" || k == "NAXIS3" ||
           k == "BZERO" || k == "BSCALE" || k == "END" || k == "EXTEND" || k.empty();
}

// Printable ASCII only (FITS header text is 0x20-0x7E).
std::string asciiOnly(const std::string &s)
{
    std::string o;
    o.reserve(s.size());
    for (unsigned char c : s)
        o.push_back((c >= 0x20 && c <= 0x7E) ? static_cast<char>(c) : '?');
    return o;
}

// Shortest decimal that reads back as the same double, always recognisable as a real (has '.' or 'E').
std::string realText(double v)
{
    char buf[40];
    for (int prec = 15; prec <= 17; ++prec)
    {
        std::snprintf(buf, sizeof(buf), "%.*G", prec, v);
        if (std::strtod(buf, nullptr) == v)
            break;
    }
    std::string s = buf;
    if (s.find('.') == std::string::npos && s.find('E') == std::string::npos)
        s += ".0";
    else if (s.find('.') == std::string::npos)
    {
        // "1E+20" -> "1.0E+20": some readers want the point.
        const size_t e = s.find('E');
        s.insert(e, ".0");
    }
    return s;
}

std::string makeCard(const std::string &key, const std::string &valueField, const std::string &comment)
{
    std::string card = key;
    card.resize(8, ' ');
    card += "= ";
    card += valueField;
    if (!comment.empty() && card.size() + 3 < kCard)
    {
        card += " / ";
        card += asciiOnly(comment);
    }
    card.resize(kCard, ' ');
    return card;
}

std::string fixedField(const std::string &v)
{
    // Fixed format: right-justified so the value ends in column 30.
    std::string f;
    if (v.size() < 20)
        f.assign(20 - v.size(), ' ');
    f += v;
    return f;
}

std::string mandatoryInt(const char *key, long long v, const char *comment)
{
    return makeCard(key, fixedField(std::to_string(v)), comment);
}

void padTo(std::vector<uint8_t> &buf, uint8_t fill)
{
    const size_t rem = buf.size() % kBlock;
    if (rem)
        buf.insert(buf.end(), kBlock - rem, fill);
}

bool viewOk(const FitsImageView &im, std::string *err)
{
    const char *why = nullptr;
    if (!im.data)
        why = "FITS: null image data";
    else if (im.width <= 0 || im.height <= 0)
        why = "FITS: image has no pixels";
    else if (im.planes != 1 && im.planes != 3)
        why = "FITS: planes must be 1 or 3";
    if (why && err)
        *err = why;
    return !why;
}

std::vector<uint8_t> headerBytes(const FitsImageView &im, const FitsHeader &header)
{
    std::string h;
    h += makeCard("SIMPLE", fixedField("T"), "conforms to the FITS standard");
    h += mandatoryInt("BITPIX", im.type == FitsPixelType::F32 ? -32 : 16,
                      im.type == FitsPixelType::F32 ? "IEEE single precision" : "16-bit integers");
    h += mandatoryInt("NAXIS", im.planes == 3 ? 3 : 2, "number of axes");
    h += mandatoryInt("NAXIS1", im.width, "columns");
    h += mandatoryInt("NAXIS2", im.height, "rows (row 1 is the bottom)");
    if (im.planes == 3)
        h += mandatoryInt("NAXIS3", 3, "colour planes");
    if (im.type == FitsPixelType::U16)
    {
        h += mandatoryInt("BZERO", 32768, "unsigned 16-bit: value = stored + BZERO");
        h += mandatoryInt("BSCALE", 1, "");
    }
    for (const FitsHeader::Card &c : header.cards())
        h += c.text;
    std::string end = "END";
    end.resize(kCard, ' ');
    h += end;
    std::vector<uint8_t> out(h.begin(), h.end());
    padTo(out, ' ');
    return out;
}

using Sink = std::function<bool(const uint8_t *, size_t)>;

bool emit(const FitsImageView &im, const FitsHeader &header, const Sink &sink)
{
    const std::vector<uint8_t> head = headerBytes(im, header);
    if (!sink(head.data(), head.size()))
        return false;

    const size_t w = static_cast<size_t>(im.width), h = static_cast<size_t>(im.height);
    const size_t bpp = im.type == FitsPixelType::F32 ? 4 : 2;
    std::vector<uint8_t> row(w * bpp);
    size_t written = 0;
    for (int p = 0; p < im.planes; ++p)
    {
        for (size_t fitsRow = 0; fitsRow < h; ++fitsRow)
        {
            const size_t srcRow = im.topDown ? (h - 1 - fitsRow) : fitsRow;
            const size_t first = (static_cast<size_t>(p) * h + srcRow) * w;
            if (im.type == FitsPixelType::F32)
            {
                const float *src = static_cast<const float *>(im.data) + first;
                for (size_t x = 0; x < w; ++x)
                {
                    uint32_t u;
                    std::memcpy(&u, &src[x], 4);
                    row[4 * x + 0] = static_cast<uint8_t>(u >> 24);
                    row[4 * x + 1] = static_cast<uint8_t>(u >> 16);
                    row[4 * x + 2] = static_cast<uint8_t>(u >> 8);
                    row[4 * x + 3] = static_cast<uint8_t>(u);
                }
            }
            else
            {
                // U16: stored = value - 32768 as a signed 16-bit integer, i.e. the top bit flipped.
                const uint16_t flip = im.type == FitsPixelType::U16 ? 0x8000u : 0u;
                const uint16_t *src = static_cast<const uint16_t *>(im.data) + first;
                for (size_t x = 0; x < w; ++x)
                {
                    const uint16_t u = static_cast<uint16_t>(src[x] ^ flip);
                    row[2 * x + 0] = static_cast<uint8_t>(u >> 8);
                    row[2 * x + 1] = static_cast<uint8_t>(u);
                }
            }
            if (!sink(row.data(), row.size()))
                return false;
            written += row.size();
        }
    }
    const size_t rem = written % kBlock;
    if (rem)
    {
        const std::vector<uint8_t> pad(kBlock - rem, 0);
        if (!sink(pad.data(), pad.size()))
            return false;
    }
    return true;
}

// ---- JSON ----

void jsonString(std::string &o, const std::string &s)
{
    o.push_back('"');
    for (unsigned char c : s)
    {
        switch (c)
        {
        case '"': o += "\\\""; break;
        case '\\': o += "\\\\"; break;
        case '\n': o += "\\n"; break;
        case '\r': o += "\\r"; break;
        case '\t': o += "\\t"; break;
        default:
            if (c < 0x20)
            {
                char b[8];
                std::snprintf(b, sizeof(b), "\\u%04x", c);
                o += b;
            }
            else
                o.push_back(static_cast<char>(c));
        }
    }
    o.push_back('"');
}

void jsonNumber(std::string &o, double v, int decimals)
{
    if (!std::isfinite(v))
    {
        o += "null";
        return;
    }
    char b[48];
    std::snprintf(b, sizeof(b), "%.*f", decimals, v);
    o += b;
}

void jsonKey(std::string &o, const char *key)
{
    o.push_back('"');
    o += key;
    o += "\": ";
}

} // namespace

// ---- FitsHeader ----

void FitsHeader::put(const std::string &key, const std::string &valueField, const std::string &comment)
{
    const std::string k = normKey(key);
    if (reservedKey(k))
        return;
    Card card{k, makeCard(k, valueField, comment)};
    for (Card &c : m_cards)
        if (c.key == k)
        {
            c = card;
            return;
        }
    m_cards.push_back(std::move(card));
}

void FitsHeader::setString(const std::string &key, const std::string &value, const std::string &comment)
{
    // Quotes are doubled; at most 68 characters fit between the quotes; shorter than 8 is padded (the standard's
    // fixed format, which old readers need for XTENSION-like keywords and which costs nothing).
    std::string body;
    for (char c : asciiOnly(value))
    {
        const size_t add = c == '\'' ? 2 : 1;
        if (body.size() + add > 68)
            break;
        body.push_back(c);
        if (c == '\'')
            body.push_back('\'');
    }
    while (!body.empty() && body.back() == ' ')
        body.pop_back();
    if (body.size() < 8)
        body.resize(8, ' ');
    put(key, "'" + body + "'", comment);
}

void FitsHeader::setInt(const std::string &key, long long value, const std::string &comment)
{
    put(key, fixedField(std::to_string(value)), comment);
}

void FitsHeader::setReal(const std::string &key, double value, const std::string &comment)
{
    if (!std::isfinite(value))
    {
        // FITS has no NaN / Inf header value: keep the card, as a string.
        setString(key, std::isnan(value) ? "NaN" : (value > 0 ? "Inf" : "-Inf"), comment);
        return;
    }
    put(key, fixedField(realText(value)), comment);
}

void FitsHeader::setBool(const std::string &key, bool value, const std::string &comment)
{
    put(key, fixedField(value ? "T" : "F"), comment);
}

void FitsHeader::commentary(const char *keyword, const std::string &text)
{
    const std::string t = asciiOnly(text);
    size_t pos = 0;
    do
    {
        std::string card = keyword;
        card.resize(8, ' ');
        card += t.substr(pos, 72);
        card.resize(kCard, ' ');
        m_cards.push_back(Card{std::string(), std::move(card)});
        pos += 72;
    } while (pos < t.size());
}

void FitsHeader::addComment(const std::string &text) { commentary("COMMENT", text); }
void FitsHeader::addHistory(const std::string &text) { commentary("HISTORY", text); }

void FitsHeader::append(const FitsHeader &other)
{
    for (const Card &c : other.m_cards)
    {
        bool replaced = false;
        if (!c.key.empty())
            for (Card &mine : m_cards)
                if (mine.key == c.key)
                {
                    mine = c;
                    replaced = true;
                    break;
                }
        if (!replaced)
            m_cards.push_back(c);
    }
}

// ---- Images ----

bool fitsEncode(const FitsImageView &image, const FitsHeader &header, std::vector<uint8_t> &out, std::string *err)
{
    out.clear();
    if (!viewOk(image, err))
        return false;
    return emit(image, header, [&out](const uint8_t *p, size_t n) {
        out.insert(out.end(), p, p + n);
        return true;
    });
}

bool fitsWrite(const std::filesystem::path &path, const FitsImageView &image, const FitsHeader &header, std::string *err)
{
    if (!viewOk(image, err))
        return false;
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f)
    {
        if (err)
            *err = "FITS: cannot open " + path.string();
        return false;
    }
    const bool ok = emit(image, header, [&f](const uint8_t *p, size_t n) {
        f.write(reinterpret_cast<const char *>(p), static_cast<std::streamsize>(n));
        return static_cast<bool>(f);
    });
    f.close();
    if ((!ok || !f) && err)
        *err = "FITS: write failed for " + path.string();
    return ok && f;
}

bool fitsWriteU16(const std::filesystem::path &path, const uint16_t *data, int width, int height, int planes,
                  const FitsHeader &header, std::string *err)
{
    FitsImageView v;
    v.data = data;
    v.type = FitsPixelType::U16;
    v.width = width;
    v.height = height;
    v.planes = planes;
    return fitsWrite(path, v, header, err);
}

bool fitsWriteF32(const std::filesystem::path &path, const float *data, int width, int height, int planes,
                  const FitsHeader &header, std::string *err)
{
    FitsImageView v;
    v.data = data;
    v.type = FitsPixelType::F32;
    v.width = width;
    v.height = height;
    v.planes = planes;
    return fitsWrite(path, v, header, err);
}

// ---- Truth sidecar ----

std::string truthToJson(const TruthSidecar &t)
{
    std::string o;
    o += "{\n  ";
    jsonKey(o, "format");
    o += "\"satlightsim-photo-truth-1\",\n  ";
    jsonKey(o, "pixel_convention");
    o += "\"FITS: 1-based, (1,1) is the centre of the bottom-left pixel\",\n  ";
    jsonKey(o, "instrument");
    jsonString(o, t.instrument);
    o += ",\n  ";
    jsonKey(o, "band");
    jsonString(o, t.band);
    o += ",\n  ";
    jsonKey(o, "width");
    o += std::to_string(t.width);
    o += ",\n  ";
    jsonKey(o, "height");
    o += std::to_string(t.height);
    o += ",\n  ";
    jsonKey(o, "star_mag_limit");
    jsonNumber(o, t.starMagLimit, 3);
    o += ",\n  ";
    jsonKey(o, "frames");
    o += "[";
    for (size_t fi = 0; fi < t.frames.size(); ++fi)
    {
        const TruthFrame &f = t.frames[fi];
        o += fi ? ",\n    {" : "\n    {";
        jsonKey(o, "index");
        o += std::to_string(f.index);
        o += ", ";
        jsonKey(o, "file");
        jsonString(o, f.file);
        o += ", ";
        jsonKey(o, "date_obs");
        jsonString(o, f.dateObs);
        o += ", ";
        jsonKey(o, "exposure_s");
        jsonNumber(o, f.exposureS, 6);
        o += ",\n      ";
        jsonKey(o, "streaks");
        o += "[";
        for (size_t i = 0; i < f.streaks.size(); ++i)
        {
            const TruthStreak &s = f.streaks[i];
            o += i ? ",\n        {" : "\n        {";
            jsonKey(o, "id");
            jsonString(o, s.id);
            o += ", ";
            jsonKey(o, "constellation");
            jsonString(o, s.constellation);
            o += ", ";
            jsonKey(o, "px");
            o += "[";
            jsonNumber(o, s.x0, 4);
            o += ", ";
            jsonNumber(o, s.y0, 4);
            o += ", ";
            jsonNumber(o, s.x1, 4);
            o += ", ";
            jsonNumber(o, s.y1, 4);
            o += "], ";
            jsonKey(o, "radec_deg");
            o += "[";
            jsonNumber(o, s.ra0, 9);
            o += ", ";
            jsonNumber(o, s.dec0, 9);
            o += ", ";
            jsonNumber(o, s.ra1, 9);
            o += ", ";
            jsonNumber(o, s.dec1, 9);
            o += "], ";
            jsonKey(o, "mag");
            jsonNumber(o, s.mag, 4);
            o += ", ";
            jsonKey(o, "rate_arcsec_s");
            jsonNumber(o, s.rateArcsecPerS, 4);
            o += ", ";
            jsonKey(o, "electrons");
            jsonNumber(o, s.electrons, 2);
            o += "}";
        }
        o += f.streaks.empty() ? "],\n      " : "\n      ],\n      ";
        jsonKey(o, "stars");
        o += "[";
        for (size_t i = 0; i < f.stars.size(); ++i)
        {
            const TruthStar &s = f.stars[i];
            o += i ? ",\n        {" : "\n        {";
            jsonKey(o, "id");
            jsonString(o, s.id);
            o += ", ";
            jsonKey(o, "px");
            o += "[";
            jsonNumber(o, s.x, 4);
            o += ", ";
            jsonNumber(o, s.y, 4);
            o += "], ";
            jsonKey(o, "radec_deg");
            o += "[";
            jsonNumber(o, s.ra, 9);
            o += ", ";
            jsonNumber(o, s.dec, 9);
            o += "], ";
            jsonKey(o, "mag");
            jsonNumber(o, s.mag, 4);
            o += "}";
        }
        o += f.stars.empty() ? "]\n    }" : "\n      ]\n    }";
    }
    o += t.frames.empty() ? "]\n}\n" : "\n  ]\n}\n";
    return o;
}

bool truthWriteJson(const std::filesystem::path &path, const TruthSidecar &truth, std::string *err)
{
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f)
    {
        if (err)
            *err = "truth: cannot open " + path.string();
        return false;
    }
    const std::string s = truthToJson(truth);
    f.write(s.data(), static_cast<std::streamsize>(s.size()));
    f.close();
    if (!f && err)
        *err = "truth: write failed for " + path.string();
    return static_cast<bool>(f);
}

} // namespace photo
