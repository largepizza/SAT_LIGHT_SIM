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
//   Underlay (manifest "underlay"): the all-sky H-alpha map as six cube faces, each read like a layer (TAN about its
//       centre, 92 degrees wide, so neighbours overlap). composite() lays the faces it is given down first, in
//       ABSOLUTE Rayleighs, and then takes each layer's lines minus their border-match surface (what the line reads
//       along the layer's border above the underlay for H-alpha, above zero for [OIII] and [SII], bilinear in the
//       layer's pixel) instead of minus background_R: an H-alpha edge fades into the underlay, the others to zero
//       along a plane.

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
    // The manifest's border_match: S = s0 + s1 u + s2 v + s3 u v Rayleighs, u = (col - (width - 1)/2) / (width/2),
    // v = (row - (height - 1)/2) / (height/2). What comes off instead of backgroundR where the underlay is drawn.
    bool hasBorderMatch = false;
    double borderMatch[4] = {0, 0, 0, 0};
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
    bool underlay = false;      // a face of the all-sky underlay: absolute Rayleighs, under every layer
    double edgePx = 0.0;        // ... and its fixed edge weight (the manifest's underlay.feather_px)
    // The feather's width in layer pixels: clamp(fraction x the shorter side, 4, kNebulaFeatherMaxPx); a face of the
    // underlay has its own fixed width whatever is asked.
    double featherPx(double fraction) const;
};
constexpr double kNebulaFeatherMaxPx = 64.0;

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
    std::vector<float> surface; // the line's border-match surface under each pixel's centre, when asked (else empty)
    int bin = 1, samples = 1; // what was used: the pre-binning (>= 4: the overview) and k
};

class NebulaLayers
{
  public:
    // Reads manifest.json. Nothing else is opened until a render.
    bool open(const std::string &folder, std::string *err = nullptr);
    bool isOpen() const { return !layers_.empty(); }
    const std::string &folder() const { return folder_; }
    // The layers, then the underlay's faces (NebulaLayerInfo::underlay): indices into this are what every call takes.
    const std::vector<NebulaLayerInfo> &layers() const { return layers_; }
    int layerCount() const { return layerCount_; }                  // without the underlay's faces
    bool hasUnderlay() const { return (int)layers_.size() > layerCount_; }
    const std::string &underlayName() const { return underlayName_; }
    int find(const std::string &id) const;                // -1 = none
    int findCatalogId(const std::string &catalogId) const; // the layer that carries a dso_catalog.json id; -1 = none
    double wavelengthNm(int line) const { return wavelengthNm_[line]; }

    // The layers within radiusRad of a direction (plus their own bounding radius) that carry `line` (-1: any),
    // finest pixel first (the reference reader's covering()).
    // The underlay's faces are not among them:
    std::vector<int> covering(const double dir[3], double radiusRad, int line = -1) const;
    // The underlay's faces within radiusRad of a direction, in the manifest's order (the reader's underlay_covering()).
    std::vector<int> underlayCovering(const double dir[3], double radiusRad) const;

    // The reference reader's render_one() on the rectangle [x0, x1) x [y0, y1) of the view, cut to the layer's
    // bounding box there. featherFraction > 0 multiplies `cover` by a smoothstep of the distance to the layer's
    // edge (NebulaLayerInfo::featherPx), evaluated at the pixel's centre; an underlay face has its own edge weight at
    // any fraction >= 0, and a negative fraction leaves `cover` bare (the reader's render_one). False: the line is
    // absent or a file failed.
    // borderSurface fills NebulaRender::surface where the line has a border match.
    bool renderLayer(int layer, int line, const NebulaView &view, int x0, int y0, int x1, int y1, NebulaRender &out,
                     double featherFraction = 0.0, std::string *err = nullptr, bool borderSurface = false);

    // Every layer on a rectangle, as electrons per pixel per second per band.
    struct CompositeParams
    {
        int x0 = 0, y0 = 0, x1 = 0, y1 = 0;      // the rectangle (it may reach outside the sensor: a margin)
        int bands = 1;
        double k[kNebulaLines][3] = {};          // electrons / px / s per Rayleigh: [line][band]
        std::vector<int> use;                    // layer indices (any order); underlay faces among them are drawn first
        std::vector<double> gain;                // per entry of `use`: a transmission (empty = 1)
        // Each line's background comes off a layer (it holds its field's diffuse sky): its border-match surface
        // when an underlay face is in `use` with a gain above 0, else background_R. Nothing comes off the underlay.
        bool subtractBackground = true;
        double featherFraction = 0.05;           // the edge fades over this fraction of the layer's shorter side
        bool pixelSolidAngle = true;             // x cos^3 of the field angle: a pixel off the axis sees less sky
    };
    struct CompositeLayer
    {
        int layer = -1;
        int x0 = 0, y0 = 0, x1 = 0, y1 = 0;      // its box in the rectangle (empty: it touched nothing)
        double electrons[3] = {0, 0, 0};         // what it put in per second per band, before any finer layer covered it
        int bin = 1, samples = 1;
        double ms = 0.0;                         // its renders and blends, wall time
        int px = 0;                              // the pixels of its box (per line)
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
    // Per line: the underlay's faces (absolute), then the layers coarsest first, out = out (1 - alpha) +
    // (R - background) gain alpha with alpha = coverage x feather; then planes[b] += k[line][b] x that. Lines with
    // no response in any band are not opened.
    bool composite(const NebulaView &view, const CompositeParams &p, Composite &out, std::string *err = nullptr);
    // The rectangle [x0, x1) x [y0, y1) (given: the bounds to cut to) cut to a layer's footprint in a view (what
    // composite gives that layer); x1 <= x0 when it misses.
    void box(int layer, const NebulaView &view, int &x0, int &y0, int &x1, int &y1) const;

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
    int layerCount_ = 0;
    std::string underlayName_;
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
