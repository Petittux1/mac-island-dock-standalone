#pragma once

#include <windows.h>
#include <commctrl.h>
#include <d2d1.h>
#include <dwrite.h>
#include <dwmapi.h>
#include <uxtheme.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cwchar>
#include <string>

namespace macui {

// Core dark graphite design tokens (strictly no purple-everywhere AI gradients)
inline constexpr COLORREF kCanvasColorRef = RGB(22, 23, 27);
inline constexpr COLORREF kSidebarColorRef = RGB(28, 29, 34);
inline constexpr COLORREF kTitlebarColorRef = RGB(30, 31, 37);
inline constexpr COLORREF kSurfaceColorRef = RGB(38, 40, 48);
inline constexpr COLORREF kBorderColorRef = RGB(52, 55, 64);
inline constexpr COLORREF kTextPrimaryRef = RGB(245, 246, 248);
inline constexpr COLORREF kTextSecondaryRef = RGB(161, 166, 179);
inline constexpr COLORREF kTextMutedRef = RGB(109, 114, 128);
inline constexpr COLORREF kAccentRef = RGB(10, 132, 255);
inline constexpr COLORREF kSelectionBgRef = RGB(31, 61, 102);

inline D2D1_COLOR_F D2DColor(uint32_t rgb, float alpha = 1.0f) {
    return D2D1::ColorF(
        static_cast<float>((rgb >> 16) & 0xFF) / 255.0f,
        static_cast<float>((rgb >> 8) & 0xFF) / 255.0f,
        static_cast<float>(rgb & 0xFF) / 255.0f,
        alpha);
}

inline D2D1_COLOR_F kCanvasD2D() { return D2DColor(0x16171B, 1.0f); }
inline D2D1_COLOR_F kSidebarD2D() { return D2DColor(0x1C1D22, 1.0f); }
inline D2D1_COLOR_F kTitlebarD2D() { return D2DColor(0x1E1F25, 1.0f); }
inline D2D1_COLOR_F kSurfaceD2D() { return D2DColor(0x262830, 1.0f); }
inline D2D1_COLOR_F kSurfaceHoverD2D() { return D2DColor(0x2E313B, 1.0f); }
inline D2D1_COLOR_F kBorderHairlineD2D() { return D2DColor(0xFFFFFF, 0.08f); }
inline D2D1_COLOR_F kHoverOverlayD2D() { return D2DColor(0xFFFFFF, 0.07f); }
inline D2D1_COLOR_F kSelectionFillD2D() { return D2DColor(0x0A84FF, 0.24f); }
inline D2D1_COLOR_F kAccentD2D() { return D2DColor(0x0A84FF, 1.0f); }
inline D2D1_COLOR_F kTextPrimaryD2D() { return D2DColor(0xF5F6F8, 1.0f); }
inline D2D1_COLOR_F kTextSecondaryD2D() { return D2DColor(0xA1A6B3, 1.0f); }
inline D2D1_COLOR_F kTextMutedD2D() { return D2DColor(0x6D7280, 1.0f); }

// Semantic hardware / action colors
inline D2D1_COLOR_F kCpuBlueD2D() { return D2DColor(0x0A84FF, 1.0f); }
inline D2D1_COLOR_F kMemGreenD2D() { return D2DColor(0x30D158, 1.0f); }
inline D2D1_COLOR_F kGpu0PurpleD2D() { return D2DColor(0xBF5AF2, 1.0f); }
inline D2D1_COLOR_F kGpu1CyanD2D() { return D2DColor(0x64D2FF, 1.0f); }
inline D2D1_COLOR_F kDiskOrangeD2D() { return D2DColor(0xFF9F0A, 1.0f); }
inline D2D1_COLOR_F kNetTealD2D() { return D2DColor(0x40C8E0, 1.0f); }
inline D2D1_COLOR_F kDangerRedD2D() { return D2DColor(0xFF453A, 1.0f); }

// Spacing scale (multiples of 4 DIP)
inline constexpr float kSpace4 = 4.0f;
inline constexpr float kSpace8 = 8.0f;
inline constexpr float kSpace12 = 12.0f;
inline constexpr float kSpace16 = 16.0f;
inline constexpr float kSpace20 = 20.0f;
inline constexpr float kSpace24 = 24.0f;

// Traffic light layout constants (in DIP)
inline constexpr float kTrafficLeftMargin = 16.0f;
inline constexpr float kTrafficRadius = 6.0f;
inline constexpr float kTrafficSpacing = 20.0f;

// Fonts
inline constexpr PCWSTR kFontUi = L"Microsoft YaHei UI";
inline constexpr PCWSTR kFontMono = L"Consolas";
inline constexpr PCWSTR kFontIcon = L"Segoe Fluent Icons";

inline void EnableMacDarkModeForApp() {
    HMODULE ux = LoadLibraryW(L"uxtheme.dll");
    if (!ux) return;
    // Ordinal 135: SetPreferredAppMode(AllowDark = 2) on Win10 1903+ / Win11
    using SetPreferredAppMode_t = int(WINAPI*)(int);
    using FlushMenuThemes_t = void(WINAPI*)();
    if (auto fn = reinterpret_cast<SetPreferredAppMode_t>(
            GetProcAddress(ux, MAKEINTRESOURCEA(135)))) {
        fn(2);
    }
    if (auto flush = reinterpret_cast<FlushMenuThemes_t>(
            GetProcAddress(ux, MAKEINTRESOURCEA(136)))) {
        flush();
    }
}

inline void ApplyMacDarkWindowFrame(HWND hwnd) {
    if (!hwnd) return;
    if (HMODULE ux = GetModuleHandleW(L"uxtheme.dll")) {
        using AllowDarkModeForWindow_t = BOOL(WINAPI*)(HWND, BOOL);
        if (auto fn = reinterpret_cast<AllowDarkModeForWindow_t>(
                GetProcAddress(ux, MAKEINTRESOURCEA(133)))) {
            fn(hwnd, TRUE);
        }
    }
    BOOL dark = TRUE;
    DwmSetWindowAttribute(hwnd, static_cast<DWMWINDOWATTRIBUTE>(20), &dark, sizeof(dark));
    DWORD corner = 2;  // DWMWCP_ROUND
    DwmSetWindowAttribute(hwnd, static_cast<DWMWINDOWATTRIBUTE>(33), &corner, sizeof(corner));
    COLORREF border = kBorderColorRef;
    DwmSetWindowAttribute(hwnd, static_cast<DWMWINDOWATTRIBUTE>(34), &border, sizeof(border));
}

inline float GetWindowDpiScale(HWND hwnd) {
    UINT dpi = hwnd ? GetDpiForWindow(hwnd) : 96;
    if (dpi == 0) dpi = 96;
    return static_cast<float>(dpi) / 96.0f;
}

inline int DipToPx(float dip, float scale) {
    return static_cast<int>(dip * scale + 0.5f);
}

inline float PxToDip(int px, float scale) {
    return scale > 0.0f ? (static_cast<float>(px) / scale) : static_cast<float>(px);
}

// Handles borderless frame sizing while preserving Win11 resize & maximize behavior.
inline bool HandleBorderlessNcCalcSize(HWND hwnd, WPARAM wParam, LPARAM lParam, LRESULT* out) {
    if (!wParam || !lParam) {
        *out = 0;
        return true;
    }
    if (IsZoomed(hwnd)) {
        auto* params = reinterpret_cast<NCCALCSIZE_PARAMS*>(lParam);
        HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi{sizeof(mi)};
        if (GetMonitorInfoW(mon, &mi)) {
            params->rgrc[0] = mi.rcWork;
        }
    }
    *out = 0;
    return true;
}

inline int HitTestTrafficLights(float dipX, float dipY, float centerY) {
    const float r = 8.0f;
    for (int i = 0; i < 3; i++) {
        float cx = kTrafficLeftMargin + kTrafficRadius + i * kTrafficSpacing;
        float dx = dipX - cx;
        float dy = dipY - centerY;
        if (dx * dx + dy * dy <= r * r) {
            return i;
        }
    }
    return -1;
}

inline bool IsOverTrafficLightsGroup(float dipX, float dipY, float centerY) {
    float left = kTrafficLeftMargin - 4.0f;
    float right = kTrafficLeftMargin + kTrafficRadius * 2.0f + kTrafficSpacing * 2.0f + 4.0f;
    return dipX >= left && dipX <= right && dipY >= (centerY - 10.0f) && dipY <= (centerY + 10.0f);
}

inline void DrawTrafficLights(ID2D1RenderTarget* rt, IDWriteTextFormat* glyphFmt,
                              float centerY, bool windowActive, bool groupHovered,
                              int hoveredBtn) {
    if (!rt) return;
    static const uint32_t kActiveColors[3] = {0xFF5F57, 0xFEBC2E, 0x28C840};
    static const PCWSTR kGlyphs[3] = {L"\u00D7", L"\u2212", L"+"};

    ID2D1SolidColorBrush* brush = nullptr;
    if (FAILED(rt->CreateSolidColorBrush(D2DColor(0x3A3D45), &brush)) || !brush) {
        return;
    }
    ID2D1SolidColorBrush* glyphBrush = nullptr;
    rt->CreateSolidColorBrush(D2DColor(0x2B0906, 0.85f), &glyphBrush);

    for (int i = 0; i < 3; i++) {
        float cx = kTrafficLeftMargin + kTrafficRadius + i * kTrafficSpacing;
        uint32_t hex = (windowActive || groupHovered) ? kActiveColors[i] : 0x3A3D45;
        brush->SetColor(D2DColor(hex, 1.0f));
        D2D1_ELLIPSE el = D2D1::Ellipse(D2D1::Point2F(cx, centerY), kTrafficRadius, kTrafficRadius);
        rt->FillEllipse(el, brush);

        if (hoveredBtn == i) {
            brush->SetColor(D2DColor(0xFFFFFF, 0.16f));
            rt->FillEllipse(el, brush);
        }

        if (groupHovered && glyphFmt && glyphBrush) {
            D2D1_RECT_F tr = D2D1::RectF(cx - 6.0f, centerY - 7.0f, cx + 6.0f, centerY + 6.0f);
            rt->DrawTextW(kGlyphs[i], 1, glyphFmt, tr, glyphBrush);
        }
    }

    if (glyphBrush) glyphBrush->Release();
    brush->Release();
}

inline void StyleDarkListView(HWND lv) {
    if (!lv) return;
    if (HMODULE ux = GetModuleHandleW(L"uxtheme.dll")) {
        using AllowDarkModeForWindow_t = BOOL(WINAPI*)(HWND, BOOL);
        if (auto fn = reinterpret_cast<AllowDarkModeForWindow_t>(
                GetProcAddress(ux, MAKEINTRESOURCEA(133)))) {
            fn(lv, TRUE);
        }
    }
    SetWindowTheme(lv, L"DarkMode_Explorer", nullptr);
    ListView_SetBkColor(lv, kCanvasColorRef);
    ListView_SetTextBkColor(lv, kCanvasColorRef);
    ListView_SetTextColor(lv, kTextPrimaryRef);
    if (HWND hdr = ListView_GetHeader(lv)) {
        SetWindowTheme(hdr, L"DarkMode_ItemsView", nullptr);
    }
}

inline std::wstring FormatBytesZh(uint64_t bytes) {
    WCHAR buf[64]{};
    const double b = static_cast<double>(bytes);
    if (bytes < 1024ULL) {
        swprintf_s(buf, L"%llu B", static_cast<unsigned long long>(bytes));
    } else if (bytes < 1024ULL * 1024ULL) {
        swprintf_s(buf, L"%.1f KB", b / 1024.0);
    } else if (bytes < 1024ULL * 1024ULL * 1024ULL) {
        swprintf_s(buf, L"%.1f MB", b / (1024.0 * 1024.0));
    } else if (bytes < 1024ULL * 1024ULL * 1024ULL * 1024ULL) {
        swprintf_s(buf, L"%.2f GB", b / (1024.0 * 1024.0 * 1024.0));
    } else {
        swprintf_s(buf, L"%.2f TB", b / (1024.0 * 1024.0 * 1024.0 * 1024.0));
    }
    return buf;
}

inline std::wstring FormatRateZh(double bytesPerSec) {
    WCHAR buf[64]{};
    if (bytesPerSec < 1024.0) {
        swprintf_s(buf, L"%.0f B/s", bytesPerSec);
    } else if (bytesPerSec < 1024.0 * 1024.0) {
        swprintf_s(buf, L"%.1f KB/s", bytesPerSec / 1024.0);
    } else if (bytesPerSec < 1024.0 * 1024.0 * 1024.0) {
        swprintf_s(buf, L"%.2f MB/s", bytesPerSec / (1024.0 * 1024.0));
    } else {
        swprintf_s(buf, L"%.2f GB/s", bytesPerSec / (1024.0 * 1024.0 * 1024.0));
    }
    return buf;
}

inline std::wstring FormatFileTimeZh(const FILETIME& ft) {
    if (ft.dwLowDateTime == 0 && ft.dwHighDateTime == 0) return L"";
    FILETIME local{};
    SYSTEMTIME st{};
    if (!FileTimeToLocalFileTime(&ft, &local) || !FileTimeToSystemTime(&local, &st)) {
        return L"";
    }
    WCHAR buf[64]{};
    swprintf_s(buf, L"%04u/%02u/%02u %02u:%02u",
               st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute);
    return buf;
}

}  // namespace macui
