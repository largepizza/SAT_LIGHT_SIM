#pragma once
// FITS writer for photo mode (plan 3.7): primary-HDU images and the truth sidecar. No external library, no Vulkan.
//
// Images: BITPIX 16 (unsigned data through BZERO = 32768, or signed) and BITPIX -32 (IEEE float), 2-D or 3-plane
// (NAXIS3 = 3). Data is big-endian in 2880-byte blocks. A FITS image's row 1 is the BOTTOM row; the app's buffers
// are top-down, so `topDown = true` (the default) writes the buffer's last row first and the picture opens the
// right way up in DS9 / astropy / Siril. Multi-plane buffers are planar: plane p starts at data + p * width * height.
//
// The writer never adds a wall-clock card, so the same inputs give the same bytes.
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace photo
{

// An ordered list of 80-character header cards. set*() replaces a card with the same keyword, otherwise appends.
// The mandatory cards (SIMPLE, BITPIX, NAXIS*, BZERO, BSCALE, END) belong to the writer: setting them here is ignored.
class FitsHeader
{
public:
    void setString(const std::string &key, const std::string &value, const std::string &comment = {});
    void setInt(const std::string &key, long long value, const std::string &comment = {});
    void setReal(const std::string &key, double value, const std::string &comment = {});
    void setBool(const std::string &key, bool value, const std::string &comment = {});
    void addComment(const std::string &text); // COMMENT cards, wrapped at 72 characters
    void addHistory(const std::string &text); // HISTORY cards, wrapped at 72 characters
    void append(const FitsHeader &other);     // other's keyed cards replace same-key cards here; commentary appends

    struct Card
    {
        std::string key;  // upper-case keyword, empty for COMMENT / HISTORY
        std::string text; // exactly 80 characters
    };
    const std::vector<Card> &cards() const { return m_cards; }

private:
    void put(const std::string &key, const std::string &valueField, const std::string &comment);
    void commentary(const char *keyword, const std::string &text);
    std::vector<Card> m_cards;
};

enum class FitsPixelType
{
    U16, // BITPIX 16, BZERO 32768: unsigned 16-bit raw frames
    I16, // BITPIX 16, signed
    F32  // BITPIX -32: stacks, the rejected-light map
};

struct FitsImageView
{
    const void *data = nullptr; // uint16_t / int16_t / float, planar, row-major
    FitsPixelType type = FitsPixelType::U16;
    int width = 0;
    int height = 0;
    int planes = 1;      // 1 (NAXIS = 2) or 3 (NAXIS = 3, NAXIS3 = 3)
    bool topDown = true; // buffer row 0 is the top of the picture (written last)
};

// Encodes the whole file into memory (tests, hashing). False + *err on a bad view.
bool fitsEncode(const FitsImageView &image, const FitsHeader &header, std::vector<uint8_t> &out, std::string *err = nullptr);
// Streams the file to disk a row at a time (a 24 Mpx frame never exists twice in memory).
bool fitsWrite(const std::filesystem::path &path, const FitsImageView &image, const FitsHeader &header,
               std::string *err = nullptr);

// Convenience wrappers.
bool fitsWriteU16(const std::filesystem::path &path, const uint16_t *data, int width, int height, int planes,
                  const FitsHeader &header, std::string *err = nullptr);
bool fitsWriteF32(const std::filesystem::path &path, const float *data, int width, int height, int planes,
                  const FitsHeader &header, std::string *err = nullptr);

// ---- Truth sidecar (JSON) -------------------------------------------------------------------------------------
// One file per exported sequence: what was drawn into each frame, for scoring streak detectors and astrometry.
// Pixel coordinates are FITS pixel coordinates of the written image (1-based, the centre of the bottom-left pixel
// is (1, 1)) so they index the FITS file directly; RA / Dec are J2000 degrees.

struct TruthStreak
{
    std::string id;            // satellite id (catalogue number or the sim's id)
    std::string constellation; // constellation name, empty if none
    double x0 = 0, y0 = 0;     // FITS px at the start of the exposure
    double x1 = 0, y1 = 0;     // FITS px at the end
    double ra0 = 0, dec0 = 0;  // deg
    double ra1 = 0, dec1 = 0;  // deg
    double mag = 0;            // mean apparent magnitude over the exposure, in the frame's band
    double rateArcsecPerS = 0; // angular rate on the sensor
    double electrons = 0;      // total electrons deposited (0 if not known)
};

struct TruthStar
{
    std::string id; // catalogue id, may be empty
    double x = 0, y = 0;
    double ra = 0, dec = 0;
    double mag = 0;
};

struct TruthFrame
{
    int index = 0;
    std::string file;    // the frame's FITS file name, relative to the sidecar
    std::string dateObs; // ISO 8601 UTC start of the exposure
    double exposureS = 0;
    std::vector<TruthStreak> streaks;
    std::vector<TruthStar> stars;
};

struct TruthSidecar
{
    std::string instrument;
    std::string band;
    int width = 0, height = 0;
    double starMagLimit = 0; // stars brighter than this are listed
    std::vector<TruthFrame> frames;
};

std::string truthToJson(const TruthSidecar &truth);
bool truthWriteJson(const std::filesystem::path &path, const TruthSidecar &truth, std::string *err = nullptr);

} // namespace photo
