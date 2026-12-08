#include "finder_window.h"
#include "../mac_ui_theme.h"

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
constexpr float kToolbarH = 44.0f;
constexpr float kTopChromeH = kTitlebarH + kToolbarH;
constexpr float kSidebarW = 208.0f;
constexpr float kStatusH = 26.0f;

constexpr UINT_PTR kSearchDebounceTimerId = 1;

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

std::wstring FormatStatusSizeZh(uint64_t bytes) {
    return macui::FormatBytesZh(bytes);
}

}  // namespace

MacFinderWindow::~MacFinderWindow() {
    m_watcher.Stop();
    DiscardD2D();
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

    // Center comfortably on cursor monitor (~1040 x 680 DIP)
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
    int winW = std::min(workW - 40, macui::DipToPx(1040.0f, scale));
    int winH = std::min(workH - 40, macui::DipToPx(680.0f, scale));
    int x = mi.rcWork.left + (workW - winW) / 2;
    int y = mi.rcWork.top + (workH - winH) / 2;

    m_hwnd = CreateWindowExW(
        WS_EX_ACCEPTFILES,
        kFinderWndClass,
        L"\u8bbf\u8fbe - \u6587\u4ef6\u7ba1\u7406",  // 访达 - 文件管理
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
        x, y, winW, winH,
        nullptr, nullptr, hInst, this);
    if (!m_hwnd) return false;

    m_dpiScale = macui::GetWindowDpiScale(m_hwnd);
    macui::ApplyMacDarkWindowFrame(m_hwnd);
    SetWindowPos(m_hwnd, nullptr, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);

    m_places = GetSidebarPlaces();
    CreateChildControls();

    std::wstring startPath = initialPath.empty() ? std::wstring(kPathThisPc) : NormalizeDirectoryPath(initialPath);
    AddTab(startPath, true);
    if (!initialSelectName.empty()) {
        SelectItemByName(initialSelectName);
    }

    LayoutChildren();
    RenderChrome();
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

    IImageList* smallList = nullptr;
    if (SUCCEEDED(SHGetImageList(SHIL_SMALL, IID_PPV_ARGS(&smallList))) && smallList) {
        ListView_SetImageList(m_list, reinterpret_cast<HIMAGELIST>(smallList), LVSIL_SMALL);
    }
    IImageList* largeList = nullptr;
    if (SUCCEEDED(SHGetImageList(SHIL_EXTRALARGE, IID_PPV_ARGS(&largeList))) && largeList) {
        ListView_SetImageList(m_list, reinterpret_cast<HIMAGELIST>(largeList), LVSIL_NORMAL);
    }
    macui::StyleDarkListView(m_list);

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
                 reinterpret_cast<LPARAM>(L"\u641c\u7d22\u5f53\u524d\u6587\u4ef6\u5939\u2026"));  // 搜索当前文件夹…
    SetWindowLongPtrW(m_searchEdit, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
    m_origSearchProc = reinterpret_cast<WNDPROC>(
        SetWindowLongPtrW(m_searchEdit, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(SearchEditProc)));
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

void MacFinderWindow::LayoutChildren() {
    if (!m_hwnd) return;
    RECT rc{};
    GetClientRect(m_hwnd, &rc);
    float winW = macui::PxToDip(rc.right - rc.left, m_dpiScale);
    float winH = macui::PxToDip(rc.bottom - rc.top, m_dpiScale);
    ComputeGeometry(winW, winH);

    int listX = macui::DipToPx(kSidebarW + 1.0f, m_dpiScale);
    int listY = macui::DipToPx(kTopChromeH + 1.0f, m_dpiScale);
    int listW = std::max<int>(50, static_cast<int>(rc.right - rc.left) - listX);
    int listH = std::max<int>(50, static_cast<int>(rc.bottom - rc.top) - listY - macui::DipToPx(kStatusH, m_dpiScale));
    if (m_list) {
        SetWindowPos(m_list, nullptr, listX, listY, listW, listH, SWP_NOZORDER | SWP_NOACTIVATE);
    }

    if (m_searchEdit) {
        int sx = macui::DipToPx(m_searchRect.left + 26.0f, m_dpiScale);
        int sy = macui::DipToPx(m_searchRect.top + 5.0f, m_dpiScale);
        int sw = std::max(40, macui::DipToPx(m_searchRect.right - m_searchRect.left - 34.0f, m_dpiScale));
        int sh = macui::DipToPx(18.0f, m_dpiScale);
        SetWindowPos(m_searchEdit, nullptr, sx, sy, sw, sh, SWP_NOZORDER | SWP_NOACTIVATE);
    }

    if (m_addressEdit) {
        int ax = macui::DipToPx(m_pathBarRect.left + 10.0f, m_dpiScale);
        int ay = macui::DipToPx(m_pathBarRect.top + 5.0f, m_dpiScale);
        int aw = std::max(60, macui::DipToPx(m_pathBarRect.right - m_pathBarRect.left - 20.0f, m_dpiScale));
        int ah = macui::DipToPx(18.0f, m_dpiScale);
        SetWindowPos(m_addressEdit, nullptr, ax, ay, aw, ah, SWP_NOZORDER | SWP_NOACTIVATE);
    }
}

void MacFinderWindow::ComputeGeometry(float winW, float winH) {
    // 1. Tabs across titlebar
    const float tabsLeft = 88.0f;
    const float tabsRightMax = std::max(tabsLeft + 120.0f, winW - 44.0f);
    const int nTabs = static_cast<int>(m_tabs.size());
    float availW = tabsRightMax - tabsLeft;
    float tabW = nTabs > 0 ? std::clamp((availW - (nTabs - 1) * 6.0f) / nTabs, 92.0f, 184.0f) : 140.0f;

    float curX = tabsLeft;
    for (int i = 0; i < nTabs; i++) {
        m_tabs[i].tabRect = D2D1::RectF(curX, 6.0f, curX + tabW, 34.0f);
        m_tabs[i].closeRect = D2D1::RectF(curX + tabW - 22.0f, 10.0f, curX + tabW - 6.0f, 30.0f);
        curX += tabW + 6.0f;
    }
    m_newTabRect = D2D1::RectF(curX + 2.0f, 8.0f, curX + 28.0f, 32.0f);

    // 2. Toolbar
    const float tbTop = kTitlebarH + 8.0f;
    const float tbBot = tbTop + 28.0f;
    float x = 12.0f;
    m_backRect = D2D1::RectF(x, tbTop, x + 28.0f, tbBot); x += 32.0f;
    m_fwdRect = D2D1::RectF(x, tbTop, x + 28.0f, tbBot); x += 32.0f;
    m_upRect = D2D1::RectF(x, tbTop, x + 28.0f, tbBot); x += 32.0f;
    m_refreshRect = D2D1::RectF(x, tbTop, x + 28.0f, tbBot); x += 36.0f;

    const float searchW = 196.0f;
    const float hiddenW = 28.0f;
    const float viewPillW = 68.0f;
    float rightEdge = winW - 12.0f;
    m_searchRect = D2D1::RectF(rightEdge - searchW, tbTop, rightEdge, tbBot);
    rightEdge -= (searchW + 8.0f);
    m_hiddenRect = D2D1::RectF(rightEdge - hiddenW, tbTop, rightEdge, tbBot);
    rightEdge -= (hiddenW + 8.0f);
    m_viewDetailsRect = D2D1::RectF(rightEdge - viewPillW, tbTop, rightEdge - viewPillW * 0.5f, tbBot);
    m_viewGridRect = D2D1::RectF(rightEdge - viewPillW * 0.5f, tbTop, rightEdge, tbBot);
    rightEdge -= (viewPillW + 10.0f);

    m_pathBarRect = D2D1::RectF(x, tbTop, std::max(x + 80.0f, rightEdge), tbBot);

    // Build breadcrumb segments inside path bar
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

        // Measure approximate segment widths (keep trailing segments if overflow)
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
            // Drop leading non-root middle segments if overflow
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
    float sy = kTopChromeH + 12.0f + 22.0f;  // header '常用'
    m_placeRects.resize(m_places.size());
    for (size_t i = 0; i < m_places.size(); i++) {
        m_placeRects[i] = D2D1::RectF(8.0f, sy, kSidebarW - 8.0f, sy + 30.0f);
        sy += 32.0f;
    }
    sy += 12.0f + 22.0f;  // header '设备与驱动器'
    m_driveRects.resize(m_drives.size());
    for (size_t i = 0; i < m_drives.size(); i++) {
        if (sy + 42.0f > winH - kStatusH - 6.0f) {
            m_driveRects[i] = D2D1::RectF(0, 0, 0, 0);
        } else {
            m_driveRects[i] = D2D1::RectF(8.0f, sy, kSidebarW - 8.0f, sy + 40.0f);
        }
        sy += 44.0f;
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
        m_dwFactory->CreateTextFormat(macui::kFontUi, nullptr, DWRITE_FONT_WEIGHT_BOLD,
                                      DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                      10.0f, L"en-US", &m_fontGlyph10);
        if (m_fontGlyph10) {
            m_fontGlyph10->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            m_fontGlyph10->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        }
    }
    if (!m_rt && m_d2dFactory && m_hwnd) {
        RECT rc{};
        GetClientRect(m_hwnd, &rc);
        D2D1_SIZE_U sz = D2D1::SizeU(
            std::max<UINT>(1, rc.right - rc.left),
            std::max<UINT>(1, rc.bottom - rc.top));
        D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties();
        props.dpiX = 96.0f * m_dpiScale;
        props.dpiY = 96.0f * m_dpiScale;
        D2D1_HWND_RENDER_TARGET_PROPERTIES hwndProps = D2D1::HwndRenderTargetProperties(m_hwnd, sz);
        m_d2dFactory->CreateHwndRenderTarget(props, hwndProps, &m_rt);
    }
}

void MacFinderWindow::DiscardD2D() {
    m_rt.Reset();
}

void MacFinderWindow::RenderChrome() {
    if (!m_hwnd) return;
    EnsureD2D();
    if (!m_rt) return;

    RECT rc{};
    GetClientRect(m_hwnd, &rc);
    float winW = macui::PxToDip(rc.right - rc.left, m_dpiScale);
    float winH = macui::PxToDip(rc.bottom - rc.top, m_dpiScale);
    ComputeGeometry(winW, winH);

    ComPtr<ID2D1SolidColorBrush> brush;
    if (FAILED(m_rt->CreateSolidColorBrush(macui::kCanvasD2D(), &brush)) || !brush) return;

    m_rt->BeginDraw();
    m_rt->Clear(macui::kCanvasD2D());

    // Top bar (title + toolbar)
    brush->SetColor(macui::kTitlebarD2D());
    m_rt->FillRectangle(D2D1::RectF(0, 0, winW, kTopChromeH), brush.Get());

    // Left sidebar
    brush->SetColor(macui::kSidebarD2D());
    m_rt->FillRectangle(D2D1::RectF(0, kTopChromeH, kSidebarW, winH - kStatusH), brush.Get());

    // Status bar
    brush->SetColor(macui::kSidebarD2D());
    m_rt->FillRectangle(D2D1::RectF(0, winH - kStatusH, winW, winH), brush.Get());

    // Hairline borders
    brush->SetColor(macui::kBorderHairlineD2D());
    m_rt->DrawLine(D2D1::Point2F(0, kTopChromeH + 0.5f), D2D1::Point2F(winW, kTopChromeH + 0.5f), brush.Get(), 1.0f);
    m_rt->DrawLine(D2D1::Point2F(kSidebarW + 0.5f, kTopChromeH), D2D1::Point2F(kSidebarW + 0.5f, winH - kStatusH), brush.Get(), 1.0f);
    m_rt->DrawLine(D2D1::Point2F(0, winH - kStatusH - 0.5f), D2D1::Point2F(winW, winH - kStatusH - 0.5f), brush.Get(), 1.0f);

    // Traffic lights
    int hoveredLight = (m_hoverHit.kind == ChromeHitKind::TrafficClose) ? 0
        : (m_hoverHit.kind == ChromeHitKind::TrafficMin ? 1
        : (m_hoverHit.kind == ChromeHitKind::TrafficMax ? 2 : -1));
    macui::DrawTrafficLights(m_rt.Get(), m_fontGlyph10.Get(), 20.0f, m_active, hoveredLight >= 0, hoveredLight);

    // Tabs
    for (int i = 0; i < static_cast<int>(m_tabs.size()); i++) {
        const auto& t = m_tabs[i];
        bool isActiveTab = (i == m_activeTab);
        bool isHovered = (m_hoverHit.kind == ChromeHitKind::Tab && m_hoverHit.index == i) ||
                         (m_hoverHit.kind == ChromeHitKind::TabClose && m_hoverHit.index == i);

        D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(t.tabRect, 8.0f, 8.0f);
        if (isActiveTab) {
            brush->SetColor(macui::kSurfaceD2D());
            m_rt->FillRoundedRectangle(rr, brush.Get());
            brush->SetColor(macui::kBorderHairlineD2D());
            m_rt->DrawRoundedRectangle(rr, brush.Get(), 1.0f);
        } else if (isHovered) {
            brush->SetColor(macui::kHoverOverlayD2D());
            m_rt->FillRoundedRectangle(rr, brush.Get());
        }

        brush->SetColor(isActiveTab ? macui::kTextPrimaryD2D() : macui::kTextSecondaryD2D());
        D2D1_RECT_F titleRect = D2D1::RectF(t.tabRect.left + 12.0f, t.tabRect.top,
                                            t.closeRect.left - 2.0f, t.tabRect.bottom);
        m_rt->DrawTextW(t.title.c_str(), static_cast<UINT32>(t.title.size()),
                        isActiveTab ? m_fontUi12Semi.Get() : m_fontUi12.Get(), titleRect, brush.Get());

        if (m_tabs.size() > 1 && (isActiveTab || isHovered)) {
            if (m_hoverHit.kind == ChromeHitKind::TabClose && m_hoverHit.index == i) {
                brush->SetColor(macui::kHoverOverlayD2D());
                m_rt->FillRoundedRectangle(D2D1::RoundedRect(t.closeRect, 4.0f, 4.0f), brush.Get());
                brush->SetColor(macui::kTextPrimaryD2D());
            } else {
                brush->SetColor(macui::kTextMutedD2D());
            }
            m_rt->DrawTextW(L"\u00D7", 1, m_fontGlyph11.Get(), t.closeRect, brush.Get());
        }
    }

    // '+' New Tab button
    if (m_hoverHit.kind == ChromeHitKind::NewTab) {
        brush->SetColor(macui::kHoverOverlayD2D());
        m_rt->FillRoundedRectangle(D2D1::RoundedRect(m_newTabRect, 6.0f, 6.0f), brush.Get());
    }
    brush->SetColor(macui::kTextSecondaryD2D());
    m_rt->DrawTextW(L"+", 1, m_fontUi12Semi.Get(), m_newTabRect, brush.Get());

    const FinderTab* tab = ActiveTab();
    const bool canBack = tab && tab->historyIndex > 0;
    const bool canFwd = tab && tab->historyIndex + 1 < static_cast<int>(tab->history.size());
    const bool canUp = tab && !IsVirtualThisPc(tab->currentPath);

    auto drawNavBtn = [&](const D2D1_RECT_F& r, WCHAR glyph, bool enabled, ChromeHitKind hk) {
        if (enabled && m_hoverHit.kind == hk) {
            brush->SetColor(macui::kHoverOverlayD2D());
            m_rt->FillRoundedRectangle(D2D1::RoundedRect(r, 6.0f, 6.0f), brush.Get());
        }
        brush->SetColor(enabled
            ? (m_hoverHit.kind == hk ? macui::kTextPrimaryD2D() : macui::kTextSecondaryD2D())
            : macui::D2DColor(0x6D7280, 0.35f));
        m_rt->DrawTextW(&glyph, 1, m_fontGlyph14.Get(), r, brush.Get());
    };

    drawNavBtn(m_backRect, L'\uE72B', canBack, ChromeHitKind::NavBack);
    drawNavBtn(m_fwdRect, L'\uE72A', canFwd, ChromeHitKind::NavForward);
    drawNavBtn(m_upRect, L'\uE74A', canUp, ChromeHitKind::NavUp);
    drawNavBtn(m_refreshRect, L'\uE72C', true, ChromeHitKind::NavRefresh);

    // Path bar pill
    {
        D2D1_ROUNDED_RECT pr = D2D1::RoundedRect(m_pathBarRect, 8.0f, 8.0f);
        brush->SetColor(macui::kSurfaceD2D());
        m_rt->FillRoundedRectangle(pr, brush.Get());
        brush->SetColor(m_addressEditing ? macui::kAccentD2D() : macui::kBorderHairlineD2D());
        m_rt->DrawRoundedRectangle(pr, brush.Get(), 1.0f);

        if (!m_addressEditing) {
            for (size_t i = 0; i < m_breadcrumbs.size(); i++) {
                const auto& b = m_breadcrumbs[i];
                if (b.rect.right <= b.rect.left) continue;
                bool hov = (m_hoverHit.kind == ChromeHitKind::BreadcrumbSegment &&
                            m_hoverHit.index == static_cast<int>(i));
                if (hov) {
                    brush->SetColor(macui::kHoverOverlayD2D());
                    m_rt->FillRoundedRectangle(D2D1::RoundedRect(b.rect, 5.0f, 5.0f), brush.Get());
                }
                bool isLast = (i + 1 == m_breadcrumbs.size());
                brush->SetColor(isLast || hov ? macui::kTextPrimaryD2D() : macui::kTextSecondaryD2D());
                D2D1_RECT_F txtR = D2D1::RectF(b.rect.left + 5.0f, b.rect.top, b.rect.right - 5.0f, b.rect.bottom);
                m_rt->DrawTextW(b.label.c_str(), static_cast<UINT32>(b.label.size()),
                                isLast ? m_fontUi12Semi.Get() : m_fontUi12.Get(), txtR, brush.Get());

                if (i + 1 < m_breadcrumbs.size()) {
                    brush->SetColor(macui::kTextMutedD2D());
                    D2D1_RECT_F sepR = D2D1::RectF(b.rect.right, b.rect.top, b.rect.right + 10.0f, b.rect.bottom);
                    m_rt->DrawTextW(L"\u203A", 1, m_fontUi12.Get(), sepR, brush.Get());
                }
            }
        }
    }

    // View mode segmented pill (Details / Grid)
    {
        D2D1_RECT_F fullView = D2D1::RectF(m_viewDetailsRect.left, m_viewDetailsRect.top,
                                            m_viewGridRect.right, m_viewGridRect.bottom);
        brush->SetColor(macui::kSurfaceD2D());
        m_rt->FillRoundedRectangle(D2D1::RoundedRect(fullView, 7.0f, 7.0f), brush.Get());
        brush->SetColor(macui::kBorderHairlineD2D());
        m_rt->DrawRoundedRectangle(D2D1::RoundedRect(fullView, 7.0f, 7.0f), brush.Get(), 1.0f);

        ViewMode vm = tab ? tab->viewMode : ViewMode::Details;
        auto drawViewPart = [&](const D2D1_RECT_F& r, WCHAR g, bool activePart, ChromeHitKind hk) {
            if (activePart) {
                brush->SetColor(macui::kSelectionFillD2D());
                m_rt->FillRoundedRectangle(D2D1::RoundedRect(r, 6.0f, 6.0f), brush.Get());
            } else if (m_hoverHit.kind == hk) {
                brush->SetColor(macui::kHoverOverlayD2D());
                m_rt->FillRoundedRectangle(D2D1::RoundedRect(r, 6.0f, 6.0f), brush.Get());
            }
            brush->SetColor(activePart ? macui::kAccentD2D() : macui::kTextSecondaryD2D());
            m_rt->DrawTextW(&g, 1, m_fontGlyph14.Get(), r, brush.Get());
        };
        drawViewPart(m_viewDetailsRect, L'\uE8FD', vm == ViewMode::Details, ChromeHitKind::ViewDetails);
        drawViewPart(m_viewGridRect, L'\uF0E2', vm == ViewMode::Grid, ChromeHitKind::ViewGrid);
    }

    // Toggle hidden files button
    {
        bool showHid = tab && tab->showHidden;
        D2D1_ROUNDED_RECT hr = D2D1::RoundedRect(m_hiddenRect, 7.0f, 7.0f);
        brush->SetColor(showHid ? macui::kSelectionFillD2D() : macui::kSurfaceD2D());
        m_rt->FillRoundedRectangle(hr, brush.Get());
        brush->SetColor(showHid ? macui::kAccentD2D() : macui::kBorderHairlineD2D());
        m_rt->DrawRoundedRectangle(hr, brush.Get(), 1.0f);
        brush->SetColor(showHid ? macui::kAccentD2D() : macui::kTextSecondaryD2D());
        WCHAR eyeGlyph = showHid ? L'\uE7B3' : L'\uED1A';
        m_rt->DrawTextW(&eyeGlyph, 1, m_fontGlyph14.Get(), m_hiddenRect, brush.Get());
    }

    // Search box pill frame + magnifier icon
    {
        D2D1_ROUNDED_RECT sr = D2D1::RoundedRect(m_searchRect, 8.0f, 8.0f);
        brush->SetColor(macui::kSurfaceD2D());
        m_rt->FillRoundedRectangle(sr, brush.Get());
        brush->SetColor(GetFocus() == m_searchEdit ? macui::kAccentD2D() : macui::kBorderHairlineD2D());
        m_rt->DrawRoundedRectangle(sr, brush.Get(), 1.0f);

        brush->SetColor(macui::kTextMutedD2D());
        D2D1_RECT_F iconR = D2D1::RectF(m_searchRect.left + 4.0f, m_searchRect.top,
                                        m_searchRect.left + 26.0f, m_searchRect.bottom);
        WCHAR searchGlyph = L'\uE721';
        m_rt->DrawTextW(&searchGlyph, 1, m_fontGlyph11.Get(), iconR, brush.Get());
    }

    // Sidebar sections: '常用' & '设备与驱动器'
    {
        brush->SetColor(macui::kTextMutedD2D());
        m_rt->DrawTextW(L"\u5e38\u7528", 2, m_fontUi11.Get(),
                        D2D1::RectF(16.0f, kTopChromeH + 10.0f, kSidebarW - 12.0f, kTopChromeH + 30.0f),
                        brush.Get());

        std::wstring curNorm = tab ? NormalizeDirectoryPath(tab->currentPath) : L"";
        for (size_t i = 0; i < m_places.size(); i++) {
            const auto& r = m_placeRects[i];
            bool activePlace = (_wcsicmp(curNorm.c_str(), NormalizeDirectoryPath(m_places[i].targetPath).c_str()) == 0);
            bool hov = (m_hoverHit.kind == ChromeHitKind::SidebarPlace &&
                        m_hoverHit.index == static_cast<int>(i));
            if (activePlace) {
                brush->SetColor(macui::kSelectionFillD2D());
                m_rt->FillRoundedRectangle(D2D1::RoundedRect(r, 7.0f, 7.0f), brush.Get());
            } else if (hov) {
                brush->SetColor(macui::kHoverOverlayD2D());
                m_rt->FillRoundedRectangle(D2D1::RoundedRect(r, 7.0f, 7.0f), brush.Get());
            }
            brush->SetColor(activePlace ? macui::kAccentD2D() : macui::kTextSecondaryD2D());
            D2D1_RECT_F gR = D2D1::RectF(r.left + 8.0f, r.top, r.left + 28.0f, r.bottom);
            m_rt->DrawTextW(&m_places[i].iconGlyph, 1, m_fontGlyph14.Get(), gR, brush.Get());

            brush->SetColor(activePlace ? macui::kTextPrimaryD2D() : macui::kTextSecondaryD2D());
            D2D1_RECT_F tR = D2D1::RectF(r.left + 32.0f, r.top, r.right - 8.0f, r.bottom);
            m_rt->DrawTextW(m_places[i].label.c_str(), static_cast<UINT32>(m_places[i].label.size()),
                            activePlace ? m_fontUi12Semi.Get() : m_fontUi12.Get(), tR, brush.Get());
        }

        if (!m_drives.empty() && !m_placeRects.empty()) {
            float drvHdrTop = m_placeRects.back().bottom + 14.0f;
            brush->SetColor(macui::kTextMutedD2D());
            m_rt->DrawTextW(L"\u8bbe\u5907\u4e0e\u9a71\u52a8\u5668", 6, m_fontUi11.Get(),
                            D2D1::RectF(16.0f, drvHdrTop, kSidebarW - 12.0f, drvHdrTop + 20.0f),
                            brush.Get());

            for (size_t i = 0; i < m_drives.size(); i++) {
                const auto& r = m_driveRects[i];
                if (r.bottom <= r.top) continue;
                bool activeDrv = (_wcsicmp(curNorm.c_str(), NormalizeDirectoryPath(m_drives[i].root).c_str()) == 0);
                bool hov = (m_hoverHit.kind == ChromeHitKind::SidebarDrive &&
                            m_hoverHit.index == static_cast<int>(i));
                if (activeDrv) {
                    brush->SetColor(macui::kSelectionFillD2D());
                    m_rt->FillRoundedRectangle(D2D1::RoundedRect(r, 7.0f, 7.0f), brush.Get());
                } else if (hov) {
                    brush->SetColor(macui::kHoverOverlayD2D());
                    m_rt->FillRoundedRectangle(D2D1::RoundedRect(r, 7.0f, 7.0f), brush.Get());
                }

                brush->SetColor(activeDrv ? macui::kAccentD2D() : macui::kTextSecondaryD2D());
                WCHAR drvGlyph = L'\uEDA2';
                m_rt->DrawTextW(&drvGlyph, 1, m_fontGlyph14.Get(),
                                D2D1::RectF(r.left + 8.0f, r.top + 3.0f, r.left + 28.0f, r.top + 23.0f),
                                brush.Get());

                brush->SetColor(activeDrv ? macui::kTextPrimaryD2D() : macui::kTextSecondaryD2D());
                m_rt->DrawTextW(m_drives[i].displayName.c_str(),
                                static_cast<UINT32>(m_drives[i].displayName.size()),
                                activeDrv ? m_fontUi12Semi.Get() : m_fontUi12.Get(),
                                D2D1::RectF(r.left + 32.0f, r.top + 2.0f, r.right - 8.0f, r.top + 20.0f),
                                brush.Get());

                // Capacity bar + free space
                if (m_drives[i].totalBytes > 0) {
                    double usedRatio = static_cast<double>(m_drives[i].totalBytes - m_drives[i].freeBytes) /
                                       static_cast<double>(m_drives[i].totalBytes);
                    usedRatio = std::clamp(usedRatio, 0.0, 1.0);
                    D2D1_RECT_F track = D2D1::RectF(r.left + 32.0f, r.top + 25.0f, r.right - 10.0f, r.top + 28.0f);
                    brush->SetColor(macui::D2DColor(0xFFFFFF, 0.10f));
                    m_rt->FillRoundedRectangle(D2D1::RoundedRect(track, 1.5f, 1.5f), brush.Get());

                    float fillW = (track.right - track.left) * static_cast<float>(usedRatio);
                    D2D1_RECT_F fill = D2D1::RectF(track.left, track.top, track.left + std::max(3.0f, fillW), track.bottom);
                    brush->SetColor(usedRatio > 0.90 ? macui::kDangerRedD2D()
                        : (usedRatio > 0.78 ? macui::kDiskOrangeD2D() : macui::kAccentD2D()));
                    m_rt->FillRoundedRectangle(D2D1::RoundedRect(fill, 1.5f, 1.5f), brush.Get());

                    std::wstring freeText = macui::FormatBytesZh(m_drives[i].freeBytes) + L" \u53ef\u7528";
                    brush->SetColor(macui::kTextMutedD2D());
                    m_rt->DrawTextW(freeText.c_str(), static_cast<UINT32>(freeText.size()),
                                    m_fontUi11.Get(),
                                    D2D1::RectF(r.left + 32.0f, r.top + 28.0f, r.right - 8.0f, r.top + 41.0f),
                                    brush.Get());
                }
            }
        }
    }

    // Bottom status bar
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
            status += L"   |   \u5df2\u9009 " + std::to_wstring(selected.size()) + L" \u9879";
            if (anyFile || selBytes > 0) {
                status += L" (" + FormatStatusSizeZh(selBytes) + L")";
            }
        }
        if (tab && IsRealDirectoryPath(tab->currentPath)) {
            ULARGE_INTEGER freeB{};
            if (GetDiskFreeSpaceExW(tab->currentPath.c_str(), &freeB, nullptr, nullptr)) {
                status += L"   |   \u53ef\u7528\u7a7a\u95f4 " + macui::FormatBytesZh(freeB.QuadPart);
            }
        }

        brush->SetColor(macui::kTextSecondaryD2D());
        m_rt->DrawTextW(status.c_str(), static_cast<UINT32>(status.size()),
                        m_fontUi11.Get(),
                        D2D1::RectF(12.0f, winH - kStatusH, winW - 260.0f, winH),
                        brush.Get());

        std::wstring hint = L"Ctrl+F \u641c\u7d22  \u00b7  F2 \u91cd\u547d\u540d  \u00b7  \u53f3\u952e\u539f\u751f\u83dc\u5355";
        brush->SetColor(macui::kTextMutedD2D());
        m_fontUi11->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
        m_rt->DrawTextW(hint.c_str(), static_cast<UINT32>(hint.size()),
                        m_fontUi11.Get(),
                        D2D1::RectF(winW - 260.0f, winH - kStatusH, winW - 12.0f, winH),
                        brush.Get());
        m_fontUi11->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    }

    if (m_rt->EndDraw() == D2DERR_RECREATE_TARGET) {
        DiscardD2D();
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
        // Fallback: if user typed a file or URI, launch it directly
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

    RefreshCurrent(selectName);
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

void MacFinderWindow::RefreshCurrent(const std::wstring& preserveOrSelectName) {
    FinderTab* tab = ActiveTab();
    if (!tab) return;

    std::wstring toSelect = preserveOrSelectName;
    if (toSelect.empty()) {
        int focusIdx = ListView_GetNextItem(m_list, -1, LVNI_FOCUSED);
        if (focusIdx >= 0 && focusIdx < static_cast<int>(tab->visibleIndices.size())) {
            toSelect = tab->items[tab->visibleIndices[focusIdx]].name;
        }
    }

    std::vector<FinderItem> pcItems;
    std::vector<DriveInfo> drives;
    EnumerateThisPc(pcItems, drives);
    m_drives = std::move(drives);

    if (IsVirtualThisPc(tab->currentPath)) {
        tab->items = std::move(pcItems);
        m_watcher.Stop();
    } else if (IsVirtualRecycleBin(tab->currentPath)) {
        EnumerateRecycleBin(tab->items);
        m_watcher.Stop();
    } else {
        EnumerateDirectory(tab->currentPath, tab->showHidden, tab->items);
        m_watcher.Watch(m_hwnd, tab->currentPath);
    }

    SetupListViewColumns();
    RebuildVisibleItems();
    PopulateListView(toSelect);
    RenderChrome();
}

void MacFinderWindow::SetupListViewColumns() {
    if (!m_list) return;
    while (ListView_DeleteColumn(m_list, 0)) {}

    const FinderTab* tab = ActiveTab();
    const bool isPc = tab && IsVirtualThisPc(tab->currentPath);
    const bool isBin = tab && IsVirtualRecycleBin(tab->currentPath);

    struct ColSpec {
        PCWSTR title;
        int dipWidth;
        int fmt;
    };

    ColSpec cols[4]{};
    if (isPc) {
        cols[0] = {L"\u540d\u79f0", 240, LVCFMT_LEFT};          // 名称
        cols[1] = {L"\u7c7b\u578b", 130, LVCFMT_LEFT};          // 类型
        cols[2] = {L"\u603b\u5927\u5c0f", 120, LVCFMT_RIGHT};   // 总大小
        cols[3] = {L"\u53ef\u7528\u7a7a\u95f4", 220, LVCFMT_LEFT};  // 可用空间
    } else if (isBin) {
        cols[0] = {L"\u540d\u79f0", 240, LVCFMT_LEFT};          // 名称
        cols[1] = {L"\u539f\u4f4d\u7f6e", 260, LVCFMT_LEFT};    // 原位置
        cols[2] = {L"\u5220\u9664\u65e5\u671f", 150, LVCFMT_LEFT};  // 删除日期
        cols[3] = {L"\u5927\u5c0f", 100, LVCFMT_RIGHT};         // 大小
    } else {
        cols[0] = {L"\u540d\u79f0", 340, LVCFMT_LEFT};          // 名称
        cols[1] = {L"\u4fee\u6539\u65e5\u671f", 150, LVCFMT_LEFT};  // 修改日期
        cols[2] = {L"\u7c7b\u578b", 150, LVCFMT_LEFT};          // 类型
        cols[3] = {L"\u5927\u5c0f", 110, LVCFMT_RIGHT};         // 大小
    }

    HWND hdr = ListView_GetHeader(m_list);
    for (int i = 0; i < 4; i++) {
        LVCOLUMNW lvc{};
        lvc.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT | LVCF_SUBITEM;
        lvc.fmt = cols[i].fmt;
        lvc.cx = macui::DipToPx(static_cast<float>(cols[i].dipWidth), m_dpiScale);
        lvc.pszText = const_cast<LPWSTR>(cols[i].title);
        lvc.iSubItem = i;
        ListView_InsertColumn(m_list, i, &lvc);

        if (hdr && tab && tab->sortColumn == i) {
            HDITEMW hdi{};
            hdi.mask = HDI_FORMAT;
            if (Header_GetItem(hdr, i, &hdi)) {
                hdi.fmt &= ~(HDF_SORTUP | HDF_SORTDOWN);
                hdi.fmt |= tab->sortAscending ? HDF_SORTUP : HDF_SORTDOWN;
                Header_SetItem(hdr, i, &hdi);
            }
        }
    }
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
            return a.isDir;  // Always folders before files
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

    const bool isPc = IsVirtualThisPc(tab->currentPath);
    const bool isBin = IsVirtualRecycleBin(tab->currentPath);

    for (int row = 0; row < static_cast<int>(tab->visibleIndices.size()); row++) {
        const FinderItem& item = tab->items[tab->visibleIndices[row]];
        LVITEMW lvi{};
        lvi.mask = LVIF_TEXT | LVIF_IMAGE | LVIF_PARAM;
        lvi.iItem = row;
        lvi.pszText = const_cast<LPWSTR>(item.name.c_str());
        lvi.iImage = item.iconIndex;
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
    if (tab) tab->viewMode = mode;
    if (!m_list) return;
    DWORD lvView = (mode == ViewMode::Grid) ? LV_VIEW_ICON : LV_VIEW_DETAILS;
    SendMessageW(m_list, LVM_SETVIEW, lvView, 0);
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
        ShowNativeShellContextMenu(m_hwnd, kPathRecycleBin, sel, pt, &m_activeMenu2, &m_activeMenu3);
        RefreshCurrent();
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

void MacFinderWindow::ShowSelectionProperties() {
    auto sel = GetSelectedItems();
    if (sel.empty()) return;
    ShowItemProperties(m_hwnd, sel.front().fullPath);
}

void MacFinderWindow::ShowContextMenuAt(POINT screenPt) {
    const FinderTab* tab = ActiveTab();
    if (!tab) return;
    auto sel = GetSelectedItems();
    if (!sel.empty()) {
        ShowNativeShellContextMenu(m_hwnd, tab->currentPath, sel, screenPt, &m_activeMenu2, &m_activeMenu3);
        RefreshCurrent();
    } else {
        ShowEmptyAreaMenuAt(screenPt);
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
        AppendMenuW(hMenu, MF_STRING, kCmdNewFolder, L"\u65b0\u5efa\u6587\u4ef6\u5939");  // 新建文件夹
        AppendMenuW(hMenu, MF_STRING, kCmdNewTextFile, L"\u65b0\u5efa\u6587\u672c\u6587\u6863");  // 新建文本文档
        AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
        UINT pasteFlags = HasClipboardFiles() ? MF_STRING : (MF_STRING | MF_GRAYED);
        AppendMenuW(hMenu, pasteFlags, kCmdPaste, L"\u7c98\u8d34");  // 粘贴
        AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
    } else if (isBin) {
        AppendMenuW(hMenu, tab->items.empty() ? (MF_STRING | MF_GRAYED) : MF_STRING,
                    kCmdEmptyRecycleBin, L"\u6e05\u7a7a\u56de\u6536\u7ad9");  // 清空回收站
        AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
    }

    AppendMenuW(hMenu, MF_STRING, kCmdRefresh, L"\u5237\u65b0 (F5)");  // 刷新 (F5)
    AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(hMenu, MF_STRING | (tab->viewMode == ViewMode::Details ? MF_CHECKED : 0),
                kCmdViewDetails, L"\u8be6\u7ec6\u4fe1\u606f\u89c6\u56fe");  // 详细信息视图
    AppendMenuW(hMenu, MF_STRING | (tab->viewMode == ViewMode::Grid ? MF_CHECKED : 0),
                kCmdViewGrid, L"\u5927\u56fe\u6807\u89c6\u56fe");  // 大图标视图
    AppendMenuW(hMenu, MF_STRING | (tab->showHidden ? MF_CHECKED : 0),
                kCmdToggleHidden, L"\u663e\u793a\u9690\u85cf\u9879\u76ee (Ctrl+H)");  // 显示隐藏项目
    AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
    if (realDir) {
        AppendMenuW(hMenu, MF_STRING, kCmdOpenTerminal, L"\u5728\u6b64\u5904\u6253\u5f00\u7ec8\u7aef");  // 在此处打开终端
    }
    AppendMenuW(hMenu, MF_STRING, kCmdOpenExplorer, L"\u5728 Windows \u8d44\u6e90\u7ba1\u7406\u5668\u4e2d\u6253\u5f00");

    UINT cmd = TrackPopupMenuEx(hMenu, TPM_RETURNCMD | TPM_RIGHTBUTTON,
                                screenPt.x, screenPt.y, m_hwnd, nullptr);
    DestroyMenu(hMenu);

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
        RefreshCurrent();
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

    if (inTextEdit) {
        return false;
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
    // Forward menu owner-draw / submenu expansion messages to native IContextMenu2/3
    if (m_activeMenu3) {
        if (msg == WM_INITMENUPOPUP || msg == WM_DRAWITEM ||
            msg == WM_MEASUREITEM || msg == WM_MENUCHAR) {
            LRESULT res = 0;
            if (SUCCEEDED(m_activeMenu3->HandleMenuMsg2(msg, wParam, lParam, &res))) {
                return (msg == WM_MENUCHAR) ? res : (msg == WM_INITMENUPOPUP ? 0 : TRUE);
            }
        }
    } else if (m_activeMenu2) {
        if (msg == WM_INITMENUPOPUP || msg == WM_DRAWITEM || msg == WM_MEASUREITEM) {
            if (SUCCEEDED(m_activeMenu2->HandleMenuMsg(msg, wParam, lParam))) {
                return (msg == WM_INITMENUPOPUP ? 0 : TRUE);
            }
        }
    }

    switch (msg) {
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
                auto hit = HitTestChrome(dipX, dipY);
                if (hit.kind == ChromeHitKind::None) {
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
            const auto* prc = reinterpret_cast<const RECT*>(lParam);
            SetWindowPos(m_hwnd, nullptr, prc->left, prc->top,
                         prc->right - prc->left, prc->bottom - prc->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            LayoutChildren();
            RenderChrome();
            return 0;
        }
        case WM_SIZE:
            if (m_rt) {
                RECT rc{};
                GetClientRect(m_hwnd, &rc);
                m_rt->Resize(D2D1::SizeU(
                    std::max<UINT>(1, rc.right - rc.left),
                    std::max<UINT>(1, rc.bottom - rc.top)));
            }
            LayoutChildren();
            RenderChrome();
            return 0;
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            BeginPaint(m_hwnd, &ps);
            RenderChrome();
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
            if (hit != m_hoverHit) {
                m_hoverHit = hit;
                RenderChrome();
            }
            return 0;
        }
        case WM_MOUSELEAVE:
            m_trackingMouse = false;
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
                case ChromeHitKind::TrafficClose:
                    PostMessageW(m_hwnd, WM_CLOSE, 0, 0);
                    break;
                case ChromeHitKind::TrafficMin:
                    ShowWindow(m_hwnd, SW_MINIMIZE);
                    break;
                case ChromeHitKind::TrafficMax:
                    ShowWindow(m_hwnd, IsZoomed(m_hwnd) ? SW_RESTORE : SW_MAXIMIZE);
                    break;
                case ChromeHitKind::Tab:
                    SwitchToTab(hit.index);
                    break;
                case ChromeHitKind::TabClose:
                    CloseTab(hit.index);
                    break;
                case ChromeHitKind::NewTab:
                    AddTab(ActiveTab() ? ActiveTab()->currentPath : kPathThisPc, true);
                    break;
                case ChromeHitKind::NavBack:
                    NavigateBack();
                    break;
                case ChromeHitKind::NavForward:
                    NavigateForward();
                    break;
                case ChromeHitKind::NavUp:
                    NavigateUp();
                    break;
                case ChromeHitKind::NavRefresh:
                    RefreshCurrent();
                    break;
                case ChromeHitKind::BreadcrumbSegment:
                    if (hit.index >= 0 && hit.index < static_cast<int>(m_breadcrumbs.size())) {
                        NavigateCurrent(m_breadcrumbs[hit.index].targetPath, true);
                    }
                    break;
                case ChromeHitKind::BreadcrumbArea:
                    BeginAddressEdit();
                    break;
                case ChromeHitKind::ViewDetails:
                    ApplyViewMode(ViewMode::Details);
                    RenderChrome();
                    break;
                case ChromeHitKind::ViewGrid:
                    ApplyViewMode(ViewMode::Grid);
                    RenderChrome();
                    break;
                case ChromeHitKind::ToggleHidden:
                    if (auto* tab = ActiveTab()) {
                        tab->showHidden = !tab->showHidden;
                        RefreshCurrent();
                    }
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
                    RenderChrome();
                }
            }
            return 0;
        case WM_DROPFILES: {
            HDROP hDrop = reinterpret_cast<HDROP>(wParam);
            const FinderTab* tab = ActiveTab();
            if (tab && IsRealDirectoryPath(tab->currentPath)) {
                std::vector<std::wstring> paths;
                UINT cnt = DragQueryFileW(hDrop, 0xFFFFFFFF, nullptr, 0);
                for (UINT i = 0; i < cnt; i++) {
                    UINT len = DragQueryFileW(hDrop, i, nullptr, 0);
                    if (len > 0) {
                        std::wstring p(len, L'\0');
                        DragQueryFileW(hDrop, i, p.data(), len + 1);
                        paths.push_back(std::move(p));
                    }
                }
                bool move = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
                if (!paths.empty() && CopyFilesToFolder(m_hwnd, paths, tab->currentPath, move)) {
                    RefreshCurrent();
                }
            }
            DragFinish(hDrop);
            return 0;
        }
        case WM_APP_DIR_CHANGED:
            RefreshCurrent();
            return 0;
        case WM_NOTIFY: {
            auto* nmh = reinterpret_cast<NMHDR*>(lParam);
            if (!nmh || nmh->hwndFrom != m_list) break;
            switch (nmh->code) {
                case NM_DBLCLK:
                    OpenSelection();
                    return 0;
                case NM_RCLICK: {
                    POINT pt{};
                    GetCursorPos(&pt);
                    ShowContextMenuAt(pt);
                    return 0;
                }
                case LVN_ITEMCHANGED:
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
                        SetupListViewColumns();
                        RebuildVisibleItems();
                        PopulateListView();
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
                        ? L"\u672a\u627e\u5230\u5339\u914d\u7684\u9879\u76ee"   // 未找到匹配的项目
                        : L"\u6b64\u6587\u4ef6\u5939\u4e3a\u7a7a";             // 此文件夹为空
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
            m_watcher.Stop();
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(m_hwnd, msg, wParam, lParam);
}

}  // namespace finder
