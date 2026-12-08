#pragma once

#include <windows.h>
#include <commctrl.h>
#include <d2d1.h>
#include <dwrite.h>
#include <dwmapi.h>
#include <uxtheme.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cwchar>
#include <string>

namespace macui {

// Core dark graphite & liquid glass palette tokens
inline constexpr COLORREF kCanvasColorRef = RGB(20, 21, 26);
inline constexpr COLORREF kSidebarColorRef = RGB(24, 26, 32);
inline constexpr COLORREF kTitlebarColorRef = RGB(26, 28, 35);
inline constexpr COLORREF kSurfaceColorRef = RGB(36, 39, 48);
inline constexpr COLORREF kBorderColorRef = RGB(64, 68, 80);
inline constexpr COLORREF kTextPrimaryRef = RGB(245, 246, 248);
inline constexpr COLORREF kTextSecondaryRef = RGB(165, 170, 184);
inline constexpr COLORREF kTextMutedRef = RGB(112, 118, 132);
inline constexpr COLORREF kAccentRef = RGB(10, 132, 255);
inline constexpr COLORREF kSelectionBgRef = RGB(28, 66, 114);

inline D2D1_COLOR_F D2DColor(uint32_t rgb, float alpha = 1.0f) {
    return D2D1::ColorF(
        static_cast<float>((rgb >> 16) & 0xFF) / 255.0f,
        static_cast<float>((rgb >> 8) & 0xFF) / 255.0f,
        static_cast<float>(rgb & 0xFF) / 255.0f,
        alpha);
}

inline D2D1_COLOR_F kCanvasD2D() { return D2DColor(0x14151A, 1.0f); }
inline D2D1_COLOR_F kGlassTitleTintD2D() { return D2DColor(0x14161D, 0.56f); }
inline D2D1_COLOR_F kGlassSidebarTintD2D() { return D2DColor(0x161820, 0.48f); }
inline D2D1_COLOR_F kSidebarD2D() { return D2DColor(0x181A20, 1.0f); }
inline D2D1_COLOR_F kTitlebarD2D() { return D2DColor(0x1A1C23, 1.0f); }
inline D2D1_COLOR_F kSurfaceD2D() { return D2DColor(0x262933, 0.72f); }
inline D2D1_COLOR_F kSurfaceSolidD2D() { return D2DColor(0x242730, 1.0f); }
inline D2D1_COLOR_F kSurfaceHoverD2D() { return D2DColor(0xFFFFFF, 0.11f); }
inline D2D1_COLOR_F kBorderHairlineD2D() { return D2DColor(0xFFFFFF, 0.09f); }
inline D2D1_COLOR_F kHoverOverlayD2D() { return D2DColor(0xFFFFFF, 0.08f); }
inline D2D1_COLOR_F kSelectionFillD2D() { return D2DColor(0x0A84FF, 0.25f); }
inline D2D1_COLOR_F kAccentD2D() { return D2DColor(0x0A84FF, 1.0f); }
inline D2D1_COLOR_F kTextPrimaryD2D() { return D2DColor(0xF5F6F8, 1.0f); }
inline D2D1_COLOR_F kTextSecondaryD2D() { return D2DColor(0xA5AAB8, 1.0f); }
inline D2D1_COLOR_F kTextMutedD2D() { return D2DColor(0x707684, 1.0f); }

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
inline constexpr float kTrafficRadius = 6.2f;
inline constexpr float kTrafficSpacing = 20.0f;

// Fonts
inline constexpr PCWSTR kFontUi = L"Microsoft YaHei UI";
inline constexpr PCWSTR kFontMono = L"Consolas";
inline constexpr PCWSTR kFontIcon = L"Segoe Fluent Icons";

inline void EnableMacDarkModeForApp() {
    HMODULE ux = LoadLibraryW(L"uxtheme.dll");
    if (!ux) return;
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

inline void ApplyMacLiquidGlassBackdrop(HWND hwnd, const MARGINS& glassMargins) {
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
    DWORD backdrop = 3;  // DWMSBT_TRANSIENTWINDOW (Win11 Acrylic blur)
    DwmSetWindowAttribute(hwnd, static_cast<DWMWINDOWATTRIBUTE>(38), &backdrop, sizeof(backdrop));
    DwmExtendFrameIntoClientArea(hwnd, &glassMargins);
}

inline void ApplyMacDarkWindowFrame(HWND hwnd) {
    MARGINS m{0, 0, 1, 0};
    ApplyMacLiquidGlassBackdrop(hwnd, m);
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

// 32-bit premultiplied BGRA surface enabling true DWM Acrylic alpha blending.
class MacGlassSurface {
public:
    ~MacGlassSurface() { Release(); }

    void Release() {
        m_rt.Reset();
        if (m_dc) {
            if (m_oldBmp) SelectObject(m_dc, m_oldBmp);
            DeleteDC(m_dc);
            m_dc = nullptr;
        }
        if (m_bmp) {
            DeleteObject(m_bmp);
            m_bmp = nullptr;
        }
        m_oldBmp = nullptr;
        m_w = 0;
        m_h = 0;
    }

    ID2D1DCRenderTarget* Begin(ID2D1Factory* factory, int pxW, int pxH, float dpiScale) {
        if (!factory || pxW <= 0 || pxH <= 0) return nullptr;
        if (pxW != m_w || pxH != m_h || !m_dc || !m_bmp) {
            Release();
            HDC screen = GetDC(nullptr);
            m_dc = CreateCompatibleDC(screen);
            ReleaseDC(nullptr, screen);
            if (!m_dc) return nullptr;

            BITMAPINFO bmi{};
            bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            bmi.bmiHeader.biWidth = pxW;
            bmi.bmiHeader.biHeight = -pxH;
            bmi.bmiHeader.biPlanes = 1;
            bmi.bmiHeader.biBitCount = 32;
            bmi.bmiHeader.biCompression = BI_RGB;
            void* bits = nullptr;
            m_bmp = CreateDIBSection(m_dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
            if (!m_bmp) {
                Release();
                return nullptr;
            }
            m_oldBmp = static_cast<HBITMAP>(SelectObject(m_dc, m_bmp));
            m_w = pxW;
            m_h = pxH;
        }

        if (!m_rt) {
            D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
                D2D1_RENDER_TARGET_TYPE_DEFAULT,
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
                96.0f * dpiScale, 96.0f * dpiScale);
            if (FAILED(factory->CreateDCRenderTarget(&props, &m_rt)) || !m_rt) {
                return nullptr;
            }
        } else {
            m_rt->SetDpi(96.0f * dpiScale, 96.0f * dpiScale);
        }

        RECT bindRc{0, 0, pxW, pxH};
        if (FAILED(m_rt->BindDC(m_dc, &bindRc))) {
            m_rt.Reset();
            return nullptr;
        }

        m_rt->BeginDraw();
        m_rt->Clear(D2D1::ColorF(0, 0, 0, 0));
        return m_rt.Get();
    }

    bool EndAndBlit(HDC dstDc) {
        if (!m_rt || !m_dc || !dstDc) return false;
        HRESULT hr = m_rt->EndDraw();
        if (hr == D2DERR_RECREATE_TARGET) {
            m_rt.Reset();
            return false;
        }
        BitBlt(dstDc, 0, 0, m_w, m_h, m_dc, 0, 0, SRCCOPY);
        return true;
    }

private:
    Microsoft::WRL::ComPtr<ID2D1DCRenderTarget> m_rt;
    HDC m_dc = nullptr;
    HBITMAP m_bmp = nullptr;
    HBITMAP m_oldBmp = nullptr;
    int m_w = 0;
    int m_h = 0;
};

inline void DrawLiquidGlassPill(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* solid,
                                const D2D1_RECT_F& rect, float radius,
                                bool active, bool hovered, uint32_t accentRgb = 0x0A84FF) {
    if (!rt || !solid) return;
    D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(rect, radius, radius);

    if (active) {
        solid->SetColor(D2DColor(accentRgb, 0.24f));
        rt->FillRoundedRectangle(rr, solid);
    } else if (hovered) {
        solid->SetColor(D2DColor(0xFFFFFF, 0.11f));
        rt->FillRoundedRectangle(rr, solid);
    } else {
        solid->SetColor(D2DColor(0xFFFFFF, 0.055f));
        rt->FillRoundedRectangle(rr, solid);
    }

    // Top specular glass gradient rim
    D2D1_GRADIENT_STOP stops[3] = {
        {0.0f, D2DColor(0xFFFFFF, active ? 0.34f : (hovered ? 0.26f : 0.18f))},
        {0.45f, D2DColor(0xFFFFFF, 0.06f)},
        {1.0f, D2DColor(0xFFFFFF, 0.03f)},
    };
    ID2D1GradientStopCollection* sc = nullptr;
    if (SUCCEEDED(rt->CreateGradientStopCollection(stops, 3, &sc)) && sc) {
        ID2D1LinearGradientBrush* rim = nullptr;
        if (SUCCEEDED(rt->CreateLinearGradientBrush(
                D2D1::LinearGradientBrushProperties(
                    D2D1::Point2F(rect.left, rect.top), D2D1::Point2F(rect.left, rect.bottom)),
                sc, &rim)) && rim) {
            rt->DrawRoundedRectangle(rr, rim, 1.0f);
            rim->Release();
        }
        sc->Release();
    }
}

inline int HitTestTrafficLights(float dipX, float dipY, float centerY) {
    const float r = 8.5f;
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
    float left = kTrafficLeftMargin - 6.0f;
    float right = kTrafficLeftMargin + kTrafficRadius * 2.0f + kTrafficSpacing * 2.0f + 6.0f;
    return dipX >= left && dipX <= right && dipY >= (centerY - 11.0f) && dipY <= (centerY + 11.0f);
}

// Liquid-glass animated vector traffic lights (no ×/−/+ glyphs on hover).
inline void DrawTrafficLights(ID2D1Factory* factory, ID2D1RenderTarget* rt,
                              float centerY, bool windowActive, float hoverAnim,
                              int hoveredBtn) {
    if (!factory || !rt) return;

    static const uint32_t kTopColors[3] = {0xFF7B74, 0xFFD052, 0x46E05C};
    static const uint32_t kBotColors[3] = {0xE03E36, 0xDE9610, 0x18A12F};
    static const uint32_t kGlowColors[3] = {0xFF5F57, 0xFEBC2E, 0x28C840};

    ID2D1SolidColorBrush* solid = nullptr;
    if (FAILED(rt->CreateSolidColorBrush(D2DColor(0xFFFFFF), &solid)) || !solid) return;

    const bool colored = windowActive || hoverAnim > 0.05f;
    const float clampedAnim = std::clamp(hoverAnim, 0.0f, 1.0f);

    for (int i = 0; i < 3; i++) {
        const float cx = kTrafficLeftMargin + kTrafficRadius + i * kTrafficSpacing;
        const bool isThisHovered = (hoveredBtn == i);
        const float r = kTrafficRadius + (isThisHovered ? 0.55f * clampedAnim : 0.0f);

        // Soft liquid glow behind orb when hovered
        if (clampedAnim > 0.01f && colored) {
            float glowAlpha = isThisHovered ? 0.36f * clampedAnim : 0.14f * clampedAnim;
            solid->SetColor(D2DColor(kGlowColors[i], glowAlpha));
            rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, centerY), r + 2.8f, r + 2.8f), solid);
        }

        D2D1_ELLIPSE el = D2D1::Ellipse(D2D1::Point2F(cx, centerY), r, r);

        if (colored) {
            D2D1_GRADIENT_STOP orbStops[2] = {
                {0.0f, D2DColor(kTopColors[i], 0.96f)},
                {1.0f, D2DColor(kBotColors[i], 0.96f)},
            };
            ID2D1GradientStopCollection* sc = nullptr;
            if (SUCCEEDED(rt->CreateGradientStopCollection(orbStops, 2, &sc)) && sc) {
                ID2D1LinearGradientBrush* grad = nullptr;
                if (SUCCEEDED(rt->CreateLinearGradientBrush(
                        D2D1::LinearGradientBrushProperties(
                            D2D1::Point2F(cx, centerY - r), D2D1::Point2F(cx, centerY + r)),
                        sc, &grad)) && grad) {
                    rt->FillEllipse(el, grad);
                    grad->Release();
                }
                sc->Release();
            }
        } else {
            // Frosted translucent glass pill when inactive
            solid->SetColor(D2DColor(0xFFFFFF, 0.16f));
            rt->FillEllipse(el, solid);
        }

        // Specular liquid glass crescent highlight in top half
        {
            D2D1_GRADIENT_STOP specStops[2] = {
                {0.0f, D2DColor(0xFFFFFF, colored ? 0.58f : 0.25f)},
                {1.0f, D2DColor(0xFFFFFF, 0.0f)},
            };
            ID2D1GradientStopCollection* sc = nullptr;
            if (SUCCEEDED(rt->CreateGradientStopCollection(specStops, 2, &sc)) && sc) {
                ID2D1LinearGradientBrush* spec = nullptr;
                D2D1_ELLIPSE specEl = D2D1::Ellipse(
                    D2D1::Point2F(cx, centerY - r * 0.30f), r * 0.72f, r * 0.42f);
                if (SUCCEEDED(rt->CreateLinearGradientBrush(
                        D2D1::LinearGradientBrushProperties(
                            D2D1::Point2F(cx, centerY - r * 0.72f), D2D1::Point2F(cx, centerY + r * 0.12f)),
                        sc, &spec)) && spec) {
                    rt->FillEllipse(specEl, spec);
                    spec->Release();
                }
                sc->Release();
            }
        }

        // Subtle glass rim
        solid->SetColor(D2DColor(0xFFFFFF, isThisHovered ? 0.46f : 0.22f));
        rt->DrawEllipse(el, solid, 0.85f);
    }

    solid->Release();
}

inline bool HandleDarkHeaderCustomDraw(HWND listView, NMHDR* nmh, LRESULT* out) {
    if (!listView || !nmh || !out || nmh->code != NM_CUSTOMDRAW) return false;
    HWND hdr = ListView_GetHeader(listView);
    if (!hdr || nmh->hwndFrom != hdr) return false;

    auto* cd = reinterpret_cast<NMCUSTOMDRAW*>(nmh);
    if (cd->dwDrawStage == CDDS_PREPAINT) {
        RECT hrc{};
        GetClientRect(hdr, &hrc);
        HBRUSH bg = CreateSolidBrush(kTitlebarColorRef);
        FillRect(cd->hdc, &hrc, bg);
        DeleteObject(bg);
        HPEN bp = CreatePen(PS_SOLID, 1, RGB(45, 49, 60));
        HGDIOBJ op = SelectObject(cd->hdc, bp);
        MoveToEx(cd->hdc, hrc.left, hrc.bottom - 1, nullptr);
        LineTo(cd->hdc, hrc.right, hrc.bottom - 1);
        SelectObject(cd->hdc, op);
        DeleteObject(bp);

        *out = CDRF_NOTIFYITEMDRAW;
        return true;
    }
    if (cd->dwDrawStage == CDDS_ITEMPREPAINT) {
        int idx = static_cast<int>(cd->dwItemSpec);
        WCHAR text[256]{};
        HDITEMW hdi{};
        hdi.mask = HDI_TEXT | HDI_FORMAT;
        hdi.pszText = text;
        hdi.cchTextMax = ARRAYSIZE(text);
        Header_GetItem(hdr, idx, &hdi);

        const bool hot = (cd->uItemState & (CDIS_HOT | CDIS_SELECTED)) != 0;
        HBRUSH bgBrush = CreateSolidBrush(hot ? RGB(36, 40, 52) : kTitlebarColorRef);
        FillRect(cd->hdc, &cd->rc, bgBrush);
        DeleteObject(bgBrush);

        HPEN sepPen = CreatePen(PS_SOLID, 1, RGB(45, 49, 60));
        HGDIOBJ oldPen = SelectObject(cd->hdc, sepPen);
        MoveToEx(cd->hdc, cd->rc.right - 1, cd->rc.top + 3, nullptr);
        LineTo(cd->hdc, cd->rc.right - 1, cd->rc.bottom - 3);
        MoveToEx(cd->hdc, cd->rc.left, cd->rc.bottom - 1, nullptr);
        LineTo(cd->hdc, cd->rc.right, cd->rc.bottom - 1);
        SelectObject(cd->hdc, oldPen);
        DeleteObject(sepPen);

        std::wstring label = text;
        if (hdi.fmt & HDF_SORTUP) label += L" \u25B4";
        else if (hdi.fmt & HDF_SORTDOWN) label += L" \u25BE";

        RECT tr = cd->rc;
        tr.left += 8;
        tr.right -= 8;
        int oldBk = SetBkMode(cd->hdc, TRANSPARENT);
        COLORREF oldClr = SetTextColor(cd->hdc, RGB(240, 243, 250));
        UINT dtFlags = DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS |
                       ((hdi.fmt & HDF_RIGHT) ? DT_RIGHT : DT_LEFT);
        DrawTextW(cd->hdc, label.c_str(), static_cast<int>(label.size()), &tr, dtFlags);
        SetTextColor(cd->hdc, oldClr);
        SetBkMode(cd->hdc, oldBk);

        *out = CDRF_SKIPDEFAULT;
        return true;
    }
    return false;
}

inline LRESULT CALLBACK DarkListViewHeaderSubclassProc(
    HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam,
    UINT_PTR uIdSubclass, DWORD_PTR) {
    if (uMsg == WM_NOTIFY) {
        auto* nmh = reinterpret_cast<NMHDR*>(lParam);
        LRESULT res = 0;
        if (HandleDarkHeaderCustomDraw(hWnd, nmh, &res)) {
            return res;
        }
    } else if (uMsg == WM_NCDESTROY) {
        RemoveWindowSubclass(hWnd, DarkListViewHeaderSubclassProc, uIdSubclass);
    }
    return DefSubclassProc(hWnd, uMsg, wParam, lParam);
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
    SetWindowSubclass(lv, DarkListViewHeaderSubclassProc, 0x4D414348, 0);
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
