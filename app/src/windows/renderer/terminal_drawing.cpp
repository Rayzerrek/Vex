#include "terminal_drawing.h"
#include "terminal_cell_glyph.h"
#include "terminal_font.h"
#include "drawing_color.h"
#include "windows_renderer.h"
#include <math.h>
#include <string.h>

namespace {
WindowsRenderer* renderer;
ID2D1Factory* drawingFactory;
IDWriteFactory* textFactory;
IDWriteTextFormat* terminalFonts[4];
const TerminalLigatureMap* ligatures;
ID2D1RenderTarget* glyphTarget;
ID2D1SolidColorBrush* glyphBrush;
float dpiScale, cellWidth, cellHeight, gridLeft, gridTop;
uint32_t paneBackground;
uint32_t cellLayer = 0;
float paneOriginX, paneOriginY;
D3D12_RECT paneClip;
bool scrollGuard;
// Padding that edge cells extend into, relative to the grid origin; set per pane.
D3D12_RECT activeClip, edgeClip;
float edgeLeft, edgeTop, edgeRight, edgeBottom;
bool edgeFillAllowed, scrollOffsetActive;
}
void beginTerminalDrawingFrame(const TerminalDrawingFrame& frame) {
    renderer = frame.renderer;
    drawingFactory = frame.factory;
    textFactory = frame.textFactory;
    for (int i = 0; i < 4; ++i) terminalFonts[i] = frame.fonts[i];
    ligatures = frame.ligatures;
    dpiScale = frame.dpiScale; cellWidth = frame.cellWidth; cellHeight = frame.cellHeight;
    paneBackground = frame.paneBackground;
}
void beginTerminalPane(VexPaneRect bounds, VexPaneRect grid, bool moving, float contentTop, float edgeInset) {
    cellLayer = 0;
    const float left = grid.x, top = grid.y;
    // Keep cached glyph geometry local: moving a pane or drawing its drag preview
    // changes only the replay transform, rather than rebuilding every terminal cell.
    gridLeft = 0; gridTop = 0;
    const float scale = dpiScale;
    // The cell rect already carries the balanced padding; clip one pixel wider
    // so antialiased ink at the last row/column is not shaved off.
    const float clipLeft = fmaxf(bounds.x, grid.x - 1.0f);
    const float clipTop = fmaxf(bounds.y, grid.y - 1.0f);
    const float clipRight = fminf(bounds.x + bounds.width, grid.x + grid.width + 1.0f);
    const float clipBottom = fminf(bounds.y + bounds.height, grid.y + grid.height + 1.0f);
    const D3D12_RECT clip = {
        (LONG)fmaxf(0, roundf(clipLeft * scale)), (LONG)fmaxf(0, roundf(clipTop * scale)),
        (LONG)fminf((float)renderer->width(), roundf(clipRight * scale)),
        (LONG)fminf((float)renderer->height(), roundf(clipBottom * scale))
    };
    paneClip = clip; scrollGuard = false;
    // Preserve fractional translation while moving; snapping each frame makes the
    // easing tail visibly step by whole pixels. Settled panes still snap for crisp text.
    paneOriginX = moving ? left : roundf(left * scale) / scale;
    paneOriginY = moving ? top : roundf(top * scale) / scale;
    activeClip = clip; scrollOffsetActive = false;
    // Edge cells extend into the padding, stopping inside the border and focus ring the chrome drew.
    edgeLeft = bounds.x + edgeInset - paneOriginX;
    edgeRight = bounds.x + bounds.width - edgeInset - paneOriginX;
    edgeTop = contentTop - paneOriginY;
    edgeBottom = bounds.y + bounds.height - edgeInset - paneOriginY;
    edgeClip = {
        (LONG)fmaxf(0, roundf((bounds.x + edgeInset) * scale)), (LONG)fmaxf(0, roundf(contentTop * scale)),
        (LONG)fminf((float)renderer->width(), roundf((bounds.x + bounds.width - edgeInset) * scale)),
        (LONG)fminf((float)renderer->height(), roundf((bounds.y + bounds.height - edgeInset) * scale))
    };
    edgeFillAllowed = edgeInset > 0.0f && edgeClip.left < edgeClip.right && edgeClip.top < edgeClip.bottom;
    renderer->beginTerminalPass(clip);
    // Align the replay origin with the scissor so settled text stays crisp at mixed DPI.
    renderer->terminal.setPreviewTransform(1, paneOriginX, paneOriginY);
}

static float snapDip(float v) {
    return dpiScale > 0.0f ? roundf(v * dpiScale) / dpiScale : roundf(v);
}

static void rectBounds(float left, float top, float right, float bottom, uint32_t color) {
    if (right <= left || bottom <= top) return;
    glyphBrush->SetColor(rgb(color));
    glyphTarget->FillRectangle(D2D1::RectF(left, top, right, bottom), glyphBrush);
}

static void drawBoxArms(float left, float top, float right, float bottom, float cx, float cy, float lightT, float heavyT, float gap, uint8_t l, uint8_t r, uint8_t u, uint8_t d, uint32_t color) {
    const float halfL = lightT * 0.5f;
    const float halfH = heavyT * 0.5f;
    const float doubleSpan = lightT * 2.0f + gap;
    const float halfSpan = doubleSpan * 0.5f;
    const float halfGap = gap * 0.5f;
    const bool vDouble = (u == 3 || d == 3);
    const bool hDouble = (l == 3 || r == 3);

    if (l == 1 || l == 2) {
        const float ht = l == 2 ? halfH : halfL;
        const float endX = vDouble ? ((u == 3 && d == 3 && r != 3) ? cx - halfGap : cx + halfSpan) : (r == 0 ? cx + (u == 2 || d == 2 ? halfH : halfL) : cx);
        rectBounds(left, snapDip(cy - ht), snapDip(endX), snapDip(cy - ht) + (l == 2 ? heavyT : lightT), color);
    }
    if (r == 1 || r == 2) {
        const float ht = r == 2 ? halfH : halfL;
        const float startX = vDouble ? ((u == 3 && d == 3 && l != 3) ? cx + halfGap : cx - halfSpan) : (l == 0 ? cx - (u == 2 || d == 2 ? halfH : halfL) : cx);
        rectBounds(snapDip(startX), snapDip(cy - ht), right, snapDip(cy - ht) + (r == 2 ? heavyT : lightT), color);
    }
    if (u == 1 || u == 2) {
        const float ht = u == 2 ? halfH : halfL;
        const float endY = hDouble ? ((l == 3 && r == 3 && d != 3) ? cy - halfGap : cy + halfSpan) : (d == 0 ? cy + (l == 2 || r == 2 ? halfH : halfL) : cy);
        rectBounds(snapDip(cx - ht), top, snapDip(cx - ht) + (u == 2 ? heavyT : lightT), snapDip(endY), color);
    }
    if (d == 1 || d == 2) {
        const float ht = d == 2 ? halfH : halfL;
        const float startY = hDouble ? ((l == 3 && r == 3 && u != 3) ? cy + halfGap : cy - halfSpan) : (u == 0 ? cy - (l == 2 || r == 2 ? halfH : halfL) : cy);
        rectBounds(snapDip(cx - ht), snapDip(startY), snapDip(cx - ht) + (d == 2 ? heavyT : lightT), bottom, color);
    }

    const float topY = snapDip(cy - halfSpan);
    const float botY = snapDip(cy + halfGap);
    const float leftX = snapDip(cx - halfSpan);
    const float rightX = snapDip(cx + halfGap);

    if (l == 3) {
        const float topEnd = u == 3 ? leftX + lightT : (vDouble || u != 0 ? cx + halfSpan : cx);
        const float botEnd = d == 3 ? leftX + lightT : (vDouble || d != 0 ? cx + halfSpan : cx);
        rectBounds(left, topY, snapDip(topEnd), topY + lightT, color);
        rectBounds(left, botY, snapDip(botEnd), botY + lightT, color);
    }
    if (r == 3) {
        const float topStart = u == 3 ? rightX : (vDouble || u != 0 ? cx - halfSpan : cx);
        const float botStart = d == 3 ? rightX : (vDouble || d != 0 ? cx - halfSpan : cx);
        rectBounds(snapDip(topStart), topY, right, topY + lightT, color);
        rectBounds(snapDip(botStart), botY, right, botY + lightT, color);
    }
    if (u == 3) {
        const float leftEnd = l == 3 ? topY + lightT : (hDouble || l != 0 ? cy + halfSpan : cy);
        const float rightEnd = r == 3 ? topY + lightT : (hDouble || r != 0 ? cy + halfSpan : cy);
        rectBounds(leftX, top, leftX + lightT, snapDip(leftEnd), color);
        rectBounds(rightX, top, rightX + lightT, snapDip(rightEnd), color);
    }
    if (d == 3) {
        const float leftStart = l == 3 ? botY : (hDouble || l != 0 ? cy - halfSpan : cy);
        const float rightStart = r == 3 ? botY : (hDouble || r != 0 ? cy - halfSpan : cy);
        rectBounds(leftX, snapDip(leftStart), leftX + lightT, bottom, color);
        rectBounds(rightX, snapDip(rightStart), rightX + lightT, bottom, color);
    }
}

#define VEX_ARMS(l, r, u, d) ((uint8_t)((l) | ((r) << 2) | ((u) << 4) | ((d) << 6)))
static const uint8_t boxArmsTable[128] = {
    VEX_ARMS(1,1,0,0), VEX_ARMS(2,2,0,0), VEX_ARMS(0,0,1,1), VEX_ARMS(0,0,2,2), 0, 0, 0, 0, 0, 0, 0, 0, VEX_ARMS(0,1,0,1), VEX_ARMS(0,2,0,1), VEX_ARMS(0,1,0,2), VEX_ARMS(0,2,0,2),
    VEX_ARMS(1,0,0,1), VEX_ARMS(2,0,0,1), VEX_ARMS(1,0,0,2), VEX_ARMS(2,0,0,2), VEX_ARMS(0,1,1,0), VEX_ARMS(0,2,1,0), VEX_ARMS(0,1,2,0), VEX_ARMS(0,2,2,0), VEX_ARMS(1,0,1,0), VEX_ARMS(2,0,1,0), VEX_ARMS(1,0,2,0), VEX_ARMS(2,0,2,0), VEX_ARMS(0,1,1,1), VEX_ARMS(0,2,1,1), VEX_ARMS(0,1,2,1), VEX_ARMS(0,1,1,2),
    VEX_ARMS(0,1,2,2), VEX_ARMS(0,2,2,1), VEX_ARMS(0,2,1,2), VEX_ARMS(0,2,2,2), VEX_ARMS(1,0,1,1), VEX_ARMS(2,0,1,1), VEX_ARMS(1,0,2,1), VEX_ARMS(1,0,1,2), VEX_ARMS(1,0,2,2), VEX_ARMS(2,0,2,1), VEX_ARMS(2,0,1,2), VEX_ARMS(2,0,2,2), VEX_ARMS(1,1,0,1), VEX_ARMS(2,1,0,1), VEX_ARMS(1,2,0,1), VEX_ARMS(2,2,0,1),
    VEX_ARMS(1,1,0,2), VEX_ARMS(2,1,0,2), VEX_ARMS(1,2,0,2), VEX_ARMS(2,2,0,2), VEX_ARMS(1,1,1,0), VEX_ARMS(2,1,1,0), VEX_ARMS(1,2,1,0), VEX_ARMS(2,2,1,0), VEX_ARMS(1,1,2,0), VEX_ARMS(2,1,2,0), VEX_ARMS(1,2,2,0), VEX_ARMS(2,2,2,0), VEX_ARMS(1,1,1,1), VEX_ARMS(2,1,1,1), VEX_ARMS(1,2,1,1), VEX_ARMS(2,2,1,1),
    VEX_ARMS(1,1,2,1), VEX_ARMS(1,1,1,2), VEX_ARMS(1,1,2,2), VEX_ARMS(2,1,2,1), VEX_ARMS(1,2,2,1), VEX_ARMS(2,1,1,2), VEX_ARMS(1,2,1,2), VEX_ARMS(2,2,2,1), VEX_ARMS(2,2,1,2), VEX_ARMS(2,1,2,2), VEX_ARMS(1,2,2,2), VEX_ARMS(2,2,2,2), 0, 0, 0, 0,
    VEX_ARMS(3,3,0,0), VEX_ARMS(0,0,3,3), VEX_ARMS(0,3,0,1), VEX_ARMS(0,1,0,3), VEX_ARMS(0,3,0,3), VEX_ARMS(3,0,0,1), VEX_ARMS(1,0,0,3), VEX_ARMS(3,0,0,3), VEX_ARMS(0,3,1,0), VEX_ARMS(0,1,3,0), VEX_ARMS(0,3,3,0), VEX_ARMS(3,0,1,0), VEX_ARMS(1,0,3,0), VEX_ARMS(3,0,3,0), VEX_ARMS(0,3,1,1), VEX_ARMS(0,1,3,3),
    VEX_ARMS(0,3,3,3), VEX_ARMS(3,0,1,1), VEX_ARMS(1,0,3,3), VEX_ARMS(3,0,3,3), VEX_ARMS(3,3,0,1), VEX_ARMS(1,1,0,3), VEX_ARMS(3,3,0,3), VEX_ARMS(3,3,1,0), VEX_ARMS(1,1,3,0), VEX_ARMS(3,3,3,0), VEX_ARMS(3,3,1,1), VEX_ARMS(1,1,3,3), VEX_ARMS(3,3,3,3), 0, 0, 0,
    0, 0, 0, 0, VEX_ARMS(1,0,0,0), VEX_ARMS(0,0,1,0), VEX_ARMS(0,1,0,0), VEX_ARMS(0,0,0,1), VEX_ARMS(2,0,0,0), VEX_ARMS(0,0,2,0), VEX_ARMS(0,2,0,0), VEX_ARMS(0,0,0,2), VEX_ARMS(1,2,0,0), VEX_ARMS(0,0,1,2), VEX_ARMS(2,1,0,0), VEX_ARMS(0,0,2,1)
};
#undef VEX_ARMS

static bool drawCustomGlyph(uint32_t cp, float x, float y, float w, float h, uint32_t foreground) {
    const float left = snapDip(x);
    const float top = snapDip(y);
    const float right = snapDip(x + w);
    const float bottom = snapDip(y + h);
    const float cw = right - left;
    const float ch = bottom - top;
    if (cw <= 0.0f || ch <= 0.0f) return false;
    const float px = dpiScale > 0.0f ? (1.0f / dpiScale) : 1.0f;
    const float lightT = fmaxf(px, roundf(dpiScale) * px);
    const float heavyT = fmaxf(lightT + px, roundf(2.0f * dpiScale) * px);

    if (cp >= 0x2580 && cp <= 0x259F) {
        if (cp == 0x2580) {
            rectBounds(left, top, right, snapDip(top + ch * 0.5f), foreground);
        } else if (cp >= 0x2581 && cp <= 0x2587) {
            const float frac = (float)(cp - 0x2580) / 8.0f;
            rectBounds(left, snapDip(bottom - ch * frac), right, bottom, foreground);
        } else if (cp == 0x2588) {
            rectBounds(left, top, right, bottom, foreground);
        } else if (cp >= 0x2589 && cp <= 0x258F) {
            const float frac = (float)(0x2590 - cp) / 8.0f;
            rectBounds(left, top, snapDip(left + cw * frac), bottom, foreground);
        } else if (cp == 0x2590) {
            rectBounds(snapDip(left + cw * 0.5f), top, right, bottom, foreground);
        } else if (cp >= 0x2591 && cp <= 0x2593) {
            const float alpha = cp == 0x2591 ? 0.25f : (cp == 0x2592 ? 0.50f : 0.75f);
            glyphBrush->SetColor(D2D1::ColorF((foreground >> 16) / 255.0f, ((foreground >> 8) & 255) / 255.0f, (foreground & 255) / 255.0f, alpha));
            glyphTarget->FillRectangle(D2D1::RectF(left, top, right, bottom), glyphBrush);
        } else if (cp == 0x2594) {
            rectBounds(left, top, right, snapDip(top + ch * 0.125f), foreground);
        } else if (cp == 0x2595) {
            rectBounds(snapDip(right - cw * 0.125f), top, right, bottom, foreground);
        } else {
            static const uint8_t quadMask[10] = { 4, 8, 1, 13, 9, 7, 11, 2, 6, 14 };
            const uint8_t m = quadMask[cp - 0x2596];
            const float midX = snapDip(left + cw * 0.5f);
            const float midY = snapDip(top + ch * 0.5f);
            if (m & 1) rectBounds(left, top, midX, midY, foreground);
            if (m & 2) rectBounds(midX, top, right, midY, foreground);
            if (m & 4) rectBounds(left, midY, midX, bottom, foreground);
            if (m & 8) rectBounds(midX, midY, right, bottom, foreground);
        }
        return true;
    }

    if (cp >= 0x2500 && cp <= 0x257F) {
        // Snap stroke edges, not the center first: double rounding biases odd
        // cells and can push a double-line arm onto the neighboring cell edge.
        const float cx = left + cw * 0.5f;
        const float cy = top + ch * 0.5f;
        if ((cp >= 0x2504 && cp <= 0x250B) || (cp >= 0x254C && cp <= 0x254F)) {
            const bool vertical = terminalDashVertical(cp);
            const bool heavy = (cp & 1) != 0;
            const int count = (cp >= 0x254C) ? 2 : ((cp == 0x2504 || cp == 0x2505 || cp == 0x2506 || cp == 0x2507) ? 3 : 4);
            const float t = heavy ? heavyT : lightT;
            const float span = vertical ? ch : cw;
            const float step = span / (float)count;
            const float dashLen = fmaxf(px, step * 0.65f);
            for (int i = 0; i < count; i++) {
                const float start = (float)i * step + (step - dashLen) * 0.5f;
                if (vertical) {
                    const float rx = snapDip(cx - t * 0.5f);
                    const float ry = snapDip(top + start);
                    rectBounds(rx, ry, rx + t, snapDip(ry + dashLen), foreground);
                } else {
                    const float rx = snapDip(left + start);
                    const float ry = snapDip(cy - t * 0.5f);
                    rectBounds(rx, ry, snapDip(rx + dashLen), ry + t, foreground);
                }
            }
            return true;
        }
        if (cp >= 0x256D && cp <= 0x2570) {
            // Strokes are centered, while the straight box arms are filled
            // rectangles. Match their pixel coverage, including odd widths.
            const float cx = snapDip(left + cw * 0.5f - lightT * 0.5f) + lightT * 0.5f;
            const float cy = snapDip(top + ch * 0.5f - lightT * 0.5f) + lightT * 0.5f;
            RendererComPtr<ID2D1PathGeometry> path;
            RendererComPtr<ID2D1GeometrySink> sink;
            if (drawingFactory && SUCCEEDED(drawingFactory->CreatePathGeometry(&path)) && path && SUCCEEDED(path->Open(&sink)) && sink) {
                // Leave a straight, fully covered pixel at each cell edge;
                // otherwise the antialiased arc can reach the neighboring arm.
                const float room = fminf(fminf(cx - left, right - cx), fminf(cy - top, bottom - cy));
                const float r = fmaxf(0.0f, fminf(fminf(cw, ch) * 0.45f, room - lightT));
                if (cp == 0x256D) {
                    sink->BeginFigure(D2D1::Point2F(right, cy), D2D1_FIGURE_BEGIN_HOLLOW);
                    sink->AddLine(D2D1::Point2F(cx + r, cy));
                    sink->AddArc(D2D1::ArcSegment(D2D1::Point2F(cx, cy + r), D2D1::SizeF(r, r), 0.0f, D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
                    sink->AddLine(D2D1::Point2F(cx, bottom));
                } else if (cp == 0x256E) {
                    sink->BeginFigure(D2D1::Point2F(left, cy), D2D1_FIGURE_BEGIN_HOLLOW);
                    sink->AddLine(D2D1::Point2F(cx - r, cy));
                    sink->AddArc(D2D1::ArcSegment(D2D1::Point2F(cx, cy + r), D2D1::SizeF(r, r), 0.0f, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
                    sink->AddLine(D2D1::Point2F(cx, bottom));
                } else if (cp == 0x256F) {
                    sink->BeginFigure(D2D1::Point2F(left, cy), D2D1_FIGURE_BEGIN_HOLLOW);
                    sink->AddLine(D2D1::Point2F(cx - r, cy));
                    sink->AddArc(D2D1::ArcSegment(D2D1::Point2F(cx, cy - r), D2D1::SizeF(r, r), 0.0f, D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
                    sink->AddLine(D2D1::Point2F(cx, top));
                } else {
                    sink->BeginFigure(D2D1::Point2F(right, cy), D2D1_FIGURE_BEGIN_HOLLOW);
                    sink->AddLine(D2D1::Point2F(cx + r, cy));
                    sink->AddArc(D2D1::ArcSegment(D2D1::Point2F(cx, cy - r), D2D1::SizeF(r, r), 0.0f, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
                    sink->AddLine(D2D1::Point2F(cx, top));
                }
                sink->EndFigure(D2D1_FIGURE_END_OPEN);
                sink->Close();
                glyphBrush->SetColor(rgb(foreground));
                glyphTarget->DrawGeometry(path.Get(), glyphBrush, lightT);
            }
            return true;
        }
        if (cp >= 0x2571 && cp <= 0x2573) {
            glyphBrush->SetColor(rgb(foreground));
            if (cp == 0x2571 || cp == 0x2573) glyphTarget->DrawLine(D2D1::Point2F(right, top), D2D1::Point2F(left, bottom), glyphBrush, lightT);
            if (cp == 0x2572 || cp == 0x2573) glyphTarget->DrawLine(D2D1::Point2F(left, top), D2D1::Point2F(right, bottom), glyphBrush, lightT);
            return true;
        }
        const uint8_t packed = boxArmsTable[cp - 0x2500];
        if (packed != 0) {
            drawBoxArms(left, top, right, bottom, cx, cy, lightT, heavyT, lightT, packed & 3, (packed >> 2) & 3, (packed >> 4) & 3, (packed >> 6) & 3, foreground);
            return true;
        }
        return false;
    }

    if (cp >= 0xE0B0 && cp <= 0xE0B7) {
        const float cy = top + ch * 0.5f;
        glyphBrush->SetColor(rgb(foreground));
        if (cp == 0xE0B1) {
            glyphTarget->DrawLine(D2D1::Point2F(left, top), D2D1::Point2F(right, cy), glyphBrush, lightT);
            glyphTarget->DrawLine(D2D1::Point2F(right, cy), D2D1::Point2F(left, bottom), glyphBrush, lightT);
            return true;
        }
        if (cp == 0xE0B3) {
            glyphTarget->DrawLine(D2D1::Point2F(right, top), D2D1::Point2F(left, cy), glyphBrush, lightT);
            glyphTarget->DrawLine(D2D1::Point2F(left, cy), D2D1::Point2F(right, bottom), glyphBrush, lightT);
            return true;
        }
        RendererComPtr<ID2D1PathGeometry> path;
        RendererComPtr<ID2D1GeometrySink> sink;
        if (drawingFactory && SUCCEEDED(drawingFactory->CreatePathGeometry(&path)) && path && SUCCEEDED(path->Open(&sink)) && sink) {
            const bool filled = (cp == 0xE0B0 || cp == 0xE0B2 || cp == 0xE0B4 || cp == 0xE0B6);
            if (cp == 0xE0B0) {
                sink->BeginFigure(D2D1::Point2F(left, top), D2D1_FIGURE_BEGIN_FILLED);
                sink->AddLine(D2D1::Point2F(right, cy));
                sink->AddLine(D2D1::Point2F(left, bottom));
                sink->EndFigure(D2D1_FIGURE_END_CLOSED);
            } else if (cp == 0xE0B2) {
                sink->BeginFigure(D2D1::Point2F(right, top), D2D1_FIGURE_BEGIN_FILLED);
                sink->AddLine(D2D1::Point2F(left, cy));
                sink->AddLine(D2D1::Point2F(right, bottom));
                sink->EndFigure(D2D1_FIGURE_END_CLOSED);
            } else if (cp == 0xE0B4 || cp == 0xE0B5) {
                sink->BeginFigure(D2D1::Point2F(left, top), filled ? D2D1_FIGURE_BEGIN_FILLED : D2D1_FIGURE_BEGIN_HOLLOW);
                sink->AddArc(D2D1::ArcSegment(D2D1::Point2F(left, bottom), D2D1::SizeF(cw, ch * 0.5f), 0.0f, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
                sink->EndFigure(filled ? D2D1_FIGURE_END_CLOSED : D2D1_FIGURE_END_OPEN);
            } else {
                sink->BeginFigure(D2D1::Point2F(right, top), filled ? D2D1_FIGURE_BEGIN_FILLED : D2D1_FIGURE_BEGIN_HOLLOW);
                sink->AddArc(D2D1::ArcSegment(D2D1::Point2F(right, bottom), D2D1::SizeF(cw, ch * 0.5f), 0.0f, D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
                sink->EndFigure(filled ? D2D1_FIGURE_END_CLOSED : D2D1_FIGURE_END_OPEN);
            }
            sink->Close();
            if (filled) glyphTarget->FillGeometry(path.Get(), glyphBrush);
            else glyphTarget->DrawGeometry(path.Get(), glyphBrush, lightT);
        }
        return true;
    }

    if (cp >= 0x2800 && cp <= 0x28FF) {
        const uint8_t mask = (uint8_t)(cp - 0x2800);
        if (mask == 0) return true;
        const float dotW = fmaxf(px, snapDip(cw * 0.22f));
        const float dotH = fmaxf(px, snapDip(ch * 0.14f));
        const float colX[2] = { snapDip(left + cw * 0.28f - dotW * 0.5f), snapDip(left + cw * 0.72f - dotW * 0.5f) };
        const float rowY[4] = {
            snapDip(top + ch * 0.15f - dotH * 0.5f),
            snapDip(top + ch * 0.38f - dotH * 0.5f),
            snapDip(top + ch * 0.62f - dotH * 0.5f),
            snapDip(top + ch * 0.85f - dotH * 0.5f),
        };
        static const uint8_t bitCol[8] = { 0, 0, 0, 1, 1, 1, 0, 1 };
        static const uint8_t bitRow[8] = { 0, 1, 2, 0, 1, 2, 3, 3 };
        for (int b = 0; b < 8; b++) {
            if (mask & (1 << b)) {
                rectBounds(colX[bitCol[b]], rowY[bitRow[b]], colX[bitCol[b]] + dotW, rowY[bitRow[b]] + dotH, foreground);
            }
        }
        return true;
    }

    return false;
}

static bool drawUnderlinePattern(uint8_t style, float x, float y, float w, float h) {
    const float left = snapDip(x);
    const float top = snapDip(y);
    const float right = snapDip(x + w);
    const float bottom = snapDip(y + h);
    const float cw = right - left;
    const float ch = bottom - top;
    if (cw <= 0.0f || ch <= 0.0f) return false;
    const float px = dpiScale > 0.0f ? (1.0f / dpiScale) : 1.0f;
    const float lightT = fmaxf(px, roundf(dpiScale) * px);
    const float uy = snapDip(bottom - lightT - px);
    if (style == 4) {
        const float dotW = fmaxf(px, snapDip(cw * 0.25f));
        const float d0 = snapDip(left + cw * 0.125f);
        const float d1 = snapDip(left + cw * 0.625f);
        rectBounds(d0, uy, fminf(right, d0 + dotW), uy + lightT, 0xffffff);
        rectBounds(d1, uy, fminf(right, d1 + dotW), uy + lightT, 0xffffff);
        return true;
    }
    if (style == 5) {
        const float dashW = fmaxf(px, snapDip(cw * 0.6f));
        const float dx = snapDip(left + (cw - dashW) * 0.5f);
        rectBounds(dx, uy, fminf(right, dx + dashW), uy + lightT, 0xffffff);
        return true;
    }
    if (style == 3 && drawingFactory) {
        const float stroke = fmaxf(px, lightT * 0.9f);
        const float amp = fmaxf(px, fminf(ch * 0.12f, 2.5f * px));
        const float midY = bottom - amp - stroke * 0.5f - px * 0.5f;
        RendererComPtr<ID2D1PathGeometry> path;
        RendererComPtr<ID2D1GeometrySink> sink;
        if (SUCCEEDED(drawingFactory->CreatePathGeometry(&path)) && path && SUCCEEDED(path->Open(&sink)) && sink) {
            // Extend half a period past both edges and clip to [left, right] so adjacent cells join seamlessly.
            const float half = cw * 0.5f;
            sink->BeginFigure(D2D1::Point2F(left - half, midY), D2D1_FIGURE_BEGIN_HOLLOW);
            sink->AddBezier(D2D1::BezierSegment(
                D2D1::Point2F(left - cw * 0.32f, midY + amp),
                D2D1::Point2F(left - cw * 0.18f, midY + amp),
                D2D1::Point2F(left, midY)));
            sink->AddBezier(D2D1::BezierSegment(
                D2D1::Point2F(left + cw * 0.18f, midY - amp),
                D2D1::Point2F(left + cw * 0.32f, midY - amp),
                D2D1::Point2F(left + half, midY)));
            sink->AddBezier(D2D1::BezierSegment(
                D2D1::Point2F(left + cw * 0.68f, midY + amp),
                D2D1::Point2F(left + cw * 0.82f, midY + amp),
                D2D1::Point2F(right, midY)));
            sink->AddBezier(D2D1::BezierSegment(
                D2D1::Point2F(right + cw * 0.18f, midY - amp),
                D2D1::Point2F(right + cw * 0.32f, midY - amp),
                D2D1::Point2F(right + half, midY)));
            sink->EndFigure(D2D1_FIGURE_END_OPEN);
            sink->Close();
            glyphTarget->PushAxisAlignedClip(D2D1::RectF(left, top, right, bottom), D2D1_ANTIALIAS_MODE_ALIASED);
            glyphBrush->SetColor(rgb(0xffffff));
            glyphTarget->DrawGeometry(path.Get(), glyphBrush, stroke);
            glyphTarget->PopAxisAlignedClip();
        }
        return true;
    }
    return false;
}

namespace {
struct MeasuredAtlasLayout {
    TerminalTextLayout layout;
    IDWriteFactory* factory = nullptr;
    IDWriteTextFormat* font = nullptr;
    uint8_t text[256];
    size_t length = 0;
    float width = 0, height = 0;

    bool matches(const uint8_t* utf8, size_t len, uint32_t flags, float w, float h) const {
        return length && length == len && width == w && height == h &&
            factory == textFactory && font == terminalFonts[flags & 3] &&
            memcmp(text, utf8, len) == 0;
    }
    void reset() {
        layout.reset();
        factory = nullptr;
        font = nullptr;
        length = 0;
    }
};
MeasuredAtlasLayout measuredAtlasLayout;
}

static HRESULT paintAtlasGlyph(ID2D1RenderTarget* raster, ID2D1SolidColorBrush* rasterBrush, const uint8_t* utf8, size_t length, uint32_t flags, float x, float y, float width, float height) {
    glyphTarget = raster; glyphBrush = rasterBrush;
    bool custom = false;
    if (length == 2 && utf8[0] == 0xff) {
        drawUnderlinePattern(utf8[1], x, y, width, height);
        glyphTarget = nullptr; glyphBrush = nullptr;
        measuredAtlasLayout.reset();
        return S_OK;
    } else if (length == 3 && (utf8[0] & 0xf0) == 0xe0) {
        const uint32_t cp = ((uint32_t)(utf8[0] & 15) << 12) | ((uint32_t)(utf8[1] & 63) << 6) | (utf8[2] & 63);
        custom = drawCustomGlyph(cp, x, y, width, height, 0xffffff);
    }
    glyphTarget = nullptr; glyphBrush = nullptr;
    if (custom) { measuredAtlasLayout.reset(); return S_OK; }
    if (measuredAtlasLayout.matches(utf8, length, flags, width, height)) {
        rasterBrush->SetColor(D2D1::ColorF(1, 1, 1, 1));
        measuredAtlasLayout.layout.draw(raster, rasterBrush, x, y);
        measuredAtlasLayout.reset();
        return S_OK;
    }
    TerminalTextLayout layout;
    const HRESULT result = layout.initialize(textFactory, terminalFonts[flags & 3], utf8, length, width, height);
    if (SUCCEEDED(result)) {
        rasterBrush->SetColor(D2D1::ColorF(1, 1, 1, 1));
        layout.draw(raster, rasterBrush, x, y);
    }
    return result;
}
static HRESULT measureAtlasGlyph(const uint8_t* utf8, size_t length, uint32_t flags, float width, float height, D2D1_RECT_F& bounds) {
    if (length <= sizeof(measuredAtlasLayout.text)) {
        measuredAtlasLayout.reset();
        const HRESULT result = measuredAtlasLayout.layout.initialize(textFactory, terminalFonts[flags & 3], utf8, length, width, height);
        if (SUCCEEDED(result)) {
            bounds = measuredAtlasLayout.layout.bounds();
            measuredAtlasLayout.factory = textFactory;
            measuredAtlasLayout.font = terminalFonts[flags & 3];
            measuredAtlasLayout.length = length;
            measuredAtlasLayout.width = width;
            measuredAtlasLayout.height = height;
            memcpy(measuredAtlasLayout.text, utf8, length);
        }
        return result;
    }
    TerminalTextLayout layout;
    const HRESULT result = layout.initialize(textFactory, terminalFonts[flags & 3], utf8, length, width, height);
    if (SUCCEEDED(result)) bounds = layout.bounds();
    return result;
}
namespace {
struct LongLigatureLayout {
    TerminalTextLayout layout;
    uint8_t text[4096];
    size_t length = 0;
    float width = 0, height = 0;
    uint32_t style = 0;
    uint64_t used = 0;
};
LongLigatureLayout longLayouts[8];
uint64_t layoutClock;
HRESULT longLigatureLayout(const uint8_t* text, size_t length, uint32_t flags, float width, float height, TerminalTextLayout*& result) {
    if (length > sizeof(longLayouts[0].text)) return E_INVALIDARG;
    LongLigatureLayout* oldest = &longLayouts[0];
    for (auto& entry : longLayouts) {
        if (entry.length == length && entry.width == width && entry.height == height && entry.style == (flags & 3) &&
            memcmp(entry.text, text, length) == 0) {
            entry.used = ++layoutClock; result = &entry.layout; return S_OK;
        }
        if (entry.used < oldest->used) oldest = &entry;
    }
    oldest->length = 0;
    const HRESULT status = oldest->layout.initialize(textFactory, terminalFonts[flags & 3], text, length, width, height);
    if (FAILED(status)) return status;
    memcpy(oldest->text, text, length);
    oldest->length = length; oldest->width = width; oldest->height = height; oldest->style = flags & 3;
    oldest->used = ++layoutClock; result = &oldest->layout;
    return S_OK;
}
struct LigatureTile {
    float width, offset;
    uint32_t length;
};
HRESULT paintLigatureTile(ID2D1RenderTarget* target, ID2D1SolidColorBrush* brush, const uint8_t* bytes, size_t length,
    uint32_t flags, float x, float y, float width, float height) {
    if (length < sizeof(LigatureTile)) return E_INVALIDARG;
    LigatureTile key;
    memcpy(&key, bytes, sizeof(key));
    if (key.length != length - sizeof(key)) return E_INVALIDARG;
    TerminalTextLayout* layout;
    const HRESULT result = longLigatureLayout(bytes + sizeof(key), key.length, flags, key.width, height, layout);
    if (SUCCEEDED(result)) {
        brush->SetColor(D2D1::ColorF(1, 1, 1, 1));
        // Integer pixel tile edges keep the atlas padding from blending the same ink twice.
        target->PushAxisAlignedClip(D2D1::RectF(x, 0, x + width, 512 / dpiScale), D2D1_ANTIALIAS_MODE_ALIASED);
        layout->draw(target, brush, x - key.offset, y);
        target->PopAxisAlignedClip();
    }
    return result;
}
HRESULT measureLigatureTile(const uint8_t* bytes, size_t length, uint32_t flags, float width, float height, D2D1_RECT_F& bounds) {
    if (length < sizeof(LigatureTile)) return E_INVALIDARG;
    LigatureTile key;
    memcpy(&key, bytes, sizeof(key));
    if (key.length != length - sizeof(key)) return E_INVALIDARG;
    TerminalTextLayout* layout;
    const HRESULT result = longLigatureLayout(bytes + sizeof(key), key.length, flags, key.width, height, layout);
    if (SUCCEEDED(result)) {
        const auto ink = layout->bounds();
        bounds = D2D1::RectF(0, ink.top, width, ink.bottom);
    }
    return result;
}
HRESULT drawLigature(float x, float y, const uint8_t* text, size_t length, uint32_t flags, uint32_t color) {
    const float width = length * cellWidth;
    if (width * dpiScale <= 384)
        return renderer->terminal.drawGlyph(x, y, width, cellHeight, text, length, flags, color, paintAtlasGlyph, 255, false, measureAtlasGlyph, true);
    TerminalTextLayout* layout;
    HRESULT result = longLigatureLayout(text, length, flags, width, cellHeight, layout);
    if (FAILED(result)) return result;
    const auto ink = layout->bounds();
    const float first = floorf((x + ink.left) * dpiScale), last = ceilf((x + ink.right) * dpiScale);
    uint8_t keyBytes[4096 + sizeof(LigatureTile)];
    if (length > sizeof(keyBytes) - sizeof(LigatureTile)) return E_INVALIDARG;
    memcpy(keyBytes + sizeof(LigatureTile), text, length);
    for (float left = first; left < last && SUCCEEDED(result); left += 384) {
        const float tileWidth = fminf(384, last - left) / dpiScale;
        const LigatureTile key = { width, left / dpiScale - x, (uint32_t)length };
        memcpy(keyBytes, &key, sizeof(key));
        result = renderer->terminal.drawGlyph(left / dpiScale, y, tileWidth, cellHeight, keyBytes, sizeof(key) + length,
            flags, color, paintLigatureTile, 255, false, measureLigatureTile, true);
    }
    return result;
}
}
void clearTerminalDrawingFontCache() {
    measuredAtlasLayout.reset();
    for (auto& entry : longLayouts) { entry.layout.reset(); entry.length = 0; entry.used = 0; }
    layoutClock = 0;
    clearTerminalTypographyCache();
}
extern "C" int vex_draw_run(uint16_t column, uint16_t row, uint16_t cells, const uint8_t* utf8, size_t length, uint32_t foreground, uint32_t background, uint32_t underline_color, uint32_t flags) {
    const float x = gridLeft + column * cellWidth, y = gridTop + row * cellHeight, width = cells * cellWidth;
    HRESULT result = S_OK;
    if (cellLayer != 2 && background != paneBackground) result = renderer->terminal.drawSolid(snapDip(x), snapDip(y), snapDip(x + width), snapDip(y + cellHeight), background);
    if (cellLayer == 1 || (flags & 64) || FAILED(result)) return (int)renderer->terminalResult(result);
    if (length) {
        if (!utf8 || length > 65536) return (int)renderer->terminalResult(E_INVALIDARG);
        size_t trimmed = length;
        while (trimmed && utf8[trimmed - 1] == ' ') trimmed--;
        bool ascii = length == cells;
        for (size_t i = 0; ascii && i < trimmed; i++) ascii = utf8[i] >= 32 && utf8[i] <= 126;
        if (ascii) {
            for (size_t i = 0; i < trimmed && SUCCEEDED(result);) {
                size_t start = trimmed - i, end = start;
                if (ligatures) ligatures->next(utf8 + i, trimmed - i, flags, start, end);
                for (size_t plain = 0; plain < start && SUCCEEDED(result); ++plain) {
                    const size_t col = i + plain;
                    if (utf8[col] != ' ') result = renderer->terminal.drawGlyph(x + (float)col * cellWidth, y, cellWidth, cellHeight,
                        utf8 + col, 1, flags, foreground, paintAtlasGlyph, 255, false, measureAtlasGlyph, true);
                }
                if (end > start && SUCCEEDED(result)) result = drawLigature(x + (float)(i + start) * cellWidth, y, utf8 + i + start, end - start, flags, foreground);
                i += end;
            }
        } else if (trimmed) {
            const bool cellAligned = terminalCellGlyph(utf8, trimmed);
            result = renderer->terminal.drawGlyph(x, y, width, cellHeight, utf8, trimmed, flags, foreground, paintAtlasGlyph, 255, cellAligned, cellAligned ? nullptr : measureAtlasGlyph, !cellAligned);
        }
    }
    const uint32_t underlineStyle = (flags >> 2) & 7u;
    const float px = dpiScale > 0.0f ? (1.0f / dpiScale) : 1.0f;
    const float lightT = fmaxf(px, roundf(dpiScale) * px);
    if (SUCCEEDED(result) && underlineStyle != 0) {
        const float runLeft = snapDip(x), runRight = snapDip(x + width);
        if (underlineStyle == 1) {
            const float uy = snapDip(y + cellHeight - lightT - px);
            result = renderer->terminal.drawSolid(runLeft, uy, runRight, uy + lightT, underline_color);
        } else if (underlineStyle == 2) {
            const float bottomY = snapDip(y + cellHeight - lightT);
            const float topY = snapDip(bottomY - 2.0f * lightT);
            result = renderer->terminal.drawSolid(runLeft, topY, runRight, topY + lightT, underline_color);
            if (SUCCEEDED(result)) result = renderer->terminal.drawSolid(runLeft, bottomY, runRight, bottomY + lightT, underline_color);
        } else if (underlineStyle >= 3 && underlineStyle <= 5) {
            const uint8_t key[2] = { 0xff, (uint8_t)underlineStyle };
            for (uint16_t c = 0; c < cells && SUCCEEDED(result); ++c) {
                result = renderer->terminal.drawGlyph(x + (float)c * cellWidth, y, cellWidth, cellHeight,
                    key, sizeof(key), 0, underline_color, paintAtlasGlyph, 255, true, nullptr, false);
            }
        }
    }
    if (SUCCEEDED(result) && (flags & 32)) {
        const float sy = snapDip(y + cellHeight * 0.55f);
        result = renderer->terminal.drawSolid(snapDip(x), sy, snapDip(x + width), sy + lightT, foreground);
    }
    if (SUCCEEDED(result) && (flags & 128)) {
        const float oy = snapDip(y);
        result = renderer->terminal.drawSolid(snapDip(x), oy, snapDip(x + width), oy + lightT, foreground);
    }
    return (int)renderer->terminalResult(result);
}
extern "C" void vex_terminal_cell_layer(uint32_t layer) { cellLayer = layer; }
// Edge cells paint their own surface into the padding beside them, so a colored
// row or column reaches the pane edge instead of stopping at the cell grid. This
// stays outside the geometry cache: it depends on pane bounds, which change
// while the cached cells are still valid. Returns 0 when nothing may extend,
// 1 for the left/right sides, 3 when the top and bottom may extend too.
extern "C" uint32_t vex_terminal_edge_begin() {
    if (!edgeFillAllowed || scrollGuard) return 0;
    D3D12_RECT clip = edgeClip;
    // Smooth scrolling clips by whole rows, so only the sides can follow it.
    if (scrollOffsetActive) { clip.top = activeClip.top; clip.bottom = activeClip.bottom; }
    if (clip.left >= clip.right || clip.top >= clip.bottom) return 0;
    if (FAILED(renderer->terminalResult(renderer->terminal.setClip(clip)))) return 0;
    return scrollOffsetActive ? 1u : 3u;
}
extern "C" void vex_terminal_edge_end() {
    renderer->terminalResult(renderer->terminal.setClip(activeClip));
}
/* edge: 0 left, 1 right (rows first..first+count); 2 top, 3 bottom (columns); 4-7 corners tl, tr, bl, br. */
extern "C" int vex_draw_edge_fill(uint32_t edge, uint16_t first, uint16_t count, uint16_t columns, uint16_t rows, uint32_t color) {
    if (color == paneBackground) return 0;
    const float width = columns * cellWidth, height = rows * cellHeight;
    const float rowTop = first * cellHeight, rowBottom = (first + count) * cellHeight;
    const float columnLeft = first * cellWidth, columnRight = (first + count) * cellWidth;
    float left, top, right, bottom;
    switch (edge) {
    case 0: left = edgeLeft; right = 0; top = rowTop; bottom = rowBottom; break;
    case 1: left = width; right = edgeRight; top = rowTop; bottom = rowBottom; break;
    case 2: left = columnLeft; right = columnRight; top = edgeTop; bottom = 0; break;
    case 3: left = columnLeft; right = columnRight; top = height; bottom = edgeBottom; break;
    case 4: left = edgeLeft; right = 0; top = edgeTop; bottom = 0; break;
    case 5: left = width; right = edgeRight; top = edgeTop; bottom = 0; break;
    case 6: left = edgeLeft; right = 0; top = height; bottom = edgeBottom; break;
    case 7: left = width; right = edgeRight; top = height; bottom = edgeBottom; break;
    default: return (int)renderer->terminalResult(E_INVALIDARG);
    }
    return (int)renderer->terminalResult(renderer->terminal.drawSolid(snapDip(left), snapDip(top), snapDip(right), snapDip(bottom), color));
}
extern "C" int vex_draw_terminal_image(VexTerminalImage image) {
    const float bounds[] = { gridLeft + image.left * cellWidth, gridTop + image.top * cellHeight,
        gridLeft + image.right * cellWidth, gridTop + image.bottom * cellHeight };
    const float uv[] = { image.u0, image.v0, image.u1, image.v1 };
    return (int)renderer->terminalResult(renderer->terminal.drawImage(image.generation, image.rgba, image.width, image.height, bounds, uv));
}
extern "C" void vex_draw_cursor(uint16_t column, uint16_t row, uint32_t style, uint32_t color) {
    const float x = gridLeft + column * cellWidth, y = gridTop + row * cellHeight;
    HRESULT result;
    if (style == 0) result = renderer->terminal.drawSolid(x, y, x + 1.5f, y + cellHeight, color);
    else if (style == 1) result = renderer->terminal.drawSolid(snapDip(x), snapDip(y), snapDip(x + cellWidth), snapDip(y + cellHeight), color);
    else if (style == 2) result = renderer->terminal.drawSolid(x, y + cellHeight - 2, x + cellWidth, y + cellHeight, color);
    else {
        result = renderer->terminal.drawSolid(x, y, x + cellWidth, y + 1, color);
        if (SUCCEEDED(result)) result = renderer->terminal.drawSolid(x, y + cellHeight - 1, x + cellWidth, y + cellHeight, color);
        if (SUCCEEDED(result)) result = renderer->terminal.drawSolid(x, y + 1, x + 1, y + cellHeight - 1, color);
        if (SUCCEEDED(result)) result = renderer->terminal.drawSolid(x + cellWidth - 1, y + 1, x + cellWidth, y + cellHeight - 1, color);
    }
    renderer->terminalResult(result);
}
extern "C" int vex_terminal_geometry_begin(VexTerminalGeometryKey key, bool* reused) {
    if (!reused) return (int)renderer->terminalResult(E_INVALIDARG);
    const uint32_t scalars[] = {
        key.pane_id, key.columns, key.rows, key.background, key.foreground, key.cursor,
        key.selection_background, key.accent, key.is_dark | (scrollGuard ? 8u : 0u),
        key.link_rows, key.link_start, key.link_end, key.cursor_row, key.cursor_column
    };
    const float geometry[] = { gridLeft, gridTop, cellWidth, cellHeight };
    return (int)renderer->terminalResult(renderer->terminal.beginGeometry(key.generation, scalars, geometry, *reused));
}
extern "C" void vex_terminal_geometry_end(bool complete) { renderer->terminal.endGeometry(complete); }
extern "C" void vex_terminal_scroll_offset(float rows, bool guard, uint16_t viewport_rows) {
    if (!isfinite(rows)) return;
    scrollGuard = guard;
    renderer->terminal.setPreviewTransform(1, paneOriginX, paneOriginY + rows * cellHeight);
    D3D12_RECT clip = paneClip;
    const float edge = (paneOriginY + (guard ? rows : viewport_rows + rows) * cellHeight) * dpiScale;
    if (guard) {
        clip.top = (LONG)fmaxf((float)clip.top, roundf(edge));
        clip.bottom = (LONG)fminf((float)clip.bottom, roundf((paneOriginY + viewport_rows * cellHeight) * dpiScale));
    } else clip.bottom = (LONG)fminf((float)clip.bottom, roundf(edge));
    activeClip = clip; scrollOffsetActive = true;
    renderer->terminalResult(renderer->terminal.setClip(clip));
}
extern "C" void vex_begin_terminal_preview(VexPaneRect bounds, uint16_t columns, uint16_t rows) {
    cellLayer = 0; scrollGuard = false; edgeFillAllowed = false;
    gridLeft = 0; gridTop = 0;
    const float factor = fminf(bounds.width / fmaxf(1, columns * cellWidth), bounds.height / fmaxf(1, rows * cellHeight));
    const D3D12_RECT clip = {
        (LONG)fmaxf(0, bounds.x * dpiScale), (LONG)fmaxf(0, bounds.y * dpiScale),
        (LONG)fminf((float)renderer->width(), (bounds.x + bounds.width) * dpiScale),
        (LONG)fminf((float)renderer->height(), (bounds.y + bounds.height) * dpiScale)
    };
    renderer->beginTerminalPass(clip);
    renderer->terminal.setPreviewTransform(factor, bounds.x, bounds.y);
}
extern "C" void vex_end_pane() {
    scrollGuard = false; edgeFillAllowed = false;
    renderer->terminal.setPreviewTransform();
    renderer->endTerminalPass();
}
