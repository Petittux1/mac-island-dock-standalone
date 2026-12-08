#include "run_dialog.h"

#include <d2d1.h>
#include <dwrite.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cwctype>
#include <fstream>
#include <thread>

using Microsoft::WRL::ComPtr;

namespace {

constexpr PCWSTR kRunWndClass = L"MacIslandDock_RunDialog";

struct KnownRunCmd {
    PCWSTR cmd;
    PCWSTR desc;
};

constexpr KnownRunCmd kKnownCommands[] = {
    {L"cmd", L"\u547d\u4ee4\u63d0\u793a\u7b26 (Command Prompt)"},
    {L"powershell", L"Windows PowerShell"},
    {L"wt", L"Windows \u7ec8\u7aef"},
    {L"regedit", L"\u6ce8\u518c\u8868\u7f16\u8f91\u5668"},
    {L"taskmgr", L"\u4efb\u52a1\u7ba1\u7406\u5668"},
    {L"control", L"\u63a7\u5236\u9762\u677f"},
    {L"services.msc", L"\u7cfb\u7edf\u670d\u52a1"},
    {L"devmgmt.msc", L"\u8bbe\u5907\u7ba1\u7406\u5668"},
    {L"msconfig", L"\u7cfb\u7edf\u914d\u7f6e\u4e0e\u542f\u52a8"},
    {L"diskmgmt.msc", L"\u78c1\u76d8\u7ba1\u7406"},
    {L"compmgmt.msc", L"\u8ba1\u7b97\u673a\u7ba1\u7406"},
    {L"eventvwr.msc", L"\u4e8b\u4ef6\u67e5\u770b\u5668"},
    {L"gpedit.msc", L"\u672c\u5730\u7ec4\u7b56\u7565\u7f16\u8f91\u5668"},
    {L"taskschd.msc", L"\u4efb\u52a1\u8ba1\u5212\u7a0b\u5e8f"},
    {L"ms-settings:", L"Windows \u7cfb\u7edf\u8bbe\u7f6e"},
    {L"finder", L"MacFinder \u6587\u4ef6\u7ba1\u7406\u5668"},
    {L"monitor", L"MacActivityMonitor \u6d3b\u52a8\u76d1\u89c6\u5668"},
    {L"explorer", L"\u6587\u4ef6\u8d44\u6e90\u7ba1\u7406\u5668"},
    {L"notepad", L"\u8bb0\u4e8b\u672c"},
    {L"calc", L"\u8ba1\u7b97\u5668"},
    {L"mspaint", L"\u753b\u56fe"},
    {L"appwiz.cpl", L"\u7a0b\u5e8f\u548c\u529f\u80fd"},
    {L"ncpa.cpl", L"\u7f51\u7edc\u8fde\u63a5"},
    {L"mmsys.cpl", L"\u58f0\u97f3\u8bbe\u7f6e"},
};

std::wstring ToLower(std::wstring s) {
    for (auto& c : s) {
        c = static_cast<wchar_t>(std::towlower(c));
    }
    return s;
}

std::wstring Trim(const std::wstring& s) {
    size_t a = s.find_first_not_of(L" \t\r\n");
    if (a == std::wstring::npos) return L"";
    size_t b = s.find_last_not_of(L" \t\r\n");
    return s.substr(a, b - a + 1);
}

bool ContainsCaseInsensitive(const std::wstring& haystack, const std::wstring& needleLower) {
    if (needleLower.empty()) return true;
    return ToLower(haystack).find(needleLower) != std::wstring::npos;
}

std::wstring ExpandEnv(const std::wstring& s) {
    if (s.find(L'%') == std::wstring::npos) return s;
    WCHAR buf[2048]{};
    DWORD n = ExpandEnvironmentStringsW(s.c_str(), buf, ARRAYSIZE(buf));
    if (n > 0 && n < ARRAYSIZE(buf)) {
        return buf;
    }
    return s;
}

bool HasUriScheme(const std::wstring& line) {
    size_t colon = line.find(L':');
    if (colon == std::wstring::npos || colon <= 1) return false;
    for (size_t i = 0; i < colon; i++) {
        wchar_t c = line[i];
        if (!iswalnum(c) && c != L'-' && c != L'+' && c != L'.') {
            return false;
        }
    }
    return true;
}

std::pair<std::wstring, std::wstring> SplitCommandLikeWinRust(const std::wstring& raw) {
    std::wstring line = Trim(raw);
    if (line.empty()) return {L"", L""};

    if (line[0] == L'"') {
        size_t q2 = line.find(L'"', 1);
        if (q2 != std::wstring::npos) {
            return {line.substr(1, q2 - 1), Trim(line.substr(q2 + 1))};
        }
        return {line.substr(1), L""};
    }

    if (HasUriScheme(line) || GetFileAttributesW(line.c_str()) != INVALID_FILE_ATTRIBUTES) {
        return {line, L""};
    }

    // Check known executable boundaries for unquoted paths containing spaces
    std::wstring low = ToLower(line);
    for (PCWSTR ext : {L".exe ", L".cmd ", L".bat ", L".lnk ", L".msc ", L".cpl "}) {
        size_t pos = low.find(ext);
        if (pos != std::wstring::npos) {
            size_t split = pos + wcslen(ext) - 1;
            return {line.substr(0, split), Trim(line.substr(split + 1))};
        }
    }

    size_t sp = line.find(L' ');
    if (sp != std::wstring::npos) {
        return {line.substr(0, sp), Trim(line.substr(sp + 1))};
    }
    return {line, L""};
}

std::wstring HistoryFilePath() {
    PWSTR local = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local)) || !local) {
        return L"run_history.txt";
    }
    std::wstring dir = std::wstring(local) + L"\\MacIslandDock";
    CoTaskMemFree(local);
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir + L"\\run_history.txt";
}

bool PointIn(const MacRunDialog::RunRectF& r, float x, float y) {
    return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
}

}  // namespace

MacRunDialog::~MacRunDialog() {
    Shutdown();
}

void MacRunDialog::LoadHistory() {
    m_history.clear();
    std::ifstream in(HistoryFilePath().c_str(), std::ios::binary);
    if (!in) return;
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        int wlen = MultiByteToWideChar(CP_UTF8, 0, line.data(), static_cast<int>(line.size()), nullptr, 0);
        if (wlen > 0) {
            std::wstring w(wlen, L'\0');
            MultiByteToWideChar(CP_UTF8, 0, line.data(), static_cast<int>(line.size()), w.data(), wlen);
            w = Trim(w);
            if (!w.empty()) m_history.push_back(std::move(w));
        }
    }
}

void MacRunDialog::SaveHistory() const {
    std::ofstream out(HistoryFilePath().c_str(), std::ios::binary | std::ios::trunc);
    if (!out) return;
    for (const auto& w : m_history) {
        int ulen = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
        if (ulen <= 0) continue;
        std::string utf8(ulen, '\0');
        WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), utf8.data(), ulen, nullptr, nullptr);
        out << utf8 << '\n';
    }
}

void MacRunDialog::RememberCommand(const std::wstring& line) {
    std::wstring t = Trim(line);
    if (t.empty()) return;
    std::erase_if(m_history, [&](const std::wstring& s) {
        return _wcsicmp(s.c_str(), t.c_str()) == 0;
    });
    m_history.insert(m_history.begin(), t);
    if (m_history.size() > 50) {
        m_history.resize(50);
    }
    SaveHistory();
}

void MacRunDialog::RebuildSuggestions() {
    m_suggestions.clear();
    std::wstring q = Trim(m_text);
    std::wstring qLow = ToLower(q);

    // Directory path completion when typing a path
    if (q.find(L'\\') != std::wstring::npos || q.find(L'/') != std::wstring::npos) {
        std::wstring expanded = ExpandEnv(q);
        size_t sep = expanded.find_last_of(L"\\/");
        if (sep != std::wstring::npos) {
            std::wstring dir = expanded.substr(0, sep + 1);
            std::wstring prefix = ToLower(expanded.substr(sep + 1));
            std::wstring typedPrefixDir = q.substr(0, q.find_last_of(L"\\/") + 1);

            WIN32_FIND_DATAW fd{};
            HANDLE hf = FindFirstFileW((dir + L"*").c_str(), &fd);
            if (hf != INVALID_HANDLE_VALUE) {
                do {
                    if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
                    std::wstring fn = fd.cFileName;
                    if (!prefix.empty() && ToLower(fn).find(prefix) != 0) continue;
                    bool isDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
                    m_suggestions.push_back(RunSuggestion{
                        typedPrefixDir + fn + (isDir ? L"\\" : L""),
                        isDir ? L"\u6587\u4ef6\u5939" : L"\u6587\u4ef6",
                        L"\u8def\u5f84"});
                    if (m_suggestions.size() >= 6) break;
                } while (FindNextFileW(hf, &fd));
                FindClose(hf);
            }
        }
    }

    // MRU history matches
    for (const auto& h : m_history) {
        if (m_suggestions.size() >= 6) break;
        if (!ContainsCaseInsensitive(h, qLow)) continue;
        bool dup = std::any_of(m_suggestions.begin(), m_suggestions.end(), [&](const RunSuggestion& s) {
            return _wcsicmp(s.command.c_str(), h.c_str()) == 0;
        });
        if (!dup) {
            m_suggestions.push_back(RunSuggestion{h, L"\u6700\u8fd1\u8fd0\u884c\u7684\u547d\u4ee4", L"\u5386\u53f2"});
        }
    }

    // Known system command matches
    for (const auto& k : kKnownCommands) {
        if (m_suggestions.size() >= 6) break;
        if (!qLow.empty() &&
            !ContainsCaseInsensitive(k.cmd, qLow) &&
            !ContainsCaseInsensitive(k.desc, qLow)) {
            continue;
        }
        bool dup = std::any_of(m_suggestions.begin(), m_suggestions.end(), [&](const RunSuggestion& s) {
            return _wcsicmp(s.command.c_str(), k.cmd) == 0;
        });
        if (!dup) {
            m_suggestions.push_back(RunSuggestion{k.cmd, k.desc, L"\u7cfb\u7edf"});
        }
    }

    if (m_suggestions.empty()) {
        m_selected = -1;
    } else if (m_selected < 0 || m_selected >= static_cast<int>(m_suggestions.size())) {
        m_selected = q.empty() ? 0 : -1;
    }
}

bool MacRunDialog::EnsureWindow() {
    if (m_hwnd && IsWindow(m_hwnd)) return true;

    HINSTANCE hInst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kRunWndClass;
    RegisterClassExW(&wc);

    m_hwnd = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED,
        kRunWndClass, L"\u8fd0\u884c", WS_POPUP,
        0, 0, 100, 100, nullptr, nullptr, hInst, this);
    return m_hwnd != nullptr;
}

void MacRunDialog::Show() {
    if (!EnsureWindow()) return;
    LoadHistory();

    POINT cur{};
    GetCursorPos(&cur);
    HMONITOR mon = MonitorFromPoint(cur, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(mon, &mi);
    UINT dpi = GetDpiForWindow(m_hwnd);
    // Use monitor DPI for mixed-DPI accuracy
    HMODULE shcore = GetModuleHandleW(L"shcore.dll");
    if (shcore) {
        using GetDpiForMon_t = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
        if (auto fn = reinterpret_cast<GetDpiForMon_t>(GetProcAddress(shcore, "GetDpiForMonitor"))) {
            UINT dx = 96, dy = 96;
            if (SUCCEEDED(fn(mon, 0, &dx, &dy)) && dx > 0) dpi = dx;
        }
    }
    m_dpiScale = dpi ? (dpi / 96.0f) : 1.0f;

    if (!m_history.empty() && m_text.empty()) {
        // Keep text empty with Spotlight-clean placeholder while pre-selecting top suggestion
    }
    m_allSelected = !m_text.empty();
    m_caret = m_text.size();
    m_hoverRow = -1;
    m_hoverAdmin = false;
    m_selected = -1;
    RebuildSuggestions();
    ResetCaretBlink();

    const int dipW = 600;
    const int nRows = static_cast<int>(m_suggestions.size());
    const float dipH = 56.0f + (nRows > 0 ? (8.0f + nRows * 38.0f) : 0.0f) + 28.0f;
    m_winW = static_cast<int>(std::ceil(dipW * m_dpiScale));
    m_winH = static_cast<int>(std::ceil(dipH * m_dpiScale));

    int monW = mi.rcMonitor.right - mi.rcMonitor.left;
    int monH = mi.rcMonitor.bottom - mi.rcMonitor.top;
    int x = mi.rcMonitor.left + (monW - m_winW) / 2;
    int y = mi.rcMonitor.top + static_cast<int>(monH * 0.24);

    SetWindowPos(m_hwnd, HWND_TOPMOST, x, y, m_winW, m_winH, SWP_NOACTIVATE);
    Render();

    ShowWindow(m_hwnd, SW_SHOW);
    SetForegroundWindow(m_hwnd);
    SetFocus(m_hwnd);
    SetTimer(m_hwnd, kCaretTimerId, 530, nullptr);
}

void MacRunDialog::Hide() {
    if (m_hwnd) {
        KillTimer(m_hwnd, kCaretTimerId);
        if (IsWindowVisible(m_hwnd)) {
            ShowWindow(m_hwnd, SW_HIDE);
        }
    }
}

void MacRunDialog::Shutdown() {
    if (m_hwnd) {
        KillTimer(m_hwnd, kCaretTimerId);
        if (IsWindow(m_hwnd)) {
            DestroyWindow(m_hwnd);
        }
        m_hwnd = nullptr;
    }
}

bool MacRunDialog::IsVisible() const {
    return m_hwnd && IsWindowVisible(m_hwnd) != FALSE;
}

void MacRunDialog::ResetCaretBlink() {
    m_caretOn = true;
    if (m_hwnd && IsWindowVisible(m_hwnd)) {
        SetTimer(m_hwnd, kCaretTimerId, 530, nullptr);
    }
}

void MacRunDialog::ExecuteLine(const std::wstring& rawLine, bool asAdmin) {
    std::wstring trimmed = Trim(rawLine);
    if (trimmed.empty()) return;

    RememberCommand(trimmed);
    std::wstring expanded = ExpandEnv(trimmed);
    auto [file, args] = SplitCommandLikeWinRust(expanded);
    if (file.empty()) return;

    // Wrap standalone .cpl applets in control.exe like Windows Run box
    if (file.size() > 4 &&
        _wcsicmp(file.c_str() + file.size() - 4, L".cpl") == 0 &&
        file.find_first_of(L"\\/:") == std::wstring::npos) {
        args = args.empty() ? file : (file + L" " + args);
        file = L"control.exe";
    } else if (_wcsicmp(file.c_str(), L"finder") == 0 || _wcsicmp(file.c_str(), L"monitor") == 0) {
        WCHAR mod[MAX_PATH]{};
        if (GetModuleFileNameW(nullptr, mod, ARRAYSIZE(mod)) > 0) {
            if (WCHAR* slash = wcsrchr(mod, L'\\')) {
                *(slash + 1) = L'\0';
                std::wstring cand = std::wstring(mod) +
                    (_wcsicmp(file.c_str(), L"finder") == 0 ? L"MacFinder.exe" : L"MacActivityMonitor.exe");
                if (GetFileAttributesW(cand.c_str()) != INVALID_FILE_ATTRIBUTES) {
                    file = cand;
                }
            }
        }
    }

    Hide();
    m_text.clear();
    m_caret = 0;

    std::wstring fCopy = file;
    std::wstring aCopy = args;
    std::thread([fCopy, aCopy, asAdmin]() {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        SHELLEXECUTEINFOW sei{sizeof(sei)};
        sei.lpVerb = asAdmin ? L"runas" : L"open";
        sei.lpFile = fCopy.c_str();
        sei.lpParameters = aCopy.empty() ? nullptr : aCopy.c_str();
        sei.nShow = SW_SHOWNORMAL;
        ShellExecuteExW(&sei);
        CoUninitialize();
    }).detach();
}

void MacRunDialog::ExecuteCurrent(bool forceAdmin) {
    bool useAdmin = forceAdmin || m_runAsAdmin;
    std::wstring cmd = Trim(m_text);
    if (cmd.empty() && m_selected >= 0 && m_selected < static_cast<int>(m_suggestions.size())) {
        cmd = m_suggestions[m_selected].command;
    } else if (m_selected >= 0 && m_selected < static_cast<int>(m_suggestions.size()) && cmd.empty()) {
        cmd = m_suggestions[m_selected].command;
    }
    if (!cmd.empty()) {
        ExecuteLine(cmd, useAdmin);
    }
}

void MacRunDialog::PasteFromClipboard() {
    if (!OpenClipboard(m_hwnd)) return;
    if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
        if (PCWSTR p = static_cast<PCWSTR>(GlobalLock(h))) {
            std::wstring clip = p;
            GlobalUnlock(h);
            for (auto& ch : clip) {
                if (ch == L'\r' || ch == L'\n') ch = L' ';
            }
            if (m_allSelected) {
                m_text = clip;
                m_caret = m_text.size();
                m_allSelected = false;
            } else {
                m_text.insert(m_caret, clip);
                m_caret += clip.size();
            }
            RebuildSuggestions();
            ResetCaretBlink();
            Render();
        }
    }
    CloseClipboard();
}

int MacRunDialog::HitTestRow(int dipX, int dipY) const {
    for (size_t i = 0; i < m_rowRects.size(); i++) {
        if (PointIn(m_rowRects[i], static_cast<float>(dipX), static_cast<float>(dipY))) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

bool MacRunDialog::HitTestAdminBadge(int dipX, int dipY) const {
    return PointIn(m_adminRect, static_cast<float>(dipX), static_cast<float>(dipY));
}

void MacRunDialog::Render() {
    if (!m_hwnd) return;

    const float dipW = 600.0f;
    const int nRows = static_cast<int>(m_suggestions.size());
    const float dipH = 56.0f + (nRows > 0 ? (8.0f + nRows * 38.0f) : 0.0f) + 28.0f;
    const int pxW = static_cast<int>(std::ceil(dipW * m_dpiScale));
    const int pxH = static_cast<int>(std::ceil(dipH * m_dpiScale));

    if (pxW != m_winW || pxH != m_winH) {
        m_winW = pxW;
        m_winH = pxH;
        SetWindowPos(m_hwnd, HWND_TOPMOST, 0, 0, m_winW, m_winH, SWP_NOMOVE | SWP_NOACTIVATE);
    }

    ComPtr<ID2D1Factory> d2d;
    D2D1_FACTORY_OPTIONS fopts{};
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, fopts, d2d.GetAddressOf()))) return;
    ComPtr<IDWriteFactory> dw;
    DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                        reinterpret_cast<IUnknown**>(dw.GetAddressOf()));

    HDC screen = GetDC(nullptr);
    HDC memDc = CreateCompatibleDC(screen);
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = pxW;
    bmi.bmiHeader.biHeight = -pxH;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP hBmp = CreateDIBSection(screen, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, screen);

    if (!hBmp || !memDc) {
        if (hBmp) DeleteObject(hBmp);
        if (memDc) DeleteDC(memDc);
        return;
    }

    HGDIOBJ old = SelectObject(memDc, hBmp);
    ComPtr<ID2D1DCRenderTarget> rt;
    D2D1_RENDER_TARGET_PROPERTIES rtp = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        96.0f * m_dpiScale, 96.0f * m_dpiScale);
    if (SUCCEEDED(d2d->CreateDCRenderTarget(&rtp, &rt)) && rt) {
        RECT rc{0, 0, pxW, pxH};
        if (SUCCEEDED(rt->BindDC(memDc, &rc))) {
            rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
            rt->BeginDraw();
            rt->Clear(D2D1::ColorF(0, 0, 0, 0));

            ComPtr<ID2D1SolidColorBrush> bg, border, accent, fg, dim, rowSel, adminBg, adminFg, selBg;
            rt->CreateSolidColorBrush(D2D1::ColorF(0.11f, 0.115f, 0.135f, 0.94f), &bg);
            rt->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.16f), &border);
            rt->CreateSolidColorBrush(D2D1::ColorF(0.28f, 0.64f, 1.0f, 0.95f), &accent);
            rt->CreateSolidColorBrush(D2D1::ColorF(0.96f, 0.97f, 0.99f, 1.0f), &fg);
            rt->CreateSolidColorBrush(D2D1::ColorF(0.68f, 0.71f, 0.78f, 0.72f), &dim);
            rt->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.10f), &rowSel);
            rt->CreateSolidColorBrush(
                m_runAsAdmin ? D2D1::ColorF(0.22f, 0.54f, 0.96f, 0.36f)
                             : D2D1::ColorF(1.0f, 1.0f, 1.0f, m_hoverAdmin ? 0.14f : 0.08f),
                &adminBg);
            rt->CreateSolidColorBrush(
                m_runAsAdmin ? D2D1::ColorF(0.55f, 0.82f, 1.0f, 1.0f)
                             : D2D1::ColorF(0.85f, 0.88f, 0.92f, 0.82f),
                &adminFg);
            rt->CreateSolidColorBrush(D2D1::ColorF(0.26f, 0.56f, 0.96f, 0.34f), &selBg);

            // Outer macOS Spotlight card
            D2D1_ROUNDED_RECT card = D2D1::RoundedRect(D2D1::RectF(1.0f, 1.0f, dipW - 1.0f, dipH - 1.0f), 16.0f, 16.0f);
            if (bg) rt->FillRoundedRectangle(card, bg.Get());
            if (border) rt->DrawRoundedRectangle(card, border.Get(), 1.0f);

            ComPtr<IDWriteTextFormat> fmtInput, fmtDesc, fmtSmall, fmtIcon;
            if (dw) {
                dw->CreateTextFormat(L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                     DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                     17.0f, L"zh-CN", &fmtInput);
                dw->CreateTextFormat(L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                     DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                     13.0f, L"zh-CN", &fmtDesc);
                dw->CreateTextFormat(L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                     DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                     11.5f, L"zh-CN", &fmtSmall);
                dw->CreateTextFormat(L"Segoe Fluent Icons", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                     DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                     17.0f, L"", &fmtIcon);
            }
            if (fmtInput) fmtInput->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            if (fmtDesc) fmtDesc->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            if (fmtSmall) fmtSmall->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            if (fmtIcon) {
                fmtIcon->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
                fmtIcon->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            }

            // Left terminal icon
            if (fmtIcon && accent) {
                const WCHAR g = 0xE756;
                rt->DrawText(&g, 1, fmtIcon.Get(), D2D1::RectF(16.0f, 8.0f, 44.0f, 48.0f), accent.Get());
            }

            // Admin badge pill on the right
            m_adminRect = {dipW - 86.0f, 14.0f, dipW - 14.0f, 42.0f};
            D2D1_ROUNDED_RECT adminPill = D2D1::RoundedRect(
                D2D1::RectF(m_adminRect.left, m_adminRect.top, m_adminRect.right, m_adminRect.bottom), 8.0f, 8.0f);
            if (adminBg) rt->FillRoundedRectangle(adminPill, adminBg.Get());
            if (m_runAsAdmin && accent) {
                rt->DrawRoundedRectangle(adminPill, accent.Get(), 1.0f);
            }
            if (fmtSmall && adminFg) {
                fmtSmall->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
                PCWSTR badgeTxt = L"\u7ba1\u7406\u5458";
                rt->DrawText(badgeTxt, static_cast<UINT32>(wcslen(badgeTxt)), fmtSmall.Get(),
                             D2D1::RectF(m_adminRect.left, m_adminRect.top, m_adminRect.right, m_adminRect.bottom),
                             adminFg.Get());
                fmtSmall->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
            }

            // Input text + caret
            D2D1_RECT_F inputRc = D2D1::RectF(50.0f, 8.0f, m_adminRect.left - 12.0f, 48.0f);
            if (m_text.empty()) {
                if (fmtInput && dim) {
                    PCWSTR ph = L"\u8fd0\u884c\u547d\u4ee4\u3001\u7a0b\u5e8f\u8def\u5f84\u6216\u7cfb\u7edf\u8bbe\u7f6e\u2026";
                    rt->DrawText(ph, static_cast<UINT32>(wcslen(ph)), fmtInput.Get(), inputRc, dim.Get());
                }
                if (m_caretOn && accent) {
                    rt->FillRectangle(D2D1::RectF(inputRc.left, 16.0f, inputRc.left + 1.8f, 40.0f), accent.Get());
                }
            } else if (dw && fmtInput && fg) {
                ComPtr<IDWriteTextLayout> layout;
                dw->CreateTextLayout(m_text.c_str(), static_cast<UINT32>(m_text.size()),
                                     fmtInput.Get(), 4000.0f, 40.0f, &layout);
                if (layout) {
                    DWRITE_HIT_TEST_METRICS htm{};
                    float cx = 0.0f, cy = 0.0f;
                    layout->HitTestTextPosition(static_cast<UINT32>(m_caret), FALSE, &cx, &cy, &htm);

                    float availW = inputRc.right - inputRc.left;
                    float scrollX = (cx > availW - 6.0f) ? (cx - (availW - 6.0f)) : 0.0f;

                    rt->PushAxisAlignedClip(inputRc, D2D1_ANTIALIAS_MODE_ALIASED);
                    if (m_allSelected && selBg) {
                        DWRITE_TEXT_METRICS tm{};
                        layout->GetMetrics(&tm);
                        rt->FillRoundedRectangle(
                            D2D1::RoundedRect(D2D1::RectF(inputRc.left - scrollX, 14.0f,
                                                          inputRc.left - scrollX + tm.width + 2.0f, 42.0f),
                                              4.0f, 4.0f),
                            selBg.Get());
                    }
                    rt->DrawTextLayout(D2D1::Point2F(inputRc.left - scrollX, inputRc.top), layout.Get(), fg.Get());
                    if (m_caretOn && !m_allSelected && accent) {
                        float caretX = inputRc.left - scrollX + cx;
                        rt->FillRectangle(D2D1::RectF(caretX, 16.0f, caretX + 1.8f, 40.0f), accent.Get());
                    }
                    rt->PopAxisAlignedClip();
                }
            }

            // Suggestions list
            m_rowRects.clear();
            float curY = 56.0f;
            if (!m_suggestions.empty()) {
                if (border) {
                    rt->FillRectangle(D2D1::RectF(14.0f, curY, dipW - 14.0f, curY + 1.0f), border.Get());
                }
                curY += 6.0f;
                for (int i = 0; i < static_cast<int>(m_suggestions.size()); i++) {
                    const auto& sug = m_suggestions[i];
                    D2D1_RECT_F rRc = D2D1::RectF(10.0f, curY, dipW - 10.0f, curY + 36.0f);
                    m_rowRects.push_back({rRc.left, rRc.top, rRc.right, rRc.bottom});
                    if (i == m_selected || i == m_hoverRow) {
                        if (i == m_selected && selBg) {
                            rt->FillRoundedRectangle(D2D1::RoundedRect(rRc, 8.0f, 8.0f), selBg.Get());
                        } else if (rowSel) {
                            rt->FillRoundedRectangle(D2D1::RoundedRect(rRc, 8.0f, 8.0f), rowSel.Get());
                        }
                    }
                    if (fmtDesc && fg) {
                        rt->DrawText(sug.command.c_str(), static_cast<UINT32>(sug.command.size()),
                                     fmtDesc.Get(), D2D1::RectF(22.0f, curY, 270.0f, curY + 36.0f),
                                     fg.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
                    }
                    if (fmtSmall && dim) {
                        rt->DrawText(sug.description.c_str(), static_cast<UINT32>(sug.description.size()),
                                     fmtSmall.Get(), D2D1::RectF(276.0f, curY, dipW - 64.0f, curY + 36.0f),
                                     dim.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
                        fmtSmall->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
                        rt->DrawText(sug.tag.c_str(), static_cast<UINT32>(sug.tag.size()),
                                     fmtSmall.Get(), D2D1::RectF(dipW - 62.0f, curY, dipW - 22.0f, curY + 36.0f),
                                     dim.Get());
                        fmtSmall->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
                    }
                    curY += 38.0f;
                }
            }

            // Footer hints
            if (border) {
                rt->FillRectangle(D2D1::RectF(14.0f, dipH - 28.0f, dipW - 14.0f, dipH - 27.0f), border.Get());
            }
            if (fmtSmall && dim) {
                PCWSTR foot = L"Enter \u8fd0\u884c  \u00b7  Ctrl+Shift+Enter \u7ba1\u7406\u5458\u8fd0\u884c  \u00b7  Tab \u8865\u5168  \u00b7  Esc \u5173\u95ed";
                rt->DrawText(foot, static_cast<UINT32>(wcslen(foot)), fmtSmall.Get(),
                             D2D1::RectF(18.0f, dipH - 27.0f, dipW - 18.0f, dipH - 2.0f), dim.Get());
            }

            rt->EndDraw();

            SIZE sz{pxW, pxH};
            POINT src{0, 0};
            BLENDFUNCTION bf{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
            UpdateLayeredWindow(m_hwnd, nullptr, nullptr, &sz, memDc, &src, 0, &bf, ULW_ALPHA);
        }
    }

    SelectObject(memDc, old);
    DeleteObject(hBmp);
    DeleteDC(memDc);
}

LRESULT CALLBACK MacRunDialog::WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* self = reinterpret_cast<MacRunDialog*>(GetWindowLongPtrW(hWnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = reinterpret_cast<MacRunDialog*>(cs->lpCreateParams);
        SetWindowLongPtrW(hWnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        return TRUE;
    }
    if (!self) return DefWindowProcW(hWnd, msg, wParam, lParam);

    switch (msg) {
        case WM_DPICHANGED:
            return 0;

        case WM_ACTIVATE:
            if (LOWORD(wParam) == WA_INACTIVE) {
                self->Hide();
            }
            return 0;

        case WM_TIMER:
            if (wParam == kCaretTimerId) {
                self->m_caretOn = !self->m_caretOn;
                self->Render();
                return 0;
            }
            break;

        case WM_MOUSEMOVE: {
            int dipX = static_cast<int>(std::lround(static_cast<short>(LOWORD(lParam)) / self->m_dpiScale));
            int dipY = static_cast<int>(std::lround(static_cast<short>(HIWORD(lParam)) / self->m_dpiScale));
            int hr = self->HitTestRow(dipX, dipY);
            bool ha = self->HitTestAdminBadge(dipX, dipY);
            if (hr != self->m_hoverRow || ha != self->m_hoverAdmin) {
                self->m_hoverRow = hr;
                self->m_hoverAdmin = ha;
                self->Render();
            }
            return 0;
        }

        case WM_LBUTTONUP: {
            int dipX = static_cast<int>(std::lround(static_cast<short>(LOWORD(lParam)) / self->m_dpiScale));
            int dipY = static_cast<int>(std::lround(static_cast<short>(HIWORD(lParam)) / self->m_dpiScale));
            if (self->HitTestAdminBadge(dipX, dipY)) {
                self->m_runAsAdmin = !self->m_runAsAdmin;
                self->Render();
                return 0;
            }
            int row = self->HitTestRow(dipX, dipY);
            if (row >= 0 && row < static_cast<int>(self->m_suggestions.size())) {
                self->m_selected = row;
                self->ExecuteLine(self->m_suggestions[row].command, self->m_runAsAdmin);
                return 0;
            }
            return 0;
        }

        case WM_KEYDOWN: {
            bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
            switch (wParam) {
                case VK_ESCAPE:
                    self->Hide();
                    return 0;
                case VK_RETURN:
                    self->ExecuteCurrent(ctrl && shift);
                    return 0;
                case VK_UP:
                    if (!self->m_suggestions.empty()) {
                        self->m_selected = (self->m_selected <= 0)
                                               ? static_cast<int>(self->m_suggestions.size()) - 1
                                               : self->m_selected - 1;
                        self->Render();
                    }
                    return 0;
                case VK_DOWN:
                    if (!self->m_suggestions.empty()) {
                        self->m_selected = (self->m_selected + 1 >= static_cast<int>(self->m_suggestions.size()))
                                               ? 0
                                               : self->m_selected + 1;
                        self->Render();
                    }
                    return 0;
                case VK_TAB:
                    if (self->m_selected >= 0 && self->m_selected < static_cast<int>(self->m_suggestions.size())) {
                        self->m_text = self->m_suggestions[self->m_selected].command;
                        self->m_caret = self->m_text.size();
                        self->m_allSelected = false;
                        self->RebuildSuggestions();
                        self->ResetCaretBlink();
                        self->Render();
                    }
                    return 0;
                case VK_LEFT:
                    self->m_allSelected = false;
                    if (self->m_caret > 0) self->m_caret--;
                    self->ResetCaretBlink();
                    self->Render();
                    return 0;
                case VK_RIGHT:
                    self->m_allSelected = false;
                    if (self->m_caret < self->m_text.size()) self->m_caret++;
                    self->ResetCaretBlink();
                    self->Render();
                    return 0;
                case VK_HOME:
                    self->m_allSelected = false;
                    self->m_caret = 0;
                    self->ResetCaretBlink();
                    self->Render();
                    return 0;
                case VK_END:
                    self->m_allSelected = false;
                    self->m_caret = self->m_text.size();
                    self->ResetCaretBlink();
                    self->Render();
                    return 0;
                case VK_DELETE:
                    if (self->m_allSelected) {
                        self->m_text.clear();
                        self->m_caret = 0;
                        self->m_allSelected = false;
                    } else if (self->m_caret < self->m_text.size()) {
                        self->m_text.erase(self->m_caret, 1);
                    }
                    self->RebuildSuggestions();
                    self->ResetCaretBlink();
                    self->Render();
                    return 0;
            }
            break;
        }

        case WM_CHAR: {
            WCHAR c = static_cast<WCHAR>(wParam);
            if (c == 0x16) {  // Ctrl+V
                self->PasteFromClipboard();
                return 0;
            }
            if (c == 0x01) {  // Ctrl+A
                self->m_allSelected = !self->m_text.empty();
                self->m_caret = self->m_text.size();
                self->Render();
                return 0;
            }
            if (c == 0x7F) {  // Ctrl+Backspace
                self->m_allSelected = false;
                if (self->m_caret > 0) {
                    size_t p = self->m_caret;
                    while (p > 0 && self->m_text[p - 1] == L' ') p--;
                    while (p > 0 && self->m_text[p - 1] != L' ') p--;
                    self->m_text.erase(p, self->m_caret - p);
                    self->m_caret = p;
                    self->RebuildSuggestions();
                    self->ResetCaretBlink();
                    self->Render();
                }
                return 0;
            }
            if (c == L'\b') {
                if (self->m_allSelected) {
                    self->m_text.clear();
                    self->m_caret = 0;
                    self->m_allSelected = false;
                } else if (self->m_caret > 0) {
                    self->m_caret--;
                    self->m_text.erase(self->m_caret, 1);
                }
                self->RebuildSuggestions();
                self->ResetCaretBlink();
                self->Render();
                return 0;
            }
            if (c >= 32) {
                if (self->m_allSelected) {
                    self->m_text.clear();
                    self->m_caret = 0;
                    self->m_allSelected = false;
                }
                self->m_text.insert(self->m_caret, 1, c);
                self->m_caret++;
                self->RebuildSuggestions();
                self->ResetCaretBlink();
                self->Render();
                return 0;
            }
            return 0;
        }
    }
    return DefWindowProcW(hWnd, msg, wParam, lParam);
}
