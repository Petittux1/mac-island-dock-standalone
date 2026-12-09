#include "mac_glass_menu.h"
#include "mac_ui_theme.h"

#include <shellscalingapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace macui {
namespace {

constexpr PCWSTR kGlassMenuClass = L"MacIslandDock_GlassMenu";
constexpr float kPadY = 6.0f;
constexpr float kItemH = 30.0f;
constexpr float kSepH = 9.0f;
constexpr float kLeftGutter = 26.0f;
constexpr float kRightPad = 14.0f;
constexpr float kShortcutGap = 24.0f;
constexpr float kMinWidthDip = 200.0f;
constexpr float kMaxWidthDip = 380.0f;
constexpr UINT kMsgMenuDismiss = WM_APP + 0x51;
constexpr UINT kMsgMenuKey = WM_APP + 0x52;

struct SharedFactories {
    ComPtr<ID2D1Factory> d2d;
    ComPtr<IDWriteFactory> dwrite;
    ComPtr<IDWriteTextFormat> fmtRegular;
    ComPtr<IDWriteTextFormat> fmtBold;
    ComPtr<IDWriteTextFormat> fmtShortcut;
    ComPtr<IDWriteInlineObject> ellipsis;

    bool Ensure() {
        if (!d2d) {
            D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d.GetAddressOf());
        }
        if (!dwrite) {
            DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                reinterpret_cast<IUnknown**>(dwrite.GetAddressOf()));
        }
        if (!d2d || !dwrite) return false;

        if (!fmtRegular) {
            dwrite->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                     DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                     13.0f, L"", &fmtRegular);
            if (fmtRegular) {
                fmtRegular->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
                fmtRegular->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
                fmtRegular->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
                if (!ellipsis) {
                    dwrite->CreateEllipsisTrimmingSign(fmtRegular.Get(), &ellipsis);
                }
                if (ellipsis) {
                    DWRITE_TRIMMING tr{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
                    fmtRegular->SetTrimming(&tr, ellipsis.Get());
                }
            }
        }
        if (!fmtBold) {
            dwrite->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                                     DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                     13.0f, L"", &fmtBold);
            if (fmtBold) {
                fmtBold->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
                fmtBold->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
                fmtBold->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
                if (ellipsis) {
                    DWRITE_TRIMMING tr{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
                    fmtBold->SetTrimming(&tr, ellipsis.Get());
                }
            }
        }
        if (!fmtShortcut) {
            dwrite->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                     DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                     11.5f, L"", &fmtShortcut);
            if (fmtShortcut) {
                fmtShortcut->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
                fmtShortcut->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
                fmtShortcut->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            }
        }
        static bool darkInit = false;
        if (!darkInit) {
            EnableMacDarkModeForApp();
            darkInit = true;
        }
        return fmtRegular && fmtBold && fmtShortcut;
    }
};

SharedFactories& GetShared() {
    static SharedFactories s;
    return s;
}

struct ItemLayout {
    float top = 0.0f;
    float bottom = 0.0f;
};

struct GlassMenuState {
    HWND hwnd = nullptr;
    float dpiScale = 1.0f;
    float dipW = 220.0f;
    float dipH = 40.0f;
    float shortcutReserve = 54.0f;
    int pxW = 220;
    int pxH = 40;
    const std::vector<GlassMenuItem>* items = nullptr;
    std::vector<ItemLayout> layout;
    int hoverIdx = -1;
    int pressedIdx = -1;
    int selectedId = 0;
    bool trackingMouse = false;
    bool sawDownInside = false;
    bool shown = false;
    bool done = false;
    MacGlassSurface surface;

    int HitTest(int pxX, int pxY) const {
        if (!items) return -1;
        float dipY = PxToDip(pxY, dpiScale);
        float dipX = PxToDip(pxX, dpiScale);
        if (dipX < 0.0f || dipX > dipW) return -1;
        for (size_t i = 0; i < items->size(); i++) {
            const auto& it = (*items)[i];
            if (it.isSeparator || !it.enabled) continue;
            if (dipY >= layout[i].top && dipY < layout[i].bottom) {
                return static_cast<int>(i);
            }
        }
        return -1;
    }

    void StepHover(int dir) {
        if (!items || items->empty()) return;
        int n = static_cast<int>(items->size());
        int cur = hoverIdx;
        for (int step = 0; step < n; step++) {
            if (cur < 0) {
                cur = (dir > 0) ? 0 : (n - 1);
            } else {
                cur = (cur + dir + n) % n;
            }
            const auto& it = (*items)[cur];
            if (!it.isSeparator && it.enabled) {
                if (hoverIdx != cur) {
                    hoverIdx = cur;
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
                return;
            }
        }
    }

    void HandleKeyVk(WPARAM vk) {
        if (vk == VK_ESCAPE || vk == VK_MENU || vk == VK_LMENU || vk == VK_RMENU || vk == VK_F10) {
            selectedId = 0;
            done = true;
            return;
        }
        if (vk == VK_DOWN) {
            StepHover(1);
            return;
        }
        if (vk == VK_UP) {
            StepHover(-1);
            return;
        }
        if (vk == VK_RETURN || vk == VK_SPACE) {
            if (hoverIdx >= 0 && items &&
                hoverIdx < static_cast<int>(items->size())) {
                const auto& it = (*items)[hoverIdx];
                if (!it.isSeparator && it.enabled && it.id > 0) {
                    selectedId = it.id;
                    done = true;
                }
            }
        }
    }

    void Paint(HDC dstDc) {
        auto& sh = GetShared();
        if (!sh.Ensure() || !items) return;

        ID2D1DCRenderTarget* rt = surface.Begin(sh.d2d.Get(), pxW, pxH, dpiScale);
        if (!rt) return;

        ComPtr<ID2D1SolidColorBrush> brush;
        rt->CreateSolidColorBrush(D2DColor(0x0B0D13, 0.52f), &brush);
        if (brush) {
            // Translucent dark Liquid Glass tint letting Win11 Acrylic blur shine through
            rt->FillRectangle(D2D1::RectF(0.0f, 0.0f, dipW, dipH), brush.Get());

            // Subtle top Liquid Glass specular gradient wash
            D2D1_GRADIENT_STOP stops[2] = {
                {0.0f, D2DColor(0xFFFFFF, 0.05f)},
                {1.0f, D2DColor(0xFFFFFF, 0.0f)},
            };
            ComPtr<ID2D1GradientStopCollection> stopCol;
            if (SUCCEEDED(rt->CreateGradientStopCollection(stops, 2, &stopCol)) && stopCol) {
                ComPtr<ID2D1LinearGradientBrush> sheen;
                if (SUCCEEDED(rt->CreateLinearGradientBrush(
                        D2D1::LinearGradientBrushProperties(D2D1::Point2F(0.0f, 0.0f),
                                                            D2D1::Point2F(0.0f, 44.0f)),
                        stopCol.Get(), &sheen)) && sheen) {
                    rt->FillRectangle(D2D1::RectF(0.0f, 0.0f, dipW, std::min(dipH, 44.0f)), sheen.Get());
                }
            }

            // Crisp 1 DIP top inner specular hairline
            brush->SetColor(D2DColor(0xFFFFFF, 0.13f));
            rt->FillRectangle(D2D1::RectF(0.0f, 0.0f, dipW, 1.0f), brush.Get());

            for (size_t i = 0; i < items->size(); i++) {
                const auto& it = (*items)[i];
                const ItemLayout& ly = layout[i];
                if (it.isSeparator) {
                    float y = std::floor((ly.top + ly.bottom) * 0.5f) + 0.5f;
                    brush->SetColor(D2DColor(0xFFFFFF, 0.13f));
                    rt->DrawLine(D2D1::Point2F(12.0f, y),
                                 D2D1::Point2F(dipW - 12.0f, y), brush.Get(), 1.0f);
                    continue;
                }

                const bool hovered = (static_cast<int>(i) == hoverIdx) && it.enabled;
                if (hovered) {
                    D2D1_ROUNDED_RECT pill = D2D1::RoundedRect(
                        D2D1::RectF(5.0f, ly.top + 1.5f, dipW - 5.0f, ly.bottom - 1.5f),
                        6.0f, 6.0f);
                    brush->SetColor(it.isDanger ? D2DColor(0xFF453A, 0.36f)
                                                : D2DColor(0x0A84FF, 0.42f));
                    rt->FillRoundedRectangle(pill, brush.Get());

                    brush->SetColor(it.isDanger ? D2DColor(0xFF7B73, 0.50f)
                                                : D2DColor(0x7CC0FF, 0.45f));
                    rt->DrawRoundedRectangle(pill, brush.Get(), 1.0f);
                }

                if (it.checked) {
                    float cx = 15.0f;
                    float cy = (ly.top + ly.bottom) * 0.5f;
                    brush->SetColor(it.enabled ? D2DColor(0xFFFFFF, 0.98f)
                                               : D2DColor(0x8E95A6, 0.8f));
                    rt->DrawLine(D2D1::Point2F(cx - 4.0f, cy + 0.2f),
                                 D2D1::Point2F(cx - 1.2f, cy + 3.2f), brush.Get(), 1.6f);
                    rt->DrawLine(D2D1::Point2F(cx - 1.2f, cy + 3.2f),
                                 D2D1::Point2F(cx + 4.3f, cy - 3.0f), brush.Get(), 1.6f);
                }

                D2D1_COLOR_F textColor = D2DColor(0xFFFFFF, 0.98f);
                if (!it.enabled) {
                    textColor = D2DColor(0x8E95A6, 0.85f);
                } else if (it.isDanger && hovered) {
                    textColor = D2DColor(0xFF9C94, 1.0f);
                }

                float textRight = dipW - kRightPad;
                if (!it.shortcut.empty()) {
                    brush->SetColor(!it.enabled ? D2DColor(0x8E95A6, 0.65f)
                                                : (hovered ? D2DColor(0xE8F3FF, 0.96f)
                                                           : D2DColor(0xC2CAD8, 0.90f)));
                    D2D1_RECT_F scRect = D2D1::RectF(kLeftGutter, ly.top, dipW - kRightPad, ly.bottom);
                    rt->DrawText(it.shortcut.c_str(), static_cast<UINT32>(it.shortcut.size()),
                                 sh.fmtShortcut.Get(), scRect, brush.Get(),
                                 D2D1_DRAW_TEXT_OPTIONS_CLIP);
                    textRight -= shortcutReserve;
                }

                brush->SetColor(textColor);
                IDWriteTextFormat* labelFmt = it.isDefault ? sh.fmtBold.Get() : sh.fmtRegular.Get();
                D2D1_RECT_F lblRect = D2D1::RectF(kLeftGutter, ly.top,
                                                  std::max(kLeftGutter + 40.0f, textRight), ly.bottom);
                rt->DrawText(it.label.c_str(), static_cast<UINT32>(it.label.size()),
                             labelFmt, lblRect, brush.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
            }
        }

        surface.EndAndBlit(dstDc);
    }
};

static GlassMenuState* g_activeMenu = nullptr;

LRESULT CALLBACK GlassMenuMouseHookProc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode == HC_ACTION && g_activeMenu && g_activeMenu->hwnd && !g_activeMenu->done) {
        if (wParam == WM_LBUTTONDOWN || wParam == WM_RBUTTONDOWN ||
            wParam == WM_MBUTTONDOWN || wParam == WM_XBUTTONDOWN ||
            wParam == WM_MOUSEWHEEL || wParam == WM_MOUSEHWHEEL) {
            const auto* ms = reinterpret_cast<const MSLLHOOKSTRUCT*>(lParam);
            RECT rc{};
            GetWindowRect(g_activeMenu->hwnd, &rc);
            if (!PtInRect(&rc, ms->pt)) {
                PostMessageW(g_activeMenu->hwnd, kMsgMenuDismiss, 0, 0);
            }
        }
    }
    return CallNextHookEx(nullptr, nCode, wParam, lParam);
}

LRESULT CALLBACK GlassMenuKeyHookProc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode == HC_ACTION && g_activeMenu && g_activeMenu->hwnd && !g_activeMenu->done &&
        (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN)) {
        const auto* kb = reinterpret_cast<const KBDLLHOOKSTRUCT*>(lParam);
        if (kb->vkCode == VK_ESCAPE || kb->vkCode == VK_UP || kb->vkCode == VK_DOWN ||
            kb->vkCode == VK_RETURN || kb->vkCode == VK_SPACE || kb->vkCode == VK_MENU ||
            kb->vkCode == VK_LMENU || kb->vkCode == VK_RMENU || kb->vkCode == VK_F10) {
            PostMessageW(g_activeMenu->hwnd, kMsgMenuKey, kb->vkCode, 0);
            return 1;
        }
    }
    return CallNextHookEx(nullptr, nCode, wParam, lParam);
}

struct MenuHookGuard {
    HHOOK mouseHook = nullptr;
    HHOOK keyHook = nullptr;

    MenuHookGuard(GlassMenuState* st, HINSTANCE hInst) {
        g_activeMenu = st;
        mouseHook = SetWindowsHookExW(WH_MOUSE_LL, GlassMenuMouseHookProc, hInst, 0);
        keyHook = SetWindowsHookExW(WH_KEYBOARD_LL, GlassMenuKeyHookProc, hInst, 0);
    }

    ~MenuHookGuard() {
        if (mouseHook) UnhookWindowsHookEx(mouseHook);
        if (keyHook) UnhookWindowsHookEx(keyHook);
        g_activeMenu = nullptr;
    }

    MenuHookGuard(const MenuHookGuard&) = delete;
    MenuHookGuard& operator=(const MenuHookGuard&) = delete;
};

LRESULT CALLBACK GlassMenuWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* st = reinterpret_cast<GlassMenuState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        st = reinterpret_cast<GlassMenuState*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
        if (st) st->hwnd = hwnd;
        return TRUE;
    }
    if (!st) return DefWindowProcW(hwnd, msg, wParam, lParam);

    switch (msg) {
        case WM_NCCALCSIZE:
            return 0;

        case WM_NCHITTEST:
            return HTCLIENT;

        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;

        case WM_ERASEBKGND:
            return 1;

        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC hdc = BeginPaint(hwnd, &ps);
            st->Paint(hdc);
            EndPaint(hwnd, &ps);
            return 0;
        }

        case WM_MOUSEMOVE: {
            if (!st->trackingMouse) {
                TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
                if (TrackMouseEvent(&tme)) {
                    st->trackingMouse = true;
                }
            }
            int mx = static_cast<short>(LOWORD(lParam));
            int my = static_cast<short>(HIWORD(lParam));
            bool inside = (mx >= 0 && my >= 0 && mx < st->pxW && my < st->pxH);
            int idx = inside ? st->HitTest(mx, my) : -1;
            if (idx != st->hoverIdx) {
                st->hoverIdx = idx;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }

        case WM_MOUSELEAVE:
            st->trackingMouse = false;
            if (st->hoverIdx != -1) {
                st->hoverIdx = -1;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;

        case WM_LBUTTONDOWN:
        case WM_RBUTTONDOWN: {
            int mx = static_cast<short>(LOWORD(lParam));
            int my = static_cast<short>(HIWORD(lParam));
            if (mx < 0 || my < 0 || mx >= st->pxW || my >= st->pxH) {
                st->selectedId = 0;
                st->done = true;
                return 0;
            }
            int idx = st->HitTest(mx, my);
            st->sawDownInside = true;
            st->pressedIdx = idx;
            if (idx != st->hoverIdx) {
                st->hoverIdx = idx;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }

        case WM_LBUTTONUP:
        case WM_RBUTTONUP: {
            if (st->sawDownInside) {
                int mx = static_cast<short>(LOWORD(lParam));
                int my = static_cast<short>(HIWORD(lParam));
                bool inside = (mx >= 0 && my >= 0 && mx < st->pxW && my < st->pxH);
                int idx = inside ? st->HitTest(mx, my) : -1;
                if (idx >= 0 && st->items && idx < static_cast<int>(st->items->size())) {
                    const auto& it = (*st->items)[idx];
                    if (!it.isSeparator && it.enabled && it.id > 0) {
                        st->selectedId = it.id;
                        st->done = true;
                    }
                }
            }
            st->pressedIdx = -1;
            st->sawDownInside = false;
            return 0;
        }

        case kMsgMenuDismiss:
            st->selectedId = 0;
            st->done = true;
            return 0;

        case kMsgMenuKey:
            st->HandleKeyVk(wParam);
            return 0;

        case WM_KEYDOWN:
            st->HandleKeyVk(wParam);
            return 0;

        case WM_SYSKEYDOWN:
            if (wParam == VK_MENU || wParam == VK_F10) {
                st->selectedId = 0;
                st->done = true;
                return 0;
            }
            break;

        case WM_CLOSE:
            st->selectedId = 0;
            st->done = true;
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void EnsureClassRegistered(HINSTANCE hInst) {
    static bool registered = false;
    if (registered) return;
    WNDCLASSEXW wc{sizeof(wc)};
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = GlassMenuWndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kGlassMenuClass;
    RegisterClassExW(&wc);
    registered = true;
}

}  // namespace

int ShowMacGlassMenu(HWND owner, POINT screenPt, const std::vector<GlassMenuItem>& items) {
    if (items.empty() || g_activeMenu != nullptr) return 0;
    auto& sh = GetShared();
    if (!sh.Ensure()) return 0;

    HMONITOR mon = MonitorFromPoint(screenPt, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{sizeof(mi)};
    if (!GetMonitorInfoW(mon, &mi)) {
        mi.rcWork = RECT{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    }
    UINT dx = 96, dy = 96;
    if (FAILED(GetDpiForMonitor(mon, MDT_EFFECTIVE_DPI, &dx, &dy)) || dx == 0) {
        dx = owner ? GetDpiForWindow(owner) : 96;
        if (dx == 0) dx = 96;
    }

    GlassMenuState state;
    state.dpiScale = static_cast<float>(dx) / 96.0f;
    state.items = &items;
    state.layout.resize(items.size());

    float curY = kPadY;
    float maxLabelW = 0.0f;
    float maxShortcutW = 0.0f;
    for (size_t i = 0; i < items.size(); i++) {
        const auto& it = items[i];
        state.layout[i].top = curY;
        if (it.isSeparator) {
            curY += kSepH;
            state.layout[i].bottom = curY;
            continue;
        }
        curY += kItemH;
        state.layout[i].bottom = curY;

        if (!it.label.empty()) {
            ComPtr<IDWriteTextLayout> tl;
            IDWriteTextFormat* fmt = it.isDefault ? sh.fmtBold.Get() : sh.fmtRegular.Get();
            if (SUCCEEDED(sh.dwrite->CreateTextLayout(it.label.c_str(),
                                                      static_cast<UINT32>(it.label.size()),
                                                      fmt, 600.0f, kItemH, &tl)) && tl) {
                DWRITE_TEXT_METRICS tm{};
                if (SUCCEEDED(tl->GetMetrics(&tm))) {
                    maxLabelW = std::max(maxLabelW, tm.width);
                }
            }
        }
        if (!it.shortcut.empty()) {
            ComPtr<IDWriteTextLayout> tl;
            if (SUCCEEDED(sh.dwrite->CreateTextLayout(it.shortcut.c_str(),
                                                      static_cast<UINT32>(it.shortcut.size()),
                                                      sh.fmtShortcut.Get(), 200.0f, kItemH, &tl)) && tl) {
                DWRITE_TEXT_METRICS tm{};
                if (SUCCEEDED(tl->GetMetrics(&tm))) {
                    maxShortcutW = std::max(maxShortcutW, tm.width);
                }
            }
        }
    }
    curY += kPadY;

    float contentW = kLeftGutter + maxLabelW + (maxShortcutW > 0.0f ? (kShortcutGap + maxShortcutW) : 12.0f) + kRightPad;
    state.shortcutReserve = maxShortcutW > 0.0f ? (maxShortcutW + 12.0f) : 0.0f;
    state.dipW = std::clamp(std::ceil(contentW), kMinWidthDip, kMaxWidthDip);
    state.dipH = curY;
    state.pxW = std::max(80, DipToPx(state.dipW, state.dpiScale));
    state.pxH = std::max(32, DipToPx(state.dipH, state.dpiScale));

    int x = screenPt.x;
    int y = screenPt.y;
    if (x + state.pxW > mi.rcWork.right - 4) {
        x = std::max<int>(mi.rcWork.left + 4, screenPt.x - state.pxW);
    }
    if (y + state.pxH > mi.rcWork.bottom - 4) {
        y = std::max<int>(mi.rcWork.top + 4, screenPt.y - state.pxH);
    }
    x = std::max<int>(mi.rcWork.left + 4, x);
    y = std::max<int>(mi.rcWork.top + 4, y);

    HINSTANCE hInst = GetModuleHandleW(nullptr);
    EnsureClassRegistered(hInst);

    HWND hwnd = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        kGlassMenuClass, L"", WS_POPUP | WS_THICKFRAME | WS_CLIPCHILDREN,
        x, y, state.pxW, state.pxH,
        nullptr, nullptr, hInst, &state);
    if (!hwnd) return 0;

    ApplyMacLiquidGlassBackdrop(hwnd, MARGINS{-1, -1, -1, -1});
    COLORREF rim = RGB(78, 84, 98);
    DwmSetWindowAttribute(hwnd, static_cast<DWMWINDOWATTRIBUTE>(34), &rim, sizeof(rim));
    SetWindowPos(hwnd, HWND_TOPMOST, x, y, state.pxW, state.pxH,
                 SWP_FRAMECHANGED | SWP_NOACTIVATE);

    ReleaseCapture();
    ShowWindow(hwnd, SW_SHOWNA);
    UpdateWindow(hwnd);
    state.shown = true;

    MenuHookGuard hookGuard(&state, hInst);

    MSG msg{};
    while (!state.done && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (msg.message == WM_QUIT) {
        PostQuitMessage(static_cast<int>(msg.wParam));
    }

    state.surface.Release();
    if (IsWindow(hwnd)) {
        DestroyWindow(hwnd);
    }
    return state.selectedId;
}

}  // namespace macui
