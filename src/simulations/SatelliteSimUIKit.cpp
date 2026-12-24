// SatelliteSimUIKit.cpp — standardized data readout & control primitives (2026-12-11).
// Replaces ad-hoc boxed stat tiles, button-soup filter strips, and hand-rolled tables across
// Trace, Satellite Light Statistics, Satellite Info, Kessler Tracker, and secondary windows.
#include "SatelliteSim.h"
#include "clay.h"
#include "UIPalette.h"
#include "UIKitTypes.h"
#include <algorithm>
#include <cstring>

namespace
{
Clay_String mkCs(const char *s)
{
    return s ? Clay_String{false, (int32_t)std::strlen(s), s} : Clay_String{false, 0, ""};
}
} // namespace

// ─── uiMetricStrip ───────────────────────────────────────────────────────────
// Borderless typographic strip for key readouts. Interactive items get a subtle hover
// background and a small downward chevron so clickable controls are visually unmistakable.
int SatelliteSim::uiMetricStrip(const UIInput &inp, UIRenderer &ui, const char *key,
                                const UIMetricItem *items, int count)
{
    int clicked = -1;
    if (!items || count <= 0)
        return -1;
    const Clay_String ks = mkCs(key);
    const float chevSz = std::max(9.0f, (float)fs(9));

    CLAY(CLAY_SIDI(ks, 0u), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                        .padding = {2, 2, 2, 4},
                                        .childGap = 0,
                                        .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                        .layoutDirection = CLAY_LEFT_TO_RIGHT}})
    {
        for (int i = 0; i < count; ++i)
        {
            const UIMetricItem &m = items[i];
            if (i > 0)
            {
                CLAY(CLAY_SIDI(ks, 500u + (uint32_t)i),
                     {.layout = {.sizing = {CLAY_SIZING_FIXED(1), CLAY_SIZING_FIXED((float)fs(24))}},
                      .backgroundColor = Pal::metricDivider}) {}
            }
            const Clay_ElementId id = CLAY_SIDI(ks, 10u + (uint32_t)i);
            const bool hovPrev = m.interactive && uiHov_[id.id];
            CLAY(id, {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(m.interactive ? touchMin(0.0f) : 0.0f)},
                                 .padding = {(uint16_t)(i == 0 ? 4 : 8), 6, 3, 3},
                                 .childGap = 1,
                                 .layoutDirection = CLAY_TOP_TO_BOTTOM},
                      .backgroundColor = hovPrev ? Pal::ghostHover : Clay_Color{0, 0, 0, 0},
                      .cornerRadius = CLAY_CORNER_RADIUS(4),
                      .clip = {.horizontal = true}})
            {
                const bool h = Clay_Hovered();
                if (m.interactive)
                {
                    uiHovRoll(id.id, h);
                    sndClick(h, inp.lmbPressed);
                    if (h && inp.lmbPressed)
                        clicked = i;
                }
                if (m.tip && *m.tip)
                    ui.tooltip(inp, h, m.tip, fs(11));

                // Label row (optional colored series dot + muted label + optional chevron).
                CLAY(CLAY_SIDI(ks, 100u + (uint32_t)i),
                     {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                 .childGap = 4,
                                 .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                 .layoutDirection = CLAY_LEFT_TO_RIGHT}})
                {
                    if (m.dotColor.a > 0.5f)
                    {
                        CLAY(CLAY_SIDI(ks, 200u + (uint32_t)i),
                             {.layout = {.sizing = {CLAY_SIZING_FIXED(6), CLAY_SIZING_FIXED(6)}},
                              .backgroundColor = m.dotColor,
                              .cornerRadius = CLAY_CORNER_RADIUS(3)}) {}
                    }
                    if (m.label && *m.label)
                    {
                        CLAY_TEXT(mkCs(m.label),
                                  CLAY_TEXT_CONFIG({.textColor = Pal::textDim,
                                                    .fontSize = fs(10),
                                                    .wrapMode = CLAY_TEXT_WRAP_NONE}));
                    }
                    if (m.interactive)
                    {
                        CLAY(CLAY_SIDI(ks, 300u + (uint32_t)i),
                             {.layout = {.sizing = {CLAY_SIZING_FIXED(chevSz), CLAY_SIZING_FIXED(chevSz)}},
                              .image = {.imageData = (void *)(intptr_t)(kUiIconChevronDown + 1)}}) {}
                    }
                }

                // Primary tabular value + optional secondary sub-value / delta on the same baseline.
                CLAY(CLAY_SIDI(ks, 400u + (uint32_t)i),
                     {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                 .childGap = (uint16_t)(phoneNarrow() ? 0 : 5),
                                 .childAlignment = {.y = CLAY_ALIGN_Y_BOTTOM},
                                 .layoutDirection = phoneNarrow() ? CLAY_TOP_TO_BOTTOM : CLAY_LEFT_TO_RIGHT}})
                {
                    CLAY_TEXT(mkCs(m.value ? m.value : "-"),
                              CLAY_TEXT_CONFIG({.textColor = m.valueColor,
                                                .fontId = m.useTabular ? ui.tabularFontId() : ui.defaultFontId(),
                                                .fontSize = fs(15),
                                                .wrapMode = CLAY_TEXT_WRAP_NONE}));
                    if (m.subValue && *m.subValue)
                    {
                        CLAY_TEXT(mkCs(m.subValue),
                                  CLAY_TEXT_CONFIG({.textColor = m.subColor,
                                                    .fontId = ui.tabularFontId(),
                                                    .fontSize = fs(10),
                                                    .wrapMode = CLAY_TEXT_WRAP_NONE}));
                    }
                }
            }
        }
    }
    return clicked;
}

// ─── uiTabs ──────────────────────────────────────────────────────────────────
// Clean underline tab bar: text tabs with a 2 px accent rule under the active tab.
int SatelliteSim::uiTabs(const UIInput &inp, UIRenderer &ui, const char *key,
                         const char *const *labels, int count, int activeIdx,
                         const std::function<void()> &trailing)
{
    (void)ui;
    int picked = -1;
    const Clay_String ks = mkCs(key);
    CLAY(CLAY_SIDI(ks, 900u),
         {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                     .childGap = 2,
                     .childAlignment = {.y = CLAY_ALIGN_Y_BOTTOM},
                     .layoutDirection = CLAY_LEFT_TO_RIGHT},
          .border = {.color = Pal::tableDivider, .width = {.bottom = 1}}})
    {
        for (int i = 0; i < count; ++i)
        {
            const bool active = (i == activeIdx);
            const Clay_ElementId id = CLAY_SIDI(ks, (uint32_t)i);
            const bool hovPrev = uiHov_[id.id];
            CLAY(id, {.layout = {.sizing = {CLAY_SIZING_FIT(touchMin(0.0f)), CLAY_SIZING_FIT(touchMin(0.0f))},
                                 .padding = {8, 8, 4, 5},
                                 .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER}},
                      .border = {.color = active ? Pal::tabUnderline : Clay_Color{0, 0, 0, 0},
                                 .width = {.bottom = (uint16_t)(active ? 2 : 0)}}})
            {
                const bool h = Clay_Hovered();
                uiHovRoll(id.id, h);
                sndClick(h, inp.lmbPressed);
                if (h && inp.lmbPressed)
                    picked = i;
                CLAY_TEXT(mkCs(labels[i]),
                          CLAY_TEXT_CONFIG({.textColor = active ? Pal::textBright : (hovPrev ? Pal::textPrimary : Pal::textDim),
                                            .fontSize = fs(11),
                                            .wrapMode = CLAY_TEXT_WRAP_NONE}));
            }
        }
        if (trailing)
        {
            CLAY(CLAY_SIDI(ks, 950u), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1)}}}) {}
            CLAY(CLAY_SIDI(ks, 951u), {.layout = {.sizing = {CLAY_SIZING_FIT(0), CLAY_SIZING_FIT(0)},
                                                  .padding = {0, 0, 0, 3},
                                                  .childGap = 4,
                                                  .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                                  .layoutDirection = CLAY_LEFT_TO_RIGHT}})
            {
                trailing();
            }
        }
    }
    return picked;
}

// ─── uiSegmented ─────────────────────────────────────────────────────────────
// Shared dark inset track containing mutually exclusive segments with one lit pill.
int SatelliteSim::uiSegmented(const UIInput &inp, UIRenderer &ui, const char *key,
                              const char *const *labels, const char *const *tips, int count, int activeIdx)
{
    int picked = -1;
    const Clay_String ks = mkCs(key);
    const float hPx = touchMin(std::max(18.0f, (float)fs(18)));
    CLAY(CLAY_SIDI(ks, 800u),
         {.layout = {.sizing = {CLAY_SIZING_FIT(0), CLAY_SIZING_FIT(0)},
                     .padding = {2, 2, 2, 2},
                     .childGap = 1,
                     .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                     .layoutDirection = CLAY_LEFT_TO_RIGHT},
          .backgroundColor = Pal::segTrack,
          .cornerRadius = CLAY_CORNER_RADIUS(4),
          .border = {.color = Pal::tableDivider, .width = CLAY_BORDER_ALL(1)}})
    {
        for (int i = 0; i < count; ++i)
        {
            const bool active = (i == activeIdx);
            const Clay_ElementId id = CLAY_SIDI(ks, (uint32_t)i);
            const bool hovPrev = uiHov_[id.id];
            const Clay_Color bg = active ? Pal::segActive : (hovPrev ? Pal::ghostHover : Clay_Color{0, 0, 0, 0});
            CLAY(id, {.layout = {.sizing = {CLAY_SIZING_FIT(touchMin(0.0f)), CLAY_SIZING_FIXED(hPx)},
                                 .padding = {7, 7, 0, 0},
                                 .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER}},
                      .backgroundColor = bg,
                      .cornerRadius = CLAY_CORNER_RADIUS(3)})
            {
                const bool h = Clay_Hovered();
                uiHovRoll(id.id, h);
                sndClick(h, inp.lmbPressed);
                if (h && inp.lmbPressed)
                    picked = i;
                if (tips && tips[i] && *tips[i])
                    ui.tooltip(inp, h, tips[i], fs(11));
                CLAY_TEXT(mkCs(labels[i]),
                          CLAY_TEXT_CONFIG({.textColor = active ? Pal::textBright : (hovPrev ? Pal::textPrimary : Pal::textDim),
                                            .fontSize = fs(10),
                                            .wrapMode = CLAY_TEXT_WRAP_NONE}));
            }
        }
    }
    return picked;
}

// ─── uiTableHeader ───────────────────────────────────────────────────────────
int SatelliteSim::uiTableHeader(const UIInput &inp, UIRenderer &ui, const char *key,
                                const UITableColumn *cols, int colCount,
                                int sortCol, bool sortAsc, bool leadSwatchSpace)
{
    (void)ui;
    int clickedCol = -1;
    const Clay_String ks = mkCs(key);
    CLAY(CLAY_SIDI(ks, 0u),
         {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                     .padding = {6, 6, 3, 4},
                     .childGap = 6,
                     .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                     .layoutDirection = CLAY_LEFT_TO_RIGHT},
          .backgroundColor = Pal::tableHeaderBg,
          .border = {.color = Pal::tableDivider, .width = {.bottom = 1}}})
    {
        if (leadSwatchSpace)
        {
            CLAY(CLAY_SIDI(ks, 900u), {.layout = {.sizing = {CLAY_SIZING_FIXED(8), CLAY_SIZING_FIXED(1)}}}) {}
        }
        for (int c = 0; c < colCount; ++c)
        {
            const UITableColumn &col = cols[c];
            const Clay_ElementId cid = CLAY_SIDI(ks, 10u + (uint32_t)c);
            const bool hovPrev = col.sortable && uiHov_[cid.id];
            const Clay_SizingAxis wx = (col.width > 0.0f) ? CLAY_SIZING_FIXED(col.width) : CLAY_SIZING_GROW(0);
            CLAY(cid, {.layout = {.sizing = {wx, CLAY_SIZING_FIT(col.sortable ? touchMin(0.0f) : 0.0f)},
                                  .childGap = 3,
                                  .childAlignment = {.x = col.alignRight ? CLAY_ALIGN_X_RIGHT : CLAY_ALIGN_X_LEFT,
                                                     .y = CLAY_ALIGN_Y_CENTER},
                                  .layoutDirection = CLAY_LEFT_TO_RIGHT}})
            {
                if (col.sortable)
                {
                    const bool h = Clay_Hovered();
                    uiHovRoll(cid.id, h);
                    sndClick(h, inp.lmbPressed);
                    if (h && inp.lmbPressed)
                        clickedCol = c;
                }
                const char *title = col.title ? col.title : "";
                if (sortCol == c)
                    title = uiKitStr("%s %s", title, sortAsc ? "^" : "v");
                CLAY_TEXT(mkCs(title),
                          CLAY_TEXT_CONFIG({.textColor = (sortCol == c || hovPrev) ? Pal::textPrimary : Pal::textDim,
                                            .fontSize = fs(10),
                                            .wrapMode = CLAY_TEXT_WRAP_NONE}));
            }
        }
    }
    return clickedCol;
}

// ─── uiTableRow ──────────────────────────────────────────────────────────────
bool SatelliteSim::uiTableRow(const UIInput &inp, UIRenderer &ui, const char *key, int rowIdx,
                              const UITableColumn *cols, const UITableCell *cells, int colCount,
                              const UITableRowOpts *optsPtr, const std::function<void()> &trailing)
{
    static const UITableRowOpts kDefaultOpts{};
    const UITableRowOpts &opts = optsPtr ? *optsPtr : kDefaultOpts;
    bool clicked = false;
    const Clay_String ks = mkCs(key);
    const Clay_ElementId rid = CLAY_SIDI(ks, (uint32_t)rowIdx);
    const bool hovPrev = opts.clickable && uiHov_[rid.id];
    const Clay_Color bg = opts.highlighted ? Pal::rowHighlight
                        : opts.selected    ? Pal::cardBgSel
                        : hovPrev          ? Pal::ghostHover
                        : ((rowIdx & 1)    ? Pal::rowStripe : Clay_Color{0, 0, 0, 0});

    CLAY(rid, {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(opts.clickable ? touchMin(0.0f) : 0.0f)},
                          .padding = {6, 6, 3, 3},
                          .childGap = 6,
                          .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                          .layoutDirection = CLAY_LEFT_TO_RIGHT},
               .backgroundColor = bg,
               .cornerRadius = CLAY_CORNER_RADIUS(3)})
    {
        const bool h = Clay_Hovered();
        if (opts.clickable)
        {
            uiHovRoll(rid.id, h);
            sndClick(h, inp.lmbPressed);
            if (h && inp.lmbPressed)
                clicked = true;
        }
        if (h)
        {
            if (opts.tipRows && opts.tipRowCount > 0)
                ui.tooltipKV(inp, true, opts.tipTitle, opts.tipRows, opts.tipRowCount, fs(10));
            else if (opts.tip && *opts.tip)
                ui.tooltip(inp, true, opts.tip, fs(11));
        }

        if (opts.hasSwatch)
        {
            CLAY(CLAY_SIDI(ks, 100000u + (uint32_t)rowIdx),
                 {.layout = {.sizing = {CLAY_SIZING_FIXED(8), CLAY_SIZING_FIXED(8)}},
                  .backgroundColor = opts.swatchColor,
                  .cornerRadius = CLAY_CORNER_RADIUS(2)}) {}
        }

        for (int c = 0; c < colCount; ++c)
        {
            const UITableColumn &col = cols[c];
            const UITableCell &cell = cells[c];
            const Clay_SizingAxis wx = (col.width > 0.0f) ? CLAY_SIZING_FIXED(col.width) : CLAY_SIZING_GROW(0);
            const uint32_t cellId = 200000u + (uint32_t)rowIdx * 32u + (uint32_t)c;
            const Clay_Color colTxt = (cell.color.a > 0.5f) ? cell.color : (cell.dim ? Pal::textDim : Pal::textPrimary);

            if (cell.barFrac >= 0.0f)
            {
                CLAY(CLAY_SIDI(ks, cellId),
                     {.layout = {.sizing = {wx, CLAY_SIZING_FIT(0)},
                                 .childGap = 2,
                                 .layoutDirection = CLAY_TOP_TO_BOTTOM}})
                {
                    if (cell.text && *cell.text)
                    {
                        CLAY_TEXT(mkCs(cell.text),
                                  CLAY_TEXT_CONFIG({.textColor = colTxt,
                                                    .fontId = col.tabular ? ui.tabularFontId() : ui.defaultFontId(),
                                                    .fontSize = fs(11),
                                                    .wrapMode = CLAY_TEXT_WRAP_NONE}));
                    }
                    const float frac = std::clamp(cell.barFrac, 0.0f, 1.0f);
                    CLAY(CLAY_SIDI(ks, cellId + 16u),
                         {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(3)},
                                     .layoutDirection = CLAY_LEFT_TO_RIGHT},
                          .backgroundColor = Pal::trackBg,
                          .cornerRadius = CLAY_CORNER_RADIUS(1)})
                    {
                        if (frac > 0.002f)
                        {
                            CLAY(CLAY_SIDI(ks, cellId + 24u),
                                 {.layout = {.sizing = {CLAY_SIZING_PERCENT(frac), CLAY_SIZING_FIXED(3)}},
                                  .backgroundColor = cell.barColor,
                                  .cornerRadius = CLAY_CORNER_RADIUS(1)}) {}
                        }
                    }
                }
            }
            else
            {
                CLAY(CLAY_SIDI(ks, cellId),
                     {.layout = {.sizing = {wx, CLAY_SIZING_FIT(0)},
                                 .childAlignment = {.x = col.alignRight ? CLAY_ALIGN_X_RIGHT : CLAY_ALIGN_X_LEFT}}})
                {
                    CLAY_TEXT(mkCs(cell.text ? cell.text : ""),
                              CLAY_TEXT_CONFIG({.textColor = colTxt,
                                                .fontId = col.tabular ? ui.tabularFontId() : ui.defaultFontId(),
                                                .fontSize = fs(col.alignRight ? 10.5f : 11.0f),
                                                .wrapMode = CLAY_TEXT_WRAP_NONE}));
                }
            }
        }

        if (trailing)
            trailing();
    }
    return clicked;
}

// ─── uiDataList ──────────────────────────────────────────────────────────────
// Standardized key-value readout sheet with right-aligned tabular values (1-col or compact 2-col).
void SatelliteSim::uiDataList(const char *key, int baseIdx, const UIDataRow *rows, int rowCount, bool twoCol)
{
    if (!rows || rowCount <= 0)
        return;
    const Clay_String ks = mkCs(key);
    auto emitRow = [&](int i, bool compact) {
        const UIDataRow &r = rows[i];
        const Clay_Color vc = (r.valueColor.a > 0.5f) ? r.valueColor : Pal::volValue;
        const uint32_t rid = (uint32_t)(baseIdx + i) * 4u;
        CLAY(CLAY_SIDI(ks, rid),
             {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                         .padding = {2, 2, 2, 2},
                         .childGap = 8,
                         .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                         .layoutDirection = CLAY_LEFT_TO_RIGHT}})
        {
            if (r.label && *r.label)
            {
                CLAY_TEXT(mkCs(r.label),
                          CLAY_TEXT_CONFIG({.textColor = Pal::textDim,
                                            .fontSize = fs(10.5f),
                                            .wrapMode = CLAY_TEXT_WRAP_NONE}));
            }
            if (!r.wrapValue)
            {
                CLAY(CLAY_SIDI(ks, rid + 1u), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1)}}}) {}
            }
            if (r.dotColor.a > 0.5f)
            {
                CLAY(CLAY_SIDI(ks, rid + 2u),
                     {.layout = {.sizing = {CLAY_SIZING_FIXED(6), CLAY_SIZING_FIXED(6)}},
                      .backgroundColor = r.dotColor,
                      .cornerRadius = CLAY_CORNER_RADIUS(3)}) {}
            }
            CLAY(CLAY_SIDI(ks, rid + 3u),
                 {.layout = {.sizing = {r.wrapValue ? CLAY_SIZING_GROW(0) : CLAY_SIZING_FIT(0), CLAY_SIZING_FIT(0)},
                             .childAlignment = {.x = r.wrapValue ? CLAY_ALIGN_X_LEFT : CLAY_ALIGN_X_RIGHT}}})
            {
                CLAY_TEXT(mkCs(r.value ? r.value : "-"),
                          CLAY_TEXT_CONFIG({.textColor = vc,
                                            .fontId = r.tabular ? (uint16_t)1 : (uint16_t)0,
                                            .fontSize = fs(compact ? 10.5f : 11.0f),
                                            .wrapMode = r.wrapValue ? CLAY_TEXT_WRAP_WORDS : CLAY_TEXT_WRAP_NONE}));
            }
        }
    };

    if (!twoCol)
    {
        for (int i = 0; i < rowCount; ++i)
            emitRow(i, false);
        return;
    }

    for (int i = 0; i < rowCount; i += 2)
    {
        const bool pair = (i + 1 < rowCount) && !rows[i].wrapValue && !rows[i + 1].wrapValue;
        if (!pair)
        {
            emitRow(i, false);
            if (i + 1 < rowCount)
                emitRow(i + 1, false);
            continue;
        }
        CLAY(CLAY_SIDI(ks, 50000u + (uint32_t)(baseIdx + i)),
             {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                         .childGap = 14,
                         .layoutDirection = CLAY_LEFT_TO_RIGHT}})
        {
            emitRow(i, true);
            emitRow(i + 1, true);
        }
    }
}

// ─── uiGroup ─────────────────────────────────────────────────────────────────
// Quiet chevron-collapsible group: subtle hairline top border, 10 px chevron icon,
// clean title-case header (no heavy button box).
void SatelliteSim::uiGroup(const UIInput &inp, const char *hdrKey, int idx, const char *title, bool &open,
                           const std::function<void()> &body)
{
    const Clay_String ks = mkCs(hdrKey);
    const Clay_ElementId hid = CLAY_SIDI(ks, (uint32_t)idx);
    const bool hovPrev = uiHov_[hid.id];
    const float chevSz = std::max(10.0f, (float)fs(10));

    CLAY(hid, {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(touchMin(0.0f))},
                          .padding = {4, 6, 5, 4},
                          .childGap = 6,
                          .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                          .layoutDirection = CLAY_LEFT_TO_RIGHT},
               .backgroundColor = hovPrev ? Pal::ghostHover : Clay_Color{0, 0, 0, 0},
               .cornerRadius = CLAY_CORNER_RADIUS(3),
               .border = {.color = Pal::tableDivider, .width = {.top = 1}}})
    {
        const bool h = Clay_Hovered();
        uiHovRoll(hid.id, h);
        sndClick(h, inp.lmbPressed);
        if (h && inp.lmbPressed)
            open = !open;
        CLAY(CLAY_SIDI(ks, 60000u + (uint32_t)idx),
             {.layout = {.sizing = {CLAY_SIZING_FIXED(chevSz), CLAY_SIZING_FIXED(chevSz)}},
              .image = {.imageData = (void *)(intptr_t)((open ? kUiIconChevronDown : kUiIconChevronRight) + 1)}}) {}
        CLAY_TEXT(mkCs(title),
                  CLAY_TEXT_CONFIG({.textColor = (open || hovPrev) ? Pal::textPrimary : Pal::textDim,
                                    .fontSize = fs(11),
                                    .wrapMode = CLAY_TEXT_WRAP_NONE}));
    }
    if (!open)
        return;
    CLAY(CLAY_SIDI(ks, 70000u + (uint32_t)idx),
         {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                     .padding = {6, 4, 2, 6},
                     .childGap = 2,
                     .layoutDirection = CLAY_TOP_TO_BOTTOM}})
    {
        body();
    }
}
