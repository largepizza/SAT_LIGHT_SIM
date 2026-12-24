#include "UIPlotWidget.h"
#include "../Phone.h"
#include "clay.h"
#include "UIPalette.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace {
inline glm::vec4 clayToVec4(Clay_Color c) {
    return glm::vec4(c.r / 255.0f, c.g / 255.0f, c.b / 255.0f, c.a / 255.0f);
}
void fmtHoverValue(double v, UIPlotTickFmt fmt, const char* unit, char* buf, size_t n) {
    switch (fmt) {
    case UIPlotTickFmt::Integer:
        std::snprintf(buf, n, "%.0f%s", std::round(v), unit ? unit : "");
        return;
    case UIPlotTickFmt::Mag:
        std::snprintf(buf, n, "%.2f%s", v, unit ? unit : "");
        return;
    case UIPlotTickFmt::Deg:
        std::snprintf(buf, n, "%.1fd", v);
        return;
    case UIPlotTickFmt::Percent:
        std::snprintf(buf, n, "%.2f%%", v);
        return;
    case UIPlotTickFmt::UtcTime: {
        // J2000 epoch is 2000-01-01 12:00:00 UTC (+43200 s offset from midnight).
        double sod = std::fmod(v + 43200.0, 86400.0);
        if (sod < 0.0) sod += 86400.0;
        const int tot = (int)std::llround(sod) % 86400;
        std::snprintf(buf, n, "%02d:%02d:%02d UTC", tot / 3600, (tot % 3600) / 60, tot % 60);
        return;
    }
    case UIPlotTickFmt::LocalSolar: {
        double s = std::fmod(v + 86400.0 * 4.0, 86400.0);
        const int tot = (int)std::llround(s) % 86400;
        std::snprintf(buf, n, "%02d:%02d LST", tot / 3600, (tot % 3600) / 60);
        return;
    }
    case UIPlotTickFmt::Days:
        std::snprintf(buf, n, "Day %.1f", v);
        return;
    case UIPlotTickFmt::AutoNumber:
    default: {
        const double av = std::abs(v);
        if (av >= 100.0)     std::snprintf(buf, n, "%.1f%s", v, unit ? unit : "");
        else if (av >= 1.0)  std::snprintf(buf, n, "%.2f%s", v, unit ? unit : "");
        else                 std::snprintf(buf, n, "%.3f%s", v, unit ? unit : "");
        return;
    }
    }
}

bool sampleSeriesX(const UIPlotSeriesV2& ser, double qx, float& outY) {
    if (!ser.x || !ser.y || ser.count <= 0) return false;
    if (ser.count == 1) {
        if (std::isnan(ser.y[0])) return false;
        outY = ser.y[0];
        return true;
    }
    if (ser.x[0] <= ser.x[ser.count - 1]) {
        if (qx < ser.x[0] || qx > ser.x[ser.count - 1]) return false;
        int lo = 0, hi = ser.count - 1;
        while (lo + 1 < hi) {
            int mid = (lo + hi) / 2;
            if (ser.x[mid] <= qx) lo = mid;
            else hi = mid;
        }
        if (ser.style == UIPlotSeriesStyle::Bars || ser.style == UIPlotSeriesStyle::Step) {
            const int pick = (std::abs(qx - ser.x[lo]) <= std::abs(ser.x[hi] - qx)) ? lo : hi;
            if (std::isnan(ser.y[pick])) return false;
            outY = ser.y[pick];
            return true;
        }
        const float y0 = ser.y[lo], y1 = ser.y[hi];
        if (std::isnan(y0) || std::isnan(y1)) return false;
        const double dx = ser.x[hi] - ser.x[lo];
        const float t = (dx > 1e-12) ? (float)std::clamp((qx - ser.x[lo]) / dx, 0.0, 1.0) : 0.0f;
        outY = y0 + (y1 - y0) * t;
        return true;
    }
    int best = -1;
    double bestD = 1e300;
    for (int i = 0; i < ser.count; ++i) {
        if (std::isnan(ser.y[i])) continue;
        const double d = std::abs(ser.x[i] - qx);
        if (d < bestD) { bestD = d; best = i; }
    }
    if (best < 0) return false;
    outY = ser.y[best];
    return true;
}

void clampViewport(double& lo, double& hi, double fitLo, double fitHi) {
    const double fitSpan = std::max(fitHi - fitLo, 1e-9);
    double span = hi - lo;
    if (span >= fitSpan) {
        lo = fitLo;
        hi = fitHi;
        return;
    }
    const double minSpan = fitSpan * 0.005;
    if (span < minSpan) {
        const double mid = 0.5 * (lo + hi);
        lo = mid - minSpan * 0.5;
        hi = mid + minSpan * 0.5;
        span = minSpan;
    }
    if (lo < fitLo) { lo = fitLo; hi = fitLo + span; }
    if (hi > fitHi) { hi = fitHi; lo = fitHi - span; }
}
} // namespace

void PlotViewState::zoomBy(double factor, double anchorFracX, double anchorFracY, bool doX, bool doY) {
    if (doX) {
        const double span = xMax - xMin;
        const double ax = xMin + span * std::clamp(anchorFracX, 0.0, 1.0);
        const double newSpan = span * factor;
        xMin = ax - newSpan * std::clamp(anchorFracX, 0.0, 1.0);
        xMax = xMin + newSpan;
        clampViewport(xMin, xMax, fitXMin, fitXMax);
    }
    if (doY) {
        const double span0 = y0Max - y0Min;
        const double ay0 = y0Min + span0 * std::clamp(anchorFracY, 0.0, 1.0);
        const double newSpan0 = span0 * factor;
        y0Min = ay0 - newSpan0 * std::clamp(anchorFracY, 0.0, 1.0);
        y0Max = y0Min + newSpan0;
        clampViewport(y0Min, y0Max, fitY0Min, fitY0Max);
    }
    const double fitSpanX = std::max(fitXMax - fitXMin, 1e-9);
    const double fitSpanY = std::max(fitY0Max - fitY0Min, 1e-9);
    const bool nearFullX = ((xMax - xMin) >= fitSpanX * 0.995) && std::abs(xMin - fitXMin) <= fitSpanX * 0.005;
    const bool nearFullY = ((y0Max - y0Min) >= fitSpanY * 0.995) && std::abs(y0Min - fitY0Min) <= fitSpanY * 0.005;
    zoomed = !(nearFullX && nearFullY);
    if (!zoomed) reset();
}

void buildPlotWidget(const UIInput& inp, UIRenderer& ui, PlotViewState& st, const PlotWidgetConfig& cfg) {
    // 1. Update fit bounds; reset zoom if domain signature changed or not zoomed.
    st.fitXMin  = cfg.fitXMin;
    st.fitXMax  = (cfg.fitXMax > cfg.fitXMin + 1e-9) ? cfg.fitXMax : cfg.fitXMin + 1.0;
    st.fitY0Min = cfg.fitY0Min;
    st.fitY0Max = (cfg.fitY0Max > cfg.fitY0Min + 1e-9) ? cfg.fitY0Max : cfg.fitY0Min + 1.0;
    st.fitY1Min = cfg.fitY1Min;
    st.fitY1Max = (cfg.fitY1Max > cfg.fitY1Min + 1e-9) ? cfg.fitY1Max : cfg.fitY1Min + 1.0;

    if (cfg.domainSignature != 0 && st.domainSignature != cfg.domainSignature) {
        st.domainSignature = cfg.domainSignature;
        st.reset();
    }
    if (!st.zoomed) {
        st.xMin  = st.fitXMin;  st.xMax  = st.fitXMax;
        st.y0Min = st.fitY0Min; st.y0Max = st.fitY0Max;
        st.y1Min = st.fitY1Min; st.y1Max = st.fitY1Max;
    } else {
        clampViewport(st.xMin, st.xMax, st.fitXMin, st.fitXMax);
        clampViewport(st.y0Min, st.y0Max, st.fitY0Min, st.fitY0Max);
    }

    const Clay_String keyStr{ false, (int32_t)std::strlen(cfg.idKey), cfg.idKey };
    const Clay_ElementId plotId    = CLAY_SIDI(keyStr, 1u);
    const Clay_ElementId overlayId = CLAY_SIDI(keyStr, 2u);

    const Clay_ElementData pd = Clay_GetElementData(plotId);
    const Clay_ElementData od = Clay_GetElementData(overlayId);

    const bool overOverlay = od.found &&
        inp.mouseX >= od.boundingBox.x && inp.mouseX <= od.boundingBox.x + od.boundingBox.width &&
        inp.mouseY >= od.boundingBox.y && inp.mouseY <= od.boundingBox.y + od.boundingBox.height;
    st.overlayHovered = overOverlay;

    st.hasHover = false;
    st.hoverRefIdx = -1;
    st.canvas.hasBoxZoom = false;

    if (pd.found && pd.boundingBox.width > 16.0f && pd.boundingBox.height > 16.0f) {
        if (phone::active() && (cfg.allowZoomX || cfg.allowZoomY)) ui.touchZone(UIRenderer::TouchZone::Slide, pd);
        const float bx = pd.boundingBox.x;
        const float by = pd.boundingBox.y;
        const float bw = pd.boundingBox.width;
        const float bh = pd.boundingBox.height;
        const float ix = bx + cfg.padL;
        const float iy = by + cfg.padT;
        const float iw = std::max(8.0f, bw - cfg.padL - cfg.padR);
        const float ih = std::max(8.0f, bh - cfg.padT - cfg.padB);

        const bool overOuter = inp.mouseX >= bx && inp.mouseX <= bx + bw &&
                               inp.mouseY >= by && inp.mouseY <= by + bh;
        const bool overInner = inp.mouseX >= ix && inp.mouseX <= ix + iw &&
                               inp.mouseY >= iy && inp.mouseY <= iy + ih;
        const bool overYGutter = overOuter && !overInner &&
                                 inp.mouseY >= iy && inp.mouseY <= iy + ih;
        st.canvasHovered = overOuter;

        const float fracX = std::clamp((inp.mouseX - ix) / iw, 0.0f, 1.0f);
        const float fracY = std::clamp((inp.mouseY - iy) / ih, 0.0f, 1.0f);
        const float dataFracY = cfg.y0Inverted ? fracY : (1.0f - fracY);

        // Hold Clay wheel scroll whenever pointer is over a zoomable plot.
        if (overOuter && (cfg.allowZoomX || cfg.allowZoomY))
            ui.holdWheelScroll();

        // Check draggable reference line proximity.
        if (overInner && !overOverlay && !st.panning && !st.boxZooming) {
            for (int r = 0; r < (int)st.refLines.size(); ++r) {
                const UIPlotRefLine& rl = st.refLines[(size_t)r];
                if (!rl.draggable) continue;
                if (!rl.horizontal) {
                    const float rx = ix + (float)((rl.pos - st.xMin) / std::max(st.xMax - st.xMin, 1e-9)) * iw;
                    if (std::abs(inp.mouseX - rx) <= 7.0f) {
                        st.hoverRefIdx = r;
                        break;
                    }
                } else {
                    const double f = (rl.pos - st.y0Min) / std::max(st.y0Max - st.y0Min, 1e-9);
                    const float ry = iy + (float)(cfg.y0Inverted ? f : (1.0 - f)) * ih;
                    if (std::abs(inp.mouseY - ry) <= 7.0f) {
                        st.hoverRefIdx = r;
                        break;
                    }
                }
            }
        }

        // Start drag (draggable ref line > box zoom > pan).
        if (overInner && !overOverlay && inp.lmbPressed) {
            if (st.hoverRefIdx >= 0) {
                st.dragRefIdx = st.hoverRefIdx;
            } else if (inp.shiftDown && (cfg.allowZoomX || cfg.allowZoomY)) {
                st.boxZooming = true;
                st.boxStartX = inp.mouseX - ix;
                st.boxStartY = inp.mouseY - iy;
            } else if (cfg.allowZoomX || cfg.allowZoomY) {
                st.panning = true;
                st.panStartMx = inp.mouseX;
                st.panStartMy = inp.mouseY;
                st.panStartX0 = st.xMin;  st.panStartX1 = st.xMax;
                st.panStartY0 = st.y0Min; st.panStartY1 = st.y0Max;
                st.panStartY10 = st.y1Min; st.panStartY11 = st.y1Max;
            }
        }
        if (overInner && !overOverlay && inp.rmbPressed && (cfg.allowZoomX || cfg.allowZoomY)) {
            st.boxZooming = true;
            st.boxStartX = inp.mouseX - ix;
            st.boxStartY = inp.mouseY - iy;
        }

        // Active draggable ref line update.
        if (st.dragRefIdx >= 0) {
            if (inp.lmbDown && st.dragRefIdx < (int)st.refLines.size()) {
                ui.holdDragScroll();
                const UIPlotRefLine& rl = st.refLines[(size_t)st.dragRefIdx];
                double newVal = rl.pos;
                if (!rl.horizontal)
                    newVal = st.xMin + (st.xMax - st.xMin) * (double)fracX;
                else
                    newVal = st.y0Min + (st.y0Max - st.y0Min) * (double)dataFracY;
                if (cfg.onRefDrag) cfg.onRefDrag(st.dragRefIdx, newVal);
                st.hoverRefIdx = st.dragRefIdx;
            } else {
                st.dragRefIdx = -1;
            }
        }
        // Active box-zoom marquee.
        else if (st.boxZooming) {
            const bool held = inp.rmbDown || inp.lmbDown;
            const float curX = std::clamp(inp.mouseX - ix, 0.0f, iw);
            const float curY = std::clamp(inp.mouseY - iy, 0.0f, ih);
            if (held) {
                ui.holdDragScroll();
                st.canvas.hasBoxZoom = true;
                st.canvas.boxX0 = st.boxStartX; st.canvas.boxY0 = st.boxStartY;
                st.canvas.boxX1 = curX;         st.canvas.boxY1 = curY;
            } else {
                const float dxPx = std::abs(curX - st.boxStartX);
                const float dyPx = std::abs(curY - st.boxStartY);
                if (dxPx >= 10.0f || dyPx >= 10.0f) {
                    if (cfg.allowZoomX && dxPx >= 10.0f) {
                        const double f0 = (double)std::min(st.boxStartX, curX) / (double)iw;
                        const double f1 = (double)std::max(st.boxStartX, curX) / (double)iw;
                        const double nx0 = st.xMin + (st.xMax - st.xMin) * f0;
                        const double nx1 = st.xMin + (st.xMax - st.xMin) * f1;
                        st.xMin = nx0; st.xMax = nx1;
                        clampViewport(st.xMin, st.xMax, st.fitXMin, st.fitXMax);
                        st.zoomed = true;
                    }
                    if (cfg.allowZoomY && dyPx >= 10.0f) {
                        const double fy0 = (double)std::min(st.boxStartY, curY) / (double)ih;
                        const double fy1 = (double)std::max(st.boxStartY, curY) / (double)ih;
                        const double d0 = cfg.y0Inverted ? fy0 : (1.0 - fy1);
                        const double d1 = cfg.y0Inverted ? fy1 : (1.0 - fy0);
                        const double ny0 = st.y0Min + (st.y0Max - st.y0Min) * d0;
                        const double ny1 = st.y0Min + (st.y0Max - st.y0Min) * d1;
                        st.y0Min = ny0; st.y0Max = ny1;
                        clampViewport(st.y0Min, st.y0Max, st.fitY0Min, st.fitY0Max);
                        st.zoomed = true;
                    }
                }
                st.boxZooming = false;
            }
        }
        // Active pan drag.
        else if (st.panning) {
            if (inp.lmbDown) {
                ui.holdDragScroll();
                const float dxPx = inp.mouseX - st.panStartMx;
                const float dyPx = inp.mouseY - st.panStartMy;
                if (st.zoomed && (std::abs(dxPx) > 1.0f || std::abs(dyPx) > 1.0f)) {
                    if (cfg.allowZoomX) {
                        const double dxData = -(double)dxPx / (double)iw * (st.panStartX1 - st.panStartX0);
                        st.xMin = st.panStartX0 + dxData;
                        st.xMax = st.panStartX1 + dxData;
                        clampViewport(st.xMin, st.xMax, st.fitXMin, st.fitXMax);
                    }
                    if (cfg.allowZoomY) {
                        const double sign = cfg.y0Inverted ? -1.0 : 1.0;
                        const double dyData = sign * (double)dyPx / (double)ih * (st.panStartY1 - st.panStartY0);
                        st.y0Min = st.panStartY0 + dyData;
                        st.y0Max = st.panStartY1 + dyData;
                        clampViewport(st.y0Min, st.y0Max, st.fitY0Min, st.fitY0Max);
                    }
                }
            } else {
                st.panning = false;
            }
        }

        // Double-click inside canvas resets view.
        if (overInner && !overOverlay && inp.lmbDoubleClicked && st.zoomed) {
            st.reset();
        }

        // Wheel zoom.
        if (overOuter && !overOverlay && std::abs(inp.scrollY) > 1e-4f && (cfg.allowZoomX || cfg.allowZoomY)) {
            const double factor = std::pow(0.84, (double)inp.scrollY);
            const bool doY = cfg.allowZoomY && (inp.shiftDown || inp.ctrlDown || overYGutter);
            const bool doX = cfg.allowZoomX && (!inp.shiftDown && !overYGutter);
            st.zoomBy(factor, (double)fracX, (double)dataFracY, doX, doY);
        }

        // Live crosshair & readout computation.
        if (overInner && !overOverlay && !st.panning && !st.boxZooming && !st.series.empty()) {
            st.hasHover = true;
            st.hoverDataX = st.xMin + (st.xMax - st.xMin) * (double)fracX;
            st.canvas.hoverScreenY = fracY;
        }
    } else {
        st.canvasHovered = false;
    }

    // Apply legend visibility & dimming flags to series and ref-line hover states.
    for (int i = 0; i < (int)st.series.size(); ++i) {
        st.series[(size_t)i].visible = ((st.hiddenMask & (1ull << (uint32_t)std::min(i, 63))) == 0ull);
        st.series[(size_t)i].dimmed  = (st.legendHover >= 0 && st.legendHover != i);
    }
    for (int r = 0; r < (int)st.refLines.size(); ++r) {
        st.refLines[(size_t)r].hovered = (r == st.hoverRefIdx);
    }

    // Populate crosshair readout card.
    st.readouts.clear();
    st.hoverHeaderBuf[0] = '\0';
    if (st.hasHover) {
        if (cfg.customReadout) {
            cfg.customReadout(st.hoverDataX, st);
        } else {
            fmtHoverValue(st.hoverDataX, cfg.xFmt, nullptr, st.hoverHeaderBuf, sizeof(st.hoverHeaderBuf));
            int outIdx = 0;
            for (int si = 0; si < (int)st.series.size() && outIdx < 12; ++si) {
                const UIPlotSeriesV2& ser = st.series[(size_t)si];
                if (!ser.visible || !ser.inReadout) continue;
                float vy = 0.0f;
                if (!sampleSeriesX(ser, st.hoverDataX, vy)) continue;
                const UIPlotTickFmt yFmt = (ser.yAxis == 1 && cfg.y1Enabled) ? cfg.y1Fmt : cfg.y0Fmt;
                fmtHoverValue((double)vy, yFmt, ser.unit, st.readoutValBuf[outIdx], sizeof(st.readoutValBuf[0]));
                st.readouts.push_back({ ser.name ? ser.name : "", st.readoutValBuf[outIdx], ser.color, true });
                ++outIdx;
            }
        }
    }

    // Fill UIPlotCanvas descriptor.
    UIPlotCanvas& c = st.canvas;
    c.magic = UIPlotCanvas::kMagic;
    c.padL = cfg.padL;
    c.padR = cfg.padR;
    c.padT = cfg.padT;
    c.padB = cfg.padB;
    c.fontSize = cfg.fontSize;

    c.bgColor         = clayToVec4(Pal::plotBg);
    c.borderColor     = clayToVec4(Pal::cardBorder);
    c.gridColor       = clayToVec4(Pal::plotGrid);
    c.gridMajorColor  = clayToVec4(Pal::plotGridMajor);
    c.axisColor       = clayToVec4(Pal::plotAxis);
    c.crosshairColor  = clayToVec4(Pal::plotCrosshair);
    c.cardBgColor     = clayToVec4(Pal::panelSolid);
    c.cardBgColor.a   = 0.94f;
    c.cardBorderColor = clayToVec4(Pal::plotOverlayBorder);
    c.cardTextColor   = clayToVec4(Pal::textBright);
    c.cardDimColor    = clayToVec4(Pal::textDim);

    c.xAxis.viewMin   = st.xMin;
    c.xAxis.viewMax   = st.xMax;
    c.xAxis.inverted  = false;
    c.xAxis.enabled   = true;
    c.xAxis.fmt       = cfg.xFmt;
    c.xAxis.tickColor = clayToVec4(Pal::textDim);

    c.yLeft.viewMin    = st.y0Min;
    c.yLeft.viewMax    = st.y0Max;
    c.yLeft.inverted   = cfg.y0Inverted;
    c.yLeft.enabled    = true;
    c.yLeft.fmt        = cfg.y0Fmt;
    c.yLeft.title      = cfg.y0Title;
    c.yLeft.titleColor = cfg.y0TitleColor.a > 0.0f ? cfg.y0TitleColor : clayToVec4(Pal::textDim);
    c.yLeft.tickColor  = clayToVec4(Pal::textDim);

    c.yRight.viewMin    = st.y1Min;
    c.yRight.viewMax    = st.y1Max;
    c.yRight.inverted   = cfg.y1Inverted;
    c.yRight.enabled    = cfg.y1Enabled;
    c.yRight.fmt        = cfg.y1Fmt;
    c.yRight.title      = cfg.y1Title;
    c.yRight.titleColor = cfg.y1TitleColor.a > 0.0f ? cfg.y1TitleColor : clayToVec4(Pal::textDim);
    c.yRight.tickColor  = cfg.y1TitleColor.a > 0.0f ? cfg.y1TitleColor : clayToVec4(Pal::textDim);

    c.bands        = st.bands.empty() ? nullptr : st.bands.data();
    c.bandCount    = (int)st.bands.size();
    c.refLines     = st.refLines.empty() ? nullptr : st.refLines.data();
    c.refLineCount = (int)st.refLines.size();
    c.series       = st.series.empty() ? nullptr : st.series.data();
    c.seriesCount  = (int)st.series.size();

    c.hasHover     = st.hasHover;
    c.hoverX       = st.hoverDataX;
    c.hoverHeader  = st.hoverHeaderBuf[0] ? st.hoverHeaderBuf : nullptr;
    c.readoutItems = st.readouts.empty() ? nullptr : st.readouts.data();
    c.readoutCount = (int)st.readouts.size();
    c.emptyMessage = cfg.emptyMessage;

    // 2. Declare outer wrapper (canvas + optional clickable legend).
    const Clay_SizingAxis hSize = (cfg.fixedHeight > 0.0f) ? CLAY_SIZING_FIXED(cfg.fixedHeight) : CLAY_SIZING_GROW(0);
    CLAY(CLAY_SIDI(keyStr, 0u), {
        .layout = {
            .sizing = { CLAY_SIZING_GROW(0), hSize },
            .childGap = 4,
            .layoutDirection = CLAY_TOP_TO_BOTTOM } })
    {
        // Optional interactive legend strip above canvas (clean swatches, click to toggle, hover to solo).
        if (cfg.showLegend && !st.series.empty()) {
            int newLegHover = -1;
            CLAY(CLAY_SIDI(keyStr, 3u), {
                .layout = {
                    .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                    .padding = { (uint16_t)cfg.padL, (uint16_t)cfg.padR, 0, 0 },
                    .childGap = 10,
                    .childAlignment = { .y = CLAY_ALIGN_Y_CENTER },
                    .layoutDirection = CLAY_LEFT_TO_RIGHT } })
            {
                const int nLeg = std::min<int>((int)st.series.size(), 12);
                for (int i = 0; i < nLeg; ++i) {
                    const UIPlotSeriesV2& ser = st.series[(size_t)i];
                    if (!ser.name || !*ser.name) continue;
                    st.legendBuf[i] = ser.name;
                    const bool vis = ser.visible;
                    const Clay_Color swCol{
                        ser.color.r * 255.0f, ser.color.g * 255.0f, ser.color.b * 255.0f,
                        vis ? 255.0f : 75.0f };
                    const Clay_Color txCol = vis ? Pal::textDim : Pal::textHint;
                    CLAY(CLAY_SIDI(keyStr, 100u + (uint32_t)i), {
                        .layout = {
                            .sizing = { CLAY_SIZING_FIT(phone::active() ? 44.0f : 0.0f), CLAY_SIZING_FIT(phone::active() ? 44.0f : 0.0f) },
                            .padding = { 2, 2, 1, 1 },
                            .childGap = 4,
                            .childAlignment = { .y = CLAY_ALIGN_Y_CENTER },
                            .layoutDirection = CLAY_LEFT_TO_RIGHT },
                        .cornerRadius = CLAY_CORNER_RADIUS(3) })
                    {
                        const bool h = Clay_Hovered();
                        if (h) newLegHover = i;
                        if (cfg.onButtonInteract) cfg.onButtonInteract(h, inp.lmbPressed);
                        if (h && inp.lmbPressed)
                            st.hiddenMask ^= (1ull << (uint32_t)i);
                        ui.tooltip(inp, h, vis ? "Click to hide series" : "Click to show series", (uint16_t)std::max(10.0f, cfg.fontSize));
                        CLAY(CLAY_SIDI(keyStr, 140u + (uint32_t)i), {
                            .layout = { .sizing = { CLAY_SIZING_FIXED(10), CLAY_SIZING_FIXED(ser.dashPeriodPx > 0.5f ? 2.0f : 3.0f) } },
                            .backgroundColor = swCol,
                            .cornerRadius = CLAY_CORNER_RADIUS(1) }) {}
                        Clay_String ls{ false, (int32_t)st.legendBuf[i].size(), st.legendBuf[i].c_str() };
                        CLAY_TEXT(ls, CLAY_TEXT_CONFIG({
                            .textColor = h ? Pal::textPrimary : txCol,
                            .fontSize = (uint16_t)std::max(9.0f, cfg.fontSize),
                            .wrapMode = CLAY_TEXT_WRAP_NONE }));
                    }
                }
            }
            st.legendHover = newLegHover;
        } else {
            st.legendHover = -1;
        }

        // Main plot canvas element.
        CLAY(plotId, {
            .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0) } },
            .custom = { .customData = &st.canvas } })
        {}

        // Translucent corner controls anchored to top-right inside inner plot rect.
        const bool hasControls = cfg.showZoomControls || (cfg.cornerActionCount > 0);
        if (hasControls) {
            const bool bright = st.canvasHovered || st.overlayHovered || st.zoomed;
            Clay_Color barBg = bright ? Pal::plotOverlayBgHv : Pal::plotOverlayBg;
            Clay_Color barBr = Pal::plotOverlayBorder;
            if (!bright) {
                barBg.a *= 0.65f;
                barBr.a *= 0.65f;
            }
            const float btnSz = phone::active() ? 44.0f : std::max(18.0f, cfg.fontSize * 1.9f);
            const float icSz  = phone::active() ? 20.0f : std::max(11.0f, btnSz * 0.62f);
            uint32_t nextCornerHov = 0;

            auto cornerBtn = [&](uint32_t subId, uint32_t bitIdx, int iconIdx, const char* lbl, const char* tip,
                                 bool active, bool enabled) -> bool {
                bool clicked = false;
                const Clay_ElementId bid = CLAY_SIDI(keyStr, subId);
                const bool hovPrev = enabled && ((st.cornerHovMask & (1u << bitIdx)) != 0u);
                Clay_Color bg{ 0, 0, 0, 0 };
                if (active)       bg = hovPrev ? Pal::btnAccentHv : Pal::btnAccent;
                else if (hovPrev) bg = Pal::btnHover;
                const float w = (iconIdx >= 0 && (!lbl || !*lbl)) ? btnSz : 0.0f;
                CLAY(bid, {
                    .layout = {
                        .sizing = { w > 0.0f ? CLAY_SIZING_FIXED(w) : CLAY_SIZING_FIT(phone::active() ? 44.0f : 0.0f), CLAY_SIZING_FIXED(btnSz) },
                        .padding = { (uint16_t)(w > 0.0f ? 0 : 5), (uint16_t)(w > 0.0f ? 0 : 5), 0, 0 },
                        .childGap = 3,
                        .childAlignment = { .x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER },
                        .layoutDirection = CLAY_LEFT_TO_RIGHT },
                    .backgroundColor = bg,
                    .cornerRadius = CLAY_CORNER_RADIUS(3) })
                {
                    const bool h = enabled && Clay_Hovered();
                    if (h) nextCornerHov |= (1u << bitIdx);
                    if (cfg.onButtonInteract && enabled) cfg.onButtonInteract(h, inp.lmbPressed);
                    if (h && inp.lmbPressed) clicked = true;
                    if (tip && *tip) ui.tooltip(inp, h, tip, (uint16_t)std::max(10.0f, cfg.fontSize));
                    if (iconIdx >= 0) {
                        CLAY(CLAY_SIDI(keyStr, subId + 200u), {
                            .layout = { .sizing = { CLAY_SIZING_FIXED(icSz), CLAY_SIZING_FIXED(icSz) } },
                            .image = { .imageData = (void*)(intptr_t)(iconIdx + 1) } }) {}
                    }
                    if (lbl && *lbl) {
                        Clay_String ls{ false, (int32_t)std::strlen(lbl), lbl };
                        CLAY_TEXT(ls, CLAY_TEXT_CONFIG({
                            .textColor = !enabled ? Pal::textHint : (active || h ? Pal::textBright : Pal::textPrimary),
                            .fontSize = (uint16_t)std::max(phone::active() ? 13.0f : 9.0f, cfg.fontSize * 0.95f),
                            .wrapMode = CLAY_TEXT_WRAP_NONE }));
                    }
                }
                return clicked;
            };

            CLAY(overlayId, {
                .layout = {
                    .sizing = { CLAY_SIZING_FIT(0), CLAY_SIZING_FIT(0) },
                    .padding = { 3, 3, 2, 2 },
                    .childGap = 2,
                    .childAlignment = { .y = CLAY_ALIGN_Y_CENTER },
                    .layoutDirection = CLAY_LEFT_TO_RIGHT },
                .backgroundColor = barBg,
                .cornerRadius = CLAY_CORNER_RADIUS(5),
                .floating = {
                    .offset = { -(cfg.padR + 6.0f), cfg.padT + 6.0f },
                    .parentId = plotId.id,
                    .zIndex = cfg.zIndex,
                    .attachPoints = { .element = CLAY_ATTACH_POINT_RIGHT_TOP, .parent = CLAY_ATTACH_POINT_RIGHT_TOP },
                    .attachTo = CLAY_ATTACH_TO_ELEMENT_WITH_ID },
                .border = { .color = barBr, .width = CLAY_BORDER_ALL(1) } })
            {
                if (cfg.showZoomControls) {
                    if (cornerBtn(20u, 0u, cfg.icons.zoomIn, cfg.icons.zoomIn < 0 ? "+" : nullptr,
                                  "Zoom in (scroll up)", false, cfg.allowZoomX || cfg.allowZoomY))
                        st.zoomBy(0.70, 0.5, 0.5, cfg.allowZoomX, false);
                    if (cornerBtn(21u, 1u, cfg.icons.zoomOut, cfg.icons.zoomOut < 0 ? "-" : nullptr,
                                  "Zoom out (scroll down)", false, st.zoomed))
                        st.zoomBy(1.42, 0.5, 0.5, cfg.allowZoomX, false);
                    if (st.zoomed) {
                        if (cornerBtn(22u, 2u, cfg.icons.resetView, cfg.icons.resetView < 0 ? "Fit" : nullptr,
                                      "Reset zoom (double-click)", true, true))
                            st.reset();
                    }
                }
                if (cfg.showZoomControls && cfg.cornerActionCount > 0) {
                    CLAY(CLAY_SIDI(keyStr, 29u), {
                        .layout = { .sizing = { CLAY_SIZING_FIXED(1), CLAY_SIZING_FIXED(btnSz * 0.65f) } },
                        .backgroundColor = Pal::metricDivider }) {}
                }
                for (int a = 0; a < cfg.cornerActionCount && a < 16; ++a) {
                    PlotCornerAction& act = cfg.cornerActions[a];
                    act.clicked = cornerBtn(30u + (uint32_t)a, 4u + (uint32_t)a, act.iconIdx, act.label, act.tip, act.active, act.enabled);
                }
            }
            st.cornerHovMask = nextCornerHov;
        }
    }
}
