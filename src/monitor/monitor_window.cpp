#include "monitor_window.h"
#include "../mac_ui_theme.h"

#include <commoncontrols.h>
#include <shellapi.h>
#include <shlobj.h>
#include <uxtheme.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cwctype>

using Microsoft::WRL::ComPtr;

namespace monitor {
namespace {

constexpr PCWSTR kMonitorWndClass = L"MacActivityMonitor_Wnd";
constexpr float kTitlebarH = 48.0f;
constexpr float kFilterBarH = 38.0f;
constexpr float kFooterH = 42.0f;
constexpr float kRailW = 228.0f;
constexpr UINT_PTR kAnimTimerId = 10;

enum {
    kCmdEndTask = 41001,
    kCmdEndTree,
    kCmdOpenLoc,
    kCmdCopyPath,
    kCmdRestartAdmin,
    kCmdProperties,
};

bool PointInRect(const D2D1_RECT_F& r, float x, float y) {
    return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
}

std::wstring ToLower(std::wstring s) {
    for (auto& c : s) {
        c = static_cast<wchar_t>(std::towlower(c));
    }
    return s;
}

std::wstring FormatUptimeZh(uint64_t sec) {
    uint64_t days = sec / 86400;
    uint64_t hrs = (sec % 86400) / 3600;
    uint64_t mins = (sec % 3600) / 60;
    uint64_t rem = sec % 60;
    WCHAR buf[64]{};
    if (days > 0) {
        swprintf_s(buf, L"%llu\u5929 %02llu:%02llu:%02llu",
                   static_cast<unsigned long long>(days),
                   static_cast<unsigned long long>(hrs),
                   static_cast<unsigned long long>(mins),
                   static_cast<unsigned long long>(rem));
    } else {
        swprintf_s(buf, L"%02llu:%02llu:%02llu",
                   static_cast<unsigned long long>(hrs),
                   static_cast<unsigned long long>(mins),
                   static_cast<unsigned long long>(rem));
    }
    return buf;
}

std::wstring FormatPct1(double pct) {
    WCHAR buf[32]{};
    swprintf_s(buf, L"%.1f%%", pct);
    return buf;
}

std::wstring FormatMemMb(uint64_t bytes) {
    WCHAR buf[32]{};
    swprintf_s(buf, L"%.1f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
    return buf;
}

std::wstring FormatMbps(double bps) {
    double mbps = bps * 8.0 / 1000000.0;
    WCHAR buf[48]{};
    if (mbps < 1.0) {
        swprintf_s(buf, L"%.0f Kbps", bps * 8.0 / 1000.0);
    } else {
        swprintf_s(buf, L"%.2f Mbps", mbps);
    }
    return buf;
}

void CopyTextToClipboard(HWND owner, const std::wstring& txt) {
    if (txt.empty() || !OpenClipboard(owner)) return;
    EmptyClipboard();
    SIZE_T sz = (txt.size() + 1) * sizeof(WCHAR);
    HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE, sz);
    if (hg) {
        void* p = GlobalLock(hg);
        memcpy(p, txt.c_str(), sz);
        GlobalUnlock(hg);
        if (!SetClipboardData(CF_UNICODETEXT, hg)) GlobalFree(hg);
    }
    CloseClipboard();
}

}  // namespace

MacMonitorWindow::~MacMonitorWindow() {
    m_sampler.Stop();
    DiscardD2D();
    if (m_editFont) {
        DeleteObject(m_editFont);
        m_editFont = nullptr;
    }
    if (m_editBgBrush) {
        DeleteObject(m_editBgBrush);
        m_editBgBrush = nullptr;
    }
}

bool MacMonitorWindow::Create() {
    HINSTANCE hInst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kMonitorWndClass;
    wc.hIcon = ExtractIconW(hInst, L"shell32.dll", 12);
    wc.style = CS_DBLCLKS;
    RegisterClassExW(&wc);

    m_editBgBrush = CreateSolidBrush(macui::kSurfaceColorRef);

    POINT cur{};
    GetCursorPos(&cur);
    HMONITOR mon = MonitorFromPoint(cur, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(mon, &mi);
    UINT dpi = GetDpiForWindow(GetDesktopWindow());
    if (HMODULE shcore = GetModuleHandleW(L"shcore.dll")) {
        using GetDpiForMon_t = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
        if (auto fn = reinterpret_cast<GetDpiForMon_t>(GetProcAddress(shcore, "GetDpiForMonitor"))) {
            UINT dx = 96, dy = 96;
            if (SUCCEEDED(fn(mon, 0, &dx, &dy)) && dx > 0) dpi = dx;
        }
    }
    float scale = dpi ? (dpi / 96.0f) : 1.0f;
    int workW = mi.rcWork.right - mi.rcWork.left;
    int workH = mi.rcWork.bottom - mi.rcWork.top;
    int winW = std::min(workW - 40, macui::DipToPx(980.0f, scale));
    int winH = std::min(workH - 40, macui::DipToPx(660.0f, scale));
    int x = mi.rcWork.left + (workW - winW) / 2;
    int y = mi.rcWork.top + (workH - winH) / 2;

    m_hwnd = CreateWindowExW(
        0,
        kMonitorWndClass,
        L"\u6d3b\u52a8\u76d1\u89c6\u5668",  // 活动监视器
        WS_POPUP | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_CLIPCHILDREN,
        x, y, winW, winH,
        nullptr, nullptr, hInst, this);
    if (!m_hwnd) return false;

    m_dpiScale = macui::GetWindowDpiScale(m_hwnd);
    UpdateLiquidGlassMargins();
    SetWindowPos(m_hwnd, nullptr, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);

    CreateChildControls();
    RefreshStartupList();
    SwitchTab(MonitorTab::Processes);

    ShowWindow(m_hwnd, SW_SHOW);
    UpdateWindow(m_hwnd);

    m_sampler.Start(m_hwnd);
    return true;
}

void MacMonitorWindow::CreateChildControls() {
    HINSTANCE hInst = GetModuleHandleW(nullptr);
    IImageList* smallList = nullptr;
    SHGetImageList(SHIL_SMALL, IID_PPV_ARGS(&smallList));

    // Process virtual ListView
    m_procList = CreateWindowExW(
        0, WC_LISTVIEWW, L"",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_OWNERDATA | LVS_SINGLESEL | LVS_SHOWSELALWAYS,
        0, 0, 100, 100,
        m_hwnd, reinterpret_cast<HMENU>(2001), hInst, nullptr);
    ListView_SetExtendedListViewStyle(m_procList, LVS_EX_DOUBLEBUFFER | LVS_EX_FULLROWSELECT | LVS_EX_INFOTIP);
    if (smallList) {
        ListView_SetImageList(m_procList, reinterpret_cast<HIMAGELIST>(smallList), LVSIL_SMALL);
    }
    macui::StyleDarkListView(m_procList);

    struct ColSpec { PCWSTR text; int widthDip; int fmt; };
    const ColSpec procCols[] = {
        {L"\u8fdb\u7a0b\u540d\u79f0", 260, LVCFMT_LEFT},  // 进程名称
        {L"PID", 76, LVCFMT_RIGHT},
        {L"CPU", 82, LVCFMT_RIGHT},
        {L"\u5185\u5b58 (\u4e13\u7528)", 104, LVCFMT_RIGHT},  // 内存 (专用)
        {L"GPU", 80, LVCFMT_RIGHT},
        {L"\u78c1\u76d8", 96, LVCFMT_RIGHT},                 // 磁盘
        {L"\u7ebf\u7a0b", 70, LVCFMT_RIGHT},                 // 线程
    };
    HWND procHdr = ListView_GetHeader(m_procList);
    for (int i = 0; i < 7; i++) {
        LVCOLUMNW lvc{};
        lvc.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT | LVCF_SUBITEM;
        lvc.fmt = procCols[i].fmt;
        lvc.cx = macui::DipToPx(static_cast<float>(procCols[i].widthDip), m_dpiScale);
        lvc.pszText = const_cast<LPWSTR>(procCols[i].text);
        lvc.iSubItem = i;
        ListView_InsertColumn(m_procList, i, &lvc);
        if (procHdr && i == m_sortCol) {
            HDITEMW hdi{};
            hdi.mask = HDI_FORMAT;
            if (Header_GetItem(procHdr, i, &hdi)) {
                hdi.fmt |= m_sortAsc ? HDF_SORTUP : HDF_SORTDOWN;
                Header_SetItem(procHdr, i, &hdi);
            }
        }
    }

    // Startup apps ListView
    m_startupList = CreateWindowExW(
        0, WC_LISTVIEWW, L"",
        WS_CHILD | WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS,
        0, 0, 100, 100,
        m_hwnd, reinterpret_cast<HMENU>(2002), hInst, nullptr);
    ListView_SetExtendedListViewStyle(m_startupList, LVS_EX_DOUBLEBUFFER | LVS_EX_FULLROWSELECT);
    macui::StyleDarkListView(m_startupList);
    const ColSpec startCols[] = {
        {L"\u540d\u79f0", 210, LVCFMT_LEFT},      // 名称
        {L"\u72b6\u6001", 92, LVCFMT_LEFT},       // 状态
        {L"\u8303\u56f4", 150, LVCFMT_LEFT},      // 范围
        {L"\u547d\u4ee4\u884c", 440, LVCFMT_LEFT},  // 命令行
    };
    for (int i = 0; i < 4; i++) {
        LVCOLUMNW lvc{};
        lvc.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT | LVCF_SUBITEM;
        lvc.fmt = startCols[i].fmt;
        lvc.cx = macui::DipToPx(static_cast<float>(startCols[i].widthDip), m_dpiScale);
        lvc.pszText = const_cast<LPWSTR>(startCols[i].text);
        lvc.iSubItem = i;
        ListView_InsertColumn(m_startupList, i, &lvc);
    }

    int fontPx = -macui::DipToPx(13.0f, m_dpiScale);
    m_editFont = CreateFontW(fontPx, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                             DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                             CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, macui::kFontUi);
    m_searchEdit = CreateWindowExW(
        0, L"EDIT", L"",
        WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
        0, 0, 100, 20,
        m_hwnd, reinterpret_cast<HMENU>(2003), hInst, nullptr);
    SendMessageW(m_searchEdit, WM_SETFONT, reinterpret_cast<WPARAM>(m_editFont), TRUE);
    SendMessageW(m_searchEdit, EM_SETCUEBANNER, TRUE,
                 reinterpret_cast<LPARAM>(L"\u641c\u7d22\u8fdb\u7a0b\u6216 PID\u2026"));  // 搜索进程或 PID…
    SetWindowLongPtrW(m_searchEdit, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
    m_origSearchProc = reinterpret_cast<WNDPROC>(
        SetWindowLongPtrW(m_searchEdit, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(SearchEditProc)));
}

LRESULT CALLBACK MacMonitorWindow::SearchEditProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* self = reinterpret_cast<MacMonitorWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!self) return DefWindowProcW(hwnd, msg, wParam, lParam);
    if (msg == WM_KEYDOWN) {
        if (wParam == VK_ESCAPE) {
            SetWindowTextW(hwnd, L"");
            self->m_searchQuery.clear();
            self->RebuildFilteredProcesses();
            SetFocus(self->m_procList);
            return 0;
        }
        if (wParam == VK_RETURN) {
            SetFocus(self->m_procList);
            return 0;
        }
    }
    return CallWindowProcW(self->m_origSearchProc, hwnd, msg, wParam, lParam);
}

void MacMonitorWindow::ComputeGeometry(float winW, float winH) {
    // Segmented control centered in titlebar
    const float segW = 228.0f;
    const float segLeft = std::max(96.0f, (winW - segW) * 0.5f);
    const float segTop = 9.0f;
    const float segBot = 39.0f;
    const float oneSeg = segW / 3.0f;
    m_segProcRect = D2D1::RectF(segLeft, segTop, segLeft + oneSeg, segBot);
    m_segPerfRect = D2D1::RectF(segLeft + oneSeg, segTop, segLeft + oneSeg * 2.0f, segBot);
    m_segStartRect = D2D1::RectF(segLeft + oneSeg * 2.0f, segTop, segLeft + segW, segBot);

    m_taskmgrRect = D2D1::RectF(winW - 42.0f, 10.0f, winW - 12.0f, 38.0f);
    m_searchRect = D2D1::RectF(16.0f, kTitlebarH + 5.0f, std::min(340.0f, winW - 16.0f), kTitlebarH + kFilterBarH - 5.0f);

    // Footer buttons
    const float fTop = winH - kFooterH + 8.0f;
    const float fBot = winH - 8.0f;
    m_procEndRect = D2D1::RectF(winW - 104.0f, fTop, winW - 12.0f, fBot);
    m_procLocRect = D2D1::RectF(m_procEndRect.left - 104.0f, fTop, m_procEndRect.left - 8.0f, fBot);

    m_startToggleRect = D2D1::RectF(winW - 116.0f, fTop, winW - 12.0f, fBot);
    m_startLocRect = D2D1::RectF(m_startToggleRect.left - 104.0f, fTop, m_startToggleRect.left - 8.0f, fBot);
    m_startRefreshRect = D2D1::RectF(m_startLocRect.left - 76.0f, fTop, m_startLocRect.left - 8.0f, fBot);

    // Performance rail cards
    m_perfCards.clear();
    float cy = kTitlebarH + 12.0f;
    auto pushCard = [&](PerfCategory cat, int gpuIdx) {
        m_perfCards.push_back({cat, gpuIdx, D2D1::RectF(10.0f, cy, kRailW - 10.0f, cy + 56.0f)});
        cy += 62.0f;
    };
    pushCard(PerfCategory::Cpu, -1);
    pushCard(PerfCategory::Memory, -1);
    const int nGpus = m_snap ? static_cast<int>(m_snap->gpus.size()) : 0;
    for (int i = 0; i < nGpus; i++) {
        pushCard(PerfCategory::Gpu, i);
    }
    pushCard(PerfCategory::Disk, -1);
    pushCard(PerfCategory::Network, -1);
}

void MacMonitorWindow::LayoutChildren() {
    if (!m_hwnd) return;
    RECT rc{};
    GetClientRect(m_hwnd, &rc);
    float winW = macui::PxToDip(rc.right - rc.left, m_dpiScale);
    float winH = macui::PxToDip(rc.bottom - rc.top, m_dpiScale);
    ComputeGeometry(winW, winH);

    int listY = macui::DipToPx(kTitlebarH + (m_tab == MonitorTab::Processes ? kFilterBarH : 0.0f) + 1.0f, m_dpiScale);
    int listW = rc.right - rc.left;
    int listH = std::max<int>(40, static_cast<int>(rc.bottom - rc.top) - listY - macui::DipToPx(kFooterH, m_dpiScale));

    if (m_procList) {
        SetWindowPos(m_procList, nullptr, 0, listY, listW, listH, SWP_NOZORDER | SWP_NOACTIVATE);
        int fixedOther = 0;
        for (int c = 1; c < 7; c++) fixedOther += ListView_GetColumnWidth(m_procList, c);
        int scrollW = GetSystemMetrics(SM_CXVSCROLL) + 6;
        int col0 = std::max<int>(macui::DipToPx(240.0f, m_dpiScale), listW - fixedOther - scrollW);
        ListView_SetColumnWidth(m_procList, 0, col0);
    }
    if (m_startupList) {
        SetWindowPos(m_startupList, nullptr, 0, listY, listW, listH, SWP_NOZORDER | SWP_NOACTIVATE);
        int fixedFirst3 = 0;
        for (int c = 0; c < 3; c++) fixedFirst3 += ListView_GetColumnWidth(m_startupList, c);
        int scrollW = GetSystemMetrics(SM_CXVSCROLL) + 6;
        int col3 = std::max<int>(macui::DipToPx(280.0f, m_dpiScale), listW - fixedFirst3 - scrollW);
        ListView_SetColumnWidth(m_startupList, 3, col3);
    }
    if (m_searchEdit) {
        int sx = macui::DipToPx(m_searchRect.left + 26.0f, m_dpiScale);
        int sy = macui::DipToPx(m_searchRect.top + 5.0f, m_dpiScale);
        int sw = std::max(40, macui::DipToPx(m_searchRect.right - m_searchRect.left - 34.0f, m_dpiScale));
        int sh = macui::DipToPx(18.0f, m_dpiScale);
        SetWindowPos(m_searchEdit, nullptr, sx, sy, sw, sh, SWP_NOZORDER | SWP_NOACTIVATE);
    }
}

void MacMonitorWindow::UpdateLiquidGlassMargins() {
    if (!m_hwnd) return;
    MARGINS m{
        (m_tab == MonitorTab::Performance) ? macui::DipToPx(kRailW, m_dpiScale) : 0,
        0,
        macui::DipToPx(kTitlebarH, m_dpiScale),
        0
    };
    macui::ApplyMacLiquidGlassBackdrop(m_hwnd, m);
}

void MacMonitorWindow::SwitchTab(MonitorTab tab) {
    m_tab = tab;
    UpdateLiquidGlassMargins();
    if (m_procList) ShowWindow(m_procList, tab == MonitorTab::Processes ? SW_SHOW : SW_HIDE);
    if (m_startupList) ShowWindow(m_startupList, tab == MonitorTab::Startup ? SW_SHOW : SW_HIDE);
    if (m_searchEdit) ShowWindow(m_searchEdit, tab == MonitorTab::Processes ? SW_SHOW : SW_HIDE);
    m_statusBanner.clear();
    LayoutChildren();
    if (tab == MonitorTab::Startup) {
        RefreshStartupList();
    } else {
        Render();
    }
}

void MacMonitorWindow::EnsureD2D() {
    if (!m_d2dFactory) {
        D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, m_d2dFactory.GetAddressOf());
    }
    if (!m_dwFactory) {
        DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                            reinterpret_cast<IUnknown**>(m_dwFactory.GetAddressOf()));
    }
    if (m_dwFactory && !m_fontUi12) {
        auto mkFmt = [&](float sz, DWRITE_FONT_WEIGHT w, PCWSTR fam, ComPtr<IDWriteTextFormat>& dst) {
            m_dwFactory->CreateTextFormat(fam, nullptr, w, DWRITE_FONT_STYLE_NORMAL,
                                          DWRITE_FONT_STRETCH_NORMAL, sz, L"zh-CN", &dst);
            if (dst) {
                dst->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
                dst->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            }
        };
        mkFmt(11.0f, DWRITE_FONT_WEIGHT_NORMAL, macui::kFontUi, m_fontUi11);
        mkFmt(12.5f, DWRITE_FONT_WEIGHT_NORMAL, macui::kFontUi, m_fontUi12);
        mkFmt(12.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, macui::kFontUi, m_fontUi12Semi);
        mkFmt(18.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, macui::kFontUi, m_fontUi18Semi);
        mkFmt(24.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, macui::kFontUi, m_fontUi24Semi);
        mkFmt(10.0f, DWRITE_FONT_WEIGHT_BOLD, macui::kFontUi, m_fontGlyph10);
        if (m_fontGlyph10) m_fontGlyph10->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        mkFmt(13.0f, DWRITE_FONT_WEIGHT_NORMAL, macui::kFontIcon, m_fontGlyph12);
        if (m_fontGlyph12) m_fontGlyph12->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    }
}

void MacMonitorWindow::DiscardD2D() {
    m_rt = nullptr;
    m_glassSurface.Release();
}

void MacMonitorWindow::Render(HDC targetDc) {
    if (!m_hwnd) return;
    EnsureD2D();

    RECT rc{};
    GetClientRect(m_hwnd, &rc);
    int pxW = rc.right - rc.left;
    int pxH = rc.bottom - rc.top;
    if (pxW <= 0 || pxH <= 0) return;

    float winW = macui::PxToDip(pxW, m_dpiScale);
    float winH = macui::PxToDip(pxH, m_dpiScale);
    ComputeGeometry(winW, winH);

    m_rt = m_glassSurface.Begin(m_d2dFactory.Get(), pxW, pxH, m_dpiScale);
    if (!m_rt) return;

    ComPtr<ID2D1SolidColorBrush> brush;
    if (FAILED(m_rt->CreateSolidColorBrush(macui::kCanvasD2D(), &brush)) || !brush) {
        m_rt->EndDraw();
        m_rt = nullptr;
        return;
    }

    // Liquid Glass titlebar tint over Win11 DWM Acrylic
    brush->SetColor(macui::kGlassTitleTintD2D());
    m_rt->FillRectangle(D2D1::RectF(0, 0, winW, kTitlebarH), brush.Get());

    if (m_tab != MonitorTab::Performance) {
        brush->SetColor(macui::kCanvasD2D());
        m_rt->FillRectangle(D2D1::RectF(0, kTitlebarH, winW, winH), brush.Get());
    } else {
        brush->SetColor(macui::kCanvasD2D());
        m_rt->FillRectangle(D2D1::RectF(kRailW, kTitlebarH, winW, winH), brush.Get());
    }

    brush->SetColor(macui::kBorderHairlineD2D());
    m_rt->DrawLine(D2D1::Point2F(0, kTitlebarH + 0.5f), D2D1::Point2F(winW, kTitlebarH + 0.5f), brush.Get(), 1.0f);

    // Liquid glass animated vector traffic lights
    int hovTl = (m_hoverHit.kind == HitKind::TrafficClose) ? 0
        : (m_hoverHit.kind == HitKind::TrafficMin ? 1
        : (m_hoverHit.kind == HitKind::TrafficMax ? 2 : -1));
    macui::DrawTrafficLights(m_d2dFactory.Get(), m_rt, 24.0f, m_active, m_tlHoverAnim, hovTl);

    // Segmented Liquid Glass pill switcher: 进程 | 性能 | 启动项
    {
        D2D1_RECT_F fullSeg = D2D1::RectF(m_segProcRect.left, m_segProcRect.top, m_segStartRect.right, m_segStartRect.bottom);
        macui::DrawLiquidGlassPill(m_rt, brush.Get(), fullSeg, 9.0f, false, false);

        auto drawSeg = [&](const D2D1_RECT_F& r, PCWSTR label, MonitorTab mt, HitKind hk) {
            bool active = (m_tab == mt);
            bool hov = (m_hoverHit.kind == hk);
            if (active || hov) {
                D2D1_RECT_F inR = D2D1::RectF(r.left + 2.0f, r.top + 2.0f, r.right - 2.0f, r.bottom - 2.0f);
                macui::DrawLiquidGlassPill(m_rt, brush.Get(), inR, 7.0f, false, true);
            }
            m_fontUi12Semi->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            brush->SetColor(active ? macui::kTextPrimaryD2D() : macui::kTextSecondaryD2D());
            m_rt->DrawTextW(label, static_cast<UINT32>(wcslen(label)), m_fontUi12Semi.Get(), r, brush.Get());
            m_fontUi12Semi->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
        };
        drawSeg(m_segProcRect, L"\u8fdb\u7a0b", MonitorTab::Processes, HitKind::TabProcesses);    // 进程
        drawSeg(m_segPerfRect, L"\u6027\u80fd", MonitorTab::Performance, HitKind::TabPerformance);  // 性能
        drawSeg(m_segStartRect, L"\u542f\u52a8\u9879", MonitorTab::Startup, HitKind::TabStartup);   // 启动项
    }

    // Filter bar & search box on Processes tab (opaque dark band below glass titlebar)
    if (m_tab == MonitorTab::Processes) {
        brush->SetColor(macui::kTitlebarD2D());
        m_rt->FillRectangle(D2D1::RectF(0, kTitlebarH + 1.0f, winW, kTitlebarH + kFilterBarH), brush.Get());
        brush->SetColor(macui::kBorderHairlineD2D());
        m_rt->DrawLine(D2D1::Point2F(0, kTitlebarH + kFilterBarH + 0.5f),
                       D2D1::Point2F(winW, kTitlebarH + kFilterBarH + 0.5f), brush.Get(), 1.0f);

        D2D1_ROUNDED_RECT sr = D2D1::RoundedRect(m_searchRect, 8.0f, 8.0f);
        brush->SetColor(macui::kSurfaceSolidD2D());
        m_rt->FillRoundedRectangle(sr, brush.Get());
        brush->SetColor(GetFocus() == m_searchEdit ? macui::kAccentD2D() : macui::kBorderHairlineD2D());
        m_rt->DrawRoundedRectangle(sr, brush.Get(), 1.0f);

        brush->SetColor(macui::kTextMutedD2D());
        WCHAR g = L'\uE721';
        m_rt->DrawTextW(&g, 1, m_fontGlyph12.Get(),
                        D2D1::RectF(m_searchRect.left + 4.0f, m_searchRect.top,
                                    m_searchRect.left + 26.0f, m_searchRect.bottom),
                        brush.Get());
    }

    // Fallback Taskmgr glass button on top right
    {
        macui::DrawLiquidGlassPill(m_rt, brush.Get(), m_taskmgrRect, 7.0f, false,
                                   m_hoverHit.kind == HitKind::TaskmgrFallback);
        brush->SetColor(m_hoverHit.kind == HitKind::TaskmgrFallback ? macui::kTextPrimaryD2D() : macui::kTextSecondaryD2D());
        WCHAR g = L'\uE9D9';
        m_rt->DrawTextW(&g, 1, m_fontGlyph12.Get(), m_taskmgrRect, brush.Get());
    }

    auto drawBtn = [&](const D2D1_RECT_F& r, PCWSTR label, HitKind hk, bool danger, bool enabled) {
        bool hov = enabled && (m_hoverHit.kind == hk);
        D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(r, 7.0f, 7.0f);
        if (danger && enabled) {
            brush->SetColor(hov ? macui::D2DColor(0xFF5A50, 1.0f) : macui::kDangerRedD2D());
            m_rt->FillRoundedRectangle(rr, brush.Get());
            brush->SetColor(macui::D2DColor(0xFFFFFF, 1.0f));
        } else {
            brush->SetColor(hov ? macui::kSurfaceHoverD2D() : macui::kSurfaceD2D());
            m_rt->FillRoundedRectangle(rr, brush.Get());
            brush->SetColor(macui::kBorderHairlineD2D());
            m_rt->DrawRoundedRectangle(rr, brush.Get(), 1.0f);
            brush->SetColor(enabled ? macui::kTextPrimaryD2D() : macui::D2DColor(0x6D7280, 0.45f));
        }
        m_fontUi12Semi->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        m_rt->DrawTextW(label, static_cast<UINT32>(wcslen(label)), m_fontUi12Semi.Get(), r, brush.Get());
        m_fontUi12Semi->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    };

    if (m_tab == MonitorTab::Performance) {
        RenderPerformanceView(winW, winH, brush.Get());
    } else {
        // Footer bar for Processes & Startup
        brush->SetColor(macui::kSidebarD2D());
        m_rt->FillRectangle(D2D1::RectF(0, winH - kFooterH, winW, winH), brush.Get());
        brush->SetColor(macui::kBorderHairlineD2D());
        m_rt->DrawLine(D2D1::Point2F(0, winH - kFooterH - 0.5f), D2D1::Point2F(winW, winH - kFooterH - 0.5f),
                       brush.Get(), 1.0f);

        if (m_tab == MonitorTab::Processes) {
            std::wstring summary = L"\u6b63\u5728\u91c7\u6837\u2026";
            if (m_snap) {
                double maxGpu = 0.0;
                for (const auto& g : m_snap->gpus) maxGpu = std::max(maxGpu, g.utilTotal);
                double usedGb = static_cast<double>(m_snap->ramUsedBytes) / (1024.0 * 1024.0 * 1024.0);
                double totalGb = static_cast<double>(m_snap->ramTotalBytes) / (1024.0 * 1024.0 * 1024.0);
                WCHAR sbuf[256]{};
                swprintf_s(sbuf,
                           L"CPU %.1f%%   \u00b7   \u5185\u5b58 %.1f / %.1f GB (%.0f%%)   \u00b7   GPU %.0f%%   \u00b7   \u8fdb\u7a0b %u \u4e2a",
                           m_snap->cpuTotalPercent, usedGb, totalGb, m_snap->ramPercent,
                           maxGpu, static_cast<unsigned>(m_snap->processes.size()));
                summary = sbuf;
            }
            brush->SetColor(macui::kTextSecondaryD2D());
            m_rt->DrawTextW(summary.c_str(), static_cast<UINT32>(summary.size()), m_fontUi12.Get(),
                            D2D1::RectF(16.0f, winH - kFooterH, m_procLocRect.left - 12.0f, winH), brush.Get());

            const ProcessRow* sel = SelectedProcess();
            drawBtn(m_procLocRect, L"\u6253\u5f00\u4f4d\u7f6e", HitKind::ProcOpenLocation, false,
                    sel && !sel->exePath.empty());
            drawBtn(m_procEndRect, L"\u7ed3\u675f\u4efb\u52a1", HitKind::ProcEndTask, true,
                    sel && sel->pid > 4);
        } else {
            std::wstring msg = m_statusBanner.empty()
                ? (L"\u5171 " + std::to_wstring(m_startupItems.size()) + L" \u4e2a\u542f\u52a8\u9879")
                : m_statusBanner;
            brush->SetColor(macui::kTextSecondaryD2D());
            m_rt->DrawTextW(msg.c_str(), static_cast<UINT32>(msg.size()), m_fontUi12.Get(),
                            D2D1::RectF(16.0f, winH - kFooterH, m_startRefreshRect.left - 12.0f, winH), brush.Get());

            int selRow = ListView_GetNextItem(m_startupList, -1, LVNI_SELECTED);
            bool hasSel = (selRow >= 0 && selRow < static_cast<int>(m_startupItems.size()));
            PCWSTR toggleLbl = (hasSel && m_startupItems[selRow].enabled)
                ? L"\u7981\u7528\u542f\u52a8\u9879" : L"\u542f\u7528\u542f\u52a8\u9879";
            drawBtn(m_startRefreshRect, L"\u5237\u65b0", HitKind::StartupRefresh, false, true);
            drawBtn(m_startLocRect, L"\u6253\u5f00\u4f4d\u7f6e", HitKind::StartupOpenLoc, false, hasSel);
            drawBtn(m_startToggleRect, toggleLbl, HitKind::StartupToggle, false, hasSel);
        }
    }

    if (targetDc) {
        if (!m_glassSurface.EndAndBlit(targetDc)) DiscardD2D();
    } else {
        HDC hdc = GetDC(m_hwnd);
        if (!m_glassSurface.EndAndBlit(hdc)) DiscardD2D();
        ReleaseDC(m_hwnd, hdc);
    }
    m_rt = nullptr;
}

void MacMonitorWindow::DrawAreaChart(const D2D1_RECT_F& rect, const float* values, int count,
                                     float maxScale, const D2D1_COLOR_F& color,
                                     const float* secondaryValues,
                                     const D2D1_COLOR_F& secondaryColor) {
    ComPtr<ID2D1SolidColorBrush> brush;
    m_rt->CreateSolidColorBrush(macui::kSurfaceD2D(), &brush);
    if (!brush) return;

    m_rt->FillRoundedRectangle(D2D1::RoundedRect(rect, 10.0f, 10.0f), brush.Get());
    brush->SetColor(macui::kBorderHairlineD2D());
    m_rt->DrawRoundedRectangle(D2D1::RoundedRect(rect, 10.0f, 10.0f), brush.Get(), 1.0f);

    const float pad = 12.0f;
    const float left = rect.left + pad;
    const float top = rect.top + pad;
    const float right = rect.right - pad;
    const float bot = rect.bottom - pad;
    const float w = std::max(10.0f, right - left);
    const float h = std::max(10.0f, bot - top);

    // Subtle 25/50/75% gridlines
    brush->SetColor(macui::D2DColor(0xFFFFFF, 0.05f));
    for (int g = 1; g <= 3; g++) {
        float y = top + h * (0.25f * g);
        m_rt->DrawLine(D2D1::Point2F(left, y), D2D1::Point2F(right, y), brush.Get(), 1.0f);
    }

    auto drawSeries = [&](const float* vals, const D2D1_COLOR_F& col, bool fillArea) {
        if (!vals || count < 2 || maxScale <= 0.0f) return;

        ComPtr<ID2D1PathGeometry> lineGeo;
        ComPtr<ID2D1PathGeometry> areaGeo;
        m_d2dFactory->CreatePathGeometry(&lineGeo);
        if (fillArea) m_d2dFactory->CreatePathGeometry(&areaGeo);
        if (!lineGeo) return;

        ComPtr<ID2D1GeometrySink> lineSink;
        ComPtr<ID2D1GeometrySink> areaSink;
        lineGeo->Open(&lineSink);
        if (areaGeo) areaGeo->Open(&areaSink);

        for (int i = 0; i < count; i++) {
            float x = left + w * (static_cast<float>(i) / static_cast<float>(count - 1));
            float norm = std::clamp(vals[i] / maxScale, 0.0f, 1.0f);
            float y = bot - h * norm;
            D2D1_POINT_2F pt = D2D1::Point2F(x, y);
            if (i == 0) {
                lineSink->BeginFigure(pt, D2D1_FIGURE_BEGIN_HOLLOW);
                if (areaSink) {
                    areaSink->BeginFigure(D2D1::Point2F(x, bot), D2D1_FIGURE_BEGIN_FILLED);
                    areaSink->AddLine(pt);
                }
            } else {
                lineSink->AddLine(pt);
                if (areaSink) areaSink->AddLine(pt);
            }
        }
        lineSink->EndFigure(D2D1_FIGURE_END_OPEN);
        lineSink->Close();
        if (areaSink) {
            areaSink->AddLine(D2D1::Point2F(right, bot));
            areaSink->EndFigure(D2D1_FIGURE_END_CLOSED);
            areaSink->Close();
        }

        if (areaGeo) {
            D2D1_GRADIENT_STOP stops[2] = {
                {0.0f, D2D1::ColorF(col.r, col.g, col.b, 0.30f)},
                {1.0f, D2D1::ColorF(col.r, col.g, col.b, 0.02f)},
            };
            ComPtr<ID2D1GradientStopCollection> stopCol;
            m_rt->CreateGradientStopCollection(stops, 2, &stopCol);
            if (stopCol) {
                ComPtr<ID2D1LinearGradientBrush> grad;
                m_rt->CreateLinearGradientBrush(
                    D2D1::LinearGradientBrushProperties(D2D1::Point2F(0, top), D2D1::Point2F(0, bot)),
                    stopCol.Get(), &grad);
                if (grad) {
                    m_rt->FillGeometry(areaGeo.Get(), grad.Get());
                }
            }
        }

        brush->SetColor(col);
        m_rt->DrawGeometry(lineGeo.Get(), brush.Get(), 2.0f);
    };

    drawSeries(values, color, true);
    if (secondaryValues) {
        drawSeries(secondaryValues, secondaryColor, false);
    }
}

void MacMonitorWindow::RenderPerformanceView(float winW, float winH, ID2D1SolidColorBrush* brush) {
    // Left Liquid Glass hardware rail
    brush->SetColor(macui::kGlassSidebarTintD2D());
    m_rt->FillRectangle(D2D1::RectF(0, kTitlebarH, kRailW, winH), brush);
    brush->SetColor(macui::kBorderHairlineD2D());
    m_rt->DrawLine(D2D1::Point2F(kRailW + 0.5f, kTitlebarH), D2D1::Point2F(kRailW + 0.5f, winH), brush, 1.0f);

    if (!m_snap) {
        brush->SetColor(macui::kTextSecondaryD2D());
        m_rt->DrawTextW(L"\u6b63\u5728\u91c7\u96c6\u786c\u4ef6\u6027\u80fd\u6570\u636e\u2026", 12,
                        m_fontUi12.Get(),
                        D2D1::RectF(kRailW + 24.0f, kTitlebarH + 24.0f, winW - 24.0f, kTitlebarH + 60.0f),
                        brush);
        return;
    }

    // Draw rail selector cards with live mini sparklines
    for (size_t i = 0; i < m_perfCards.size(); i++) {
        const auto& card = m_perfCards[i];
        bool selected = (card.category == m_perfCategory) &&
                        (card.category != PerfCategory::Gpu || card.gpuIndex == m_perfGpuIndex);
        bool hov = (m_hoverHit.kind == HitKind::PerfNavCard && m_hoverHit.index == static_cast<int>(i));

        if (selected || hov) {
            macui::DrawLiquidGlassPill(m_rt, brush, card.rect, 8.0f, false, selected || hov);
        }

        std::wstring title, sub;
        D2D1_COLOR_F accent = macui::kCpuBlueD2D();
        const float* spark = nullptr;
        float sparkMax = 100.0f;

        switch (card.category) {
            case PerfCategory::Cpu: {
                title = L"CPU";
                WCHAR b[64]{};
                swprintf_s(b, L"%.0f%%  \u00b7  %.2f GHz", m_snap->cpuTotalPercent, m_snap->baseMhz / 1000.0);
                sub = b;
                accent = macui::kCpuBlueD2D();
                spark = m_snap->cpuHistory.data();
                break;
            }
            case PerfCategory::Memory: {
                title = L"\u5185\u5b58";
                double u = static_cast<double>(m_snap->ramUsedBytes) / (1024.0 * 1024.0 * 1024.0);
                double t = static_cast<double>(m_snap->ramTotalBytes) / (1024.0 * 1024.0 * 1024.0);
                WCHAR b[64]{};
                swprintf_s(b, L"%.1f/%.0f GB (%.0f%%)", u, t, m_snap->ramPercent);
                sub = b;
                accent = macui::kMemGreenD2D();
                spark = m_snap->ramHistory.data();
                break;
            }
            case PerfCategory::Gpu: {
                const auto& g = m_snap->gpus[card.gpuIndex];
                title = L"GPU " + std::to_wstring(card.gpuIndex);
                WCHAR b[96]{};
                swprintf_s(b, L"%s  %.0f%%", g.shortName.c_str(), g.utilTotal);
                sub = b;
                accent = (card.gpuIndex == 0) ? macui::kGpu0PurpleD2D() : macui::kGpu1CyanD2D();
                spark = g.history.data();
                break;
            }
            case PerfCategory::Disk: {
                title = L"\u78c1\u76d8";
                sub = FormatPct1(m_snap->diskActivePercent) + L"  " + macui::FormatRateZh(m_snap->diskReadBps + m_snap->diskWriteBps);
                accent = macui::kDiskOrangeD2D();
                spark = m_snap->diskHistory.data();
                break;
            }
            case PerfCategory::Network: {
                title = L"\u7f51\u7edc";
                sub = L"\u2193 " + FormatMbps(m_snap->netRecvBps);
                accent = macui::kNetTealD2D();
                spark = m_snap->netRecvHistory.data();
                sparkMax = 10.0f;
                for (float v : m_snap->netRecvHistory) sparkMax = std::max(sparkMax, v * 1.25f);
                break;
            }
        }

        // Mini sparkline box on left of card
        D2D1_RECT_F spR = D2D1::RectF(card.rect.left + 8.0f, card.rect.top + 10.0f,
                                      card.rect.left + 58.0f, card.rect.bottom - 10.0f);
        brush->SetColor(macui::D2DColor(0x14151A, 1.0f));
        m_rt->FillRoundedRectangle(D2D1::RoundedRect(spR, 5.0f, 5.0f), brush);
        if (spark) {
            ComPtr<ID2D1PathGeometry> geo;
            m_d2dFactory->CreatePathGeometry(&geo);
            if (geo) {
                ComPtr<ID2D1GeometrySink> sink;
                geo->Open(&sink);
                float sw = spR.right - spR.left - 4.0f;
                float sh = spR.bottom - spR.top - 6.0f;
                for (int k = 0; k < kHistoryLen; k++) {
                    float px = spR.left + 2.0f + sw * (static_cast<float>(k) / (kHistoryLen - 1));
                    float py = (spR.bottom - 3.0f) - sh * std::clamp(spark[k] / sparkMax, 0.0f, 1.0f);
                    if (k == 0) sink->BeginFigure(D2D1::Point2F(px, py), D2D1_FIGURE_BEGIN_HOLLOW);
                    else sink->AddLine(D2D1::Point2F(px, py));
                }
                sink->EndFigure(D2D1_FIGURE_END_OPEN);
                sink->Close();
                brush->SetColor(accent);
                m_rt->DrawGeometry(geo.Get(), brush, 1.5f);
            }
        }

        brush->SetColor(selected ? macui::kTextPrimaryD2D() : macui::kTextSecondaryD2D());
        m_rt->DrawTextW(title.c_str(), static_cast<UINT32>(title.size()), m_fontUi12Semi.Get(),
                        D2D1::RectF(spR.right + 10.0f, card.rect.top + 8.0f, card.rect.right - 8.0f, card.rect.top + 27.0f),
                        brush);
        brush->SetColor(macui::kTextMutedD2D());
        m_rt->DrawTextW(sub.c_str(), static_cast<UINT32>(sub.size()), m_fontUi11.Get(),
                        D2D1::RectF(spR.right + 10.0f, card.rect.top + 28.0f, card.rect.right - 8.0f, card.rect.bottom - 8.0f),
                        brush);
    }

    // Right detailed canvas
    const float pLeft = kRailW + 24.0f;
    const float pRight = winW - 24.0f;
    float pTop = kTitlebarH + 20.0f;

    std::wstring headerTitle, headerModel, bigStat;
    D2D1_COLOR_F mainColor = macui::kCpuBlueD2D();
    const float* series1 = nullptr;
    const float* series2 = nullptr;
    D2D1_COLOR_F secColor = macui::kGpu0PurpleD2D();
    float chartScale = 100.0f;

    if (m_perfCategory == PerfCategory::Cpu) {
        headerTitle = L"CPU";
        headerModel = m_snap->cpuName;
        bigStat = FormatPct1(m_snap->cpuTotalPercent);
        mainColor = macui::kCpuBlueD2D();
        series1 = m_snap->cpuHistory.data();
    } else if (m_perfCategory == PerfCategory::Memory) {
        headerTitle = L"\u5185\u5b58";
        double totalGb = static_cast<double>(m_snap->ramTotalBytes) / (1024.0 * 1024.0 * 1024.0);
        double usedGb = static_cast<double>(m_snap->ramUsedBytes) / (1024.0 * 1024.0 * 1024.0);
        WCHAR buf[64]{};
        swprintf_s(buf, L"%.1f GB \u7269\u7406\u5185\u5b58", totalGb);
        headerModel = buf;
        swprintf_s(buf, L"%.1f / %.0f GB", usedGb, totalGb);
        bigStat = buf;
        mainColor = macui::kMemGreenD2D();
        series1 = m_snap->ramHistory.data();
    } else if (m_perfCategory == PerfCategory::Gpu &&
               m_perfGpuIndex >= 0 && m_perfGpuIndex < static_cast<int>(m_snap->gpus.size())) {
        const auto& g = m_snap->gpus[m_perfGpuIndex];
        headerTitle = L"GPU " + std::to_wstring(m_perfGpuIndex);
        headerModel = g.name;
        bigStat = FormatPct1(g.utilTotal);
        mainColor = (m_perfGpuIndex == 0) ? macui::kGpu0PurpleD2D() : macui::kGpu1CyanD2D();
        series1 = g.history.data();
    } else if (m_perfCategory == PerfCategory::Disk) {
        headerTitle = L"\u78c1\u76d8\u6d3b\u52a8";
        headerModel = L"\u6240\u6709\u7269\u7406\u78c1\u76d8 (\u8bfb\u53d6 / \u5199\u5165)";
        bigStat = FormatPct1(m_snap->diskActivePercent);
        mainColor = macui::kDiskOrangeD2D();
        series1 = m_snap->diskHistory.data();
    } else {
        headerTitle = L"\u7f51\u7edc";
        headerModel = m_snap->netAdapterName.empty() ? L"\u4ee5\u592a\u7f51 / WLAN" : m_snap->netAdapterName;
        bigStat = FormatMbps(m_snap->netRecvBps);
        mainColor = macui::kNetTealD2D();
        series1 = m_snap->netRecvHistory.data();
        series2 = m_snap->netSendHistory.data();
        secColor = macui::kDiskOrangeD2D();
        chartScale = 10.0f;
        for (int k = 0; k < kHistoryLen; k++) {
            chartScale = std::max(chartScale, std::max(series1[k], series2[k]) * 1.25f);
        }
    }

    // Header text + big live metric
    brush->SetColor(macui::kTextPrimaryD2D());
    m_rt->DrawTextW(headerTitle.c_str(), static_cast<UINT32>(headerTitle.size()), m_fontUi18Semi.Get(),
                    D2D1::RectF(pLeft, pTop, pRight - 180.0f, pTop + 26.0f), brush);
    brush->SetColor(macui::kTextSecondaryD2D());
    m_rt->DrawTextW(headerModel.c_str(), static_cast<UINT32>(headerModel.size()), m_fontUi12.Get(),
                    D2D1::RectF(pLeft, pTop + 26.0f, pRight - 180.0f, pTop + 46.0f), brush);

    brush->SetColor(mainColor);
    m_fontUi24Semi->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
    m_rt->DrawTextW(bigStat.c_str(), static_cast<UINT32>(bigStat.size()), m_fontUi24Semi.Get(),
                    D2D1::RectF(pRight - 220.0f, pTop, pRight, pTop + 42.0f), brush);
    m_fontUi24Semi->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);

    pTop += 54.0f;
    float chartH = std::clamp((winH - pTop) * 0.42f, 136.0f, 220.0f);
    DrawAreaChart(D2D1::RectF(pLeft, pTop, pRight, pTop + chartH), series1, kHistoryLen,
                  chartScale, mainColor, series2, secColor);
    pTop += chartH + 14.0f;

    auto drawMetricGrid = [&](const std::vector<std::pair<std::wstring, std::wstring>>& items,
                              int cols, float startY) {
        const float gap = 10.0f;
        const float cw = (pRight - pLeft - gap * (cols - 1)) / cols;
        const float ch = 52.0f;
        for (size_t i = 0; i < items.size(); i++) {
            int col = static_cast<int>(i) % cols;
            int row = static_cast<int>(i) / cols;
            float cx = pLeft + col * (cw + gap);
            float cy = startY + row * (ch + gap);
            D2D1_RECT_F cr = D2D1::RectF(cx, cy, cx + cw, cy + ch);
            brush->SetColor(macui::kSurfaceD2D());
            m_rt->FillRoundedRectangle(D2D1::RoundedRect(cr, 8.0f, 8.0f), brush);
            brush->SetColor(macui::kBorderHairlineD2D());
            m_rt->DrawRoundedRectangle(D2D1::RoundedRect(cr, 8.0f, 8.0f), brush, 1.0f);

            brush->SetColor(macui::kTextMutedD2D());
            m_rt->DrawTextW(items[i].first.c_str(), static_cast<UINT32>(items[i].first.size()),
                            m_fontUi11.Get(),
                            D2D1::RectF(cx + 12.0f, cy + 6.0f, cx + cw - 12.0f, cy + 23.0f),
                            brush);
            brush->SetColor(macui::kTextPrimaryD2D());
            m_rt->DrawTextW(items[i].second.c_str(), static_cast<UINT32>(items[i].second.size()),
                            m_fontUi12Semi.Get(),
                            D2D1::RectF(cx + 12.0f, cy + 24.0f, cx + cw - 12.0f, cy + 45.0f),
                            brush);
        }
    };

    if (m_perfCategory == PerfCategory::Cpu) {
        // Per-core mini utilization bars across up to 12 columns
        const int cores = static_cast<int>(m_snap->corePercents.size());
        if (cores > 0) {
            const int cols = std::min(12, cores);
            const int rows = (cores + cols - 1) / cols;
            const float gapX = 6.0f;
            const float gapY = 6.0f;
            const float barW = (pRight - pLeft - gapX * (cols - 1)) / cols;
            const float barH = (rows <= 2) ? 26.0f : 18.0f;
            for (int c = 0; c < cores; c++) {
                int rIdx = c / cols;
                int cIdx = c % cols;
                float bx = pLeft + cIdx * (barW + gapX);
                float by = pTop + rIdx * (barH + gapY);
                D2D1_RECT_F tr = D2D1::RectF(bx, by, bx + barW, by + barH);
                brush->SetColor(macui::kSurfaceD2D());
                m_rt->FillRoundedRectangle(D2D1::RoundedRect(tr, 4.0f, 4.0f), brush);

                float pct = std::clamp(m_snap->corePercents[c] / 100.0f, 0.0f, 1.0f);
                if (pct > 0.01f) {
                    float fh = std::max(3.0f, barH * pct);
                    D2D1_RECT_F fr = D2D1::RectF(bx, by + (barH - fh), bx + barW, by + barH);
                    brush->SetColor(pct > 0.85f ? macui::kDangerRedD2D()
                        : (pct > 0.60f ? macui::kDiskOrangeD2D() : macui::kCpuBlueD2D()));
                    m_rt->FillRoundedRectangle(D2D1::RoundedRect(fr, 4.0f, 4.0f), brush);
                }
            }
            pTop += rows * (barH + gapY) + 10.0f;
        }
        WCHAR freqStr[32]{};
        swprintf_s(freqStr, L"%.2f GHz", m_snap->baseMhz / 1000.0);
        drawMetricGrid({
            {L"\u603b\u5229\u7528\u7387", FormatPct1(m_snap->cpuTotalPercent)},
            {L"\u57fa\u51c6\u9891\u7387", freqStr},
            {L"\u903b\u8f91\u5904\u7406\u5668", std::to_wstring(m_snap->logicalCores)},
            {L"\u8fdb\u7a0b / \u7ebf\u7a0b", std::to_wstring(m_snap->processCount) + L" / " + std::to_wstring(m_snap->threadCount)},
            {L"\u53e5\u67c4\u6570", std::to_wstring(m_snap->handleCount)},
            {L"\u8fd0\u884c\u65f6\u95f4", FormatUptimeZh(m_snap->uptimeSeconds)},
        }, 3, pTop);
    } else if (m_perfCategory == PerfCategory::Memory) {
        // Segmented physical memory composition bar
        const float barH = 14.0f;
        D2D1_RECT_F bar = D2D1::RectF(pLeft, pTop, pRight, pTop + barH);
        brush->SetColor(macui::kSurfaceD2D());
        m_rt->FillRoundedRectangle(D2D1::RoundedRect(bar, 7.0f, 7.0f), brush);
        if (m_snap->ramTotalBytes > 0) {
            float fullW = pRight - pLeft;
            float usedW = fullW * static_cast<float>(
                static_cast<double>(m_snap->ramUsedBytes) / m_snap->ramTotalBytes);
            brush->SetColor(macui::kMemGreenD2D());
            m_rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(pLeft, pTop, pLeft + std::max(8.0f, usedW), pTop + barH),
                                                         7.0f, 7.0f), brush);
        }
        pTop += barH + 14.0f;

        drawMetricGrid({
            {L"\u4f7f\u7528\u4e2d", macui::FormatBytesZh(m_snap->ramUsedBytes)},
            {L"\u53ef\u7528\u5185\u5b58", macui::FormatBytesZh(m_snap->ramAvailBytes)},
            {L"\u5df2\u63d0\u4ea4", macui::FormatBytesZh(m_snap->ramCommitBytes) + L" / " + macui::FormatBytesZh(m_snap->ramCommitLimitBytes)},
            {L"\u5df2\u7f13\u5b58", macui::FormatBytesZh(m_snap->ramCachedBytes)},
            {L"\u5206\u9875\u7f13\u51b2\u6c60", macui::FormatBytesZh(m_snap->ramPagedPoolBytes)},
            {L"\u975e\u5206\u9875\u7f13\u51b2\u6c60", macui::FormatBytesZh(m_snap->ramNonPagedPoolBytes)},
        }, 3, pTop);
    } else if (m_perfCategory == PerfCategory::Gpu &&
               m_perfGpuIndex >= 0 && m_perfGpuIndex < static_cast<int>(m_snap->gpus.size())) {
        const auto& g = m_snap->gpus[m_perfGpuIndex];
        auto drawMemBar = [&](PCWSTR lbl, uint64_t used, uint64_t total, float y) {
            std::wstring txt = std::wstring(lbl) + L":  " + macui::FormatBytesZh(used) + L" / " + macui::FormatBytesZh(total);
            brush->SetColor(macui::kTextSecondaryD2D());
            m_rt->DrawTextW(txt.c_str(), static_cast<UINT32>(txt.size()), m_fontUi12.Get(),
                            D2D1::RectF(pLeft, y, pRight, y + 18.0f), brush);
            D2D1_RECT_F tr = D2D1::RectF(pLeft, y + 22.0f, pRight, y + 32.0f);
            brush->SetColor(macui::kSurfaceD2D());
            m_rt->FillRoundedRectangle(D2D1::RoundedRect(tr, 5.0f, 5.0f), brush);
            if (total > 0 && used > 0) {
                float r = std::clamp(static_cast<float>(static_cast<double>(used) / total), 0.0f, 1.0f);
                D2D1_RECT_F fr = D2D1::RectF(pLeft, tr.top, pLeft + std::max(6.0f, (pRight - pLeft) * r), tr.bottom);
                brush->SetColor(mainColor);
                m_rt->FillRoundedRectangle(D2D1::RoundedRect(fr, 5.0f, 5.0f), brush);
            }
        };
        drawMemBar(L"\u4e13\u7528 GPU \u5185\u5b58 (VRAM)", g.vramUsedBytes, g.vramTotalBytes, pTop);
        pTop += 42.0f;
        drawMemBar(L"\u5171\u4eab GPU \u5185\u5b58", g.sharedUsedBytes, g.sharedTotalBytes, pTop);
        pTop += 44.0f;

        drawMetricGrid({
            {L"3D \u5f15\u64ce", FormatPct1(g.util3D)},
            {L"\u590d\u5236\u5f15\u64ce", FormatPct1(g.utilCopy)},
            {L"\u89c6\u9891\u7f16\u89e3\u7801", FormatPct1(g.utilVideo)},
        }, 3, pTop);
    } else if (m_perfCategory == PerfCategory::Disk) {
        drawMetricGrid({
            {L"\u6d3b\u52a8\u65f6\u95f4", FormatPct1(m_snap->diskActivePercent)},
            {L"\u8bfb\u53d6\u901f\u5ea6", macui::FormatRateZh(m_snap->diskReadBps)},
            {L"\u5199\u5165\u901f\u5ea6", macui::FormatRateZh(m_snap->diskWriteBps)},
        }, 3, pTop);
    } else {
        std::wstring linkStr = m_snap->netLinkMbps > 0
            ? (std::to_wstring(m_snap->netLinkMbps) + L" Mbps") : L"-";
        drawMetricGrid({
            {L"\u63a5\u6536\u901f\u5ea6", FormatMbps(m_snap->netRecvBps)},
            {L"\u53d1\u9001\u901f\u5ea6", FormatMbps(m_snap->netSendBps)},
            {L"\u94fe\u8def\u901f\u5ea6", linkStr},
        }, 3, pTop);
    }
}

void MacMonitorWindow::RebuildFilteredProcesses() {
    if (!m_snap) return;

    // Remember previously focused PID before updating index vector
    int selRow = ListView_GetNextItem(m_procList, -1, LVNI_SELECTED);
    if (selRow >= 0 && selRow < static_cast<int>(m_procIndices.size())) {
        m_selectedPid = m_snap->processes[m_procIndices[selRow]].pid;
    }

    std::wstring qLow = ToLower(m_searchQuery);
    std::vector<int> filtered;
    filtered.reserve(m_snap->processes.size());
    for (int i = 0; i < static_cast<int>(m_snap->processes.size()); i++) {
        const auto& p = m_snap->processes[i];
        if (!qLow.empty()) {
            bool matchName = ToLower(p.name).find(qLow) != std::wstring::npos;
            bool matchPid = std::to_wstring(p.pid).find(qLow) != std::wstring::npos;
            if (!matchName && !matchPid) continue;
        }
        filtered.push_back(i);
    }

    const int col = m_sortCol;
    const bool asc = m_sortAsc;
    std::sort(filtered.begin(), filtered.end(), [&](int ia, int ib) {
        const auto& a = m_snap->processes[ia];
        const auto& b = m_snap->processes[ib];
        int cmp = 0;
        switch (col) {
            case 0: cmp = _wcsicmp(a.name.c_str(), b.name.c_str()); break;
            case 1: cmp = (a.pid < b.pid ? -1 : (a.pid > b.pid ? 1 : 0)); break;
            case 2: cmp = (a.cpuPercent < b.cpuPercent ? -1 : (a.cpuPercent > b.cpuPercent ? 1 : 0)); break;
            case 3: cmp = (a.workingSetPrivateBytes < b.workingSetPrivateBytes ? -1 : (a.workingSetPrivateBytes > b.workingSetPrivateBytes ? 1 : 0)); break;
            case 4: cmp = (a.gpuPercent < b.gpuPercent ? -1 : (a.gpuPercent > b.gpuPercent ? 1 : 0)); break;
            case 5: cmp = (a.diskBytesPerSec < b.diskBytesPerSec ? -1 : (a.diskBytesPerSec > b.diskBytesPerSec ? 1 : 0)); break;
            case 6: cmp = (a.threadCount < b.threadCount ? -1 : (a.threadCount > b.threadCount ? 1 : 0)); break;
        }
        if (cmp == 0) cmp = (a.pid < b.pid ? -1 : (a.pid > b.pid ? 1 : 0));
        return asc ? (cmp < 0) : (cmp > 0);
    });

    m_procIndices = std::move(filtered);
    ListView_SetItemCountEx(m_procList, static_cast<int>(m_procIndices.size()), LVSICF_NOINVALIDATEALL | LVSICF_NOSCROLL);

    if (m_selectedPid != 0) {
        int newRow = -1;
        for (int r = 0; r < static_cast<int>(m_procIndices.size()); r++) {
            if (m_snap->processes[m_procIndices[r]].pid == m_selectedPid) {
                newRow = r;
                break;
            }
        }
        if (newRow >= 0 && newRow != selRow) {
            if (selRow >= 0) ListView_SetItemState(m_procList, selRow, 0, LVIS_SELECTED | LVIS_FOCUSED);
            ListView_SetItemState(m_procList, newRow, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        }
    }
    InvalidateRect(m_procList, nullptr, FALSE);
}

void MacMonitorWindow::RefreshStartupList() {
    m_startupItems = EnumerateStartupItems();
    if (!m_startupList) return;

    SendMessageW(m_startupList, WM_SETREDRAW, FALSE, 0);
    ListView_DeleteAllItems(m_startupList);
    for (int i = 0; i < static_cast<int>(m_startupItems.size()); i++) {
        const auto& it = m_startupItems[i];
        LVITEMW lvi{};
        lvi.mask = LVIF_TEXT;
        lvi.iItem = i;
        lvi.pszText = const_cast<LPWSTR>(it.name.c_str());
        int row = ListView_InsertItem(m_startupList, &lvi);
        if (row < 0) continue;
        PCWSTR st = it.enabled ? L"\u5df2\u542f\u7528" : L"\u5df2\u7981\u7528";  // 已启用 / 已禁用
        ListView_SetItemText(m_startupList, row, 1, const_cast<LPWSTR>(st));
        ListView_SetItemText(m_startupList, row, 2, const_cast<LPWSTR>(it.scopeLabel.c_str()));
        ListView_SetItemText(m_startupList, row, 3, const_cast<LPWSTR>(it.command.c_str()));
    }
    SendMessageW(m_startupList, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(m_startupList, nullptr, TRUE);
    Render();
}

void MacMonitorWindow::ToggleSelectedStartup() {
    int row = ListView_GetNextItem(m_startupList, -1, LVNI_SELECTED);
    if (row < 0 || row >= static_cast<int>(m_startupItems.size())) return;
    DWORD err = ERROR_SUCCESS;
    bool nextState = !m_startupItems[row].enabled;
    if (SetStartupItemEnabled(m_startupItems[row], nextState, &err)) {
        m_statusBanner = L"\u5df2\u66f4\u65b0\u542f\u52a8\u9879\u72b6\u6001: " + m_startupItems[row].name;
        RefreshStartupList();
        ListView_SetItemState(m_startupList, row, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    } else if (err == ERROR_ACCESS_DENIED) {
        m_statusBanner = L"\u4fee\u6539\u7cfb\u7edf\u7ea7\u542f\u52a8\u9879\u9700\u8981\u7ba1\u7406\u5458\u6743\u9650";  // 需要管理员权限
        Render();
    }
}

void MacMonitorWindow::OpenSelectedStartupLocation() {
    int row = ListView_GetNextItem(m_startupList, -1, LVNI_SELECTED);
    if (row < 0 || row >= static_cast<int>(m_startupItems.size())) return;
    OpenProcessFileLocation(m_startupItems[row].exePath);
}

const ProcessRow* MacMonitorWindow::SelectedProcess() const {
    if (!m_snap || !m_procList) return nullptr;
    int row = ListView_GetNextItem(m_procList, -1, LVNI_SELECTED);
    if (row < 0 || row >= static_cast<int>(m_procIndices.size())) return nullptr;
    int idx = m_procIndices[row];
    if (idx < 0 || idx >= static_cast<int>(m_snap->processes.size())) return nullptr;
    return &m_snap->processes[idx];
}

void MacMonitorWindow::EndSelectedProcess(bool tree) {
    const ProcessRow* p = SelectedProcess();
    if (!p || p->pid <= 4) return;
    DWORD err = ERROR_SUCCESS;
    bool ok = tree
        ? TerminateProcessTree(p->pid, m_snap->processes, &err)
        : TerminateProcessByPid(p->pid, &err);
    if (!ok && err == ERROR_ACCESS_DENIED) {
        MessageBoxW(m_hwnd,
                    L"\u65e0\u6cd5\u7ed3\u675f\u8be5\u7cfb\u7edf/\u53d7\u4fdd\u62a4\u8fdb\u7a0b\uff0c\u53ef\u5c1d\u8bd5\u4ee5\u7ba1\u7406\u5458\u8eab\u4efd\u8fd0\u884c\u3002",
                    L"\u6d3b\u52a8\u76d1\u89c6\u5668", MB_OK | MB_ICONWARNING);
    }
}

void MacMonitorWindow::OpenSelectedProcessLocation() {
    if (const ProcessRow* p = SelectedProcess()) {
        OpenProcessFileLocation(p->exePath);
    }
}

void MacMonitorWindow::RestartSelectedProcessAdmin() {
    if (const ProcessRow* p = SelectedProcess()) {
        RestartProcessAsAdmin(p->exePath);
    }
}

void MacMonitorWindow::CopySelectedProcessPath() {
    if (const ProcessRow* p = SelectedProcess()) {
        CopyTextToClipboard(m_hwnd, !p->exePath.empty() ? p->exePath : p->name);
    }
}

void MacMonitorWindow::ShowSelectedProcessProperties() {
    if (const ProcessRow* p = SelectedProcess()) {
        ShowFilePropertiesDialog(m_hwnd, p->exePath);
    }
}

void MacMonitorWindow::ShowProcessContextMenu(POINT screenPt) {
    const ProcessRow* p = SelectedProcess();
    if (!p) return;

    HMENU hMenu = CreatePopupMenu();
    if (!hMenu) return;

    const bool canKill = (p->pid > 4);
    const bool hasPath = !p->exePath.empty();
    AppendMenuW(hMenu, canKill ? MF_STRING : (MF_STRING | MF_GRAYED),
                kCmdEndTask, L"\u7ed3\u675f\u4efb\u52a1 (Del)");  // 结束任务
    AppendMenuW(hMenu, canKill ? MF_STRING : (MF_STRING | MF_GRAYED),
                kCmdEndTree, L"\u7ed3\u675f\u8fdb\u7a0b\u6811");  // 结束进程树
    AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(hMenu, hasPath ? MF_STRING : (MF_STRING | MF_GRAYED),
                kCmdOpenLoc, L"\u6253\u5f00\u6587\u4ef6\u4f4d\u7f6e");  // 打开文件位置
    AppendMenuW(hMenu, MF_STRING, kCmdCopyPath, L"\u590d\u5236\u8def\u5f84");  // 复制路径
    AppendMenuW(hMenu, hasPath ? MF_STRING : (MF_STRING | MF_GRAYED),
                kCmdRestartAdmin, L"\u4ee5\u7ba1\u7406\u5458\u8eab\u4efd\u542f\u52a8");  // 以管理员身份启动
    AppendMenuW(hMenu, hasPath ? MF_STRING : (MF_STRING | MF_GRAYED),
                kCmdProperties, L"\u5c5e\u6027");  // 属性

    UINT cmd = TrackPopupMenuEx(hMenu, TPM_RETURNCMD | TPM_RIGHTBUTTON,
                                screenPt.x, screenPt.y, m_hwnd, nullptr);
    DestroyMenu(hMenu);

    switch (cmd) {
        case kCmdEndTask: EndSelectedProcess(false); break;
        case kCmdEndTree: EndSelectedProcess(true); break;
        case kCmdOpenLoc: OpenSelectedProcessLocation(); break;
        case kCmdCopyPath: CopySelectedProcessPath(); break;
        case kCmdRestartAdmin: RestartSelectedProcessAdmin(); break;
        case kCmdProperties: ShowSelectedProcessProperties(); break;
    }
}

MacMonitorWindow::Hit MacMonitorWindow::HitTest(float dipX, float dipY) const {
    if (dipY < kTitlebarH) {
        int tl = macui::HitTestTrafficLights(dipX, dipY, 24.0f);
        if (tl == 0) return {HitKind::TrafficClose, 0};
        if (tl == 1) return {HitKind::TrafficMin, 1};
        if (tl == 2) return {HitKind::TrafficMax, 2};
        if (PointInRect(m_segProcRect, dipX, dipY)) return {HitKind::TabProcesses, 0};
        if (PointInRect(m_segPerfRect, dipX, dipY)) return {HitKind::TabPerformance, 1};
        if (PointInRect(m_segStartRect, dipX, dipY)) return {HitKind::TabStartup, 2};
        if (PointInRect(m_taskmgrRect, dipX, dipY)) return {HitKind::TaskmgrFallback, 0};
        return {};
    }

    if (m_tab == MonitorTab::Performance) {
        for (int i = 0; i < static_cast<int>(m_perfCards.size()); i++) {
            if (PointInRect(m_perfCards[i].rect, dipX, dipY)) {
                return {HitKind::PerfNavCard, i};
            }
        }
        return {};
    }

    if (m_tab == MonitorTab::Processes) {
        if (PointInRect(m_procEndRect, dipX, dipY)) return {HitKind::ProcEndTask, 0};
        if (PointInRect(m_procLocRect, dipX, dipY)) return {HitKind::ProcOpenLocation, 0};
    } else if (m_tab == MonitorTab::Startup) {
        if (PointInRect(m_startToggleRect, dipX, dipY)) return {HitKind::StartupToggle, 0};
        if (PointInRect(m_startLocRect, dipX, dipY)) return {HitKind::StartupOpenLoc, 0};
        if (PointInRect(m_startRefreshRect, dipX, dipY)) return {HitKind::StartupRefresh, 0};
    }
    return {};
}

bool MacMonitorWindow::HandleAccelerator(const MSG& msg) {
    if (!m_hwnd) return false;
    if (msg.hwnd != m_hwnd && !IsChild(m_hwnd, msg.hwnd)) return false;
    if (msg.message != WM_KEYDOWN && msg.message != WM_SYSKEYDOWN) return false;

    const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    const WPARAM vk = msg.wParam;

    if (ctrl && vk == 'F' && m_tab == MonitorTab::Processes && m_searchEdit) {
        SetFocus(m_searchEdit);
        SendMessageW(m_searchEdit, EM_SETSEL, 0, -1);
        return true;
    }
    if (ctrl && vk == '1') { SwitchTab(MonitorTab::Processes); return true; }
    if (ctrl && vk == '2') { SwitchTab(MonitorTab::Performance); return true; }
    if (ctrl && vk == '3') { SwitchTab(MonitorTab::Startup); return true; }
    if (vk == VK_DELETE && m_tab == MonitorTab::Processes && GetFocus() == m_procList) {
        EndSelectedProcess(false);
        return true;
    }
    if (vk == VK_F5 && m_tab == MonitorTab::Startup) {
        RefreshStartupList();
        return true;
    }
    return false;
}

LRESULT CALLBACK MacMonitorWindow::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* self = reinterpret_cast<MacMonitorWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = reinterpret_cast<MacMonitorWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->m_hwnd = hwnd;
        return TRUE;
    }
    if (!self) return DefWindowProcW(hwnd, msg, wParam, lParam);
    return self->OnMessage(msg, wParam, lParam);
}

LRESULT MacMonitorWindow::OnMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_NCLBUTTONDBLCLK:
            if (wParam == HTCAPTION) {
                ShowWindow(m_hwnd, IsZoomed(m_hwnd) ? SW_RESTORE : SW_MAXIMIZE);
                return 0;
            }
            break;
        case WM_NCCALCSIZE: {
            LRESULT out = 0;
            if (macui::HandleBorderlessNcCalcSize(m_hwnd, wParam, lParam, &out)) return out;
            break;
        }
        case WM_NCHITTEST: {
            POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            RECT wr{};
            GetWindowRect(m_hwnd, &wr);
            if (!IsZoomed(m_hwnd)) {
                const int b = macui::DipToPx(7.0f, m_dpiScale);
                bool left = pt.x < wr.left + b;
                bool right = pt.x >= wr.right - b;
                bool top = pt.y < wr.top + b;
                bool bot = pt.y >= wr.bottom - b;
                if (top && left) return HTTOPLEFT;
                if (top && right) return HTTOPRIGHT;
                if (bot && left) return HTBOTTOMLEFT;
                if (bot && right) return HTBOTTOMRIGHT;
                if (left) return HTLEFT;
                if (right) return HTRIGHT;
                if (top) return HTTOP;
                if (bot) return HTBOTTOM;
            }
            ScreenToClient(m_hwnd, &pt);
            float dipX = macui::PxToDip(pt.x, m_dpiScale);
            float dipY = macui::PxToDip(pt.y, m_dpiScale);
            if (dipY < kTitlebarH) {
                if (HitTest(dipX, dipY).kind == HitKind::None) return HTCAPTION;
            }
            return HTCLIENT;
        }
        case WM_ACTIVATE:
            m_active = (LOWORD(wParam) != WA_INACTIVE);
            Render();
            return 0;
        case WM_DPICHANGED: {
            m_dpiScale = static_cast<float>(HIWORD(wParam)) / 96.0f;
            DiscardD2D();
            UpdateLiquidGlassMargins();
            const auto* prc = reinterpret_cast<const RECT*>(lParam);
            SetWindowPos(m_hwnd, nullptr, prc->left, prc->top,
                         prc->right - prc->left, prc->bottom - prc->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            LayoutChildren();
            Render();
            return 0;
        }
        case WM_SIZE:
            m_sampler.SetMinimized(wParam == SIZE_MINIMIZED);
            LayoutChildren();
            Render();
            return 0;
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC hdc = BeginPaint(m_hwnd, &ps);
            Render(hdc);
            EndPaint(m_hwnd, &ps);
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_CTLCOLOREDIT: {
            HDC hdc = reinterpret_cast<HDC>(wParam);
            SetTextColor(hdc, macui::kTextPrimaryRef);
            SetBkColor(hdc, macui::kSurfaceColorRef);
            return reinterpret_cast<LRESULT>(m_editBgBrush);
        }
        case WM_APP_SNAPSHOT_READY:
            m_snap = m_sampler.Latest();
            if (m_tab == MonitorTab::Processes) {
                RebuildFilteredProcesses();
            }
            Render();
            return 0;
        case WM_MOUSEMOVE: {
            if (!m_trackingMouse) {
                TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, m_hwnd, 0};
                TrackMouseEvent(&tme);
                m_trackingMouse = true;
            }
            float dipX = macui::PxToDip(GET_X_LPARAM(lParam), m_dpiScale);
            float dipY = macui::PxToDip(GET_Y_LPARAM(lParam), m_dpiScale);
            Hit h = HitTest(dipX, dipY);
            SetCursor(LoadCursorW(nullptr, h.kind != HitKind::None ? IDC_HAND : IDC_ARROW));
            float newTarget = macui::IsOverTrafficLightsGroup(dipX, dipY, 24.0f) ? 1.0f : 0.0f;
            if (newTarget != m_tlHoverTarget) {
                m_tlHoverTarget = newTarget;
                SetTimer(m_hwnd, kAnimTimerId, 16, nullptr);
            }
            if (h != m_hoverHit) {
                m_hoverHit = h;
                Render();
            }
            return 0;
        }
        case WM_MOUSELEAVE:
            m_trackingMouse = false;
            m_tlHoverTarget = 0.0f;
            SetTimer(m_hwnd, kAnimTimerId, 16, nullptr);
            if (m_hoverHit.kind != HitKind::None) {
                m_hoverHit = {};
                Render();
            }
            return 0;
        case WM_TIMER:
            if (wParam == kAnimTimerId) {
                float diff = m_tlHoverTarget - m_tlHoverAnim;
                if (std::fabs(diff) <= 0.04f) {
                    m_tlHoverAnim = m_tlHoverTarget;
                    KillTimer(m_hwnd, kAnimTimerId);
                } else {
                    m_tlHoverAnim += diff * 0.28f;
                }
                Render();
            }
            return 0;
        case WM_LBUTTONUP: {
            float dipX = macui::PxToDip(GET_X_LPARAM(lParam), m_dpiScale);
            float dipY = macui::PxToDip(GET_Y_LPARAM(lParam), m_dpiScale);
            Hit h = HitTest(dipX, dipY);
            switch (h.kind) {
                case HitKind::TrafficClose: PostMessageW(m_hwnd, WM_CLOSE, 0, 0); break;
                case HitKind::TrafficMin: ShowWindow(m_hwnd, SW_MINIMIZE); break;
                case HitKind::TrafficMax: ShowWindow(m_hwnd, IsZoomed(m_hwnd) ? SW_RESTORE : SW_MAXIMIZE); break;
                case HitKind::TabProcesses: SwitchTab(MonitorTab::Processes); break;
                case HitKind::TabPerformance: SwitchTab(MonitorTab::Performance); break;
                case HitKind::TabStartup: SwitchTab(MonitorTab::Startup); break;
                case HitKind::TaskmgrFallback:
                    ShellExecuteW(nullptr, L"open", L"Taskmgr.exe", nullptr, nullptr, SW_SHOWNORMAL);
                    break;
                case HitKind::ProcEndTask: EndSelectedProcess(false); break;
                case HitKind::ProcOpenLocation: OpenSelectedProcessLocation(); break;
                case HitKind::PerfNavCard:
                    if (h.index >= 0 && h.index < static_cast<int>(m_perfCards.size())) {
                        m_perfCategory = m_perfCards[h.index].category;
                        m_perfGpuIndex = m_perfCards[h.index].gpuIndex;
                        Render();
                    }
                    break;
                case HitKind::StartupToggle: ToggleSelectedStartup(); break;
                case HitKind::StartupOpenLoc: OpenSelectedStartupLocation(); break;
                case HitKind::StartupRefresh: RefreshStartupList(); break;
                default: break;
            }
            return 0;
        }
        case WM_COMMAND:
            if (reinterpret_cast<HWND>(lParam) == m_searchEdit && HIWORD(wParam) == EN_CHANGE) {
                WCHAR buf[128]{};
                GetWindowTextW(m_searchEdit, buf, ARRAYSIZE(buf));
                m_searchQuery = buf;
                RebuildFilteredProcesses();
                Render();
            } else if (reinterpret_cast<HWND>(lParam) == m_searchEdit &&
                       (HIWORD(wParam) == EN_SETFOCUS || HIWORD(wParam) == EN_KILLFOCUS)) {
                Render();
            }
            return 0;
        case WM_NOTIFY: {
            auto* nmh = reinterpret_cast<NMHDR*>(lParam);
            if (!nmh) break;
            LRESULT hdrRes = 0;
            if (macui::HandleDarkHeaderCustomDraw(m_procList, nmh, &hdrRes) ||
                macui::HandleDarkHeaderCustomDraw(m_startupList, nmh, &hdrRes)) {
                return hdrRes;
            }
            if (nmh->hwndFrom == m_procList) {
                if (nmh->code == LVN_GETDISPINFOW) {
                    auto* disp = reinterpret_cast<NMLVDISPINFOW*>(lParam);
                    int r = disp->item.iItem;
                    if (!m_snap || r < 0 || r >= static_cast<int>(m_procIndices.size())) return 0;
                    const auto& p = m_snap->processes[m_procIndices[r]];
                    if (disp->item.mask & LVIF_IMAGE) {
                        disp->item.iImage = p.iconIndex;
                    }
                    if (disp->item.mask & LVIF_TEXT) {
                        std::wstring s;
                        switch (disp->item.iSubItem) {
                            case 0: s = p.name; break;
                            case 1: s = std::to_wstring(p.pid); break;
                            case 2: s = FormatPct1(p.cpuPercent); break;
                            case 3: s = FormatMemMb(p.workingSetPrivateBytes); break;
                            case 4: s = p.gpuPercent > 0.05 ? FormatPct1(p.gpuPercent) : L"0%"; break;
                            case 5: s = p.diskBytesPerSec > 100.0 ? macui::FormatRateZh(p.diskBytesPerSec) : L"0 MB/s"; break;
                            case 6: s = std::to_wstring(p.threadCount); break;
                        }
                        wcsncpy_s(disp->item.pszText, disp->item.cchTextMax, s.c_str(), _TRUNCATE);
                    }
                    return 0;
                }
                if (nmh->code == LVN_COLUMNCLICK) {
                    auto* nmlv = reinterpret_cast<NMLISTVIEW*>(lParam);
                    if (m_sortCol == nmlv->iSubItem) {
                        m_sortAsc = !m_sortAsc;
                    } else {
                        m_sortCol = nmlv->iSubItem;
                        m_sortAsc = (m_sortCol == 0 || m_sortCol == 1);
                    }
                    if (HWND hdr = ListView_GetHeader(m_procList)) {
                        for (int i = 0; i < 7; i++) {
                            HDITEMW hdi{};
                            hdi.mask = HDI_FORMAT;
                            if (Header_GetItem(hdr, i, &hdi)) {
                                hdi.fmt &= ~(HDF_SORTUP | HDF_SORTDOWN);
                                if (i == m_sortCol) hdi.fmt |= m_sortAsc ? HDF_SORTUP : HDF_SORTDOWN;
                                Header_SetItem(hdr, i, &hdi);
                            }
                        }
                    }
                    RebuildFilteredProcesses();
                    return 0;
                }
                if (nmh->code == LVN_ITEMCHANGED) {
                    Render();
                    return 0;
                }
                if (nmh->code == NM_RCLICK) {
                    POINT pt{};
                    GetCursorPos(&pt);
                    ShowProcessContextMenu(pt);
                    return 0;
                }
                if (nmh->code == NM_CUSTOMDRAW) {
                    auto* cd = reinterpret_cast<NMLVCUSTOMDRAW*>(lParam);
                    if (cd->nmcd.dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
                    if (cd->nmcd.dwDrawStage == CDDS_ITEMPREPAINT) return CDRF_NOTIFYSUBITEMDRAW;
                    if (cd->nmcd.dwDrawStage == (CDDS_ITEMPREPAINT | CDDS_SUBITEM)) {
                        int row = static_cast<int>(cd->nmcd.dwItemSpec);
                        bool sel = (ListView_GetItemState(m_procList, row, LVIS_SELECTED) & LVIS_SELECTED) != 0;
                        cd->clrTextBk = sel ? macui::kSelectionBgRef : macui::kCanvasColorRef;
                        cd->clrText = RGB(240, 243, 250);
                        if (m_snap && row >= 0 && row < static_cast<int>(m_procIndices.size())) {
                            const auto& pr = m_snap->processes[m_procIndices[row]];
                            if (cd->iSubItem == 2) {
                                if (pr.cpuPercent >= 50.0) cd->clrText = RGB(255, 92, 82);
                                else if (pr.cpuPercent >= 15.0) cd->clrText = RGB(255, 184, 64);
                                else if (pr.cpuPercent < 0.05) cd->clrText = RGB(192, 198, 212);
                            } else if (cd->iSubItem == 4) {
                                if (pr.gpuPercent >= 30.0) cd->clrText = RGB(198, 124, 252);
                                else if (pr.gpuPercent < 0.05) cd->clrText = RGB(192, 198, 212);
                            } else if (cd->iSubItem == 5 && pr.diskBytesPerSec <= 100.0) {
                                cd->clrText = RGB(192, 198, 212);
                            } else if (cd->iSubItem == 1) {
                                cd->clrText = RGB(205, 212, 224);
                            }
                        }
                        return CDRF_NEWFONT;
                    }
                }
            } else if (nmh->hwndFrom == m_startupList) {
                if (nmh->code == LVN_ITEMCHANGED || nmh->code == NM_DBLCLK) {
                    if (nmh->code == NM_DBLCLK) ToggleSelectedStartup();
                    else Render();
                    return 0;
                }
                if (nmh->code == NM_CUSTOMDRAW) {
                    auto* cd = reinterpret_cast<NMLVCUSTOMDRAW*>(lParam);
                    if (cd->nmcd.dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
                    if (cd->nmcd.dwDrawStage == CDDS_ITEMPREPAINT) return CDRF_NOTIFYSUBITEMDRAW;
                    if (cd->nmcd.dwDrawStage == (CDDS_ITEMPREPAINT | CDDS_SUBITEM)) {
                        int row = static_cast<int>(cd->nmcd.dwItemSpec);
                        bool sel = (ListView_GetItemState(m_startupList, row, LVIS_SELECTED) & LVIS_SELECTED) != 0;
                        cd->clrTextBk = sel ? macui::kSelectionBgRef : macui::kCanvasColorRef;
                        cd->clrText = (cd->iSubItem == 0) ? RGB(240, 243, 250) : RGB(205, 212, 224);
                        if (cd->iSubItem == 1 && row >= 0 && row < static_cast<int>(m_startupItems.size())) {
                            cd->clrText = m_startupItems[row].enabled ? RGB(48, 209, 88) : RGB(125, 130, 145);
                        }
                        return CDRF_NEWFONT;
                    }
                }
            }
            break;
        }
        case WM_DESTROY:
            m_sampler.Stop();
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(m_hwnd, msg, wParam, lParam);
}

}  // namespace monitor
