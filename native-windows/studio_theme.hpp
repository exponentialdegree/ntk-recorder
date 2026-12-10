#pragma once
#include <windows.h>
#include <algorithm>
#include <array>

namespace ntk {
enum class Theme : DWORD { System = 0, Light = 1, Dark = 2 };
struct Palette {
    COLORREF canvas, panel, inset, line, ink, muted, mint, mintInk, coral, coralInk;
};
inline Palette palette(bool dark, bool highContrast) {
    if (highContrast) return {GetSysColor(COLOR_WINDOW), GetSysColor(COLOR_WINDOW),
        GetSysColor(COLOR_WINDOW), GetSysColor(COLOR_WINDOWTEXT), GetSysColor(COLOR_WINDOWTEXT),
        GetSysColor(COLOR_WINDOWTEXT), GetSysColor(COLOR_HIGHLIGHT), GetSysColor(COLOR_HIGHLIGHTTEXT),
        GetSysColor(COLOR_HIGHLIGHT), GetSysColor(COLOR_HIGHLIGHTTEXT)};
    if (dark) return {RGB(17,20,25), RGB(26,32,40), RGB(18,23,29), RGB(55,64,76),
        RGB(246,245,238), RGB(170,184,194), RGB(169,234,216), RGB(18,41,36),
        RGB(255,155,131), RGB(54,20,16)};
    return {RGB(241,245,247), RGB(255,255,255), RGB(230,237,239), RGB(191,204,211),
        RGB(21,31,40), RGB(69,83,96), RGB(18,102,80), RGB(255,255,255),
        RGB(174,55,40), RGB(255,255,255)};
}
inline bool systemDark() {
    DWORD v = 1, length = sizeof(v);
    return RegGetValueW(HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
        L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &v, &length) == ERROR_SUCCESS && v == 0;
}
inline Theme loadTheme() {
    DWORD v = 0, length = sizeof(v);
    const auto result = RegGetValueW(HKEY_CURRENT_USER, L"Software\\NTK\\RecorderNative",
        L"Theme", RRF_RT_REG_DWORD, nullptr, &v, &length);
    return result == ERROR_SUCCESS && v <= 2 ? static_cast<Theme>(v) : Theme::System;
}
inline void saveTheme(Theme theme) {
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER,L"Software\\NTK\\RecorderNative",0,nullptr,
        0,KEY_SET_VALUE,nullptr,&key,nullptr) != ERROR_SUCCESS) return;
    const auto v = static_cast<DWORD>(theme);
    RegSetValueExW(key,L"Theme",0,REG_DWORD,reinterpret_cast<const BYTE*>(&v),sizeof(v));
    RegCloseKey(key);
}
inline void updateCaption(HWND hwnd,bool dark) {
    const auto dll=LoadLibraryW(L"dwmapi.dll");
    if (!dll) return;
    using SetAttribute = HRESULT (WINAPI*)(HWND,DWORD,LPCVOID,DWORD);
    const auto proc = reinterpret_cast<SetAttribute>(GetProcAddress(dll,"DwmSetWindowAttribute"));
    const BOOL useDark=dark;
    if (proc) {
        if (FAILED(proc(hwnd,20,&useDark,sizeof(useDark)))) proc(hwnd,19,&useDark,sizeof(useDark));
    }
    FreeLibrary(dll);
}
inline void rectangle(HDC dc,RECT r,COLORREF color) {
    HBRUSH brush=CreateSolidBrush(color); FillRect(dc,&r,brush); DeleteObject(brush);
}
inline void roundBox(HDC dc,RECT r,int radius,COLORREF color,COLORREF stroke) {
    HBRUSH brush=CreateSolidBrush(color); HPEN pen=CreatePen(PS_SOLID,1,stroke);
    const auto oldBrush=SelectObject(dc,brush); const auto oldPen=SelectObject(dc,pen);
    RoundRect(dc,r.left,r.top,r.right,r.bottom,radius,radius);
    SelectObject(dc,oldPen); SelectObject(dc,oldBrush); DeleteObject(pen); DeleteObject(brush);
}
}
