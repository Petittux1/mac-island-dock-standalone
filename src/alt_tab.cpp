#include "alt_tab.h"

#include <shellapi.h>
#include <algorithm>
#include <cmath>

namespace {

constexpr UINT_PTR kAltTabClipTimerId = 1;
constexpr DWORD kDwmapiWindowCornerPref = 33;  // DWMWA_WINDOW_CORNER_PREFERENCE
constexpr DWORD kDwmwcpRound = 2;

std::wstring GetExePathByPid(DWORD pid) {
    if (!pid) return {};
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return {};
    WCHAR buf[MAX_PATH * 2]{};
    DWORD len = ARRAYSIZE(buf);
    std::wstring res;
    if (QueryFullProcessImageNameW(h, 0, buf, &len)) {
        res.assign(buf, len);
    }
    CloseHandle(h);
    return res;
}

bool IsAltTabCandidate(HWND hwnd, HWND selfHwnd) {
    if (!hwnd || hwnd == selfHwnd || !IsWindowVisible(hwnd)) return false;
    if (GetAncestor(hwnd, GA_ROOT) != hwnd) return false;

    LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if (ex & WS_EX_NOACTIVATE) {
        if (!(ex & WS_EX_APPWINDOW)) return false;
    }
    if ((ex & WS_EX_TOOLWINDOW) && !(ex & WS_EX_APPWINDOW)) return false;
    if (GetWindow(hwnd, GW_OWNER) && !(ex & WS_EX_APPWINDOW)) return false;

    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0) {
        return false;
    }

    WCHAR cls[96]{};
    GetClassNameW(hwnd, cls, ARRAYSIZE(cls));
    if (_wcsicmp(cls, L"Progman") == 0 ||
        _wcsicmp(cls, L"WorkerW") == 0 ||
        _wcsicmp(cls, L"Shell_TrayWnd") == 0 ||
        _wcsicmp(cls, L"Shell_SecondaryTrayWnd") == 0 ||
        _wcsicmp(cls, L"Windows.UI.Core.CoreWindow") == 0 ||
        wcsncmp(cls, L"MacIslandDock", 13) == 0 ||
        wcsncmp(cls, L"WindhawkMacIslandDock", 21) == 0) {
        return false;
    }

    if (GetWindowTextLengthW(hwnd) <= 0) return false;
    RECT rc{};
    if (!GetWindowRect(hwnd, &rc) || (rc.right - rc.left) <= 0 || (rc.bottom - rc.top) <= 0) {
        return false;
    }
    return true;
}

HICON CopyWindowIcon(HWND hwnd, int pxSize) {
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    std::wstring exe = GetExePathByPid(pid);
    if (!exe.empty()) {
        // Ignore generic host wrappers so each UWP/host app keeps its window icon
        const WCHAR* slash = wcsrchr(exe.c_str(), L'\\');
        const WCHAR* fname = slash ? slash + 1 : exe.c_str();
        if (_wcsicmp(fname, L"ApplicationFrameHost.exe") != 0 &&
            _wcsicmp(fname, L"rundll32.exe") != 0) {
            HICON hIcon = nullptr;
            UINT id = 0;
            if (PrivateExtractIconsW(exe.c_str(), 0, pxSize, pxSize, &hIcon, &id, 1, LR_LOADFROMFILE) > 0 && hIcon) {
                return hIcon;
            }
        }
    }
    HICON h = reinterpret_cast<HICON>(SendMessageW(hwnd, WM_GETICON, ICON_BIG, 0));
    if (!h) h = reinterpret_cast<HICON>(GetClassLongPtrW(hwnd, GCLP_HICON));
    if (!h) h = reinterpret_cast<HICON>(SendMessageW(hwnd, WM_GETICON, ICON_SMALL2, 0));
    if (!h) h = reinterpret_cast<HICON>(GetClassLongPtrW(hwnd, GCLP_HICONSM));
    if (h) return CopyIcon(h);
    return CopyIcon(LoadIconW(nullptr, IDI_APPLICATION));
}

}  // namespace

AltTabSwitcher::~AltTabSwitcher() {
    Shutdown();
}

int AltTabSwitcher::Sc(int dip) const {
    return std::max(1, static_cast<int>(std::lround(dip * m_dpiScale)));
}

bool AltTabSwitcher::Init(std::atomic<bool>* switchingFlag) {
    m_switchingFlag = switchingFlag;
    HINSTANCE hInst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"MacIslandDock_AltTab";
    RegisterClassExW(&wc);

    m_hwnd = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        L"MacIslandDock_AltTab", L"", WS_POPUP,
        0, 0, 100, 100, nullptr, nullptr, hInst, this);
    if (!m_hwnd) return false;

    DWORD corner = kDwmwcpRound;
    DwmSetWindowAttribute(m_hwnd, kDwmapiWindowCornerPref, &corner, sizeof(corner));
    return true;
}

void AltTabSwitcher::Shutdown() {
    Commit(true);
    if (m_font) {
        DeleteObject(m_font);
        m_font = nullptr;
    }
    if (m_hwnd) {
        DestroyWindow(m_hwnd);
        m_hwnd = nullptr;
    }
}

void AltTabSwitcher::ClearEntries() {
    UnregisterThumbs();
    for (auto& e : m_entries) {
        if (e.icon) {
            DestroyIcon(e.icon);
            e.icon = nullptr;
        }
    }
    m_entries.clear();
}

void AltTabSwitcher::UnregisterThumbs() {
    for (auto& e : m_entries) {
        if (e.thumb) {
            DwmUnregisterThumbnail(e.thumb);
            e.thumb = nullptr;
        }
    }
}

void AltTabSwitcher::CollectWindows() {
    ClearEntries();
    struct Ctx {
        HWND self;
        std::vector<Entry>* out;
    } ctx{m_hwnd, &m_entries};

    EnumWindows([](HWND hwnd, LPARAM lp) -> BOOL {
        auto* c = reinterpret_cast<Ctx*>(lp);
        if (!IsAltTabCandidate(hwnd, c->self)) return TRUE;
        WCHAR buf[256]{};
        GetWindowTextW(hwnd, buf, ARRAYSIZE(buf));
        Entry e;
        e.hwnd = hwnd;
        e.title = buf;
        e.iconic = IsIconic(hwnd) != 0;
        c->out->push_back(std::move(e));
        return TRUE;
    }, reinterpret_cast<LPARAM>(&ctx));

    // Order matches Z-order (active first); put minimized windows after active/open ones
    std::stable_sort(m_entries.begin(), m_entries.end(),
                     [](const Entry& a, const Entry& b) { return !a.iconic && b.iconic; });
}

RECT AltTabSwitcher::CloseButtonRect(const RECT& cardRc) const {
    int s = Sc(20);
    int m = Sc(6);
    return RECT{cardRc.right - s - m, cardRc.top + m, cardRc.right - m, cardRc.top + m + s};
}

void AltTabSwitcher::LayoutAndRegister() {
    if (!m_hwnd || m_entries.empty()) return;

    HMONITOR mon = nullptr;
    if (HWND fg = GetForegroundWindow(); fg && fg != m_hwnd) {
        mon = MonitorFromWindow(fg, MONITOR_DEFAULTTONEAREST);
    }
    if (!mon) {
        POINT pt{};
        GetCursorPos(&pt);
        mon = MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY);
    }

    MONITORINFO mi{sizeof(mi)};
    if (!GetMonitorInfoW(mon, &mi)) return;

    UINT dpi = GetDpiForWindow(m_hwnd);
    m_dpiScale = dpi ? dpi / 96.0f : 1.0f;

    if (m_font) {
        DeleteObject(m_font);
        m_font = nullptr;
    }
    m_font = CreateFontW(-Sc(13), 0, 0, 0, FW_MEDIUM, FALSE, FALSE, FALSE,
                         DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                         CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");

    int monW = mi.rcMonitor.right - mi.rcMonitor.left;
    int monH = mi.rcMonitor.bottom - mi.rcMonitor.top;
    int pad = Sc(16);
    int gap = Sc(12);
    int maxAw = static_cast<int>(monW * 0.88) - pad * 2;
    int maxAh = static_cast<int>(monH * 0.78) - pad * 2;
    int baseCw = Sc(240);
    int baseCh = Sc(170);

    size_t n = m_entries.size();
    float s = 1.0f;
    int cw = baseCw, ch = baseCh;
    size_t rows = 1, cols = n;
    for (;;) {
        cw = std::max(1, static_cast<int>(baseCw * s));
        ch = std::max(1, static_cast<int>(baseCh * s));
        size_t fit = static_cast<size_t>(std::max(1, (maxAw + gap) / (cw + gap)));
        rows = (n + fit - 1) / fit;
        int needH = static_cast<int>(rows) * (ch + gap) - gap;
        if (needH <= maxAh || s < 0.35f) {
            cols = (n + rows - 1) / rows;
            break;
        }
        s *= 0.9f;
    }

    int gridW = static_cast<int>(cols) * (cw + gap) - gap;
    int gridH = static_cast<int>(rows) * (ch + gap) - gap;
    m_winW = gridW + pad * 2;
    m_winH = gridH + pad * 2;

    int winX = mi.rcMonitor.left + (monW - m_winW) / 2;
    int winY = mi.rcMonitor.top + (monH - m_winH) / 2;

    for (size_t i = 0; i < n; i++) {
        size_t r = i / cols;
        size_t c = i % cols;
        size_t rowCount = std::min(cols, n - r * cols);
        int rowW = static_cast<int>(rowCount) * (cw + gap) - gap;
        int x0 = pad + (gridW - rowW) / 2;
        int x = x0 + static_cast<int>(c) * (cw + gap);
        int y = pad + static_cast<int>(r) * (ch + gap);
        m_entries[i].cardRc = RECT{x, y, x + cw, y + ch};
        if (!m_entries[i].icon) {
            m_entries[i].icon = CopyWindowIcon(m_entries[i].hwnd, Sc(40));
        }
    }

    HRGN rgn = CreateRoundRectRgn(0, 0, m_winW + 1, m_winH + 1, Sc(16), Sc(16));
    SetWindowRgn(m_hwnd, rgn, TRUE);

    // Temporarily clear WS_EX_NOACTIVATE so fullscreen games release ClipCursor on SetForegroundWindow
    LONG_PTR ex = GetWindowLongPtrW(m_hwnd, GWL_EXSTYLE);
    SetWindowLongPtrW(m_hwnd, GWL_EXSTYLE, ex & ~WS_EX_NOACTIVATE);
    SetWindowPos(m_hwnd, HWND_TOPMOST, winX, winY, m_winW, m_winH, SWP_SHOWWINDOW);
    SetForegroundWindow(m_hwnd);
    ClipCursor(nullptr);

    UnregisterThumbs();
    int titleH = Sc(30);
    int innerPad = Sc(8);
    for (auto& e : m_entries) {
        if (e.iconic) continue;
        HTHUMBNAIL th = nullptr;
        if (FAILED(DwmRegisterThumbnail(m_hwnd, e.hwnd, &th)) || !th) continue;
        SIZE src{};
        DwmQueryThumbnailSourceSize(th, &src);
        RECT area{e.cardRc.left + innerPad, e.cardRc.top + titleH,
                  e.cardRc.right - innerPad, e.cardRc.bottom - innerPad};
        int aw = std::max(1, static_cast<int>(area.right - area.left));
        int ah = std::max(1, static_cast<int>(area.bottom - area.top));
        double k = (src.cx > 0 && src.cy > 0)
                       ? std::min({static_cast<double>(aw) / src.cx, static_cast<double>(ah) / src.cy, 1.0})
                       : 1.0;
        int dw = std::max(1, static_cast<int>(std::lround(src.cx * k)));
        int dh = std::max(1, static_cast<int>(std::lround(src.cy * k)));
        int dx = area.left + (aw - dw) / 2;
        int dy = area.top + (ah - dh) / 2;

        DWM_THUMBNAIL_PROPERTIES props{};
        props.dwFlags = DWM_TNP_RECTDESTINATION | DWM_TNP_VISIBLE | DWM_TNP_SOURCECLIENTAREAONLY;
        props.rcDestination = RECT{dx, dy, dx + dw, dy + dh};
        props.fVisible = TRUE;
        props.fSourceClientAreaOnly = FALSE;
        DwmUpdateThumbnailProperties(th, &props);
        e.thumb = th;
    }

    InvalidateRect(m_hwnd, nullptr, FALSE);
}

void AltTabSwitcher::Step(bool backwards) {
    if (!m_hwnd) return;
    if (!m_open) {
        CollectWindows();
        if (m_entries.empty()) {
            if (m_switchingFlag) m_switchingFlag->store(false, std::memory_order_release);
            return;
        }
        m_open = true;
        m_hoverArmed = false;
        GetCursorPos(&m_openCursor);
        m_sel = m_entries.size() > 1 ? (backwards ? m_entries.size() - 1 : 1) : 0;
        if (m_switchingFlag) m_switchingFlag->store(true, std::memory_order_release);
        LayoutAndRegister();
        SetTimer(m_hwnd, kAltTabClipTimerId, 25, nullptr);
    } else if (!m_entries.empty()) {
        size_t n = m_entries.size();
        m_sel = backwards ? (m_sel == 0 ? n - 1 : m_sel - 1) : ((m_sel + 1) % n);
        InvalidateRect(m_hwnd, nullptr, FALSE);
    }
}

void AltTabSwitcher::Commit(bool cancel) {
    if (!m_open) {
        if (m_switchingFlag) m_switchingFlag->store(false, std::memory_order_release);
        return;
    }
    HWND target = (!cancel && m_sel < m_entries.size()) ? m_entries[m_sel].hwnd : nullptr;
    m_open = false;
    if (m_switchingFlag) m_switchingFlag->store(false, std::memory_order_release);

    if (m_hwnd) {
        KillTimer(m_hwnd, kAltTabClipTimerId);
        ShowWindow(m_hwnd, SW_HIDE);
        LONG_PTR ex = GetWindowLongPtrW(m_hwnd, GWL_EXSTYLE);
        SetWindowLongPtrW(m_hwnd, GWL_EXSTYLE, ex | WS_EX_NOACTIVATE);
    }
    ClearEntries();

    if (target && IsWindow(target)) {
        DWORD pid = 0;
        GetWindowThreadProcessId(target, &pid);
        AllowSetForegroundWindow(pid ? pid : ASFW_ANY);
        if (IsIconic(target)) {
            ShowWindowAsync(target, SW_RESTORE);
        }
        SetForegroundWindow(target);
    }
}

void AltTabSwitcher::CloseCardAt(size_t idx) {
    if (idx >= m_entries.size()) return;
    HWND target = m_entries[idx].hwnd;
    if (target && IsWindow(target)) {
        PostMessageW(target, WM_CLOSE, 0, 0);
    }
    if (m_entries[idx].thumb) DwmUnregisterThumbnail(m_entries[idx].thumb);
    if (m_entries[idx].icon) DestroyIcon(m_entries[idx].icon);
    m_entries.erase(m_entries.begin() + static_cast<ptrdiff_t>(idx));
    if (m_entries.empty()) {
        Commit(true);
        return;
    }
    if (m_sel >= m_entries.size()) m_sel = m_entries.size() - 1;
    LayoutAndRegister();
}

void AltTabSwitcher::CloseSelected() {
    if (m_open && m_sel < m_entries.size()) {
        CloseCardAt(m_sel);
    }
}

int AltTabSwitcher::HitTestCard(int x, int y) const {
    POINT pt{x, y};
    for (size_t i = 0; i < m_entries.size(); i++) {
        if (PtInRect(&m_entries[i].cardRc, pt)) return static_cast<int>(i);
    }
    return -1;
}

void AltTabSwitcher::Paint(HDC hdc) {
    if (m_winW <= 0 || m_winH <= 0) return;

    HDC mem = CreateCompatibleDC(hdc);
    HBITMAP bmp = CreateCompatibleBitmap(hdc, m_winW, m_winH);
    HGDIOBJ oldBmp = SelectObject(mem, bmp);

    RECT bgRc{0, 0, m_winW, m_winH};
    HBRUSH panelBr = CreateSolidBrush(RGB(22, 24, 30));
    FillRect(mem, &bgRc, panelBr);
    DeleteObject(panelBr);

    SetBkMode(mem, TRANSPARENT);
    HGDIOBJ oldFont = m_font ? SelectObject(mem, m_font) : nullptr;

    HBRUSH cardBr = CreateSolidBrush(RGB(34, 37, 46));
    HBRUSH selCardBr = CreateSolidBrush(RGB(44, 52, 70));
    HPEN normPen = CreatePen(PS_SOLID, 1, RGB(60, 64, 78));
    HPEN selPen = CreatePen(PS_SOLID, std::max(2, Sc(2)), RGB(88, 166, 255));
    HBRUSH closeBr = CreateSolidBrush(RGB(68, 72, 86));

    int titleH = Sc(30);
    int smallIcon = Sc(16);
    int bigIcon = Sc(44);
    int rad = Sc(10);

    for (size_t i = 0; i < m_entries.size(); i++) {
        const auto& e = m_entries[i];
        bool isSel = (i == m_sel);
        HGDIOBJ oldBr = SelectObject(mem, isSel ? selCardBr : cardBr);
        HGDIOBJ oldPen = SelectObject(mem, isSel ? selPen : normPen);
        RoundRect(mem, e.cardRc.left, e.cardRc.top, e.cardRc.right, e.cardRc.bottom, rad, rad);
        SelectObject(mem, oldBr);
        SelectObject(mem, oldPen);

        if (e.icon) {
            DrawIconEx(mem, e.cardRc.left + Sc(8), e.cardRc.top + (titleH - smallIcon) / 2,
                       e.icon, smallIcon, smallIcon, 0, nullptr, DI_NORMAL);
        }

        RECT closeRc = CloseButtonRect(e.cardRc);
        RECT textRc{e.cardRc.left + Sc(30), e.cardRc.top + Sc(2),
                    closeRc.left - Sc(4), e.cardRc.top + titleH};
        SetTextColor(mem, isSel ? RGB(248, 250, 255) : RGB(214, 219, 230));
        DrawTextW(mem, e.title.c_str(), -1, &textRc,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

        if (isSel) {
            HGDIOBJ cbOld = SelectObject(mem, closeBr);
            HGDIOBJ cpOld = SelectObject(mem, GetStockObject(NULL_PEN));
            RoundRect(mem, closeRc.left, closeRc.top, closeRc.right, closeRc.bottom, Sc(5), Sc(5));
            SelectObject(mem, cbOld);
            SelectObject(mem, cpOld);
            SetTextColor(mem, RGB(220, 225, 235));
            DrawTextW(mem, L"×", -1, &closeRc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }

        if (e.iconic && e.icon) {
            int cx = (e.cardRc.left + e.cardRc.right - bigIcon) / 2;
            int cy = e.cardRc.top + titleH + ((e.cardRc.bottom - e.cardRc.top - titleH) - bigIcon) / 2;
            DrawIconEx(mem, cx, cy, e.icon, bigIcon, bigIcon, 0, nullptr, DI_NORMAL);
        }
    }

    DeleteObject(closeBr);
    DeleteObject(selPen);
    DeleteObject(normPen);
    DeleteObject(selCardBr);
    DeleteObject(cardBr);
    if (oldFont) SelectObject(mem, oldFont);

    BitBlt(hdc, 0, 0, m_winW, m_winH, mem, 0, 0, SRCCOPY);
    SelectObject(mem, oldBmp);
    DeleteObject(bmp);
    DeleteDC(mem);
}

LRESULT CALLBACK AltTabSwitcher::WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* self = reinterpret_cast<AltTabSwitcher*>(GetWindowLongPtrW(hWnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = reinterpret_cast<AltTabSwitcher*>(cs->lpCreateParams);
        SetWindowLongPtrW(hWnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        return TRUE;
    }
    if (!self) return DefWindowProcW(hWnd, msg, wParam, lParam);

    switch (msg) {
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC hdc = BeginPaint(hWnd, &ps);
            self->Paint(hdc);
            EndPaint(hWnd, &ps);
            return 0;
        }
        case WM_TIMER:
            if (wParam == kAltTabClipTimerId) {
                ClipCursor(nullptr);
                return 0;
            }
            break;
        case WM_MOUSEMOVE: {
            if (!self->m_open) return 0;
            if (!self->m_hoverArmed) {
                POINT cur{};
                GetCursorPos(&cur);
                if (std::abs(cur.x - self->m_openCursor.x) <= 4 &&
                    std::abs(cur.y - self->m_openCursor.y) <= 4) {
                    return 0;
                }
                self->m_hoverArmed = true;
            }
            int idx = self->HitTestCard(static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam)));
            if (idx >= 0 && static_cast<size_t>(idx) != self->m_sel) {
                self->m_sel = static_cast<size_t>(idx);
                InvalidateRect(hWnd, nullptr, FALSE);
            }
            return 0;
        }
        case WM_LBUTTONUP: {
            if (!self->m_open) return 0;
            int x = static_cast<short>(LOWORD(lParam));
            int y = static_cast<short>(HIWORD(lParam));
            int idx = self->HitTestCard(x, y);
            if (idx < 0) return 0;
            POINT pt{x, y};
            RECT cr = self->CloseButtonRect(self->m_entries[idx].cardRc);
            if (PtInRect(&cr, pt)) {
                self->CloseCardAt(static_cast<size_t>(idx));
            } else {
                self->m_sel = static_cast<size_t>(idx);
                self->Commit(false);
            }
            return 0;
        }
        case WM_MBUTTONUP: {
            if (!self->m_open) return 0;
            int idx = self->HitTestCard(static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam)));
            if (idx >= 0) self->CloseCardAt(static_cast<size_t>(idx));
            return 0;
        }
        case WM_MOUSEWHEEL: {
            if (!self->m_open) return 0;
            short delta = GET_WHEEL_DELTA_WPARAM(wParam);
            self->Step(delta > 0);
            return 0;
        }
        case WM_KILLFOCUS:
            if (self->m_open) {
                self->Commit(true);
            }
            return 0;
    }
    return DefWindowProcW(hWnd, msg, wParam, lParam);
}
