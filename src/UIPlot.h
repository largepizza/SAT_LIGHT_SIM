#pragma once
#include <glm/glm.hpp>
#include <cstdint>

// ── Structured multi-line tooltip row ─────────────────────────────────────────
struct UITooltipRow {
    const char* label = nullptr;
    const char* value = nullptr;
    glm::vec4   valueColor{0.85f, 0.85f, 0.88f, 1.0f};
    bool        useCustomColor = false;
};

// ── Generalized Plot Canvas (Clay CUSTOM element, magic 'PLT2') ───────────────
// Renders anti-aliased curves, dashed lines, gradient area fills, rounded-top
// histogram bars, shaded bands, inline-labeled reference lines, hardware-scissored
// zoom/pan viewports, dynamically computed nice ticks, and a zero-lag crosshair
// readout card directly inside UIRenderer::record().
enum class UIPlotSeriesStyle : uint8_t {
    Line = 0,
    Step = 1,
    Bars = 2,
    Scatter = 3,
};

enum class UIPlotTickFmt : uint8_t {
    AutoNumber = 0, // compact adaptive decimals (120, 4.5, 0.02)
    Integer    = 1, // whole numbers (0, 50, 100)
    Mag        = 2, // apparent magnitude (+2, 0, -2 or 1.5)
    Deg        = 3, // degrees (90d, -12d)
    Percent    = 4, // percentage (10%, 2.5%)
    UtcTime    = 5, // J2000 seconds -> HH:MM (or HH:MM:SS when zoomed)
    LocalSolar = 6, // seconds offset from local midnight (-43200..+43200 -> 12:00..00:00..12:00)
    Days       = 7, // elapsed days (d+0, d+30)
};

struct UIPlotSeriesV2 {
    const double*     x = nullptr;          // data-space X (double so J2000 seconds stay exact)
    const float*      y = nullptr;          // data-space Y (NaN breaks line)
    int               count = 0;
    const char*       name = nullptr;       // shown in hover readout card
    const char*       unit = nullptr;       // optional suffix in hover readout (e.g. "deg", "%")
    glm::vec4         color{1.0f};
    glm::vec4         barDimColor{0.45f, 0.48f, 0.56f, 0.42f}; // used for Bars beyond barSplitX
    double            barSplitX = 1e300;    // bars with x > barSplitX use barDimColor
    float             barWidthData = 0.0f;  // bar width in X data units (0 = auto from spacing)
    float             thickness = 1.8f;     // pixels
    float             dashPeriodPx = 0.0f;  // 0 = solid, >0 = dashed period in px
    float             dashDuty = 0.58f;     // dash on-fraction
    float             fillAlpha = 0.0f;     // >0 = vertical gradient fill from curve to baseline
    uint8_t           yAxis = 0;            // 0 = left Y axis, 1 = right Y axis
    UIPlotSeriesStyle style = UIPlotSeriesStyle::Line;
    bool              visible = true;
    bool              dimmed = false;       // when another series is legend-hovered
    bool              inReadout = true;     // include in crosshair hover readout card
};

struct UIPlotBand {
    double      a = 0.0, b = 0.0;           // data-space interval [a, b]
    glm::vec4   color{0.2f, 0.3f, 0.5f, 0.2f};
    const char* label = nullptr;            // optional quiet label along top edge
    glm::vec4   labelColor{0.7f, 0.75f, 0.85f, 0.65f};
    bool        horizontal = false;         // false = vertical X band, true = horizontal Y0 band
};

struct UIPlotRefLine {
    double      pos = 0.0;                  // data-space X (vertical) or Y (horizontal)
    glm::vec4   color{1.0f, 0.8f, 0.3f, 0.85f};
    float       thickness = 1.25f;
    float       dashPeriodPx = 6.0f;        // 0 = solid
    const char* label = nullptr;            // optional inline pill tag at top/right inside canvas
    uint8_t     yAxis = 0;                  // for horizontal lines: 0 = left, 1 = right
    bool        horizontal = false;
    bool        draggable = false;          // slightly thicker / active accent when hovered
    bool        hovered = false;
};

struct UIPlotAxisSpec {
    double        viewMin = 0.0;
    double        viewMax = 1.0;
    bool          inverted = false;         // true for magnitude (smaller value at top)
    bool          enabled = true;
    UIPlotTickFmt fmt = UIPlotTickFmt::AutoNumber;
    const char*   title = nullptr;
    glm::vec4     titleColor{0.55f, 0.55f, 0.60f, 0.85f};
    glm::vec4     tickColor{0.55f, 0.55f, 0.60f, 0.85f};
};

struct UIPlotReadoutItem {
    const char* label = nullptr;
    const char* value = nullptr;
    glm::vec4   color{1.0f};
    bool        hasSwatch = true;
};

struct UIPlotCanvas {
    static constexpr uint32_t kMagic = 0x504C5432u; // 'PLT2'
    uint32_t magic = kMagic;

    // Inner canvas margins inside the Clay element's bounding box (pixels, already DPI/uiScale scaled).
    float padL = 42.0f;
    float padR = 10.0f;
    float padT = 8.0f;
    float padB = 22.0f;
    float fontSize = 10.0f;

    // Theme-aware colors (supplied from Pal:: so Night red / Navy / Classic / Midnight all work).
    glm::vec4 bgColor{0.01f, 0.01f, 0.02f, 1.0f};
    glm::vec4 borderColor{0.15f, 0.15f, 0.18f, 1.0f};
    glm::vec4 gridColor{1.0f, 1.0f, 1.0f, 0.06f};
    glm::vec4 gridMajorColor{1.0f, 1.0f, 1.0f, 0.11f};
    glm::vec4 axisColor{1.0f, 1.0f, 1.0f, 0.16f};
    glm::vec4 crosshairColor{1.0f, 1.0f, 1.0f, 0.35f};
    glm::vec4 cardBgColor{0.04f, 0.04f, 0.05f, 0.92f};
    glm::vec4 cardBorderColor{1.0f, 1.0f, 1.0f, 0.16f};
    glm::vec4 cardTextColor{0.85f, 0.85f, 0.88f, 1.0f};
    glm::vec4 cardDimColor{0.55f, 0.55f, 0.60f, 0.90f};

    UIPlotAxisSpec xAxis{};
    UIPlotAxisSpec yLeft{};
    UIPlotAxisSpec yRight{.enabled = false};

    const UIPlotBand*     bands = nullptr;
    int                   bandCount = 0;
    const UIPlotRefLine*  refLines = nullptr;
    int                   refLineCount = 0;
    const UIPlotSeriesV2* series = nullptr;
    int                   seriesCount = 0;

    // Optional live hover crosshair & readout card (computed by PlotWidget, rendered at 0-frame lag).
    bool                     hasHover = false;
    double                   hoverX = 0.0;
    float                    hoverScreenY = 0.0f; // normalized 0..1 inside plot height
    const char*              hoverHeader = nullptr;
    const UIPlotReadoutItem* readoutItems = nullptr;
    int                      readoutCount = 0;

    // Optional box-zoom marquee rectangle (in pixels relative to inner plot rect).
    bool  hasBoxZoom = false;
    float boxX0 = 0.0f, boxY0 = 0.0f, boxX1 = 0.0f, boxY1 = 0.0f;

    // Optional centered empty-state message when seriesCount == 0.
    const char* emptyMessage = nullptr;
};
