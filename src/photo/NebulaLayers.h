#pragma once
// Photo mode's nebula emission layers (assets/dso/nebulae/: manifest.json + 16-bit PNGs in Rayleighs), read and
// resampled onto a sensor grid. No Vulkan, no app state: the app's provider (SatelliteSimPhotoNebula.cpp) and
// tools/nebula_tool use the same calls. docs/subsystems/photo-mode.md, "Nebula emission layers" (the format) and
// "Nebula layers in exposures" (this loader).
//
// The Python reference is tools/photo/nebula_layers.py: renderLayer() is its render_one(), operation for operation
// (the same pre-binning, the same k x k bilinear samples, the same footprint and no-data rules), with the field's
// trigonometry replaced by the equivalent dot products.
//
// CONVENTIONS
//   Stored value -> Rayleighs: v == 0 is no data, else R = c + a (exp(b (v - 1)) - 1).
//   Layer grid: TAN about (ra, dec) ICRS, north up; file pixel (col 0, row 0) is the NORTH-EAST corner, +col west,
//       +row south; for a pixel centre, xi = -(col - (width/2 - 1)) s and eta = -(row - height/2) s.
//   Output grid (NebulaView): photo mode's target pixels. Continuous coordinates, (0, 0) = the top-left corner of
//       the top-left pixel, +x right, +y down; pixel (i, j) has its centre at (i + 0.5, j + 0.5). A direction on
//       the sky is fwd + right (x - centreX) / focalPx - up (y - centreY) / focalPx.
//   Minifying: decode to linear first, box-average by the integer part of the scale ratio (the shipped 4 x 4
//       overview when that is 4 or more), then k x k bilinear samples per output pixel. Never average stored codes.
//   Overlap: the finer layer lies over the coarser (the same sky, never a sum).

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace photo
{

constexpr int kNebulaLines = 3;               // 0 H-alpha, 1 [OIII] 5007, 2 [SII] 6716 + 6731
const char *nebulaLineKey(int line);          // "halpha" | "oiii" | "sii"
int nebulaLineIndex(const std::string &key);  // -1 = unknown

struct NebulaLineInfo
{
    bool present = false;
    std::string file, overview;
    double a = 0.0, b = 0.0, c = 0.0;
    double wavelengthNm = 0.0, peakR = 0.0, backgroundR = 0.0, noiseR = 0.0;
    bool clips = false;            // the source is flat-topped in this line: the core is a lower limit
    double plateauArcmin2 = 0.0;   // ... over this much sky
};

struct NebulaLayerInfo
{
    std::string id, name, source, caveat;
    std::vector<std::string> catalog; // ids in data/dso_catalog.json
    double raDeg = 0.0, decDeg = 0.0, scaleArcsec = 0.0;
    int width = 0, height = 0;
    NebulaLineInfo line[kNebulaLines];
    double centre[3] = {0, 0, 1}, east[3] = {1, 0, 0}, north[3] = {0, 1, 0}; // unit vectors, ICRS
    double halfDiagRad = 0.0;                                               // the footprint's bounding radius
    double featherPx(double fraction) const;                                // the feather's width in layer pixels
};

// An output grid. right / up / fwd are orthonormal (ICRS): image right, image up, the boresight.
struct NebulaView
{
    double right[3] = {1, 0, 0}, up[3] = {0, 1, 0}, fwd[3] = {0, 0, 1};
    double focalPx = 1.0;                // pixels per radian of tangent plane (206264.806 / arcsec per pixel)
    double centreX = 0.0, centreY = 0.0; // the boresight's pixel (continuous)
    // The reference reader's field: north up and east left at roll 0, roll = the position angle of image-up, the
    // boresight at the centre of a width x height grid.
    static NebulaView fromRaDecRoll(double raDeg, double decDeg, double rollDeg, double scaleArcsec, int width, int height);
    double scaleArcsec() const { return 206264.80624709636 / focalPx; }
};

// One layer, one line, on a rectangle of the output grid (row-major, row 0 = y0).
struct NebulaRender
{
    int x0 = 0, y0 = 0, w = 0, h = 0;
    std::vector<float> value; // the mean of the valid samples, Rayleighs (0 where none); nothing subtracted
    std::vector<float> cover; // the fraction of the pixel's samples on the layer's data, x the feather when asked
    int bin = 1, samples = 1; // what was used: the pre-binning (>= 4: the overview) and k
};

class NebulaLayers
{
  public:
    // Reads manifest.json. Nothing else is opened until a render.
    bool open(const std::string &folder, std::string *err = nullptr);
    bool isOpen() const { return !layers_.empty(); }
    const std::string &folder() const { return folder_; }
    const std::vector<NebulaLayerInfo> &layers() const { return layers_; }
    int find(const std::string &id) const;                // -1 = none
    int findCatalogId(const std::string &catalogId) const; // the layer that carries a dso_catalog.json id; -1 = none
    double wavelengthNm(int line) const { return wavelengthNm_[line]; }

    // The layers within radiusRad of a direction (plus their own bounding radius) that carry `line` (-1: any),
    // finest pixel first (the reference reader's covering()).
    std::vector<int> covering(const double dir[3], double radiusRad, int line = -1) const;

    // The reference reader's render_one() on the rectangle [x0, x1) x [y0, y1) of the view, cut to the layer's
    // bounding box there. featherFraction > 0 multiplies `cover` by a smoothstep of the distance to the layer's
    // edge (NebulaLayerInfo::featherPx), evaluated at the pixel's centre. False: the line is absent or a file failed.
    bool renderLayer(int layer, int line, const NebulaView &view, int x0, int y0, int x1, int y1, NebulaRender &out,
                     double featherFraction = 0.0, std::string *err = nullptr);

    // Every layer on a rectangle, as electrons per pixel per second per band.
    struct CompositeParams
    {
        int x0 = 0, y0 = 0, x1 = 0, y1 = 0;      // the rectangle (it may reach outside the sensor: a margin)
        int bands = 1;
        double k[kNebulaLines][3] = {};          // electrons / px / s per Rayleigh: [line][band]
        std::vector<int> use;                    // layer indices (any order)
        std::vector<double> gain;                // per entry of `use`: a transmission (empty = 1)
        bool subtractBackground = true;          // each line's background_R comes off: a layer holds its field's diffuse sky
        double featherFraction = 0.05;           // the edge fades over this fraction of the layer's shorter side
        bool pixelSolidAngle = true;             // x cos^3 of the field angle: a pixel off the axis sees less sky
    };
    struct CompositeLayer
    {
        int layer = -1;
        int x0 = 0, y0 = 0, x1 = 0, y1 = 0;      // its box in the rectangle (empty: it touched nothing)
        double electrons[3] = {0, 0, 0};         // what it put in per second per band, before any finer layer covered it
        int bin = 1, samples = 1;
    };
    struct Composite
    {
        int x0 = 0, y0 = 0, w = 0, h = 0;        // the union box of the layers' boxes (w = 0: nothing)
        std::vector<float> planes;               // bands x h x w, row 0 at the top
        std::vector<CompositeLayer> layers;      // coarsest first: the order they were laid down
        double total[3] = {0, 0, 0};             // the sum of each plane
        double decodeMs = 0.0, resampleMs = 0.0;
        int decodes = 0;
    };
    // Per line: the layers coarsest first, out = out (1 - alpha) + (R - background) gain alpha with alpha = coverage
    // x feather; then planes[b] += k[line][b] x that. Lines with no response in any band are not opened.
    bool composite(const NebulaView &view, const CompositeParams &p, Composite &out, std::string *err = nullptr);

    // Decoded images are kept (full layers, overviews, pre-binned copies) up to this many bytes, least recently
    // used first out; an image in use by a render is never dropped. Default 256 MB: an 1800 x 1800 line is 13 MB.
    void setCacheLimit(size_t bytes);
    size_t cacheLimit() const { return cacheLimit_; }
    size_t cacheBytes() const;
    void clearCache();
    uint64_t decodes() const { return decodes_; }
    double decodeMsTotal() const { return decodeMs_; }
    int threads = 0; // resampling threads (0: the machine's, at most 16)

    struct Image
    {
        int w = 0, h = 0;
        std::vector<float> v;         // Rayleighs, 0 where there is no data
        std::vector<uint8_t> good;    // empty when every pixel has data
        size_t bytes() const { return v.size() * sizeof(float) + good.size(); }
    };
    // The decoded image a render at this pre-binning uses (bin 1: the layer; 2, 3: its box means; >= 4: the overview
    // and its box means). Null + err on a missing or malformed file.
    std::shared_ptr<const Image> image(int layer, int line, int bin, std::string *err = nullptr);

  private:
    std::shared_ptr<const Image> decode(int layer, int line, bool overview, std::string *err);
    std::shared_ptr<const Image> cached(uint64_t key);
    void store(uint64_t key, std::shared_ptr<const Image> img);
    void trim();
    static int binFor(double ratio);

    std::string folder_;
    std::vector<NebulaLayerInfo> layers_;
    double wavelengthNm_[kNebulaLines] = {656.28, 500.68, 672.4};
    struct Entry
    {
        std::shared_ptr<const Image> img;
        uint64_t used = 0;
    };
    mutable std::mutex mutex_;
    std::unordered_map<uint64_t, Entry> cache_;
    uint64_t tick_ = 0, decodes_ = 0;
    double decodeMs_ = 0.0;
    size_t cacheLimit_ = (size_t)256 << 20;
};

} // namespace photo
