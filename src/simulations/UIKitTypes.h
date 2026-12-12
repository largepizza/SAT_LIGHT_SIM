#pragma once
#include "clay.h"
#include "UIRenderer.h"
#include <functional>

// ── Standardized Data Readout Kit Types ──────────────────────────────────────

struct UIMetricItem {
    const char* label     = nullptr;
    const char* value     = nullptr;
    const char* subValue  = nullptr;       // optional quiet delta / secondary note beside value (e.g. "+12", "02:14 UTC")
    const char* tip       = nullptr;
    Clay_Color  valueColor{225, 225, 232, 255};
    Clay_Color  subColor{130, 130, 138, 210};
    Clay_Color  dotColor{0, 0, 0, 0};      // alpha > 0 draws a small colored series dot beside label
    bool        interactive = false;       // true -> draws subtle hover pill + dropdown chevron
    bool        useTabular  = true;        // fixed-width digits (fontId 1)
};

struct UITableColumn {
    const char* title     = nullptr;
    float       width     = 0.0f;          // 0 = GROW, >0 = FIXED px (scaled by caller or fs-based)
    bool        alignRight = false;
    bool        tabular   = false;         // uses tabularFontId() for crisp vertical numeric alignment
    bool        sortable  = false;
};

struct UITableCell {
    const char* text      = nullptr;
    Clay_Color  color{0, 0, 0, 0};         // alpha == 0 uses default (Pal::textPrimary / Pal::textDim)
    float       barFrac   = -1.0f;         // >= 0 draws a sleek 3 px proportional bar underneath text
    Clay_Color  barColor{95, 195, 255, 140};
    bool        dim       = false;
};

struct UITableRowOpts {
    bool               selected    = false;
    bool               highlighted = false;
    bool               clickable   = false;
    bool               hasSwatch   = false;
    Clay_Color         swatchColor{255, 255, 255, 255};
    const char*        tip         = nullptr;
    const char*        tipTitle    = nullptr;
    const UITooltipRow* tipRows    = nullptr;
    int                tipRowCount = 0;
};

struct UIDataRow {
    const char* label     = nullptr;
    const char* value     = nullptr;
    Clay_Color  valueColor{0, 0, 0, 0};    // alpha == 0 -> Pal::volValue
    Clay_Color  dotColor{0, 0, 0, 0};      // alpha > 0 -> inline status dot before value
    bool        tabular   = true;
    bool        wrapValue = false;
};
