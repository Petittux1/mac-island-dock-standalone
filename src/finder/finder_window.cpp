#include "finder_window.h"

#include <commoncontrols.h>
#include <shellapi.h>
#include <shlobj.h>
#include <uxtheme.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <cwctype>

using Microsoft::WRL::ComPtr;

namespace finder {
namespace {

constexpr PCWSTR kFinderWndClass = L"MacFinder_MainWindow";
constexpr float kTitlebarH = 40.0f;
constexpr float kToolbarH = 42.0f;
constexpr float kTopChromeH = kTitlebarH + kToolbarH;
constexpr float kSidebarW = 204.0f;
constexpr float kPreviewW = 248.0f;
constexpr float kStatusH = 24.0f;
constexpr float kGridZoomDips[] = {64.0f, 80.0f, 96.0f, 120.0f, 152.0f, 192.0f};
constexpr int kGridZoomCount = static_cast<int>(sizeof(kGridZoomDips) / sizeof(kGridZoomDips[0]));

struct DetailsZoomLevel {
    float iconDip;
    float fontDip;
};
constexpr DetailsZoomLevel kDetailsZoomLevels[] = {
    {16.0f, 12.0f},
    {20.0f, 13.0f},
    {26.0f, 14.5f},
    {32.0f, 16.0f},
    {40.0f, 18.0f},
    {48.0f, 20.0f},
};
constexpr int kDetailsZoomCount = static_cast<int>(sizeof(kDetailsZoomLevels) / sizeof(kDetailsZoomLevels[0]));

constexpr UINT_PTR kSearchDebounceTimerId = 1;
constexpr UINT_PTR kAnimTimerId = 2;
constexpr UINT WM_APP_THUMBS_READY = WM_APP + 311;
constexpr UINT WM_APP_PREVIEW_READY = WM_APP + 312;
constexpr UINT WM_APP_START_DRAG_OUT = WM_APP + 313;

enum {
    kCmdNewFolder = 40001,
    kCmdNewTextFile,
    kCmdPaste,
    kCmdRefresh,
    kCmdViewDetails,
    kCmdViewGrid,
    kCmdToggleHidden,
    kCmdOpenTerminal,
    kCmdOpenExplorer,
    kCmdEmptyRecycleBin,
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

std::wstring TitleForPath(const std::wstring& path) {
    if (IsVirtualThisPc(path)) return L"\u6b64\u7535\u8111";  // 此电脑
    if (IsVirtualRecycleBin(path)) return L"\u56de\u6536\u7ad9";  // 回收站
    std::wstring norm = NormalizeDirectoryPath(path);
    if (norm.size() == 3 && norm[1] == L':') {
        return std::wstring(L"\u672c\u5730\u78c1\u76d8 (") + norm.substr(0, 2) + L")";
    }
    size_t pos = norm.find_last_of(L'\\');
    return (pos != std::wstring::npos && pos + 1 < norm.size()) ? norm.substr(pos + 1) : norm;
}

int CompareFileTimes(const FILETIME& a, const FILETIME& b) {
    ULARGE_INTEGER ua{a.dwLowDateTime, a.dwHighDateTime};
    ULARGE_INTEGER ub{b.dwLowDateTime, b.dwHighDateTime};
    if (ua.QuadPart < ub.QuadPart) return -1;
    if (ua.QuadPart > ub.QuadPart) return 1;
    return 0;
}

}  // namespace

MacFinderWindow::~MacFinderWindow() {
    m_thumbGen.fetch_add(1, std::memory_order_release);
    m_previewGen.fetch_add(1, std::memory_order_release);
    m_watcher.Stop();
    {
        std::lock_guard<std::mutex> lock(m_thumbMu);
        for (auto& u : m_pendingThumbs) {
            if (u.tileBitmap) DeleteObject(u.tileBitmap);
        }
        m_pendingThumbs.clear();
    }
    if (m_detailsImageList) {
        ImageList_Destroy(m_detailsImageList);
        m_detailsImageList = nullptr;
    }
    if (m_gridImageList) {
        ImageList_Destroy(m_gridImageList);
        m_gridImageList = nullptr;
    }
    DiscardD2D();
    if (m_listFont) {
        DeleteObject(m_listFont);
        m_listFont = nullptr;
    }
    if (m_headerFont) {
        DeleteObject(m_headerFont);
        m_headerFont = nullptr;
    }
    if (m_editFont) {
        DeleteObject(m_editFont);
        m_editFont = nullptr;
    }
    if (m_editBgBrush) {
        DeleteObject(m_editBgBrush);
        m_editBgBrush = nullptr;
    }
    if (m_canvasBrush) {
        DeleteObject(m_canvasBrush);
        m_canvasBrush = nullptr;
    }
}

FinderTab* MacFinderWindow::ActiveTab() {
    if (m_activeTab >= 0 && m_activeTab < static_cast<int>(m_tabs.size())) {
        return &m_tabs[m_activeTab];
    }
    return nullptr;
}

const FinderTab* MacFinderWindow::ActiveTab() const {
    if (m_activeTab >= 0 && m_activeTab < static_cast<int>(m_tabs.size())) {
        return &m_tabs[m_activeTab];
    }
    return nullptr;
}

bool MacFinderWindow::Create(const std::wstring& initialPath, const std::wstring& initialSelectName) {
    HINSTANCE hInst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kFinderWndClass;
    wc.hIcon = ExtractIconW(hInst, L"shell32.dll", 3);
    wc.style = CS_DBLCLKS;
    RegisterClassExW(&wc);

    m_editBgBrush = CreateSolidBrush(macui::kSurfaceColorRef);
    m_canvasBrush = CreateSolidBrush(macui::kCanvasColorRef);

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
    int winW = std::min<int>(workW - 40, macui::DipToPx(1060.0f, scale));
    int winH = std::min<int>(workH - 40, macui::DipToPx(690.0f, scale));
    int x = mi.rcWork.left + (workW - winW) / 2;
    int y = mi.rcWork.top + (workH - winH) / 2;

    m_hwnd = CreateWindowExW(
        WS_EX_ACCEPTFILES,
        kFinderWndClass,
        L"\u8bbf\u8fbe - \u6587\u4ef6\u7ba1\u7406",
        WS_POPUP | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_CLIPCHILDREN,
        x, y, winW, winH,
        nullptr, nullptr, hInst, this);
    if (!m_hwnd) return false;
    DragAcceptFiles(m_hwnd, TRUE);

    m_dpiScale = macui::GetWindowDpiScale(m_hwnd);
    MARGINS glassMargins{
        macui::DipToPx(kSidebarW, m_dpiScale),
        0,
        macui::DipToPx(kTitlebarH, m_dpiScale),
        0
    };
    macui::ApplyMacLiquidGlassBackdrop(m_hwnd, glassMargins);
    SetWindowPos(m_hwnd, nullptr, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);

    m_places = GetSidebarPlaces();
    {
        std::vector<FinderItem> unused;
        EnumerateThisPc(unused, m_drives);
    }

    CreateChildControls();

    std::wstring startPath = initialPath.empty() ? std::wstring(kPathThisPc) : NormalizeDirectoryPath(initialPath);
    AddTab(startPath, true);
    if (!initialSelectName.empty()) {
        SelectItemByName(initialSelectName);
        UpdatePreviewForSelection(true);
    }

    LayoutChildren();
    InvalidateRect(m_hwnd, nullptr, FALSE);
    ShowWindow(m_hwnd, SW_SHOW);
    UpdateWindow(m_hwnd);
    SetFocus(m_list);
    return true;
}

void MacFinderWindow::CreateChildControls() {
    HINSTANCE hInst = GetModuleHandleW(nullptr);
    m_list = CreateWindowExW(
        0, WC_LISTVIEWW, L"",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_EDITLABELS | LVS_SHOWSELALWAYS,
        0, 0, 100, 100,
        m_hwnd, reinterpret_cast<HMENU>(1001), hInst, nullptr);

    DWORD exStyle = LVS_EX_DOUBLEBUFFER | LVS_EX_FULLROWSELECT | LVS_EX_INFOTIP;
    ListView_SetExtendedListViewStyle(m_list, exStyle);

    SHGetImageList(SHIL_SMALL, IID_PPV_ARGS(&m_sysSmallIcons));
    SHGetImageList(SHIL_EXTRALARGE, IID_PPV_ARGS(&m_sysLargeIcons));
    SHGetImageList(0x4 /*SHIL_JUMBO*/, IID_PPV_ARGS(&m_sysJumboIcons));
    if (m_sysSmallIcons) {
        ListView_SetImageList(m_list, reinterpret_cast<HIMAGELIST>(m_sysSmallIcons), LVSIL_SMALL);
    }
    EnsureGridImageList();
    macui::StyleDarkListView(m_list);
    SetWindowSubclass(m_list, ListWheelSubclassProc, 0x4D414357, reinterpret_cast<DWORD_PTR>(this));
    // The list view covers the client area, so it must accept drops itself.
    DragAcceptFiles(m_list, TRUE);

    int hdrPx = -macui::DipToPx(12.5f, m_dpiScale);
    m_headerFont = CreateFontW(hdrPx, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                               DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                               CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, macui::kFontUi);
    ApplyDetailsZoom();

    int fontPx = -macui::DipToPx(13.0f, m_dpiScale);
    m_editFont = CreateFontW(fontPx, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                             DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                             CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, macui::kFontUi);

    m_addressEdit = CreateWindowExW(
        0, L"EDIT", L"",
        WS_CHILD | ES_AUTOHSCROLL,
        0, 0, 100, 20,
        m_hwnd, reinterpret_cast<HMENU>(1002), hInst, nullptr);
    SendMessageW(m_addressEdit, WM_SETFONT, reinterpret_cast<WPARAM>(m_editFont), TRUE);
    SetWindowLongPtrW(m_addressEdit, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
    m_origAddrProc = reinterpret_cast<WNDPROC>(
        SetWindowLongPtrW(m_addressEdit, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(AddressEditProc)));

    m_searchEdit = CreateWindowExW(
        0, L"EDIT", L"",
        WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
        0, 0, 100, 20,
        m_hwnd, reinterpret_cast<HMENU>(1003), hInst, nullptr);
    SendMessageW(m_searchEdit, WM_SETFONT, reinterpret_cast<WPARAM>(m_editFont), TRUE);
    SendMessageW(m_searchEdit, EM_SETCUEBANNER, TRUE,
                 reinterpret_cast<LPARAM>(L"\u641c\u7d22\u2026"));  // 搜索…
    SetWindowLongPtrW(m_searchEdit, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
    m_origSearchProc = reinterpret_cast<WNDPROC>(
        SetWindowLongPtrW(m_searchEdit, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(SearchEditProc)));
}

void MacFinderWindow::ApplyDetailsZoom() {
    if (!m_list) return;
    m_detailsZoomIdx = std::clamp(m_detailsZoomIdx, 0, kDetailsZoomCount - 1);
    const auto& lvl = kDetailsZoomLevels[m_detailsZoomIdx];

    if (!m_headerFont) {
        int hdrPx = -macui::DipToPx(12.5f, m_dpiScale);
        m_headerFont = CreateFontW(hdrPx, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                   DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                   CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, macui::kFontUi);
    }

    int rowFontPx = -macui::DipToPx(lvl.fontDip, m_dpiScale);
    HFONT nextFont = CreateFontW(rowFontPx, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                 DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                 CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, macui::kFontUi);
    if (nextFont) {
        SendMessageW(m_list, WM_SETFONT, reinterpret_cast<WPARAM>(nextFont), TRUE);
        if (m_listFont) DeleteObject(m_listFont);
        m_listFont = nextFont;
    }
    if (HWND hdr = ListView_GetHeader(m_list); hdr && m_headerFont) {
        SendMessageW(hdr, WM_SETFONT, reinterpret_cast<WPARAM>(m_headerFont), TRUE);
    }

    if (m_detailsZoomIdx == 0) {
        if (m_sysSmallIcons) {
            ListView_SetImageList(m_list, reinterpret_cast<HIMAGELIST>(m_sysSmallIcons), LVSIL_SMALL);
        }
        return;
    }

    int wantPx = macui::DipToPx(lvl.iconDip, m_dpiScale);
    if (!m_detailsImageList || m_detailsIconPx != wantPx) {
        if (m_detailsImageList) {
            ImageList_Destroy(m_detailsImageList);
            m_detailsImageList = nullptr;
        }
        m_detailsIconMap.clear();
        m_detailsIconPx = wantPx;
        m_detailsImageList = ImageList_Create(wantPx, wantPx, ILC_COLOR32, 32, 32);
    }
    if (m_detailsImageList) {
        ListView_SetImageList(m_list, m_detailsImageList, LVSIL_SMALL);
    }
}

int MacFinderWindow::GetOrAddDetailsIconTile(int sysIconIdx) {
    if (!m_detailsImageList || sysIconIdx < 0) return -1;
    if (auto it = m_detailsIconMap.find(sysIconIdx); it != m_detailsIconMap.end()) {
        return it->second;
    }
    HIMAGELIST fallback = nullptr;
    HIMAGELIST primary = PickIconList(m_detailsIconPx, fallback);
    HBITMAP tile = ComposeIconTile(primary, fallback, sysIconIdx, m_detailsIconPx);
    if (!tile) return -1;
    int idx = ImageList_Add(m_detailsImageList, tile, nullptr);
    DeleteObject(tile);
    if (idx >= 0) {
        m_detailsIconMap[sysIconIdx] = idx;
    }
    return idx;
}

void MacFinderWindow::EnsureGridImageList() {
    float tileDip = kGridZoomDips[std::clamp(m_gridZoomIdx, 0, kGridZoomCount - 1)];
    int wantPx = macui::DipToPx(tileDip, m_dpiScale);
    if (m_gridImageList && m_gridTilePx == wantPx) return;
    if (m_gridImageList) {
        ImageList_Destroy(m_gridImageList);
        m_gridImageList = nullptr;
    }
    m_gridTilePx = wantPx;
    m_gridPlaceholderMap.clear();
    for (auto& t : m_tabs) {
        for (auto& it : t.items) {
            it.gridImageIndex = -1;
        }
    }
    m_gridImageList = ImageList_Create(wantPx, wantPx, ILC_COLOR32, 64, 64);
    if (m_list && m_gridImageList) {
        ListView_SetImageList(m_list, m_gridImageList, LVSIL_NORMAL);
        ListView_SetIconSpacing(m_list,
                                macui::DipToPx(tileDip + 22.0f, m_dpiScale),
                                macui::DipToPx(tileDip + 38.0f, m_dpiScale));
    }
}

void MacFinderWindow::AdjustZoom(int wheelDelta) {
    FinderTab* tab = ActiveTab();
    if (!tab) return;
    m_wheelAccum += wheelDelta;
    int steps = m_wheelAccum / WHEEL_DELTA;
    if (steps == 0) return;
    m_wheelAccum -= steps * WHEEL_DELTA;

    std::wstring selName;
    int selRow = m_list ? ListView_GetNextItem(m_list, -1, LVNI_SELECTED) : -1;
    if (selRow >= 0 && selRow < static_cast<int>(tab->visibleIndices.size())) {
        selName = tab->items[tab->visibleIndices[selRow]].name;
    }

    if (tab->viewMode == ViewMode::Details) {
        int nextIdx = std::clamp(m_detailsZoomIdx + steps, 0, kDetailsZoomCount - 1);
        if (nextIdx == m_detailsZoomIdx) return;
        m_detailsZoomIdx = nextIdx;
        ApplyDetailsZoom();
        PopulateListView(selName);
        int curSel = m_list ? ListView_GetNextItem(m_list, -1, LVNI_SELECTED) : -1;
        if (curSel >= 0) ListView_EnsureVisible(m_list, curSel, FALSE);
        RenderChrome();
        return;
    }

    int nextIdx = std::clamp(m_gridZoomIdx + steps, 0, kGridZoomCount - 1);
    if (nextIdx == m_gridZoomIdx) return;
    m_gridZoomIdx = nextIdx;
    EnsureGridImageList();
    SendMessageW(m_list, LVM_SETVIEW, LV_VIEW_ICON, 0);
    PopulateListView(selName);
    int curSel = m_list ? ListView_GetNextItem(m_list, -1, LVNI_SELECTED) : -1;
    if (curSel >= 0) ListView_EnsureVisible(m_list, curSel, FALSE);
    StartAsyncItemMediaWorker();
    RenderChrome();
}

void MacFinderWindow::ResetZoom() {
    FinderTab* tab = ActiveTab();
    if (!tab) return;
    m_wheelAccum = 0;

    std::wstring selName;
    int selRow = m_list ? ListView_GetNextItem(m_list, -1, LVNI_SELECTED) : -1;
    if (selRow >= 0 && selRow < static_cast<int>(tab->visibleIndices.size())) {
        selName = tab->items[tab->visibleIndices[selRow]].name;
    }

    if (tab->viewMode == ViewMode::Details) {
        m_detailsZoomIdx = 0;
        ApplyDetailsZoom();
        PopulateListView(selName);
        RenderChrome();
        return;
    }

    m_gridZoomIdx = 2;
    EnsureGridImageList();
    SendMessageW(m_list, LVM_SETVIEW, LV_VIEW_ICON, 0);
    PopulateListView(selName);
    StartAsyncItemMediaWorker();
    RenderChrome();
}

LRESULT CALLBACK MacFinderWindow::ListWheelSubclassProc(
    HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam,
    UINT_PTR uIdSubclass, DWORD_PTR dwRefData) {
    auto* self = reinterpret_cast<MacFinderWindow*>(dwRefData);
    if (msg == WM_MOUSEWHEEL && self && (GET_KEYSTATE_WPARAM(wParam) & MK_CONTROL) != 0) {
        self->AdjustZoom(GET_WHEEL_DELTA_WPARAM(wParam));
        return 0;
    }
    if (msg == WM_DROPFILES && self) {
        POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        self->HandleFileDrop(reinterpret_cast<HDROP>(wParam), pt, true);
        return 0;
    }
    if (msg == WM_NCDESTROY) {
        RemoveWindowSubclass(hwnd, ListWheelSubclassProc, uIdSubclass);
    }
    return DefSubclassProc(hwnd, msg, wParam, lParam);
}

// Large tiles come from the 256px list so the icon fills the tile and stays sharp.
HIMAGELIST MacFinderWindow::PickIconList(int tilePx, HIMAGELIST& fallback) const {
    HIMAGELIST extra = reinterpret_cast<HIMAGELIST>(m_sysLargeIcons);
    HIMAGELIST jumbo = reinterpret_cast<HIMAGELIST>(m_sysJumboIcons);
    if (tilePx > 56 && jumbo) {
        fallback = extra;
        return jumbo;
    }
    fallback = jumbo;
    return extra;
}

int MacFinderWindow::GetOrAddGridIconTile(int sysIconIdx) {
    EnsureGridImageList();
    if (!m_gridImageList || sysIconIdx < 0) return -1;
    if (auto it = m_gridPlaceholderMap.find(sysIconIdx); it != m_gridPlaceholderMap.end()) {
        return it->second;
    }
    HIMAGELIST fallback = nullptr;
    HIMAGELIST primary = PickIconList(m_gridTilePx, fallback);
    HBITMAP tile = ComposeIconTile(primary, fallback, sysIconIdx, m_gridTilePx);
    if (!tile) return -1;
    int idx = ImageList_Add(m_gridImageList, tile, nullptr);
    DeleteObject(tile);
    if (idx >= 0) {
        m_gridPlaceholderMap[sysIconIdx] = idx;
    }
    return idx;
}

LRESULT CALLBACK MacFinderWindow::AddressEditProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* self = reinterpret_cast<MacFinderWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!self) return DefWindowProcW(hwnd, msg, wParam, lParam);
    if (msg == WM_KEYDOWN) {
        if (wParam == VK_RETURN) {
            self->CommitAddressEdit();
            return 0;
        }
        if (wParam == VK_ESCAPE) {
            self->CancelAddressEdit();
            return 0;
        }
    } else if (msg == WM_KILLFOCUS) {
        self->CancelAddressEdit();
    }
    return CallWindowProcW(self->m_origAddrProc, hwnd, msg, wParam, lParam);
}

LRESULT CALLBACK MacFinderWindow::SearchEditProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* self = reinterpret_cast<MacFinderWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!self) return DefWindowProcW(hwnd, msg, wParam, lParam);
    if (msg == WM_KEYDOWN) {
        if (wParam == VK_ESCAPE) {
            SetWindowTextW(hwnd, L"");
            if (auto* tab = self->ActiveTab()) {
                tab->searchQuery.clear();
                self->RebuildVisibleItems();
                self->PopulateListView();
            }
            SetFocus(self->m_list);
            return 0;
        }
        if (wParam == VK_RETURN) {
            SetFocus(self->m_list);
            return 0;
        }
    }
    return CallWindowProcW(self->m_origSearchProc, hwnd, msg, wParam, lParam);
}

bool MacFinderWindow::IsPreviewPaneVisible() const {
    if (m_previewMode == PreviewMode::ForcedOff) return false;
    if (m_previewMode == PreviewMode::ForcedOn) return true;
    return !m_previewPath.empty();
}

void MacFinderWindow::LayoutChildren() {
    if (!m_hwnd) return;
    RECT rc{};
    GetClientRect(m_hwnd, &rc);
    float winW = macui::PxToDip(rc.right - rc.left, m_dpiScale);
    float winH = macui::PxToDip(rc.bottom - rc.top, m_dpiScale);
    ComputeGeometry(winW, winH);

    const float previewReserve = IsPreviewPaneVisible() ? kPreviewW : 0.0f;
    int listX = macui::DipToPx(kSidebarW + 1.0f, m_dpiScale);
    int listY = macui::DipToPx(kTopChromeH + 1.0f, m_dpiScale);
    int listRight = static_cast<int>(rc.right - rc.left) - macui::DipToPx(previewReserve, m_dpiScale);
    int listW = std::max<int>(80, listRight - listX);
    int listH = std::max<int>(50, static_cast<int>(rc.bottom - rc.top) - listY - macui::DipToPx(kStatusH, m_dpiScale));
    if (m_list) {
        SetWindowPos(m_list, nullptr, listX, listY, listW, listH, SWP_NOZORDER | SWP_NOACTIVATE);
    }

    if (m_searchEdit) {
        int sx = macui::DipToPx(m_searchRect.left + 26.0f, m_dpiScale);
        int sy = macui::DipToPx(m_searchRect.top + 5.0f, m_dpiScale);
        int sw = std::max<int>(40, macui::DipToPx(m_searchRect.right - m_searchRect.left - 34.0f, m_dpiScale));
        int sh = macui::DipToPx(18.0f, m_dpiScale);
        SetWindowPos(m_searchEdit, nullptr, sx, sy, sw, sh, SWP_NOZORDER | SWP_NOACTIVATE);
    }

    if (m_addressEdit) {
        int ax = macui::DipToPx(m_pathBarRect.left + 10.0f, m_dpiScale);
        int ay = macui::DipToPx(m_pathBarRect.top + 5.0f, m_dpiScale);
        int aw = std::max<int>(60, macui::DipToPx(m_pathBarRect.right - m_pathBarRect.left - 20.0f, m_dpiScale));
        int ah = macui::DipToPx(18.0f, m_dpiScale);
        SetWindowPos(m_addressEdit, nullptr, ax, ay, aw, ah, SWP_NOZORDER | SWP_NOACTIVATE);
    }
}

void MacFinderWindow::ComputeGeometry(float winW, float winH) {
    // 1. Tabs across Liquid Glass titlebar
    const float tabsLeft = 88.0f;
    const float newTabW = 24.0f;
    const float tabsRightMax = std::max(tabsLeft + 80.0f, winW - 12.0f - newTabW - 4.0f);
    const int nTabs = static_cast<int>(m_tabs.size());
    float availW = tabsRightMax - tabsLeft;
    float tabW = nTabs > 0 ? std::clamp((availW - (nTabs - 1) * 6.0f) / nTabs, 56.0f, 180.0f) : 140.0f;

    float curX = tabsLeft;
    for (int i = 0; i < nTabs; i++) {
        m_tabs[i].tabRect = D2D1::RectF(curX, 6.0f, curX + tabW, 34.0f);
        m_tabs[i].closeRect = D2D1::RectF(curX + tabW - 23.0f, 11.0f, curX + tabW - 5.0f, 29.0f);
        curX += tabW + 6.0f;
    }
    float newTabX = std::min(curX + 2.0f, winW - 12.0f - newTabW);
    m_newTabRect = D2D1::RectF(newTabX, 8.0f, newTabX + newTabW, 32.0f);

    // 2. Cleaner Toolbar
    const float tbTop = kTitlebarH + 7.0f;
    const float tbBot = tbTop + 28.0f;
    float x = 12.0f;
    m_navGroupRect = D2D1::RectF(x, tbTop, x + 56.0f, tbBot);
    m_backRect = D2D1::RectF(x, tbTop, x + 28.0f, tbBot);
    m_fwdRect = D2D1::RectF(x + 28.0f, tbTop, x + 56.0f, tbBot);
    x += 62.0f;
    m_upRect = D2D1::RectF(x, tbTop, x + 28.0f, tbBot); x += 32.0f;
    m_refreshRect = D2D1::RectF(x, tbTop, x + 28.0f, tbBot); x += 36.0f;

    const float searchW = 168.0f;
    const float btnSq = 28.0f;
    const float viewPillW = 60.0f;
    float rightEdge = winW - 12.0f;

    m_searchRect = D2D1::RectF(rightEdge - searchW, tbTop, rightEdge, tbBot);
    rightEdge -= (searchW + 8.0f);

    m_previewBtnRect = D2D1::RectF(rightEdge - btnSq, tbTop, rightEdge, tbBot);
    rightEdge -= (btnSq + 6.0f);

    m_hiddenRect = D2D1::RectF(rightEdge - btnSq, tbTop, rightEdge, tbBot);
    rightEdge -= (btnSq + 6.0f);

    m_viewDetailsRect = D2D1::RectF(rightEdge - viewPillW, tbTop, rightEdge - viewPillW * 0.5f, tbBot);
    m_viewGridRect = D2D1::RectF(rightEdge - viewPillW * 0.5f, tbTop, rightEdge, tbBot);
    rightEdge -= (viewPillW + 10.0f);

    m_pathBarRect = D2D1::RectF(x, tbTop, std::max(x + 80.0f, rightEdge), tbBot);

    m_breadcrumbs.clear();
    if (const auto* tab = ActiveTab()) {
        std::wstring p = tab->currentPath;
        if (IsVirtualThisPc(p)) {
            m_breadcrumbs.push_back({L"\u6b64\u7535\u8111", kPathThisPc, {}});
        } else if (IsVirtualRecycleBin(p)) {
            m_breadcrumbs.push_back({L"\u6b64\u7535\u8111", kPathThisPc, {}});
            m_breadcrumbs.push_back({L"\u56de\u6536\u7ad9", kPathRecycleBin, {}});
        } else {
            m_breadcrumbs.push_back({L"\u6b64\u7535\u8111", kPathThisPc, {}});
            std::wstring norm = NormalizeDirectoryPath(p);
            size_t pos = 0;
            if (norm.size() >= 3 && norm[1] == L':') {
                std::wstring drv = norm.substr(0, 3);
                m_breadcrumbs.push_back({norm.substr(0, 2), drv, {}});
                pos = 3;
            }
            while (pos < norm.size()) {
                size_t next = norm.find(L'\\', pos);
                std::wstring seg = (next == std::wstring::npos) ? norm.substr(pos) : norm.substr(pos, next - pos);
                std::wstring target = (next == std::wstring::npos) ? norm : norm.substr(0, next);
                if (!seg.empty()) {
                    m_breadcrumbs.push_back({seg, target, {}});
                }
                if (next == std::wstring::npos) break;
                pos = next + 1;
            }
        }

        if (m_dwFactory && m_fontUi12) {
            std::vector<float> segWidths(m_breadcrumbs.size(), 40.0f);
            for (size_t i = 0; i < m_breadcrumbs.size(); i++) {
                ComPtr<IDWriteTextLayout> tl;
                if (SUCCEEDED(m_dwFactory->CreateTextLayout(
                        m_breadcrumbs[i].label.c_str(),
                        static_cast<UINT32>(m_breadcrumbs[i].label.size()),
                        m_fontUi12.Get(), 400.0f, 24.0f, &tl)) && tl) {
                    DWRITE_TEXT_METRICS tm{};
                    tl->GetMetrics(&tm);
                    segWidths[i] = tm.widthIncludingTrailingWhitespace + 12.0f;
                }
            }
            float bx = m_pathBarRect.left + 8.0f;
            float maxRight = m_pathBarRect.right - 8.0f;
            size_t startIdx = 0;
            float totalW = 0.0f;
            for (float w : segWidths) totalW += w + 10.0f;
            while (totalW > (maxRight - bx) && startIdx + 2 < m_breadcrumbs.size()) {
                totalW -= (segWidths[startIdx] + 10.0f);
                startIdx++;
            }
            if (startIdx > 0) {
                m_breadcrumbs.erase(m_breadcrumbs.begin(), m_breadcrumbs.begin() + startIdx);
                segWidths.erase(segWidths.begin(), segWidths.begin() + startIdx);
            }
            for (size_t i = 0; i < m_breadcrumbs.size(); i++) {
                float w = segWidths[i];
                if (bx + w > maxRight) break;
                m_breadcrumbs[i].rect = D2D1::RectF(bx, tbTop + 3.0f, bx + w, tbBot - 3.0f);
                bx += w + 10.0f;
            }
        }
    }

    // 3. Sidebar
    float sy = kTopChromeH + 12.0f + 22.0f;
    m_placeRects.resize(m_places.size());
    for (size_t i = 0; i < m_places.size(); i++) {
        m_placeRects[i] = D2D1::RectF(8.0f, sy, kSidebarW - 8.0f, sy + 29.0f);
        sy += 31.0f;
    }
    sy += 12.0f + 22.0f;
    m_driveRects.resize(m_drives.size());
    for (size_t i = 0; i < m_drives.size(); i++) {
        if (sy + 40.0f > winH - kStatusH - 6.0f) {
            m_driveRects[i] = D2D1::RectF(0, 0, 0, 0);
        } else {
            m_driveRects[i] = D2D1::RectF(8.0f, sy, kSidebarW - 8.0f, sy + 38.0f);
        }
        sy += 42.0f;
    }
}

void MacFinderWindow::EnsureD2D() {
    if (!m_d2dFactory) {
        D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, m_d2dFactory.GetAddressOf());
    }
    if (!m_dwFactory) {
        DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                            reinterpret_cast<IUnknown**>(m_dwFactory.GetAddressOf()));
    }
    if (m_dwFactory && !m_fontUi12) {
        m_dwFactory->CreateTextFormat(macui::kFontUi, nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                      DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                      12.5f, L"zh-CN", &m_fontUi12);
        if (m_fontUi12) {
            m_fontUi12->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            m_fontUi12->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
            ComPtr<IDWriteInlineObject> ell;
            if (SUCCEEDED(m_dwFactory->CreateEllipsisTrimmingSign(m_fontUi12.Get(), &ell))) {
                m_fontUi12->SetTrimming(&trim, ell.Get());
            }
        }
        m_dwFactory->CreateTextFormat(macui::kFontUi, nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                                      DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                      12.5f, L"zh-CN", &m_fontUi12Semi);
        if (m_fontUi12Semi) {
            m_fontUi12Semi->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            m_fontUi12Semi->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
            ComPtr<IDWriteInlineObject> ell;
            if (SUCCEEDED(m_dwFactory->CreateEllipsisTrimmingSign(m_fontUi12Semi.Get(), &ell))) {
                m_fontUi12Semi->SetTrimming(&trim, ell.Get());
            }
        }
        m_dwFactory->CreateTextFormat(macui::kFontUi, nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                      DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                      11.0f, L"zh-CN", &m_fontUi11);
        if (m_fontUi11) {
            m_fontUi11->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            m_fontUi11->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        }
        m_dwFactory->CreateTextFormat(macui::kFontIcon, nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                      DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                      11.0f, L"en-US", &m_fontGlyph11);
        if (m_fontGlyph11) {
            m_fontGlyph11->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            m_fontGlyph11->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        }
        m_dwFactory->CreateTextFormat(macui::kFontIcon, nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                      DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                      13.5f, L"en-US", &m_fontGlyph14);
        if (m_fontGlyph14) {
            m_fontGlyph14->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            m_fontGlyph14->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        }
    }
}

void MacFinderWindow::DiscardD2D() {
    m_previewBitmap.Reset();
    m_glassSurface.Release();
}

void MacFinderWindow::RenderChrome(HDC targetDc) {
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

    ID2D1DCRenderTarget* rt = m_glassSurface.Begin(m_d2dFactory.Get(), pxW, pxH, m_dpiScale);
    if (!rt) return;

    ComPtr<ID2D1SolidColorBrush> brush;
    if (FAILED(rt->CreateSolidColorBrush(macui::kCanvasD2D(), &brush)) || !brush) {
        rt->EndDraw();
        return;
    }

    // 1. Liquid Glass zones (transparent tint over DWM Acrylic!)
    brush->SetColor(macui::kGlassTitleTintD2D());
    rt->FillRectangle(D2D1::RectF(0, 0, winW, kTitlebarH), brush.Get());

    brush->SetColor(macui::kGlassSidebarTintD2D());
    rt->FillRectangle(D2D1::RectF(0, kTitlebarH, kSidebarW, winH), brush.Get());

    // 2. Opaque clean toolbar + main canvas + status bar
    brush->SetColor(macui::kTitlebarD2D());
    rt->FillRectangle(D2D1::RectF(kSidebarW, kTitlebarH, winW, kTopChromeH), brush.Get());
    // Toolbar subtle glass-tint right-aligned over sidebar seam too so pathbar & nav buttons stay clean
    brush->SetColor(macui::D2DColor(0x181A22, 0.88f));
    rt->FillRectangle(D2D1::RectF(0, kTitlebarH, kSidebarW, kTopChromeH), brush.Get());

    brush->SetColor(macui::kCanvasD2D());
    rt->FillRectangle(D2D1::RectF(kSidebarW, kTopChromeH, winW, winH - kStatusH), brush.Get());

    brush->SetColor(macui::kSidebarD2D());
    rt->FillRectangle(D2D1::RectF(kSidebarW, winH - kStatusH, winW, winH), brush.Get());

    // Hairline structural dividers
    brush->SetColor(macui::kBorderHairlineD2D());
    rt->DrawLine(D2D1::Point2F(0, kTopChromeH + 0.5f), D2D1::Point2F(winW, kTopChromeH + 0.5f), brush.Get(), 1.0f);
    rt->DrawLine(D2D1::Point2F(kSidebarW + 0.5f, kTopChromeH), D2D1::Point2F(kSidebarW + 0.5f, winH), brush.Get(), 1.0f);
    rt->DrawLine(D2D1::Point2F(kSidebarW, winH - kStatusH - 0.5f), D2D1::Point2F(winW, winH - kStatusH - 0.5f), brush.Get(), 1.0f);

    // Liquid glass traffic lights
    int hoveredLight = (m_hoverHit.kind == ChromeHitKind::TrafficClose) ? 0
        : (m_hoverHit.kind == ChromeHitKind::TrafficMin ? 1
        : (m_hoverHit.kind == ChromeHitKind::TrafficMax ? 2 : -1));
    macui::DrawTrafficLights(m_d2dFactory.Get(), rt, 20.0f, m_active, m_tlHoverAnim, hoveredLight);

    // Liquid glass tabs
    for (int i = 0; i < static_cast<int>(m_tabs.size()); i++) {
        const auto& t = m_tabs[i];
        bool isActiveTab = (i == m_activeTab);
        bool isHovered = (m_hoverHit.kind == ChromeHitKind::Tab && m_hoverHit.index == i) ||
                         (m_hoverHit.kind == ChromeHitKind::TabClose && m_hoverHit.index == i);

        if (isActiveTab || isHovered) {
            macui::DrawLiquidGlassPill(rt, brush.Get(), t.tabRect, 8.0f, false, isActiveTab || isHovered);
        }

        brush->SetColor(isActiveTab ? macui::kTextPrimaryD2D() : macui::kTextSecondaryD2D());
        float titleRight = (m_tabs.size() > 1) ? (t.closeRect.left - 4.0f) : (t.tabRect.right - 10.0f);
        D2D1_RECT_F titleRect = D2D1::RectF(t.tabRect.left + 12.0f, t.tabRect.top,
                                            std::max(t.tabRect.left + 20.0f, titleRight), t.tabRect.bottom);
        rt->DrawTextW(t.title.c_str(), static_cast<UINT32>(t.title.size()),
                      isActiveTab ? m_fontUi12Semi.Get() : m_fontUi12.Get(), titleRect, brush.Get());

        if (m_tabs.size() > 1 && (isActiveTab || isHovered)) {
            const bool closeHover = (m_hoverHit.kind == ChromeHitKind::TabClose && m_hoverHit.index == i);
            if (closeHover) {
                brush->SetColor(macui::D2DColor(0xFFFFFF, 0.14f));
                rt->FillRoundedRectangle(D2D1::RoundedRect(t.closeRect, 5.0f, 5.0f), brush.Get());
                brush->SetColor(macui::kTextPrimaryD2D());
            } else {
                brush->SetColor(macui::kTextSecondaryD2D());
            }
            float cx = (t.closeRect.left + t.closeRect.right) * 0.5f;
            float cy = (t.closeRect.top + t.closeRect.bottom) * 0.5f;
            float r = 3.4f;
            rt->DrawLine(D2D1::Point2F(cx - r, cy - r), D2D1::Point2F(cx + r, cy + r), brush.Get(), 1.4f);
            rt->DrawLine(D2D1::Point2F(cx + r, cy - r), D2D1::Point2F(cx - r, cy + r), brush.Get(), 1.4f);
        }
    }

    // '+' New Tab glass button
    const bool newTabHover = (m_hoverHit.kind == ChromeHitKind::NewTab);
    if (newTabHover) {
        macui::DrawLiquidGlassPill(rt, brush.Get(), m_newTabRect, 6.0f, false, true);
    }
    brush->SetColor(newTabHover ? macui::kTextPrimaryD2D() : macui::kTextSecondaryD2D());
    {
        float ncx = (m_newTabRect.left + m_newTabRect.right) * 0.5f;
        float ncy = (m_newTabRect.top + m_newTabRect.bottom) * 0.5f;
        float nr = 4.6f;
        rt->DrawLine(D2D1::Point2F(ncx - nr, ncy), D2D1::Point2F(ncx + nr, ncy), brush.Get(), 1.5f);
        rt->DrawLine(D2D1::Point2F(ncx, ncy - nr), D2D1::Point2F(ncx, ncy + nr), brush.Get(), 1.5f);
    }

    const FinderTab* tab = ActiveTab();
    const bool canBack = tab && tab->historyIndex > 0;
    const bool canFwd = tab && tab->historyIndex + 1 < static_cast<int>(tab->history.size());
    const bool canUp = tab && !IsVirtualThisPc(tab->currentPath);

    // Unified < > nav pill
    macui::DrawLiquidGlassPill(rt, brush.Get(), m_navGroupRect, 7.0f, false, false);
    auto drawNavGlyph = [&](const D2D1_RECT_F& r, WCHAR glyph, bool enabled, ChromeHitKind hk, bool standalone) {
        if (enabled && m_hoverHit.kind == hk) {
            if (standalone) macui::DrawLiquidGlassPill(rt, brush.Get(), r, 7.0f, false, true);
            else {
                brush->SetColor(macui::kHoverOverlayD2D());
                rt->FillRoundedRectangle(D2D1::RoundedRect(r, 6.0f, 6.0f), brush.Get());
            }
        }
        brush->SetColor(enabled
            ? (m_hoverHit.kind == hk ? macui::kTextPrimaryD2D() : macui::kTextSecondaryD2D())
            : macui::D2DColor(0x707684, 0.32f));
        rt->DrawTextW(&glyph, 1, m_fontGlyph14.Get(), r, brush.Get());
    };
    drawNavGlyph(m_backRect, L'\uE72B', canBack, ChromeHitKind::NavBack, false);
    drawNavGlyph(m_fwdRect, L'\uE72A', canFwd, ChromeHitKind::NavForward, false);
    drawNavGlyph(m_upRect, L'\uE74A', canUp, ChromeHitKind::NavUp, true);
    drawNavGlyph(m_refreshRect, L'\uE72C', true, ChromeHitKind::NavRefresh, true);

    // Path bar pill
    {
        D2D1_ROUNDED_RECT pr = D2D1::RoundedRect(m_pathBarRect, 8.0f, 8.0f);
        brush->SetColor(macui::D2DColor(0x242730, 1.0f));
        rt->FillRoundedRectangle(pr, brush.Get());
        brush->SetColor(m_addressEditing ? macui::kAccentD2D() : macui::kBorderHairlineD2D());
        rt->DrawRoundedRectangle(pr, brush.Get(), 1.0f);

        if (!m_addressEditing) {
            for (size_t i = 0; i < m_breadcrumbs.size(); i++) {
                const auto& b = m_breadcrumbs[i];
                if (b.rect.right <= b.rect.left) continue;
                bool hov = (m_hoverHit.kind == ChromeHitKind::BreadcrumbSegment &&
                            m_hoverHit.index == static_cast<int>(i));
                if (hov) {
                    brush->SetColor(macui::kHoverOverlayD2D());
                    rt->FillRoundedRectangle(D2D1::RoundedRect(b.rect, 5.0f, 5.0f), brush.Get());
                }
                bool isLast = (i + 1 == m_breadcrumbs.size());
                brush->SetColor(isLast || hov ? macui::kTextPrimaryD2D() : macui::kTextSecondaryD2D());
                D2D1_RECT_F txtR = D2D1::RectF(b.rect.left + 5.0f, b.rect.top, b.rect.right - 5.0f, b.rect.bottom);
                rt->DrawTextW(b.label.c_str(), static_cast<UINT32>(b.label.size()),
                              isLast ? m_fontUi12Semi.Get() : m_fontUi12.Get(), txtR, brush.Get());

                if (i + 1 < m_breadcrumbs.size()) {
                    brush->SetColor(macui::kTextMutedD2D());
                    D2D1_RECT_F sepR = D2D1::RectF(b.rect.right, b.rect.top, b.rect.right + 10.0f, b.rect.bottom);
                    rt->DrawTextW(L"\u203A", 1, m_fontUi12.Get(), sepR, brush.Get());
                }
            }
        }
    }

    // View mode segmented pill (Details / Grid)
    {
        D2D1_RECT_F fullView = D2D1::RectF(m_viewDetailsRect.left, m_viewDetailsRect.top,
                                            m_viewGridRect.right, m_viewGridRect.bottom);
        macui::DrawLiquidGlassPill(rt, brush.Get(), fullView, 7.0f, false, false);

        ViewMode vm = tab ? tab->viewMode : ViewMode::Details;
        auto drawViewPart = [&](const D2D1_RECT_F& r, WCHAR g, bool activePart, ChromeHitKind hk) {
            if (activePart) {
                brush->SetColor(macui::kSelectionFillD2D());
                rt->FillRoundedRectangle(D2D1::RoundedRect(r, 6.0f, 6.0f), brush.Get());
            } else if (m_hoverHit.kind == hk) {
                brush->SetColor(macui::kHoverOverlayD2D());
                rt->FillRoundedRectangle(D2D1::RoundedRect(r, 6.0f, 6.0f), brush.Get());
            }
            brush->SetColor(activePart ? macui::kAccentD2D() : macui::kTextSecondaryD2D());
            rt->DrawTextW(&g, 1, m_fontGlyph14.Get(), r, brush.Get());
        };
        drawViewPart(m_viewDetailsRect, L'\uE8FD', vm == ViewMode::Details, ChromeHitKind::ViewDetails);
        drawViewPart(m_viewGridRect, L'\uF0E2', vm == ViewMode::Grid, ChromeHitKind::ViewGrid);
    }

    // Hidden files & Preview pane toggle pills
    {
        bool showHid = tab && tab->showHidden;
        macui::DrawLiquidGlassPill(rt, brush.Get(), m_hiddenRect, 7.0f, showHid,
                                   m_hoverHit.kind == ChromeHitKind::ToggleHidden);
        brush->SetColor(showHid ? macui::kAccentD2D() : macui::kTextSecondaryD2D());
        WCHAR eyeGlyph = showHid ? L'\uE7B3' : L'\uED1A';
        rt->DrawTextW(&eyeGlyph, 1, m_fontGlyph14.Get(), m_hiddenRect, brush.Get());

        bool pvOpen = IsPreviewPaneVisible();
        macui::DrawLiquidGlassPill(rt, brush.Get(), m_previewBtnRect, 7.0f, pvOpen,
                                   m_hoverHit.kind == ChromeHitKind::TogglePreview);
        brush->SetColor(pvOpen ? macui::kAccentD2D() : macui::kTextSecondaryD2D());
        WCHAR pvGlyph = L'\uE8A0';
        rt->DrawTextW(&pvGlyph, 1, m_fontGlyph14.Get(), m_previewBtnRect, brush.Get());
    }

    // Search box pill
    {
        D2D1_ROUNDED_RECT sr = D2D1::RoundedRect(m_searchRect, 8.0f, 8.0f);
        brush->SetColor(macui::D2DColor(0x242730, 1.0f));
        rt->FillRoundedRectangle(sr, brush.Get());
        brush->SetColor(GetFocus() == m_searchEdit ? macui::kAccentD2D() : macui::kBorderHairlineD2D());
        rt->DrawRoundedRectangle(sr, brush.Get(), 1.0f);

        brush->SetColor(macui::kTextMutedD2D());
        D2D1_RECT_F iconR = D2D1::RectF(m_searchRect.left + 4.0f, m_searchRect.top,
                                        m_searchRect.left + 26.0f, m_searchRect.bottom);
        WCHAR searchGlyph = L'\uE721';
        rt->DrawTextW(&searchGlyph, 1, m_fontGlyph11.Get(), iconR, brush.Get());
    }

    // Left Liquid Glass Sidebar: 常用 + 设备与驱动器
    {
        brush->SetColor(macui::kTextMutedD2D());
        rt->DrawTextW(L"\u5e38\u7528", 2, m_fontUi11.Get(),
                      D2D1::RectF(16.0f, kTopChromeH + 10.0f, kSidebarW - 12.0f, kTopChromeH + 30.0f),
                      brush.Get());

        std::wstring curNorm = tab ? NormalizeDirectoryPath(tab->currentPath) : L"";
        const size_t placeCount = std::min(m_places.size(), m_placeRects.size());
        for (size_t i = 0; i < placeCount; i++) {
            const auto& r = m_placeRects[i];
            bool activePlace = (_wcsicmp(curNorm.c_str(), NormalizeDirectoryPath(m_places[i].targetPath).c_str()) == 0);
            bool hov = (m_hoverHit.kind == ChromeHitKind::SidebarPlace &&
                        m_hoverHit.index == static_cast<int>(i));
            if (activePlace || hov) {
                macui::DrawLiquidGlassPill(rt, brush.Get(), r, 7.0f, activePlace, hov);
            }
            brush->SetColor(activePlace ? macui::kAccentD2D() : macui::kTextSecondaryD2D());
            D2D1_RECT_F gR = D2D1::RectF(r.left + 8.0f, r.top, r.left + 28.0f, r.bottom);
            rt->DrawTextW(&m_places[i].iconGlyph, 1, m_fontGlyph14.Get(), gR, brush.Get());

            brush->SetColor(activePlace ? macui::kTextPrimaryD2D() : macui::kTextSecondaryD2D());
            D2D1_RECT_F tR = D2D1::RectF(r.left + 32.0f, r.top, r.right - 8.0f, r.bottom);
            rt->DrawTextW(m_places[i].label.c_str(), static_cast<UINT32>(m_places[i].label.size()),
                          activePlace ? m_fontUi12Semi.Get() : m_fontUi12.Get(), tR, brush.Get());
        }

        if (!m_drives.empty() && !m_placeRects.empty()) {
            float drvHdrTop = m_placeRects.back().bottom + 14.0f;
            brush->SetColor(macui::kTextMutedD2D());
            rt->DrawTextW(L"\u8bbe\u5907\u4e0e\u9a71\u52a8\u5668", 6, m_fontUi11.Get(),
                          D2D1::RectF(16.0f, drvHdrTop, kSidebarW - 12.0f, drvHdrTop + 20.0f),
                          brush.Get());

            const size_t driveCount = std::min(m_drives.size(), m_driveRects.size());
            for (size_t i = 0; i < driveCount; i++) {
                const auto& r = m_driveRects[i];
                if (r.bottom <= r.top) continue;
                bool activeDrv = (_wcsicmp(curNorm.c_str(), NormalizeDirectoryPath(m_drives[i].root).c_str()) == 0);
                bool hov = (m_hoverHit.kind == ChromeHitKind::SidebarDrive &&
                            m_hoverHit.index == static_cast<int>(i));
                if (activeDrv || hov) {
                    macui::DrawLiquidGlassPill(rt, brush.Get(), r, 7.0f, activeDrv, hov);
                }

                brush->SetColor(activeDrv ? macui::kAccentD2D() : macui::kTextSecondaryD2D());
                WCHAR drvGlyph = L'\uEDA2';
                rt->DrawTextW(&drvGlyph, 1, m_fontGlyph14.Get(),
                              D2D1::RectF(r.left + 8.0f, r.top + 3.0f, r.left + 28.0f, r.top + 22.0f),
                              brush.Get());

                brush->SetColor(activeDrv ? macui::kTextPrimaryD2D() : macui::kTextSecondaryD2D());
                rt->DrawTextW(m_drives[i].displayName.c_str(),
                              static_cast<UINT32>(m_drives[i].displayName.size()),
                              activeDrv ? m_fontUi12Semi.Get() : m_fontUi12.Get(),
                              D2D1::RectF(r.left + 32.0f, r.top + 2.0f, r.right - 8.0f, r.top + 19.0f),
                              brush.Get());

                if (m_drives[i].totalBytes > 0) {
                    double usedRatio = static_cast<double>(m_drives[i].totalBytes - m_drives[i].freeBytes) /
                                       static_cast<double>(m_drives[i].totalBytes);
                    usedRatio = std::clamp(usedRatio, 0.0, 1.0);
                    D2D1_RECT_F track = D2D1::RectF(r.left + 32.0f, r.top + 24.0f, r.right - 10.0f, r.top + 27.0f);
                    brush->SetColor(macui::D2DColor(0xFFFFFF, 0.12f));
                    rt->FillRoundedRectangle(D2D1::RoundedRect(track, 1.5f, 1.5f), brush.Get());

                    float fillW = (track.right - track.left) * static_cast<float>(usedRatio);
                    D2D1_RECT_F fill = D2D1::RectF(track.left, track.top, track.left + std::max(3.0f, fillW), track.bottom);
                    brush->SetColor(usedRatio > 0.90 ? macui::kDangerRedD2D()
                        : (usedRatio > 0.78 ? macui::kDiskOrangeD2D() : macui::kAccentD2D()));
                    rt->FillRoundedRectangle(D2D1::RoundedRect(fill, 1.5f, 1.5f), brush.Get());

                    std::wstring freeText = macui::FormatBytesZh(m_drives[i].freeBytes) + L" \u53ef\u7528";
                    brush->SetColor(macui::kTextMutedD2D());
                    rt->DrawTextW(freeText.c_str(), static_cast<UINT32>(freeText.size()),
                                  m_fontUi11.Get(),
                                  D2D1::RectF(r.left + 32.0f, r.top + 27.0f, r.right - 8.0f, r.top + 39.0f),
                                  brush.Get());
                }
            }
        }
    }

    // Right Quick Preview Pane (when visible)
    if (IsPreviewPaneVisible()) {
        const float pvLeft = winW - kPreviewW;
        const float pvTop = kTopChromeH;
        const float pvBot = winH - kStatusH;

        brush->SetColor(macui::D2DColor(0x181A21, 1.0f));
        rt->FillRectangle(D2D1::RectF(pvLeft, pvTop, winW, pvBot), brush.Get());
        brush->SetColor(macui::kBorderHairlineD2D());
        rt->DrawLine(D2D1::Point2F(pvLeft + 0.5f, pvTop), D2D1::Point2F(pvLeft + 0.5f, pvBot), brush.Get(), 1.0f);

        if (m_previewPath.empty()) {
            brush->SetColor(macui::kTextMutedD2D());
            m_fontUi12->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            rt->DrawTextW(L"\u9009\u62e9\u56fe\u7247\u6216\u6587\u4ef6\u4ee5\u9884\u89c8", 10,
                          m_fontUi12.Get(),
                          D2D1::RectF(pvLeft + 16.0f, pvTop + 40.0f, winW - 16.0f, pvTop + 100.0f),
                          brush.Get());
            m_fontUi12->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
        } else {
            const float pad = 16.0f;
            const float boxW = kPreviewW - pad * 2.0f;
            const float boxH = std::min(boxW, std::max(140.0f, (pvBot - pvTop) * 0.48f));
            D2D1_RECT_F imgBox = D2D1::RectF(pvLeft + pad, pvTop + pad, winW - pad, pvTop + pad + boxH);

            brush->SetColor(macui::kSurfaceSolidD2D());
            rt->FillRoundedRectangle(D2D1::RoundedRect(imgBox, 10.0f, 10.0f), brush.Get());
            brush->SetColor(macui::kBorderHairlineD2D());
            rt->DrawRoundedRectangle(D2D1::RoundedRect(imgBox, 10.0f, 10.0f), brush.Get(), 1.0f);

            if (!m_previewPixels.empty() && m_previewPxW > 0 && m_previewPxH > 0) {
                if (!m_previewBitmap) {
                    rt->CreateBitmap(
                        D2D1::SizeU(static_cast<UINT32>(m_previewPxW), static_cast<UINT32>(m_previewPxH)),
                        m_previewPixels.data(),
                        static_cast<UINT32>(m_previewPxW * 4),
                        D2D1::BitmapProperties(D2D1::PixelFormat(
                            DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)),
                        &m_previewBitmap);
                }
                if (m_previewBitmap) {
                    const float innerPad = 8.0f;
                    const float aw = (imgBox.right - imgBox.left) - innerPad * 2.0f;
                    const float ah = (imgBox.bottom - imgBox.top) - innerPad * 2.0f;
                    float scale = std::min(aw / m_previewPxW, ah / m_previewPxH);
                    float dw = m_previewPxW * scale;
                    float dh = m_previewPxH * scale;
                    float dx = imgBox.left + innerPad + (aw - dw) * 0.5f;
                    float dy = imgBox.top + innerPad + (ah - dh) * 0.5f;
                    rt->DrawBitmap(m_previewBitmap.Get(),
                                   D2D1::RectF(dx, dy, dx + dw, dy + dh),
                                   1.0f,
                                   D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                }
            } else {
                PCWSTR msg = m_previewLoading ? L"\u6b63\u5728\u52a0\u8f7d\u9884\u89c8\u2026" : L"\u6682\u65e0\u7f29\u7565\u56fe";
                brush->SetColor(macui::kTextMutedD2D());
                m_fontUi12->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
                rt->DrawTextW(msg, static_cast<UINT32>(wcslen(msg)), m_fontUi12.Get(), imgBox, brush.Get());
                m_fontUi12->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
            }

            // Metadata block under preview image
            float my = imgBox.bottom + 14.0f;
            brush->SetColor(macui::kTextPrimaryD2D());
            rt->DrawTextW(m_previewItemMeta.name.c_str(),
                          static_cast<UINT32>(m_previewItemMeta.name.size()),
                          m_fontUi12Semi.Get(),
                          D2D1::RectF(pvLeft + pad, my, winW - pad, my + 20.0f), brush.Get());
            my += 22.0f;

            auto drawMetaRow = [&](PCWSTR k, const std::wstring& v) {
                if (v.empty() || my + 18.0f > pvBot - 8.0f) return;
                brush->SetColor(macui::kTextMutedD2D());
                rt->DrawTextW(k, static_cast<UINT32>(wcslen(k)), m_fontUi11.Get(),
                              D2D1::RectF(pvLeft + pad, my, pvLeft + pad + 64.0f, my + 18.0f), brush.Get());
                brush->SetColor(macui::kTextSecondaryD2D());
                rt->DrawTextW(v.c_str(), static_cast<UINT32>(v.size()), m_fontUi11.Get(),
                              D2D1::RectF(pvLeft + pad + 64.0f, my, winW - pad, my + 18.0f), brush.Get());
                my += 20.0f;
            };
            drawMetaRow(L"\u7c7b\u578b", m_previewItemMeta.typeLabel);
            if (m_previewOrigW > 0 && m_previewOrigH > 0) {
                drawMetaRow(L"\u5c3a\u5bf8", std::to_wstring(m_previewOrigW) + L" \u00d7 " + std::to_wstring(m_previewOrigH));
            }
            if (!m_previewItemMeta.isDir) {
                drawMetaRow(L"\u5927\u5c0f", macui::FormatBytesZh(m_previewItemMeta.sizeBytes));
            }
            drawMetaRow(L"\u4fee\u6539\u65e5\u671f", macui::FormatFileTimeZh(m_previewItemMeta.modifiedTime));
        }
    }

    // Minimalist status bar
    {
        const size_t totalCount = tab ? tab->visibleIndices.size() : 0;
        const auto selected = GetSelectedItems();
        std::wstring status = L"\u5171 " + std::to_wstring(totalCount) + L" \u4e2a\u9879\u76ee";
        if (!selected.empty()) {
            uint64_t selBytes = 0;
            bool anyFile = false;
            for (const auto& s : selected) {
                if (!s.isDir) {
                    selBytes += s.sizeBytes;
                    anyFile = true;
                }
            }
            status += L"   \u00b7   \u5df2\u9009 " + std::to_wstring(selected.size()) + L" \u9879";
            if (anyFile || selBytes > 0) {
                status += L" (" + macui::FormatBytesZh(selBytes) + L")";
            }
        }
        if (tab && IsRealDirectoryPath(tab->currentPath)) {
            ULARGE_INTEGER freeB{};
            if (GetDiskFreeSpaceExW(tab->currentPath.c_str(), &freeB, nullptr, nullptr)) {
                status += L"   \u00b7   \u53ef\u7528 " + macui::FormatBytesZh(freeB.QuadPart);
            }
        }
        if (tab && tab->viewMode == ViewMode::Grid) {
            int px = static_cast<int>(kGridZoomDips[std::clamp(m_gridZoomIdx, 0, kGridZoomCount - 1)]);
            status += L"   \u00b7   \u7f29\u7565\u56fe " + std::to_wstring(px) + L"px (Ctrl+\u6eda\u8f6e)";
        }

        brush->SetColor(macui::kTextSecondaryD2D());
        rt->DrawTextW(status.c_str(), static_cast<UINT32>(status.size()),
                      m_fontUi11.Get(),
                      D2D1::RectF(kSidebarW + 12.0f, winH - kStatusH, winW - 12.0f, winH),
                      brush.Get());
    }

    if (targetDc) {
        if (!m_glassSurface.EndAndBlit(targetDc)) {
            DiscardD2D();
        }
    } else {
        HDC hdc = GetDC(m_hwnd);
        if (!m_glassSurface.EndAndBlit(hdc)) {
            DiscardD2D();
        }
        ReleaseDC(m_hwnd, hdc);
    }
}

void MacFinderWindow::AddTab(const std::wstring& path, bool switchTo) {
    FinderTab tab;
    tab.currentPath = NormalizeDirectoryPath(path);
    tab.title = TitleForPath(tab.currentPath);
    tab.history.push_back(tab.currentPath);
    tab.historyIndex = 0;
    m_tabs.push_back(std::move(tab));
    if (switchTo) {
        SwitchToTab(static_cast<int>(m_tabs.size()) - 1);
    } else {
        LayoutChildren();
        RenderChrome();
    }
}

void MacFinderWindow::CloseTab(int index) {
    if (m_tabs.size() <= 1) {
        PostMessageW(m_hwnd, WM_CLOSE, 0, 0);
        return;
    }
    if (index < 0 || index >= static_cast<int>(m_tabs.size())) return;
    m_tabs.erase(m_tabs.begin() + index);
    if (m_activeTab >= static_cast<int>(m_tabs.size())) {
        m_activeTab = static_cast<int>(m_tabs.size()) - 1;
    }
    SwitchToTab(m_activeTab);
}

void MacFinderWindow::SwitchToTab(int index) {
    if (index < 0 || index >= static_cast<int>(m_tabs.size())) return;
    CancelAddressEdit();
    m_activeTab = index;
    FinderTab* tab = ActiveTab();
    if (!tab) return;

    m_suppressSearchChange = true;
    SetWindowTextW(m_searchEdit, tab->searchQuery.c_str());
    m_suppressSearchChange = false;

    ApplyViewMode(tab->viewMode);
    if (tab->items.empty()) {
        RefreshCurrent();
    } else {
        m_watcher.Watch(m_hwnd, tab->currentPath);
        SetupListViewColumns();
        RebuildVisibleItems();
        PopulateListView();
        StartAsyncItemMediaWorker();
        UpdatePreviewForSelection(true);
        LayoutChildren();
        RenderChrome();
    }
}

void MacFinderWindow::NavigateCurrent(const std::wstring& path, bool recordHistory,
                                      const std::wstring& selectName) {
    FinderTab* tab = ActiveTab();
    if (!tab) return;
    CancelAddressEdit();

    std::wstring norm = NormalizeDirectoryPath(path);
    if (!IsVirtualThisPc(norm) && !IsVirtualRecycleBin(norm) && !IsRealDirectoryPath(norm)) {
        SHELLEXECUTEINFOW sei{sizeof(sei)};
        sei.hwnd = m_hwnd;
        sei.lpVerb = L"open";
        sei.lpFile = path.c_str();
        sei.nShow = SW_SHOWNORMAL;
        ShellExecuteExW(&sei);
        return;
    }

    if (recordHistory) {
        if (tab->historyIndex + 1 < static_cast<int>(tab->history.size())) {
            tab->history.erase(tab->history.begin() + tab->historyIndex + 1, tab->history.end());
        }
        if (tab->history.empty() || _wcsicmp(tab->history.back().c_str(), norm.c_str()) != 0) {
            tab->history.push_back(norm);
            tab->historyIndex = static_cast<int>(tab->history.size()) - 1;
        }
    }

    tab->currentPath = norm;
    tab->title = TitleForPath(norm);
    tab->searchQuery.clear();
    m_suppressSearchChange = true;
    SetWindowTextW(m_searchEdit, L"");
    m_suppressSearchChange = false;

    RefreshCurrent(selectName, IsVirtualThisPc(norm));
}

void MacFinderWindow::NavigateBack() {
    FinderTab* tab = ActiveTab();
    if (!tab || tab->historyIndex <= 0) return;
    tab->historyIndex--;
    NavigateCurrent(tab->history[tab->historyIndex], false);
}

void MacFinderWindow::NavigateForward() {
    FinderTab* tab = ActiveTab();
    if (!tab || tab->historyIndex + 1 >= static_cast<int>(tab->history.size())) return;
    tab->historyIndex++;
    NavigateCurrent(tab->history[tab->historyIndex], false);
}

void MacFinderWindow::NavigateUp() {
    FinderTab* tab = ActiveTab();
    if (!tab || IsVirtualThisPc(tab->currentPath)) return;
    std::wstring prevName = TitleForPath(tab->currentPath);
    std::wstring parent = GetParentNavigationPath(tab->currentPath);
    NavigateCurrent(parent, true, IsVirtualThisPc(parent) ? L"" : prevName);
}

void MacFinderWindow::RefreshCurrent(const std::wstring& preserveOrSelectName, bool refreshDrives) {
    FinderTab* tab = ActiveTab();
    if (!tab) return;

    std::wstring toSelect = preserveOrSelectName;
    if (toSelect.empty()) {
        int focusIdx = ListView_GetNextItem(m_list, -1, LVNI_FOCUSED);
        if (focusIdx >= 0 && focusIdx < static_cast<int>(tab->visibleIndices.size())) {
            toSelect = tab->items[tab->visibleIndices[focusIdx]].name;
        }
    }

    if (IsVirtualThisPc(tab->currentPath) || refreshDrives) {
        std::vector<FinderItem> pcItems;
        std::vector<DriveInfo> drives;
        EnumerateThisPc(pcItems, drives);
        m_drives = std::move(drives);
        if (IsVirtualThisPc(tab->currentPath)) {
            tab->items = std::move(pcItems);
            m_watcher.Stop();
        }
    }
    if (IsVirtualRecycleBin(tab->currentPath)) {
        EnumerateRecycleBin(tab->items);
        m_watcher.Stop();
    } else if (!IsVirtualThisPc(tab->currentPath)) {
        EnumerateDirectory(tab->currentPath, tab->showHidden, tab->items);
        m_watcher.Watch(m_hwnd, tab->currentPath);
    }

    SetupListViewColumns(false);
    RebuildVisibleItems();
    PopulateListView(toSelect);
    StartAsyncItemMediaWorker();
    UpdatePreviewForSelection(true);
    LayoutChildren();
    RenderChrome();
}

void MacFinderWindow::SetupListViewColumns(bool force) {
    if (!m_list) return;
    const FinderTab* tab = ActiveTab();
    ColSchema schema = ColSchema::Normal;
    if (tab && IsVirtualThisPc(tab->currentPath)) schema = ColSchema::ThisPc;
    else if (tab && IsVirtualRecycleBin(tab->currentPath)) schema = ColSchema::RecycleBin;

    int sortCol = tab ? tab->sortColumn : 0;
    bool sortAsc = tab ? tab->sortAscending : true;

    if (!force && schema == m_colSchema && m_lastSortCol == sortCol && m_lastSortAsc == sortAsc) {
        return;
    }

    if (force || schema != m_colSchema) {
        while (ListView_DeleteColumn(m_list, 0)) {}
        struct ColSpec { PCWSTR title; int dipWidth; int fmt; };
        ColSpec cols[4]{};
        if (schema == ColSchema::ThisPc) {
            cols[0] = {L"\u540d\u79f0", 240, LVCFMT_LEFT};
            cols[1] = {L"\u7c7b\u578b", 130, LVCFMT_LEFT};
            cols[2] = {L"\u603b\u5927\u5c0f", 120, LVCFMT_RIGHT};
            cols[3] = {L"\u53ef\u7528\u7a7a\u95f4", 220, LVCFMT_LEFT};
        } else if (schema == ColSchema::RecycleBin) {
            cols[0] = {L"\u540d\u79f0", 240, LVCFMT_LEFT};
            cols[1] = {L"\u539f\u4f4d\u7f6e", 260, LVCFMT_LEFT};
            cols[2] = {L"\u5220\u9664\u65e5\u671f", 150, LVCFMT_LEFT};
            cols[3] = {L"\u5927\u5c0f", 100, LVCFMT_RIGHT};
        } else {
            cols[0] = {L"\u540d\u79f0", 330, LVCFMT_LEFT};
            cols[1] = {L"\u4fee\u6539\u65e5\u671f", 148, LVCFMT_LEFT};
            cols[2] = {L"\u7c7b\u578b", 148, LVCFMT_LEFT};
            cols[3] = {L"\u5927\u5c0f", 106, LVCFMT_RIGHT};
        }
        for (int i = 0; i < 4; i++) {
            LVCOLUMNW lvc{};
            lvc.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT | LVCF_SUBITEM;
            lvc.fmt = cols[i].fmt;
            lvc.cx = macui::DipToPx(static_cast<float>(cols[i].dipWidth), m_dpiScale);
            lvc.pszText = const_cast<LPWSTR>(cols[i].title);
            lvc.iSubItem = i;
            ListView_InsertColumn(m_list, i, &lvc);
        }
        m_colSchema = schema;
    }

    if (HWND hdr = ListView_GetHeader(m_list)) {
        for (int i = 0; i < 4; i++) {
            HDITEMW hdi{};
            hdi.mask = HDI_FORMAT;
            if (Header_GetItem(hdr, i, &hdi)) {
                hdi.fmt &= ~(HDF_SORTUP | HDF_SORTDOWN);
                if (i == sortCol) hdi.fmt |= sortAsc ? HDF_SORTUP : HDF_SORTDOWN;
                Header_SetItem(hdr, i, &hdi);
            }
        }
    }
    m_lastSortCol = sortCol;
    m_lastSortAsc = sortAsc;
}

void MacFinderWindow::RebuildVisibleItems() {
    FinderTab* tab = ActiveTab();
    if (!tab) return;
    tab->visibleIndices.clear();
    std::wstring qLow = ToLower(tab->searchQuery);
    for (int i = 0; i < static_cast<int>(tab->items.size()); i++) {
        if (!qLow.empty() && ToLower(tab->items[i].name).find(qLow) == std::wstring::npos) {
            continue;
        }
        tab->visibleIndices.push_back(i);
    }

    const int col = tab->sortColumn;
    const bool asc = tab->sortAscending;
    const bool isPc = IsVirtualThisPc(tab->currentPath);
    const bool isBin = IsVirtualRecycleBin(tab->currentPath);

    std::sort(tab->visibleIndices.begin(), tab->visibleIndices.end(), [&](int ia, int ib) {
        const FinderItem& a = tab->items[ia];
        const FinderItem& b = tab->items[ib];
        if (!isPc && a.isDir != b.isDir) {
            return a.isDir;
        }
        int cmp = 0;
        if (isPc) {
            if (col == 0) cmp = _wcsicmp(a.fullPath.c_str(), b.fullPath.c_str());
            else if (col == 1) cmp = _wcsicmp(a.typeLabel.c_str(), b.typeLabel.c_str());
            else if (col == 2) cmp = (a.sizeBytes < b.sizeBytes ? -1 : (a.sizeBytes > b.sizeBytes ? 1 : 0));
            else cmp = (a.freeBytes < b.freeBytes ? -1 : (a.freeBytes > b.freeBytes ? 1 : 0));
        } else if (isBin) {
            if (col == 0) cmp = _wcsicmp(a.name.c_str(), b.name.c_str());
            else if (col == 1) cmp = _wcsicmp(a.extraColumn.c_str(), b.extraColumn.c_str());
            else if (col == 2) cmp = CompareFileTimes(a.modifiedTime, b.modifiedTime);
            else cmp = (a.sizeBytes < b.sizeBytes ? -1 : (a.sizeBytes > b.sizeBytes ? 1 : 0));
        } else {
            if (col == 0) cmp = _wcsicmp(a.name.c_str(), b.name.c_str());
            else if (col == 1) cmp = CompareFileTimes(a.modifiedTime, b.modifiedTime);
            else if (col == 2) cmp = _wcsicmp(a.typeLabel.c_str(), b.typeLabel.c_str());
            else cmp = (a.sizeBytes < b.sizeBytes ? -1 : (a.sizeBytes > b.sizeBytes ? 1 : 0));
        }
        if (cmp == 0) cmp = _wcsicmp(a.name.c_str(), b.name.c_str());
        return asc ? (cmp < 0) : (cmp > 0);
    });
}

void MacFinderWindow::PopulateListView(const std::wstring& selectName) {
    if (!m_list) return;
    FinderTab* tab = ActiveTab();
    if (!tab) return;

    SendMessageW(m_list, WM_SETREDRAW, FALSE, 0);
    ListView_DeleteAllItems(m_list);
    ListView_SetItemCount(m_list, static_cast<int>(tab->visibleIndices.size()));

    const bool isPc = IsVirtualThisPc(tab->currentPath);
    const bool isBin = IsVirtualRecycleBin(tab->currentPath);
    const bool isGrid = (tab->viewMode == ViewMode::Grid);

    for (int row = 0; row < static_cast<int>(tab->visibleIndices.size()); row++) {
        auto& item = tab->items[tab->visibleIndices[row]];
        int imgIdx = item.iconIndex;
        if (isGrid) {
            if (item.gridImageIndex < 0) {
                item.gridImageIndex = GetOrAddGridIconTile(item.iconIndex);
            }
            imgIdx = item.gridImageIndex;
        } else if (m_detailsZoomIdx > 0) {
            int tileIdx = GetOrAddDetailsIconTile(item.iconIndex);
            if (tileIdx >= 0) imgIdx = tileIdx;
        }

        LVITEMW lvi{};
        lvi.mask = LVIF_TEXT | LVIF_IMAGE | LVIF_PARAM;
        lvi.iItem = row;
        lvi.pszText = const_cast<LPWSTR>(item.name.c_str());
        lvi.iImage = imgIdx;
        lvi.lParam = tab->visibleIndices[row];
        int inserted = ListView_InsertItem(m_list, &lvi);
        if (inserted < 0) continue;

        if (isPc) {
            ListView_SetItemText(m_list, inserted, 1, const_cast<LPWSTR>(item.typeLabel.c_str()));
            std::wstring totalStr = item.sizeBytes > 0 ? macui::FormatBytesZh(item.sizeBytes) : L"";
            ListView_SetItemText(m_list, inserted, 2, const_cast<LPWSTR>(totalStr.c_str()));
            ListView_SetItemText(m_list, inserted, 3, const_cast<LPWSTR>(item.extraColumn.c_str()));
        } else if (isBin) {
            ListView_SetItemText(m_list, inserted, 1, const_cast<LPWSTR>(item.extraColumn.c_str()));
            std::wstring dt = macui::FormatFileTimeZh(item.modifiedTime);
            ListView_SetItemText(m_list, inserted, 2, const_cast<LPWSTR>(dt.c_str()));
            std::wstring szStr = item.sizeBytes > 0 ? macui::FormatBytesZh(item.sizeBytes) : L"";
            ListView_SetItemText(m_list, inserted, 3, const_cast<LPWSTR>(szStr.c_str()));
        } else {
            std::wstring dt = macui::FormatFileTimeZh(item.modifiedTime);
            ListView_SetItemText(m_list, inserted, 1, const_cast<LPWSTR>(dt.c_str()));
            ListView_SetItemText(m_list, inserted, 2, const_cast<LPWSTR>(item.typeLabel.c_str()));
            std::wstring szStr = item.isDir ? L"" : macui::FormatBytesZh(item.sizeBytes);
            ListView_SetItemText(m_list, inserted, 3, const_cast<LPWSTR>(szStr.c_str()));
        }
    }

    SendMessageW(m_list, WM_SETREDRAW, TRUE, 0);
    if (!selectName.empty()) {
        SelectItemByName(selectName);
    }
    InvalidateRect(m_list, nullptr, TRUE);
}

void MacFinderWindow::ApplyViewMode(ViewMode mode) {
    FinderTab* tab = ActiveTab();
    bool changed = tab && (tab->viewMode != mode);
    if (tab) tab->viewMode = mode;
    if (!m_list) return;

    if (mode == ViewMode::Grid) {
        EnsureGridImageList();
    } else {
        ApplyDetailsZoom();
    }
    DWORD lvView = (mode == ViewMode::Grid) ? LV_VIEW_ICON : LV_VIEW_DETAILS;
    SendMessageW(m_list, LVM_SETVIEW, lvView, 0);

    if (changed && tab) {
        PopulateListView();
        StartAsyncItemMediaWorker();
    }
}

void MacFinderWindow::SelectItemByName(const std::wstring& name) {
    const FinderTab* tab = ActiveTab();
    if (!tab || !m_list || name.empty()) return;
    for (int row = 0; row < static_cast<int>(tab->visibleIndices.size()); row++) {
        const auto& item = tab->items[tab->visibleIndices[row]];
        if (_wcsicmp(item.name.c_str(), name.c_str()) == 0) {
            ListView_SetItemState(m_list, row, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
            ListView_EnsureVisible(m_list, row, FALSE);
            break;
        }
    }
}

void MacFinderWindow::StartAsyncItemMediaWorker() {
    const FinderTab* tab = ActiveTab();
    if (!tab || IsVirtualThisPc(tab->currentPath) || IsVirtualRecycleBin(tab->currentPath)) {
        m_thumbGen.fetch_add(1, std::memory_order_release);
        return;
    }

    struct WorkItem {
        int itemIdx = -1;
        std::wstring fullPath;
        bool isDir = false;
        bool needThumb = false;
        bool needIcon = false;
    };

    const bool wantGridThumbs = (tab->viewMode == ViewMode::Grid);
    const int tilePx = m_gridTilePx;
    std::vector<WorkItem> jobs;
    jobs.reserve(tab->visibleIndices.size());

    for (int visIdx : tab->visibleIndices) {
        const auto& item = tab->items[visIdx];
        bool wantThumb = wantGridThumbs && item.isPreviewable && item.gridImageIndex < 0;
        bool wantThumbForce = wantGridThumbs && item.isPreviewable;
        bool wantIcon = item.needsAsyncIcon;
        if (wantThumbForce || wantIcon) {
            jobs.push_back({visIdx, item.fullPath, item.isDir, wantThumbForce || wantThumb, wantIcon});
        }
    }
    if (jobs.empty()) return;

    const uint64_t gen = m_thumbGen.fetch_add(1, std::memory_order_acq_rel) + 1;
    HWND notify = m_hwnd;

    std::thread([this, gen, notify, wantGridThumbs, tilePx, jobs = std::move(jobs)]() {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

        std::vector<AsyncThumbUpdate> batch;
        batch.reserve(8);

        for (const auto& j : jobs) {
            if (m_thumbGen.load(std::memory_order_acquire) != gen) break;

            AsyncThumbUpdate upd;
            upd.gen = gen;
            upd.itemIndex = j.itemIdx;
            if (j.needIcon) {
                upd.sysIconIndex = FetchExactSystemIconIndex(j.fullPath, j.isDir);
            }
            if (wantGridThumbs && j.needThumb) {
                if (HBITMAP raw = LoadShellThumbnailHBitmap(j.fullPath, tilePx)) {
                    upd.tileBitmap = ComposeThumbnailTile(raw, tilePx);
                    DeleteObject(raw);
                }
            }

            if (upd.sysIconIndex >= 0 || upd.tileBitmap != nullptr) {
                batch.push_back(upd);
            }
            if (batch.size() >= 8) {
                {
                    std::lock_guard<std::mutex> lock(m_thumbMu);
                    m_pendingThumbs.insert(m_pendingThumbs.end(), batch.begin(), batch.end());
                }
                batch.clear();
                PostMessageW(notify, WM_APP_THUMBS_READY, 0, 0);
            }
        }

        if (!batch.empty() && m_thumbGen.load(std::memory_order_acquire) == gen) {
            {
                std::lock_guard<std::mutex> lock(m_thumbMu);
                m_pendingThumbs.insert(m_pendingThumbs.end(), batch.begin(), batch.end());
            }
            PostMessageW(notify, WM_APP_THUMBS_READY, 0, 0);
        }

        CoUninitialize();
    }).detach();
}

void MacFinderWindow::ApplyCompletedThumbs() {
    std::vector<AsyncThumbUpdate> ready;
    {
        std::lock_guard<std::mutex> lock(m_thumbMu);
        ready.swap(m_pendingThumbs);
    }
    if (ready.empty()) return;

    const uint64_t curGen = m_thumbGen.load(std::memory_order_acquire);
    FinderTab* tab = ActiveTab();
    if (!tab || !m_list) {
        for (auto& u : ready) {
            if (u.tileBitmap) DeleteObject(u.tileBitmap);
        }
        return;
    }

    // Build reverse lookup: itemIndex -> row in m_list
    std::unordered_map<int, int> rowForItem;
    rowForItem.reserve(tab->visibleIndices.size());
    for (int r = 0; r < static_cast<int>(tab->visibleIndices.size()); r++) {
        rowForItem[tab->visibleIndices[r]] = r;
    }

    const bool isGrid = (tab->viewMode == ViewMode::Grid);
    if (isGrid) EnsureGridImageList();

    for (auto& u : ready) {
        if (u.gen != curGen || u.itemIndex < 0 || u.itemIndex >= static_cast<int>(tab->items.size())) {
            if (u.tileBitmap) DeleteObject(u.tileBitmap);
            continue;
        }
        auto& item = tab->items[u.itemIndex];
        item.needsAsyncIcon = false;
        if (u.sysIconIndex >= 0) {
            item.iconIndex = u.sysIconIndex;
        }
        if (u.tileBitmap) {
            if (isGrid && m_gridImageList) {
                int imgIdx = ImageList_Add(m_gridImageList, u.tileBitmap, nullptr);
                if (imgIdx >= 0) {
                    item.gridImageIndex = imgIdx;
                }
            }
            DeleteObject(u.tileBitmap);
            u.tileBitmap = nullptr;
        }

        if (auto it = rowForItem.find(u.itemIndex); it != rowForItem.end()) {
            LVITEMW lvi{};
            lvi.mask = LVIF_IMAGE;
            lvi.iItem = it->second;
            lvi.iImage = isGrid
                ? (item.gridImageIndex >= 0 ? item.gridImageIndex : GetOrAddGridIconTile(item.iconIndex))
                : (m_detailsZoomIdx > 0 ? GetOrAddDetailsIconTile(item.iconIndex) : item.iconIndex);
            ListView_SetItem(m_list, &lvi);
        }
    }
}

void MacFinderWindow::UpdatePreviewForSelection(bool forceReload) {
    bool wasVisible = IsPreviewPaneVisible();
    auto sel = GetSelectedItems();

    if (sel.size() != 1 || sel[0].isDir || sel[0].isDrive || sel[0].isRecycleItem || !sel[0].isPreviewable) {
        bool cleared = !m_previewPath.empty();
        m_previewPath.clear();
        m_previewPixels.clear();
        m_previewBitmap.Reset();
        m_previewPxW = m_previewPxH = m_previewOrigW = m_previewOrigH = 0;
        m_previewLoading = false;
        m_previewGen.fetch_add(1, std::memory_order_release);
        if (wasVisible != IsPreviewPaneVisible()) LayoutChildren();
        if (cleared || wasVisible != IsPreviewPaneVisible()) RenderChrome();
        return;
    }

    const FinderItem& item = sel[0];
    if (!forceReload && _wcsicmp(m_previewPath.c_str(), item.fullPath.c_str()) == 0) {
        if (wasVisible != IsPreviewPaneVisible()) {
            LayoutChildren();
            RenderChrome();
        }
        return;
    }

    m_previewPath = item.fullPath;
    m_previewItemMeta = item;
    m_previewPixels.clear();
    m_previewBitmap.Reset();
    m_previewPxW = m_previewPxH = m_previewOrigW = m_previewOrigH = 0;
    m_previewLoading = true;

    if (wasVisible != IsPreviewPaneVisible()) {
        LayoutChildren();
    }
    RenderChrome();

    const uint64_t gen = m_previewGen.fetch_add(1, std::memory_order_acq_rel) + 1;
    std::wstring path = item.fullPath;
    HWND notify = m_hwnd;
    const int targetPx = macui::DipToPx(440.0f, m_dpiScale);

    std::thread([this, gen, path, targetPx, notify]() {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        AsyncPreviewResult res;
        res.gen = gen;
        res.fullPath = path;
        QueryImageDimensions(path, res.origW, res.origH);
        if (HBITMAP hBmp = LoadShellThumbnailHBitmap(path, targetPx)) {
            res.bgraPixels = ExtractBgraPixels(hBmp, res.pxW, res.pxH);
            DeleteObject(hBmp);
        }
        {
            std::lock_guard<std::mutex> lock(m_previewMu);
            m_pendingPreview = std::move(res);
        }
        PostMessageW(notify, WM_APP_PREVIEW_READY, 0, 0);
        CoUninitialize();
    }).detach();
}

void MacFinderWindow::ApplyCompletedPreview() {
    AsyncPreviewResult res;
    {
        std::lock_guard<std::mutex> lock(m_previewMu);
        res = std::move(m_pendingPreview);
    }
    if (res.gen != m_previewGen.load(std::memory_order_acquire)) return;
    if (_wcsicmp(res.fullPath.c_str(), m_previewPath.c_str()) != 0) return;

    m_previewLoading = false;
    m_previewPixels = std::move(res.bgraPixels);
    m_previewPxW = res.pxW;
    m_previewPxH = res.pxH;
    m_previewOrigW = res.origW;
    m_previewOrigH = res.origH;
    m_previewBitmap.Reset();
    RenderChrome();
}

void MacFinderWindow::BeginAddressEdit() {
    const FinderTab* tab = ActiveTab();
    if (!tab || !m_addressEdit) return;
    m_addressEditing = true;
    SetWindowTextW(m_addressEdit, IsVirtualThisPc(tab->currentPath) ? L"" : tab->currentPath.c_str());
    ShowWindow(m_addressEdit, SW_SHOW);
    SetFocus(m_addressEdit);
    SendMessageW(m_addressEdit, EM_SETSEL, 0, -1);
    RenderChrome();
}

void MacFinderWindow::CommitAddressEdit() {
    if (!m_addressEditing || !m_addressEdit) return;
    WCHAR buf[1024]{};
    GetWindowTextW(m_addressEdit, buf, ARRAYSIZE(buf));
    m_addressEditing = false;
    ShowWindow(m_addressEdit, SW_HIDE);
    SetFocus(m_list);

    std::wstring path = buf;
    if (!path.empty()) {
        NavigateCurrent(path, true);
    } else {
        RenderChrome();
    }
}

void MacFinderWindow::CancelAddressEdit() {
    if (!m_addressEditing) return;
    m_addressEditing = false;
    if (m_addressEdit) {
        ShowWindow(m_addressEdit, SW_HIDE);
    }
    if (m_list && GetFocus() == m_addressEdit) {
        SetFocus(m_list);
    }
    RenderChrome();
}

void MacFinderWindow::FocusSearchBox() {
    if (!m_searchEdit) return;
    SetFocus(m_searchEdit);
    SendMessageW(m_searchEdit, EM_SETSEL, 0, -1);
    RenderChrome();
}

std::vector<FinderItem> MacFinderWindow::GetSelectedItems() const {
    std::vector<FinderItem> res;
    const FinderTab* tab = ActiveTab();
    if (!tab || !m_list) return res;
    int idx = -1;
    while ((idx = ListView_GetNextItem(m_list, idx, LVNI_SELECTED)) != -1) {
        if (idx >= 0 && idx < static_cast<int>(tab->visibleIndices.size())) {
            res.push_back(tab->items[tab->visibleIndices[idx]]);
        }
    }
    return res;
}

std::vector<std::wstring> MacFinderWindow::GetSelectedPaths() const {
    std::vector<std::wstring> paths;
    for (const auto& it : GetSelectedItems()) {
        if (!it.fullPath.empty()) paths.push_back(it.fullPath);
    }
    return paths;
}

void MacFinderWindow::OpenSelection() {
    auto sel = GetSelectedItems();
    if (sel.empty()) return;
    const auto& first = sel.front();
    if (first.isRecycleItem) {
        OpenItemDefault(m_hwnd, first);
        return;
    }
    if (first.isDir || first.isDrive) {
        NavigateCurrent(first.fullPath, true);
        return;
    }
    for (const auto& it : sel) {
        OpenItemDefault(m_hwnd, it);
    }
}

void MacFinderWindow::CopySelection(bool cut) {
    const FinderTab* tab = ActiveTab();
    if (!tab || IsVirtualThisPc(tab->currentPath) || IsVirtualRecycleBin(tab->currentPath)) return;
    auto paths = GetSelectedPaths();
    if (!paths.empty()) {
        SetClipboardFiles(m_hwnd, paths, cut);
    }
}

void MacFinderWindow::PasteIntoCurrent() {
    const FinderTab* tab = ActiveTab();
    if (!tab || !IsRealDirectoryPath(tab->currentPath)) return;
    if (PasteClipboardFiles(m_hwnd, tab->currentPath)) {
        RefreshCurrent();
    }
}

void MacFinderWindow::DeleteSelection(bool permanent) {
    const FinderTab* tab = ActiveTab();
    if (!tab || IsVirtualThisPc(tab->currentPath)) return;
    auto sel = GetSelectedItems();
    if (sel.empty()) return;

    if (IsVirtualRecycleBin(tab->currentPath)) {
        POINT pt{};
        GetCursorPos(&pt);
        ShowContextMenuAt(pt);
        return;
    }

    auto paths = GetSelectedPaths();
    if (!paths.empty() && DeleteFiles(m_hwnd, paths, permanent)) {
        RefreshCurrent();
    }
}

void MacFinderWindow::RenameSelection() {
    const FinderTab* tab = ActiveTab();
    if (!tab || IsVirtualThisPc(tab->currentPath) || IsVirtualRecycleBin(tab->currentPath)) return;
    int idx = ListView_GetNextItem(m_list, -1, LVNI_SELECTED);
    if (idx >= 0) {
        SetForegroundWindow(m_hwnd);
        SetFocus(m_list);
        ListView_EditLabel(m_list, idx);
    }
}

void MacFinderWindow::CreateFolderAndRename() {
    const FinderTab* tab = ActiveTab();
    if (!tab || !IsRealDirectoryPath(tab->currentPath)) return;
    std::wstring created = CreateNewFolder(tab->currentPath);
    if (!created.empty()) {
        RefreshCurrent(created);
        int idx = ListView_GetNextItem(m_list, -1, LVNI_SELECTED);
        if (idx >= 0) {
            SetFocus(m_list);
            ListView_EditLabel(m_list, idx);
        }
    }
}

void MacFinderWindow::CreateTextFileAndSelect() {
    const FinderTab* tab = ActiveTab();
    if (!tab || !IsRealDirectoryPath(tab->currentPath)) return;
    std::wstring created = CreateNewTextFile(tab->currentPath);
    if (!created.empty()) {
        RefreshCurrent(created);
        int idx = ListView_GetNextItem(m_list, -1, LVNI_SELECTED);
        if (idx >= 0) {
            SetFocus(m_list);
            ListView_EditLabel(m_list, idx);
        }
    }
}

void MacFinderWindow::HandleFileDrop(HDROP hDrop, POINT clientPt, bool fromList) {
    FinderTab* tab = ActiveTab();
    std::wstring target = (tab && IsRealDirectoryPath(tab->currentPath))
        ? NormalizeDirectoryPath(tab->currentPath)
        : std::wstring();

    std::vector<std::wstring> paths;
    if (hDrop) {
        UINT cnt = DragQueryFileW(hDrop, 0xFFFFFFFF, nullptr, 0);
        for (UINT i = 0; i < cnt; i++) {
            UINT len = DragQueryFileW(hDrop, i, nullptr, 0);
            if (len == 0) continue;
            std::wstring p(len, L'\0');
            if (DragQueryFileW(hDrop, i, p.data(), len + 1) == len) {
                paths.push_back(std::move(p));
            }
        }
    }

    // Dropping onto a folder row targets that folder.
    if (fromList && m_list && tab && !paths.empty()) {
        LVHITTESTINFO ht{};
        ht.pt = clientPt;
        int row = ListView_HitTest(m_list, &ht);
        if (row >= 0 && row < static_cast<int>(tab->visibleIndices.size())) {
            const FinderItem& hitItem = tab->items[tab->visibleIndices[row]];
            if (hitItem.isDir && !hitItem.fullPath.empty()) {
                target = NormalizeDirectoryPath(hitItem.fullPath);
            }
        }
    }

    if (hDrop) DragFinish(hDrop);
    if (paths.empty() || target.empty()) return;

    // Skip sources already in the target and sources that would land inside themselves.
    std::vector<std::wstring> filtered;
    for (const auto& p : paths) {
        std::wstring src = NormalizeDirectoryPath(p);
        if (src.empty() || _wcsicmp(src.c_str(), target.c_str()) == 0) continue;
        std::wstring prefix = src;
        if (!prefix.empty() && prefix.back() != L'\\') prefix.push_back(L'\\');
        if (_wcsicmp(target.substr(0, prefix.size()).c_str(), prefix.c_str()) == 0) continue;
        filtered.push_back(p);
    }
    if (filtered.empty()) return;

    const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
    const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    const bool sameDrive = !target.empty() &&
        towupper(filtered[0][0]) == towupper(target[0]);
    // Windows drag-drop default: move inside one volume, copy across volumes.
    const bool move = shift || (!ctrl && sameDrive);

    const std::wstring currentDir = NormalizeDirectoryPath(tab->currentPath);
    if (CopyFilesToFolder(m_hwnd, filtered, target, move) &&
        _wcsicmp(target.c_str(), currentDir.c_str()) == 0) {
        RefreshCurrent();
    }
}

void MacFinderWindow::CompressSelectionToZip() {
    const FinderTab* tab = ActiveTab();
    if (!tab || !IsRealDirectoryPath(tab->currentPath)) return;
    std::vector<std::wstring> paths = GetSelectedPaths();
    if (paths.empty()) return;
    std::wstring destDir = NormalizeDirectoryPath(tab->currentPath);
    HWND owner = m_hwnd;
    std::thread([owner, paths, destDir]() {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        CompressToZip(owner, paths, destDir);
        CoUninitialize();
    }).detach();
}

void MacFinderWindow::ShowSelectionProperties() {
    auto sel = GetSelectedItems();
    if (sel.empty()) return;
    ShowItemProperties(m_hwnd, sel.front().fullPath);
}

void MacFinderWindow::ShowContextMenuAt(POINT screenPt) {
    if (m_inContextMenu) return;
    const FinderTab* tab = ActiveTab();
    if (!tab) return;

    m_inContextMenu = true;
    m_pendingDirRefresh = false;
    m_thumbGen.fetch_add(1, std::memory_order_release);
    m_previewGen.fetch_add(1, std::memory_order_release);

    bool invoked = false;
    bool renameRequested = false;
    bool compressRequested = false;
    auto sel = GetSelectedItems();
    // Keep a copy: the tab data can be reloaded while the modal menu runs.
    const std::wstring currentDir = tab->currentPath;
    if (!sel.empty()) {
        ShowNativeShellContextMenu(m_hwnd, currentDir, sel, screenPt,
                                   &invoked, &renameRequested, &compressRequested);
    } else {
        ShowEmptyAreaMenuAt(screenPt);
    }

    m_inContextMenu = false;
    if (compressRequested) {
        CompressSelectionToZip();
    } else if (renameRequested) {
        RenameSelection();
    } else if (invoked || m_pendingDirRefresh) {
        m_pendingDirRefresh = false;
        RefreshCurrent();
    }
}

void MacFinderWindow::ShowEmptyAreaMenuAt(POINT screenPt) {
    FinderTab* tab = ActiveTab();
    if (!tab) return;
    HMENU hMenu = CreatePopupMenu();
    if (!hMenu) return;

    const bool realDir = IsRealDirectoryPath(tab->currentPath);
    const bool isBin = IsVirtualRecycleBin(tab->currentPath);

    if (realDir) {
        AppendMenuW(hMenu, MF_STRING, kCmdNewFolder, L"\u65b0\u5efa\u6587\u4ef6\u5939");
        AppendMenuW(hMenu, MF_STRING, kCmdNewTextFile, L"\u65b0\u5efa\u6587\u672c\u6587\u6863");
        AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
        UINT pasteFlags = HasClipboardFiles() ? MF_STRING : (MF_STRING | MF_GRAYED);
        AppendMenuW(hMenu, pasteFlags, kCmdPaste, L"\u7c98\u8d34");
        AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
    } else if (isBin) {
        AppendMenuW(hMenu, tab->items.empty() ? (MF_STRING | MF_GRAYED) : MF_STRING,
                    kCmdEmptyRecycleBin, L"\u6e05\u7a7a\u56de\u6536\u7ad9");
        AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
    }

    AppendMenuW(hMenu, MF_STRING, kCmdRefresh, L"\u5237\u65b0 (F5)");
    AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(hMenu, MF_STRING | (tab->viewMode == ViewMode::Details ? MF_CHECKED : 0),
                kCmdViewDetails, L"\u8be6\u7ec6\u4fe1\u606f\u89c6\u56fe");
    AppendMenuW(hMenu, MF_STRING | (tab->viewMode == ViewMode::Grid ? MF_CHECKED : 0),
                kCmdViewGrid, L"\u5927\u56fe\u6807\u9884\u89c8\u89c6\u56fe");
    AppendMenuW(hMenu, MF_STRING | (tab->showHidden ? MF_CHECKED : 0),
                kCmdToggleHidden, L"\u663e\u793a\u9690\u85cf\u9879\u76ee (Ctrl+H)");
    AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
    if (realDir) {
        AppendMenuW(hMenu, MF_STRING, kCmdOpenTerminal, L"\u5728\u6b64\u5904\u6253\u5f00\u7ec8\u7aef");
    }
    AppendMenuW(hMenu, MF_STRING, kCmdOpenExplorer, L"\u5728 Windows \u8d44\u6e90\u7ba1\u7406\u5668\u4e2d\u6253\u5f00");

    UINT cmd = TrackPopupMenuEx(hMenu, TPM_RETURNCMD | TPM_RIGHTBUTTON,
                                screenPt.x, screenPt.y, m_hwnd, nullptr);
    DestroyMenu(hMenu);

    tab = ActiveTab();
    if (!tab) return;

    switch (cmd) {
        case kCmdNewFolder: CreateFolderAndRename(); break;
        case kCmdNewTextFile: CreateTextFileAndSelect(); break;
        case kCmdPaste: PasteIntoCurrent(); break;
        case kCmdRefresh: RefreshCurrent(); break;
        case kCmdViewDetails: ApplyViewMode(ViewMode::Details); RenderChrome(); break;
        case kCmdViewGrid: ApplyViewMode(ViewMode::Grid); RenderChrome(); break;
        case kCmdToggleHidden:
            tab->showHidden = !tab->showHidden;
            RefreshCurrent();
            break;
        case kCmdOpenTerminal: OpenPathInTerminal(tab->currentPath); break;
        case kCmdOpenExplorer: OpenInStockExplorer(tab->currentPath); break;
        case kCmdEmptyRecycleBin:
            if (EmptyRecycleBin(m_hwnd)) RefreshCurrent();
            break;
    }
}

MacFinderWindow::ChromeHit MacFinderWindow::HitTestChrome(float dipX, float dipY) const {
    if (dipY < kTitlebarH) {
        int tl = macui::HitTestTrafficLights(dipX, dipY, 20.0f);
        if (tl == 0) return {ChromeHitKind::TrafficClose, 0};
        if (tl == 1) return {ChromeHitKind::TrafficMin, 1};
        if (tl == 2) return {ChromeHitKind::TrafficMax, 2};
        if (PointInRect(m_newTabRect, dipX, dipY)) return {ChromeHitKind::NewTab, 0};
        for (int i = 0; i < static_cast<int>(m_tabs.size()); i++) {
            if (m_tabs.size() > 1 && PointInRect(m_tabs[i].closeRect, dipX, dipY)) {
                return {ChromeHitKind::TabClose, i};
            }
            if (PointInRect(m_tabs[i].tabRect, dipX, dipY)) {
                return {ChromeHitKind::Tab, i};
            }
        }
        return {};
    }

    if (dipY < kTopChromeH) {
        if (PointInRect(m_backRect, dipX, dipY)) return {ChromeHitKind::NavBack, 0};
        if (PointInRect(m_fwdRect, dipX, dipY)) return {ChromeHitKind::NavForward, 0};
        if (PointInRect(m_upRect, dipX, dipY)) return {ChromeHitKind::NavUp, 0};
        if (PointInRect(m_refreshRect, dipX, dipY)) return {ChromeHitKind::NavRefresh, 0};
        if (PointInRect(m_viewDetailsRect, dipX, dipY)) return {ChromeHitKind::ViewDetails, 0};
        if (PointInRect(m_viewGridRect, dipX, dipY)) return {ChromeHitKind::ViewGrid, 0};
        if (PointInRect(m_hiddenRect, dipX, dipY)) return {ChromeHitKind::ToggleHidden, 0};
        if (PointInRect(m_previewBtnRect, dipX, dipY)) return {ChromeHitKind::TogglePreview, 0};
        if (PointInRect(m_pathBarRect, dipX, dipY)) {
            for (int i = 0; i < static_cast<int>(m_breadcrumbs.size()); i++) {
                if (PointInRect(m_breadcrumbs[i].rect, dipX, dipY)) {
                    return {ChromeHitKind::BreadcrumbSegment, i};
                }
            }
            return {ChromeHitKind::BreadcrumbArea, 0};
        }
        return {};
    }

    if (dipX <= kSidebarW && dipY >= kTopChromeH) {
        for (int i = 0; i < static_cast<int>(m_placeRects.size()); i++) {
            if (PointInRect(m_placeRects[i], dipX, dipY)) {
                return {ChromeHitKind::SidebarPlace, i};
            }
        }
        for (int i = 0; i < static_cast<int>(m_driveRects.size()); i++) {
            if (PointInRect(m_driveRects[i], dipX, dipY)) {
                return {ChromeHitKind::SidebarDrive, i};
            }
        }
    }
    return {};
}

void MacFinderWindow::UpdateCursorForHit(const ChromeHit& hit) {
    bool hand = hit.kind != ChromeHitKind::None && hit.kind != ChromeHitKind::BreadcrumbArea;
    SetCursor(LoadCursorW(nullptr, hand ? IDC_HAND : (hit.kind == ChromeHitKind::BreadcrumbArea ? IDC_IBEAM : IDC_ARROW)));
}

bool MacFinderWindow::HandleAccelerator(const MSG& msg) {
    if (!m_hwnd) return false;
    if (msg.hwnd != m_hwnd && !IsChild(m_hwnd, msg.hwnd)) return false;
    if (msg.message != WM_KEYDOWN && msg.message != WM_SYSKEYDOWN) return false;

    const HWND focus = GetFocus();
    const HWND renameEdit = m_list ? ListView_GetEditControl(m_list) : nullptr;
    const bool inTextEdit = (focus == m_addressEdit || focus == m_searchEdit ||
                             (renameEdit && focus == renameEdit));
    const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
    const bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
    const WPARAM vk = msg.wParam;

    if (vk == VK_F5 && !ctrl && !alt) {
        RefreshCurrent(L"", true);
        return true;
    }
    if (ctrl && !alt && vk == 'T') {
        const FinderTab* t = ActiveTab();
        AddTab(t ? t->currentPath : kPathThisPc, true);
        return true;
    }
    if (ctrl && !alt && vk == 'W') {
        CloseTab(m_activeTab);
        return true;
    }
    if (ctrl && !alt && vk == VK_TAB) {
        if (m_tabs.size() > 1) {
            int delta = shift ? -1 : 1;
            int next = (m_activeTab + delta + static_cast<int>(m_tabs.size())) % static_cast<int>(m_tabs.size());
            SwitchToTab(next);
        }
        return true;
    }
    if (ctrl && !alt && vk == 'F') {
        FocusSearchBox();
        return true;
    }
    if ((ctrl && !alt && vk == 'L') || (alt && !ctrl && vk == 'D')) {
        BeginAddressEdit();
        return true;
    }
    if (ctrl && !alt && vk == 'H') {
        if (auto* tab = ActiveTab()) {
            tab->showHidden = !tab->showHidden;
            RefreshCurrent();
        }
        return true;
    }

    if (ctrl && !alt && (vk == VK_OEM_PLUS || vk == VK_ADD)) {
        AdjustZoom(WHEEL_DELTA);
        return true;
    }
    if (ctrl && !alt && (vk == VK_OEM_MINUS || vk == VK_SUBTRACT)) {
        AdjustZoom(-WHEEL_DELTA);
        return true;
    }
    if (ctrl && !alt && (vk == '0' || vk == VK_NUMPAD0)) {
        ResetZoom();
        return true;
    }

    if (inTextEdit) {
        return false;
    }

    if (vk == VK_SPACE && !ctrl && !alt && !shift && focus == m_list) {
        m_previewMode = IsPreviewPaneVisible() ? PreviewMode::ForcedOff : PreviewMode::ForcedOn;
        LayoutChildren();
        RenderChrome();
        return true;
    }
    if (alt && !ctrl && vk == VK_LEFT) { NavigateBack(); return true; }
    if (alt && !ctrl && vk == VK_RIGHT) { NavigateForward(); return true; }
    if (alt && !ctrl && vk == VK_UP) { NavigateUp(); return true; }
    if (vk == VK_BACK && !ctrl && !alt) { NavigateUp(); return true; }
    if (vk == VK_RETURN && alt && !ctrl) { ShowSelectionProperties(); return true; }
    if (vk == VK_RETURN && !ctrl && !alt && focus == m_list) { OpenSelection(); return true; }
    if (vk == VK_F2 && !ctrl && !alt) { RenameSelection(); return true; }
    if (vk == VK_DELETE && !ctrl && !alt) { DeleteSelection(shift); return true; }
    if (ctrl && shift && !alt && vk == 'N') { CreateFolderAndRename(); return true; }
    if (ctrl && !alt && !shift && vk == 'C') { CopySelection(false); return true; }
    if (ctrl && !alt && !shift && vk == 'X') { CopySelection(true); return true; }
    if (ctrl && !alt && !shift && vk == 'V') { PasteIntoCurrent(); return true; }
    if (ctrl && !alt && !shift && vk == 'A' && focus == m_list) {
        ListView_SetItemState(m_list, -1, LVIS_SELECTED, LVIS_SELECTED);
        RenderChrome();
        return true;
    }
    return false;
}

LRESULT CALLBACK MacFinderWindow::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* self = reinterpret_cast<MacFinderWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = reinterpret_cast<MacFinderWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->m_hwnd = hwnd;
        return TRUE;
    }
    if (!self) return DefWindowProcW(hwnd, msg, wParam, lParam);
    return self->OnMessage(msg, wParam, lParam);
}

LRESULT MacFinderWindow::OnMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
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
                if (HitTestChrome(dipX, dipY).kind == ChromeHitKind::None) {
                    return HTCAPTION;
                }
            }
            return HTCLIENT;
        }
        case WM_ACTIVATE:
            m_active = (LOWORD(wParam) != WA_INACTIVE);
            RenderChrome();
            return 0;
        case WM_DPICHANGED: {
            m_dpiScale = static_cast<float>(HIWORD(wParam)) / 96.0f;
            DiscardD2D();
            if (m_headerFont) {
                DeleteObject(m_headerFont);
                m_headerFont = nullptr;
            }
            ApplyDetailsZoom();
            MARGINS glassMargins{
                macui::DipToPx(kSidebarW, m_dpiScale), 0,
                macui::DipToPx(kTitlebarH, m_dpiScale), 0
            };
            macui::ApplyMacLiquidGlassBackdrop(m_hwnd, glassMargins);
            const auto* prc = reinterpret_cast<const RECT*>(lParam);
            SetWindowPos(m_hwnd, nullptr, prc->left, prc->top,
                         prc->right - prc->left, prc->bottom - prc->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            LayoutChildren();
            RenderChrome();
            return 0;
        }
        case WM_SIZE:
            m_previewBitmap.Reset();
            LayoutChildren();
            RenderChrome();
            return 0;
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC hdc = BeginPaint(m_hwnd, &ps);
            RenderChrome(hdc);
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
        case WM_MOUSEMOVE: {
            if (!m_trackingMouse) {
                TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, m_hwnd, 0};
                TrackMouseEvent(&tme);
                m_trackingMouse = true;
            }
            float dipX = macui::PxToDip(GET_X_LPARAM(lParam), m_dpiScale);
            float dipY = macui::PxToDip(GET_Y_LPARAM(lParam), m_dpiScale);
            ChromeHit hit = HitTestChrome(dipX, dipY);
            UpdateCursorForHit(hit);

            float newTarget = macui::IsOverTrafficLightsGroup(dipX, dipY, 20.0f) ? 1.0f : 0.0f;
            if (newTarget != m_tlHoverTarget) {
                m_tlHoverTarget = newTarget;
                SetTimer(m_hwnd, kAnimTimerId, 16, nullptr);
            }
            if (hit != m_hoverHit) {
                m_hoverHit = hit;
                RenderChrome();
            }
            return 0;
        }
        case WM_MOUSELEAVE:
            m_trackingMouse = false;
            m_tlHoverTarget = 0.0f;
            SetTimer(m_hwnd, kAnimTimerId, 16, nullptr);
            if (m_hoverHit.kind != ChromeHitKind::None) {
                m_hoverHit = {};
                RenderChrome();
            }
            return 0;
        case WM_LBUTTONUP: {
            float dipX = macui::PxToDip(GET_X_LPARAM(lParam), m_dpiScale);
            float dipY = macui::PxToDip(GET_Y_LPARAM(lParam), m_dpiScale);
            ChromeHit hit = HitTestChrome(dipX, dipY);
            switch (hit.kind) {
                case ChromeHitKind::TrafficClose: PostMessageW(m_hwnd, WM_CLOSE, 0, 0); break;
                case ChromeHitKind::TrafficMin: ShowWindow(m_hwnd, SW_MINIMIZE); break;
                case ChromeHitKind::TrafficMax: ShowWindow(m_hwnd, IsZoomed(m_hwnd) ? SW_RESTORE : SW_MAXIMIZE); break;
                case ChromeHitKind::Tab: SwitchToTab(hit.index); break;
                case ChromeHitKind::TabClose: CloseTab(hit.index); break;
                case ChromeHitKind::NewTab: AddTab(ActiveTab() ? ActiveTab()->currentPath : kPathThisPc, true); break;
                case ChromeHitKind::NavBack: NavigateBack(); break;
                case ChromeHitKind::NavForward: NavigateForward(); break;
                case ChromeHitKind::NavUp: NavigateUp(); break;
                case ChromeHitKind::NavRefresh: RefreshCurrent(L"", true); break;
                case ChromeHitKind::BreadcrumbSegment:
                    if (hit.index >= 0 && hit.index < static_cast<int>(m_breadcrumbs.size())) {
                        NavigateCurrent(m_breadcrumbs[hit.index].targetPath, true);
                    }
                    break;
                case ChromeHitKind::BreadcrumbArea: BeginAddressEdit(); break;
                case ChromeHitKind::ViewDetails: ApplyViewMode(ViewMode::Details); RenderChrome(); break;
                case ChromeHitKind::ViewGrid: ApplyViewMode(ViewMode::Grid); RenderChrome(); break;
                case ChromeHitKind::ToggleHidden:
                    if (auto* tab = ActiveTab()) {
                        tab->showHidden = !tab->showHidden;
                        RefreshCurrent();
                    }
                    break;
                case ChromeHitKind::TogglePreview:
                    m_previewMode = IsPreviewPaneVisible() ? PreviewMode::ForcedOff : PreviewMode::ForcedOn;
                    LayoutChildren();
                    RenderChrome();
                    break;
                case ChromeHitKind::SidebarPlace:
                    if (hit.index >= 0 && hit.index < static_cast<int>(m_places.size())) {
                        NavigateCurrent(m_places[hit.index].targetPath, true);
                    }
                    break;
                case ChromeHitKind::SidebarDrive:
                    if (hit.index >= 0 && hit.index < static_cast<int>(m_drives.size())) {
                        NavigateCurrent(m_drives[hit.index].root, true);
                    }
                    break;
                default:
                    break;
            }
            return 0;
        }
        case WM_MBUTTONUP: {
            float dipX = macui::PxToDip(GET_X_LPARAM(lParam), m_dpiScale);
            float dipY = macui::PxToDip(GET_Y_LPARAM(lParam), m_dpiScale);
            ChromeHit hit = HitTestChrome(dipX, dipY);
            if (hit.kind == ChromeHitKind::Tab || hit.kind == ChromeHitKind::TabClose) {
                CloseTab(hit.index);
            } else if (hit.kind == ChromeHitKind::SidebarPlace &&
                       hit.index >= 0 && hit.index < static_cast<int>(m_places.size())) {
                AddTab(m_places[hit.index].targetPath, true);
            } else if (hit.kind == ChromeHitKind::SidebarDrive &&
                       hit.index >= 0 && hit.index < static_cast<int>(m_drives.size())) {
                AddTab(m_drives[hit.index].root, true);
            }
            return 0;
        }
        case WM_MOUSEWHEEL:
            if ((GET_KEYSTATE_WPARAM(wParam) & MK_CONTROL) != 0) {
                AdjustZoom(GET_WHEEL_DELTA_WPARAM(wParam));
                return 0;
            }
            break;
        case WM_XBUTTONUP: {
            WORD xb = GET_XBUTTON_WPARAM(wParam);
            if (xb == XBUTTON1) NavigateBack();
            else if (xb == XBUTTON2) NavigateForward();
            return TRUE;
        }
        case WM_COMMAND:
            if (reinterpret_cast<HWND>(lParam) == m_searchEdit && HIWORD(wParam) == EN_CHANGE && !m_suppressSearchChange) {
                SetTimer(m_hwnd, kSearchDebounceTimerId, 90, nullptr);
            } else if (reinterpret_cast<HWND>(lParam) == m_searchEdit &&
                       (HIWORD(wParam) == EN_SETFOCUS || HIWORD(wParam) == EN_KILLFOCUS)) {
                RenderChrome();
            }
            return 0;
        case WM_TIMER:
            if (wParam == kSearchDebounceTimerId) {
                KillTimer(m_hwnd, kSearchDebounceTimerId);
                if (auto* tab = ActiveTab()) {
                    WCHAR q[256]{};
                    GetWindowTextW(m_searchEdit, q, ARRAYSIZE(q));
                    tab->searchQuery = q;
                    RebuildVisibleItems();
                    PopulateListView();
                    StartAsyncItemMediaWorker();
                    RenderChrome();
                }
            } else if (wParam == kAnimTimerId) {
                float diff = m_tlHoverTarget - m_tlHoverAnim;
                if (std::fabs(diff) <= 0.04f) {
                    m_tlHoverAnim = m_tlHoverTarget;
                    KillTimer(m_hwnd, kAnimTimerId);
                } else {
                    m_tlHoverAnim += diff * 0.28f;
                }
                RenderChrome();
            }
            return 0;
        case WM_DROPFILES: {
            POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            HandleFileDrop(reinterpret_cast<HDROP>(wParam), pt, false);
            return 0;
        }
        case WM_DEVICECHANGE:
            if (const FinderTab* tab = ActiveTab()) {
                RefreshCurrent(L"", true);
            }
            return 0;
        case WM_APP_START_DRAG_OUT: {
            auto paths = GetSelectedPaths();
            if (!paths.empty() && StartFileDragAndDrop(m_hwnd, paths)) {
                RefreshCurrent();
            }
            return 0;
        }
        case WM_APP_DIR_CHANGED:
            if (m_inContextMenu) {
                m_pendingDirRefresh = true;
            } else {
                RefreshCurrent();
            }
            return 0;
        case WM_APP_THUMBS_READY:
            if (!m_inContextMenu) ApplyCompletedThumbs();
            return 0;
        case WM_APP_PREVIEW_READY:
            if (!m_inContextMenu) ApplyCompletedPreview();
            return 0;
        case WM_NOTIFY: {
            auto* nmh = reinterpret_cast<NMHDR*>(lParam);
            if (!nmh) break;
            LRESULT hdrRes = 0;
            if (macui::HandleDarkHeaderCustomDraw(m_list, nmh, &hdrRes)) {
                return hdrRes;
            }
            if (nmh->hwndFrom != m_list) break;
            switch (nmh->code) {
                case NM_DBLCLK:
                    OpenSelection();
                    return 0;
                case LVN_BEGINDRAG:
                    // Defer: the list view must finish its own drag-start handling first.
                    PostMessageW(m_hwnd, WM_APP_START_DRAG_OUT, 0, 0);
                    return 0;
                case LVN_ITEMCHANGED:
                    if (!m_inContextMenu && (GetAsyncKeyState(VK_RBUTTON) & 0x8000) == 0) {
                        UpdatePreviewForSelection(false);
                    }
                    RenderChrome();
                    return 0;
                case LVN_COLUMNCLICK: {
                    auto* nmlv = reinterpret_cast<NMLISTVIEW*>(lParam);
                    if (auto* tab = ActiveTab()) {
                        if (tab->sortColumn == nmlv->iSubItem) {
                            tab->sortAscending = !tab->sortAscending;
                        } else {
                            tab->sortColumn = nmlv->iSubItem;
                            tab->sortAscending = true;
                        }
                        SetupListViewColumns(false);
                        RebuildVisibleItems();
                        PopulateListView();
                        StartAsyncItemMediaWorker();
                    }
                    return 0;
                }
                case LVN_BEGINLABELEDITW: {
                    const FinderTab* tab = ActiveTab();
                    if (!tab || IsVirtualThisPc(tab->currentPath) || IsVirtualRecycleBin(tab->currentPath)) {
                        return TRUE;
                    }
                    HWND edit = ListView_GetEditControl(m_list);
                    if (edit) {
                        auto* disp = reinterpret_cast<NMLVDISPINFOW*>(lParam);
                        int row = disp->item.iItem;
                        if (row >= 0 && row < static_cast<int>(tab->visibleIndices.size())) {
                            const auto& item = tab->items[tab->visibleIndices[row]];
                            if (!item.isDir) {
                                size_t dot = item.name.find_last_of(L'.');
                                if (dot != std::wstring::npos && dot > 0) {
                                    PostMessageW(edit, EM_SETSEL, 0, static_cast<LPARAM>(dot));
                                }
                            }
                        }
                    }
                    return FALSE;
                }
                case LVN_ENDLABELEDITW: {
                    auto* disp = reinterpret_cast<NMLVDISPINFOW*>(lParam);
                    const FinderTab* tab = ActiveTab();
                    if (!tab || !disp->item.pszText || !disp->item.pszText[0]) return FALSE;
                    int row = disp->item.iItem;
                    if (row < 0 || row >= static_cast<int>(tab->visibleIndices.size())) return FALSE;
                    const auto& item = tab->items[tab->visibleIndices[row]];
                    if (RenameFileOrFolder(m_hwnd, item.fullPath, disp->item.pszText)) {
                        RefreshCurrent(disp->item.pszText);
                        return TRUE;
                    }
                    return FALSE;
                }
                case LVN_GETEMPTYMARKUP: {
                    auto* em = reinterpret_cast<NMLVEMPTYMARKUP*>(lParam);
                    em->dwFlags = EMF_CENTERED;
                    const FinderTab* tab = ActiveTab();
                    PCWSTR text = (tab && !tab->searchQuery.empty())
                        ? L"\u672a\u627e\u5230\u5339\u914d\u7684\u9879\u76ee"
                        : L"\u6b64\u6587\u4ef6\u5939\u4e3a\u7a7a";
                    wcsncpy_s(em->szMarkup, text, ARRAYSIZE(em->szMarkup) - 1);
                    return TRUE;
                }
                case NM_CUSTOMDRAW: {
                    auto* cd = reinterpret_cast<NMLVCUSTOMDRAW*>(lParam);
                    if (cd->nmcd.dwDrawStage == CDDS_PREPAINT) {
                        return CDRF_NOTIFYITEMDRAW;
                    }
                    if (cd->nmcd.dwDrawStage == CDDS_ITEMPREPAINT) {
                        return CDRF_NOTIFYSUBITEMDRAW;
                    }
                    if (cd->nmcd.dwDrawStage == (CDDS_ITEMPREPAINT | CDDS_SUBITEM)) {
                        const FinderTab* tab = ActiveTab();
                        int row = static_cast<int>(cd->nmcd.dwItemSpec);
                        bool sel = (ListView_GetItemState(m_list, row, LVIS_SELECTED) & LVIS_SELECTED) != 0;
                        bool hidden = false;
                        if (tab && row >= 0 && row < static_cast<int>(tab->visibleIndices.size())) {
                            hidden = tab->items[tab->visibleIndices[row]].isHidden;
                        }
                        cd->clrTextBk = sel ? macui::kSelectionBgRef : macui::kCanvasColorRef;
                        if (cd->iSubItem == 0) {
                            cd->clrText = hidden ? macui::kTextSecondaryRef : macui::kTextPrimaryRef;
                        } else {
                            cd->clrText = macui::kTextSecondaryRef;
                        }
                        return CDRF_NEWFONT;
                    }
                    break;
                }
            }
            break;
        }
        case WM_CONTEXTMENU:
            if (reinterpret_cast<HWND>(wParam) == m_list) {
                POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
                if (pt.x == -1 && pt.y == -1) {
                    RECT lr{};
                    GetWindowRect(m_list, &lr);
                    pt = {lr.left + 40, lr.top + 40};
                }
                ShowContextMenuAt(pt);
                return 0;
            }
            break;
        case WM_DESTROY:
            m_thumbGen.fetch_add(1, std::memory_order_release);
            m_previewGen.fetch_add(1, std::memory_order_release);
            m_watcher.Stop();
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(m_hwnd, msg, wParam, lParam);
}

}  // namespace finder
