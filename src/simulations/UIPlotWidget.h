#pragma once
#include "../UIRenderer.h"
#include <vector>
#include <string>
#include <functional>
#include <cstdint>

struct PlotCornerAction {
    const char* idSuffix = nullptr;
    const char* tip      = nullptr;
    const char* label    = nullptr; // optional text (shown if iconIdx < 0, or alongside icon if short)
    int         iconIdx  = -1;      // >= 0 draws icon from UIRenderer atlas
    bool        active   = false;
    bool        enabled  = true;
    bool        clicked  = false;   // output: true on frame clicked
};

struct PlotWidgetIcons {
    int zoomIn    = -1;
    int zoomOut   = -1;
    int resetView = -1;
};

struct PlotViewState {
    // Active viewport in data coordinates.
    double xMin = 0.0, xMax = 1.0;
    double y0Min = 0.0, y0Max = 1.0;
    double y1Min = 0.0, y1Max = 1.0;
    bool   zoomed = false;

    // Fit extents from last build (used for reset & soft pan clamping).
    double fitXMin = 0.0, fitXMax = 1.0;
    double fitY0Min = 0.0, fitY0Max = 1.0;
    double fitY1Min = 0.0, fitY1Max = 1.0;
    uint64_t domainSignature = 0; // if changed by caller, auto-resets zoom

    // Interactive state.
    uint64_t hiddenMask    = 0;
    int      legendHover   = -1;
    bool     canvasHovered = false;
    bool     overlayHovered = false;
    uint32_t cornerHovMask = 0;

    // Pan / box-zoom / ref-line drag state.
    bool   panning = false;
    float  panStartMx = 0.0f, panStartMy = 0.0f;
    double panStartX0 = 0.0, panStartX1 = 1.0;
    double panStartY0 = 0.0, panStartY1 = 1.0;
    double panStartY10 = 0.0, panStartY11 = 1.0;

    bool   boxZooming = false;
    float  boxStartX = 0.0f, boxStartY = 0.0f;

    int    dragRefIdx = -1;
    int    hoverRefIdx = -1;
    double hoverDataX = 0.0;
    bool   hasHover = false;

    // Retained draw buffers (must outlive buildUI until UIRenderer::record()).
    UIPlotCanvas                  canvas{};
    std::vector<UIPlotSeriesV2>   series;
    std::vector<UIPlotBand>       bands;
    std::vector<UIPlotRefLine>    refLines;
    std::vector<UIPlotReadoutItem> readouts;
    char                          hoverHeaderBuf[64]{};
    char                          readoutValBuf[12][48]{};
    std::string                   legendBuf[12];

    void reset() {
        zoomed = false;
        xMin = fitXMin; xMax = fitXMax;
        y0Min = fitY0Min; y0Max = fitY0Max;
        y1Min = fitY1Min; y1Max = fitY1Max;
        panning = false;
        boxZooming = false;
    }

    void zoomBy(double factor, double anchorFracX, double anchorFracY, bool doX, bool doY);
};

struct PlotWidgetConfig {
    const char*    idKey = "Plot";
    int16_t        zIndex = 10;
    float          fontSize = 10.0f;      // already fs()-scaled
    float          fixedHeight = 0.0f;    // 0 = CLAY_SIZING_GROW(0)
    float          padL = 44.0f;
    float          padR = 10.0f;
    float          padT = 8.0f;
    float          padB = 22.0f;

    double         fitXMin = 0.0, fitXMax = 1.0;
    double         fitY0Min = 0.0, fitY0Max = 1.0;
    double         fitY1Min = 0.0, fitY1Max = 1.0;
    uint64_t       domainSignature = 0;   // optional hash of mode/pass to auto-reset zoom on switch

    UIPlotTickFmt  xFmt = UIPlotTickFmt::AutoNumber;
    UIPlotTickFmt  y0Fmt = UIPlotTickFmt::AutoNumber;
    UIPlotTickFmt  y1Fmt = UIPlotTickFmt::AutoNumber;
    bool           y0Inverted = false;
    bool           y1Enabled = false;
    bool           y1Inverted = false;
    const char*    y0Title = nullptr;
    const char*    y1Title = nullptr;
    glm::vec4      y0TitleColor{0.0f};       // a == 0 -> Pal::textDim
    glm::vec4      y1TitleColor{0.0f};

    bool           allowZoomX = true;
    bool           allowZoomY = true;
    bool           showZoomControls = true;
    bool           showLegend = false;
    const char*    emptyMessage = nullptr;

    PlotWidgetIcons   icons{};
    PlotCornerAction* cornerActions = nullptr;
    int               cornerActionCount = 0;

    // Optional callback when user drags a draggable reference line: (refIndex, newDataPos).
    std::function<void(int, double)> onRefDrag;
    // Optional custom hover readout builder: if set, replaces automatic per-series readout.
    std::function<void(double hoverX, PlotViewState& st)> customReadout;
    // Optional sound feedback hooks (match SatelliteSim's sndClick / sndRollover without tight coupling).
    std::function<void(bool hovered, bool clicked)> onButtonInteract;
};

// Declares a generalized interactive plot (canvas + optional clickable legend + translucent corner controls).
// Populate state.series / state.bands / state.refLines BEFORE calling this.
void buildPlotWidget(const UIInput& inp, UIRenderer& ui, PlotViewState& state, const PlotWidgetConfig& cfg);
