#pragma once

#include <windows.h>
#include <cmath>
#include <cwchar>

namespace ntk::level_desk {

enum class Mode { StudioBar, Tower, VuNeedle, Arc, LedDots, SlimRail };
enum class Palette { Gold, RoyalBlue, SkyBlue, RoyalPurple, Olive, White };
inline constexpr const wchar_t* ModeNames[]{L"Studio Bar", L"Tower", L"VU Needle", L"Arc", L"LED Dots", L"Slim Rail"};
inline constexpr const wchar_t* PaletteNames[]{L"Gold", L"Royal Blue", L"Sky Blue", L"Royal Purple", L"Olive Green", L"White"};

inline COLORREF Accent(Palette p, bool dark) noexcept {
    switch (p) {
        case Palette::RoyalBlue: return dark ? RGB(119,155,255) : RGB(35,72,183);
        case Palette::SkyBlue: return dark ? RGB(132,202,250) : RGB(0,99,152);
        case Palette::RoyalPurple: return dark ? RGB(181,150,255) : RGB(100,61,162);
        case Palette::Olive: return dark ? RGB(182,197,119) : RGB(76,97,27);
        case Palette::White: return dark ? RGB(255,255,255) : RGB(255,255,255);
        default: return dark ? RGB(241,208,126) : RGB(125,83,11);
    }
}
inline float Decibels(float linearPeak) noexcept {
    if (!std::isfinite(linearPeak) || linearPeak <= 0.001f) return -60.f;
    return linearPeak >= 1.f ? 0.f : 20.f * std::log10(linearPeak);
}
namespace detail {
inline void shape(HDC dc, int x, int y, int w, int h, COLORREF c, int radius = 0, bool circle = false) noexcept {
    if (w <= 0 || h <= 0) return;
    SetDCBrushColor(dc, c);
    if (circle) Ellipse(dc, x, y, x+w, y+h);
    else if (radius) RoundRect(dc, x, y, x+w, y+h, radius, radius);
    else {
        RECT r{x,y,x+w,y+h};
        FillRect(dc, &r, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    }
}
inline void line(HDC dc, int x1, int y1, int x2, int y2, COLORREF c, int width = 1) noexcept {
    HPEN p = CreatePen(PS_SOLID,width,c);
    if (!p) return;
    HGDIOBJ old = SelectObject(dc,p);
    MoveToEx(dc,x1,y1,nullptr);
    LineTo(dc,x2,y2);
    SelectObject(dc,old);
    DeleteObject(p);
}
}  // namespace detail

// Draw during WM_PAINT, using the caller's font and a normalized instantaneous PCM peak.
// clipHeld can report a previous clipped buffer; inputActive=false suppresses stale readings.
inline void Draw(HDC dc, RECT bounds, float linearPeak, Mode mode, Palette palette, bool dark,
                 bool inputActive = true, bool clipHeld = false) noexcept {
    const int width = bounds.right-bounds.left, height = bounds.bottom-bounds.top;
    if (!dc || width < 36 || height < 24) return;
    const int saved = SaveDC(dc);
    if (!saved) return;
    IntersectClipRect(dc,bounds.left,bounds.top,bounds.right,bounds.bottom);
    SelectObject(dc,GetStockObject(DC_BRUSH));
    SelectObject(dc,GetStockObject(NULL_PEN));
    SetBkMode(dc, TRANSPARENT);
    const COLORREF bg = dark ? RGB(21,29,53) : RGB(235,239,249);
    const COLORREF border = dark ? RGB(64,77,117) : RGB(181,191,217);
    const COLORREF ink = dark ? RGB(248,246,255) : RGB(22,33,76);
    const COLORREF muted = dark ? RGB(186,197,222) : RGB(73,88,123);
    const COLORREF track = dark ? RGB(51,60,85) : RGB(199,208,229);
    const COLORREF whiteOutline = RGB(93,106,136);
    const COLORREF active = Accent(palette,dark);
    const COLORREF warning = dark ? RGB(247,197,111) : RGB(133,84,12);
    const COLORREF danger = dark ? RGB(255,155,161) : RGB(169,36,54);
    const bool outline = !dark && palette == Palette::White;
    const float db = Decibels(inputActive ? linearPeak : 0.f);
    const float fraction = (db+60.f)/60.f;
    const bool clipping = inputActive && (clipHeld || db >= -0.01f);
    const bool quiet = db < -36.f;
    const bool nearClip = db >= -6.f;
    const wchar_t* status = !inputActive ? L"NO INPUT" : clipping ? L"CLIPPING" :
                            nearClip ? L"NEAR CLIPPING" : quiet ? L"QUIET" : L"IN RANGE";
    const COLORREF statusColor = clipping ? danger : nearClip ? warning : quiet || !inputActive ?
                                 muted : outline ? ink : active;
    detail::shape(dc,bounds.left,bounds.top,width,height,border,14);
    detail::shape(dc,bounds.left+1,bounds.top+1,width-2,height-2,bg,13);
    const int padding = height >= 86 ? 12 : 8;
    const int x = bounds.left+padding, right=bounds.right-padding, w=right-x;
    const int top = bounds.top+padding;
    TEXTMETRICW metric{}; GetTextMetricsW(dc, &metric);
    const int fontHeight = metric.tmHeight > 0 ? metric.tmHeight : 14;
    const bool fullHeader = w >= 200;
    const int bottom = bounds.bottom-padding;
    RECT statusRect{x,bottom-fontHeight,right,bottom};
    if (height >= fontHeight*2+padding*3+6 || height < fontHeight*2+padding*2) {
        if (height < fontHeight*2+padding*2) statusRect = RECT{x,bounds.top,right,bounds.bottom};
        SetTextColor(dc,statusColor);
        DrawTextW(dc,status,-1,&statusRect,DT_CENTER|DT_VCENTER|DT_SINGLELINE|DT_END_ELLIPSIS|DT_NOPREFIX);
        if (statusRect.bottom==bounds.bottom) { RestoreDC(dc,saved); return; }
    } else {
        SetTextColor(dc,statusColor);
        DrawTextW(dc,status,-1,&statusRect,DT_LEFT|DT_VCENTER|DT_SINGLELINE|DT_END_ELLIPSIS|DT_NOPREFIX);
    }
    wchar_t reading[24]{};
    if (!inputActive || db <= -60.f) std::swprintf(reading,24,L"%ls",L"\x2014 dBFS");
    else std::swprintf(reading,24,L"%.0f dBFS",db > -0.5f ? 0.f : db);
    const int graphicsTop = top + fontHeight + 3;
    const int graphicsBottom = statusRect.top - 3;
    RECT numeric{x,top,right,top+fontHeight};
    if (graphicsBottom-graphicsTop < 6) numeric = statusRect;
    if (fullHeader && numeric.bottom != statusRect.bottom) {
        RECT label{x,top,right-90,top+fontHeight};
        SetTextColor(dc,muted);
        DrawTextW(dc,L"LIVE INPUT LEVEL",-1,&label,DT_SINGLELINE|DT_VCENTER|DT_END_ELLIPSIS|DT_NOPREFIX);
    }
    if (numeric.bottom != statusRect.bottom || w >= 132) {
        SetTextColor(dc,ink);
        DrawTextW(dc,reading,-1,&numeric,DT_SINGLELINE|DT_RIGHT|DT_VCENTER|DT_END_ELLIPSIS|DT_NOPREFIX);
    }
    const int h = graphicsBottom-graphicsTop;
    if (h < 6 || w < 10) { RestoreDC(dc,saved); return; }
    const int cy = graphicsTop+h/2;
    auto tickColor = [&](float f, float step) {
        if (fraction<=0 || fraction+step*.30f < f) return track;
        return f >= .98f && clipping ? danger : f >= .87f ? warning : active;
    };
    auto mark = [&](int px,int py,int pw,int ph,COLORREF c,int r,bool circle=false) {
        if (outline && c==active && pw>=4 && ph>=4) {
            detail::shape(dc,px,py,pw,ph,whiteOutline,r,circle);
            detail::shape(dc,px+1,py+1,pw-2,ph-2,c,r,circle);
        } else detail::shape(dc,px,py,pw,ph,outline && c==active ? whiteOutline : c,r,circle);
    };

    if (mode==Mode::StudioBar || mode==Mode::LedDots) {
        const bool dots = mode==Mode::LedDots;
        const int target = dots ? 14 : 24;
        const int count = w/6 < target ? w/6 : target;
        const int barH = h<20 ? h : 20;
        for (int i=0;i<count;++i) {
            const int left=x+i*w/count;
            const int cellW=(i+1)*w/count-i*w/count;
            int fillW=cellW-3;
            if (dots) {
                if (fillW>11) fillW=11;
                if (fillW>barH) fillW=barH;
            }
            const int fillH=dots ? fillW : barH;
            mark(left+(dots ? (cellW-fillW)/2 : 0),cy-fillH/2,fillW,fillH,
                 tickColor(static_cast<float>(i+1)/count,1.f/count),4,dots);
        }
    } else if (mode==Mode::Tower) {
        const int count = h/4 < 12 ? h/4 : 12;
        const int towerW = w/3 < 46 ? w/3 : 46;
        for (int i=0;i<count;++i) {
            const int base=graphicsBottom-i*h/count;
            const int row=h*(i+1)/count-h*i/count;
            const int left = x+(w-towerW)/2;
            mark(left,base-row,towerW,row-1,tickColor(static_cast<float>(i+1)/count,1.f/count),3);
            if (i%3==0) detail::shape(dc,left+towerW+5,base-row/2,7,1,track);
        }
    } else if (mode==Mode::SlimRail) {
        const int rail=h/2<10 ? h/2 : 10, base=cy-rail/2;
        mark(x,base,w,rail,track,rail);
        mark(x,base,static_cast<int>(w*fraction),rail,clipping ? danger : active,rail);
        const int cue=x+static_cast<int>(w*.90f);
        detail::shape(dc,cue,base-3,2,rail+6,warning);
    } else {
        const bool needle = mode==Mode::VuNeedle;
        const int radius=(h-1)<w/2 ? h-1 : w/2;
        const int center=x+w/2, pivot=graphicsBottom-1;
        auto point = [&](float f,int r) {
            const double angle=3.141592653589793*(.96-.92*f);
            return POINT{center+static_cast<int>(std::lround(r*std::cos(angle))),
                         pivot-static_cast<int>(std::lround(r*std::sin(angle)))};
        };
        const int number = radius<23 ? 12 : 24;
        for (int i=0;i<=number;++i) {
            const float f=static_cast<float>(i)/number;
            const int tickLength=needle ? (i%6==0 ? 7 : 4) : (radius>=30 ? 9 : 5);
            const int inner=radius>tickLength ? radius-tickLength : 0;
            const POINT outer=point(f,radius), tip=point(f,inner);
            const COLORREF c=tickColor(f,1.f/number);
            detail::line(dc,outer.x,outer.y,tip.x,tip.y,outline && c==active ? whiteOutline : c,
                         !needle && radius>=30 ? 3 : 2);
        }
        if (needle && inputActive && fraction>0.f) {
            const POINT tip=point(fraction,radius>3 ? radius-3 : radius);
            detail::line(dc,center,pivot,tip.x,tip.y,clipping ? danger : warning,2);
            detail::shape(dc,center-3,pivot-3,6,6,clipping ? danger : warning,0,true);
        }
    }
    RestoreDC(dc,saved);
}
}  // namespace ntk::level_desk
