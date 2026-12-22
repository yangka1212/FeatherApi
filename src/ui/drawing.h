#pragma once

#include "ui/theme.h"

namespace ui::drawing {

inline HFONT createFont(const theme::FontSpec& spec, UINT dpi) {
    return CreateFontW(-MulDiv(spec.height, dpi, 96), 0, 0, 0, spec.weight,
                       FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                       CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, spec.pitch, spec.family);
}

// All dimensions here are device pixels. Callers scale DIPs or dialog units once.
inline void roundedRect(HDC dc, const RECT& rect, COLORREF fill, COLORREF edge,
                        int diameter, int stroke=1) {
    HPEN pen=stroke==1 ? nullptr : CreatePen(PS_SOLID, stroke, edge);
    auto oldPen=SelectObject(dc, pen ? (HGDIOBJ)pen : GetStockObject(DC_PEN));
    auto oldBrush=SelectObject(dc, GetStockObject(DC_BRUSH));
    COLORREF oldEdge=SetDCPenColor(dc, edge);
    COLORREF oldFill=SetDCBrushColor(dc, fill);
    RoundRect(dc, rect.left, rect.top, rect.right, rect.bottom, diameter, diameter);
    SetDCBrushColor(dc, oldFill);
    SetDCPenColor(dc, oldEdge);
    SelectObject(dc, oldBrush);
    SelectObject(dc, oldPen);
    if(pen)DeleteObject(pen);
}

inline void focusRing(HDC dc, const RECT& rect, COLORREF color, int diameter, int stroke) {
    HPEN pen=CreatePen(PS_SOLID, stroke, color);
    auto oldPen=SelectObject(dc, pen);
    auto oldBrush=SelectObject(dc, GetStockObject(NULL_BRUSH));
    RoundRect(dc, rect.left, rect.top, rect.right, rect.bottom, diameter, diameter);
    SelectObject(dc, oldBrush);
    SelectObject(dc, oldPen);
    DeleteObject(pen);
}

inline void solidRect(HDC dc, const RECT& rect, COLORREF color) {
    COLORREF previous=SetDCBrushColor(dc,color);
    FillRect(dc,&rect,(HBRUSH)GetStockObject(DC_BRUSH));
    SetDCBrushColor(dc,previous);
}

// Paint only the requested area, keeping the caller's coordinate system.
// If GDI cannot allocate the buffer, draw directly into the destination.
class PaintBuffer {
public:
    PaintBuffer(HDC target, const RECT& area) : target_(target), area_(area) {
        dc_=CreateCompatibleDC(target);
        if(!dc_)return;
        bitmap_=CreateCompatibleBitmap(target,width(),height());
        if(!bitmap_)return;
        previous_=SelectObject(dc_,bitmap_);
        if(previous_)SetViewportOrgEx(dc_,-area.left,-area.top,nullptr);
    }

    PaintBuffer(const PaintBuffer&)=delete;
    PaintBuffer& operator=(const PaintBuffer&)=delete;

    ~PaintBuffer() {
        if(previous_) {
            BitBlt(target_,area_.left,area_.top,width(),height(),dc_,area_.left,area_.top,SRCCOPY);
            SelectObject(dc_,previous_);
        }
        if(bitmap_)DeleteObject(bitmap_);
        if(dc_)DeleteDC(dc_);
    }

    HDC context() const { return previous_ ? dc_ : target_; }

private:
    int width() const { return area_.right-area_.left; }
    int height() const { return area_.bottom-area_.top; }

    HDC target_;
    RECT area_;
    HDC dc_{};
    HBITMAP bitmap_{};
    HGDIOBJ previous_{};
};

inline void drawBufferedItem(const DRAWITEMSTRUCT& item, void (*paint)(const DRAWITEMSTRUCT&)) {
    if(IsRectEmpty(&item.rcItem))return;
    PaintBuffer buffer(item.hDC,item.rcItem);
    DRAWITEMSTRUCT buffered=item;
    buffered.hDC=buffer.context();
    paint(buffered);
}

} // namespace ui::drawing
