#include <string>
#include <vector>
#include <memory>
#include <unordered_map>
#include <algorithm>
#include <cmath>

#include "standalone_dock.h"
#include "windhawk_shim.h"
#include "island_core.h"

#include <d3d11.h>
#include <dxgi1_2.h>
#include <d2d1_1.h>
#include <dcomp.h>
#include <dwrite.h>
#include <dwmapi.h>
#include <wincodec.h>
#include <shlobj.h>
#include <shellscalingapi.h>
#include <shlwapi.h>
#include <shellapi.h>
#include <psapi.h>
#include <propkey.h>
#include <propsys.h>
#include <wrl/client.h>

using Microsoft::WRL::ComPtr;

namespace {

StandaloneDock* g_dockInstance = nullptr;

constexpr UINT_PTR kHideDelayTimerId = 102;
constexpr UINT_PTR kRefreshDebounceTimerId = 103;
constexpr UINT_PTR kTriggerHidePollId = 104;
constexpr UINT WM_APP_DOCK_VSYNC = WM_APP + 201;

bool IsIslandPanelOpen() {
    HWND prev = nullptr;
    while (HWND w = FindWindowExW(nullptr, prev, L"WindhawkMacIslandDockPanel", nullptr)) {
        if (IsWindowVisible(w)) {
            RECT r{};
            if (GetWindowRect(w, &r) && (r.right - r.left) > 40 && (r.bottom - r.top) > 40) {
                return true;
            }
        }
        prev = w;
    }
    return false;
}

double QpcSeconds() {
    static double freq = [] {
        LARGE_INTEGER f{};
        QueryPerformanceFrequency(&f);
        return f.QuadPart ? 1.0 / static_cast<double>(f.QuadPart) : 0.0;
    }();
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    return static_cast<double>(now.QuadPart) * freq;
}

std::wstring ToLower(std::wstring s) {
    for (auto& ch : s) {
        ch = static_cast<WCHAR>(towlower(ch));
    }
    return s;
}

std::wstring FileNameFromPath(const std::wstring& path) {
    size_t pos = path.find_last_of(L"\\/");
    return pos == std::wstring::npos ? path : path.substr(pos + 1);
}

std::wstring ResolveSiblingMacFinder() {
    WCHAR mod[MAX_PATH]{};
    DWORD n = GetModuleFileNameW(nullptr, mod, ARRAYSIZE(mod));
    if (n > 0 && n < ARRAYSIZE(mod)) {
        if (WCHAR* slash = wcsrchr(mod, L'\\')) {
            *(slash + 1) = L'\0';
            std::wstring cand = std::wstring(mod) + L"MacFinder.exe";
            if (GetFileAttributesW(cand.c_str()) != INVALID_FILE_ATTRIBUTES) {
                return cand;
            }
        }
    }
    return L"";
}

std::wstring StripExeExt(const std::wstring& name) {
    if (name.size() > 4 && _wcsicmp(name.c_str() + name.size() - 4, L".exe") == 0) {
        return name.substr(0, name.size() - 4);
    }
    if (name.size() > 4 && _wcsicmp(name.c_str() + name.size() - 4, L".lnk") == 0) {
        return name.substr(0, name.size() - 4);
    }
    return name;
}

std::wstring GetAppDataFolder() {
    PWSTR p = nullptr;
    std::wstring dir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &p)) && p) {
        dir = std::wstring(p) + L"\\MacIslandDock";
        CoTaskMemFree(p);
    } else {
        WCHAR buf[MAX_PATH]{};
        GetEnvironmentVariableW(L"LOCALAPPDATA", buf, ARRAYSIZE(buf));
        dir = std::wstring(buf[0] ? buf : L".") + L"\\MacIslandDock";
    }
    SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
    return dir;
}

std::wstring GetProcessExePath(DWORD pid) {
    if (!pid) return {};
    HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!hProc) return {};
    WCHAR buf[MAX_PATH * 2]{};
    DWORD len = ARRAYSIZE(buf);
    std::wstring res;
    if (QueryFullProcessImageNameW(hProc, 0, buf, &len)) {
        res.assign(buf, len);
    }
    CloseHandle(hProc);
    return res;
}

std::wstring GetWindowAppUserModelId(HWND hwnd) {
    ComPtr<IPropertyStore> store;
    if (FAILED(SHGetPropertyStoreForWindow(hwnd, IID_PPV_ARGS(&store))) || !store) {
        return {};
    }
    PROPVARIANT pv;
    PropVariantInit(&pv);
    std::wstring res;
    if (SUCCEEDED(store->GetValue(PKEY_AppUserModel_ID, &pv)) && pv.vt == VT_LPWSTR && pv.pwszVal) {
        res = pv.pwszVal;
    }
    PropVariantClear(&pv);
    return res;
}

std::wstring JsonEscape(const std::wstring& s) {
    std::wstring out;
    out.reserve(s.size() + 8);
    for (WCHAR c : s) {
        if (c == L'\\') out += L"\\\\";
        else if (c == L'"') out += L"\\\"";
        else if (c == L'\n') out += L"\\n";
        else if (c == L'\r') out += L"\\r";
        else if (c == L'\t') out += L"\\t";
        else out += c;
    }
    return out;
}

bool ParseJsonStringField(const std::wstring& obj, PCWSTR key, std::wstring& out) {
    std::wstring pat = std::wstring(L"\"") + key + L"\"";
    size_t k = obj.find(pat);
    if (k == std::wstring::npos) return false;
    size_t colon = obj.find(L':', k + pat.size());
    if (colon == std::wstring::npos) return false;
    size_t q1 = obj.find(L'"', colon + 1);
    if (q1 == std::wstring::npos) return false;
    out.clear();
    for (size_t i = q1 + 1; i < obj.size(); i++) {
        if (obj[i] == L'\\' && i + 1 < obj.size()) {
            WCHAR nx = obj[++i];
            if (nx == L'n') out += L'\n';
            else if (nx == L'r') out += L'\r';
            else if (nx == L't') out += L'\t';
            else out += nx;
        } else if (obj[i] == L'"') {
            return true;
        } else {
            out += obj[i];
        }
    }
    return false;
}

bool ParseJsonIntField(const std::wstring& obj, PCWSTR key, int& out) {
    std::wstring pat = std::wstring(L"\"") + key + L"\"";
    size_t k = obj.find(pat);
    if (k == std::wstring::npos) return false;
    size_t colon = obj.find(L':', k + pat.size());
    if (colon == std::wstring::npos) return false;
    out = _wtoi(obj.c_str() + colon + 1);
    return true;
}

bool IsTaskbarWindow(HWND hwnd, DWORD selfPid) {
    if (!hwnd || !IsWindow(hwnd) || !IsWindowVisible(hwnd)) {
        return false;
    }
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == selfPid || pid == 0) {
        return false;
    }
    if (GetAncestor(hwnd, GA_ROOT) != hwnd) {
        return false;
    }
    LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if ((ex & WS_EX_TOOLWINDOW) && !(ex & WS_EX_APPWINDOW)) {
        return false;
    }
    HWND owner = GetWindow(hwnd, GW_OWNER);
    if (owner && !(ex & WS_EX_APPWINDOW)) {
        return false;
    }
    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0) {
        return false;
    }
    WCHAR cls[64]{};
    GetClassNameW(hwnd, cls, ARRAYSIZE(cls));
    if (_wcsicmp(cls, L"Progman") == 0 || _wcsicmp(cls, L"WorkerW") == 0 ||
        _wcsicmp(cls, L"Shell_TrayWnd") == 0 || _wcsicmp(cls, L"Shell_SecondaryTrayWnd") == 0 ||
        _wcsicmp(cls, L"Windows.UI.Core.CoreWindow") == 0) {
        return false;
    }
    if (GetWindowTextLengthW(hwnd) == 0) {
        return false;
    }
    RECT rc{};
    if (!GetWindowRect(hwnd, &rc) || (rc.right - rc.left) <= 0 || (rc.bottom - rc.top) <= 0) {
        return false;
    }
    return true;
}

}  // namespace

struct StandaloneDock::ComResources {
    ComPtr<ID3D11Device> d3dDevice;
    ComPtr<IDXGIDevice> dxgiDevice;
    ComPtr<IDXGIFactory2> dxgiFactory;
    ComPtr<ID2D1Factory1> d2dFactory;
    ComPtr<ID2D1Device> d2dDevice;
    ComPtr<ID2D1DeviceContext> d2dCtx;
    ComPtr<IDCompositionDevice> dcompDevice;
    ComPtr<IDCompositionTarget> dcompTarget;
    ComPtr<IDCompositionVisual> dcompVisual;
    ComPtr<IDXGISwapChain1> swapChain;
    ComPtr<ID2D1Bitmap1> targetBitmap;
    ComPtr<IDWriteFactory> dwrite;
    ComPtr<IWICImagingFactory> wic;
    ComPtr<ID2D1SolidColorBrush> bgBrush;
    ComPtr<ID2D1SolidColorBrush> borderBrush;
    ComPtr<ID2D1SolidColorBrush> dotBrush;
    ComPtr<ID2D1SolidColorBrush> sepBrush;
    ComPtr<ID2D1SolidColorBrush> tileBrush;
    SRWLOCK dxgiLock = SRWLOCK_INIT;
    ComPtr<IDXGIOutput> dxgiOutput;
    HMONITOR dxgiOutputMonitor = nullptr;
    int swapW = 0;
    int swapH = 0;
    std::unordered_map<std::wstring, ComPtr<ID2D1Bitmap>> iconCache;
};

StandaloneDock::StandaloneDock() = default;

StandaloneDock::~StandaloneDock() {
    Stop();
}

bool StandaloneDock::Start() {
    g_dockInstance = this;
    m_gfx = std::make_unique<ComResources>();
    LoadSettings();
    LoadOrImportPins();

    HINSTANCE hInst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"MacIslandDock_Bar";
    RegisterClassExW(&wc);

    WNDCLASSEXW twc{sizeof(twc)};
    twc.lpfnWndProc = TriggerWndProc;
    twc.hInstance = hInst;
    twc.lpszClassName = L"MacIslandDock_Trigger";
    RegisterClassExW(&twc);

    WNDCLASSEXW tipWc{sizeof(tipWc)};
    tipWc.lpfnWndProc = TooltipWndProc;
    tipWc.hInstance = hInst;
    tipWc.lpszClassName = L"MacIslandDock_Tooltip";
    RegisterClassExW(&tipWc);

    m_monitor = TargetMonitor();
    m_hwnd = CreateWindowExW(
        WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        L"MacIslandDock_Bar", L"", WS_POPUP,
        0, 0, 100, 64, nullptr, nullptr, hInst, this);
    if (!m_hwnd) {
        return false;
    }

    m_tooltipHwnd = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED | WS_EX_TRANSPARENT,
        L"MacIslandDock_Tooltip", L"", WS_POPUP,
        0, 0, 120, 28, nullptr, nullptr, hInst, this);

    if (!InitDeviceResources()) {
        return false;
    }

    m_animWakeEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    m_vsyncStop.store(false);
    m_framePending.store(false);
    m_vsyncThread = std::thread(&StandaloneDock::VSyncLoop, this);

    m_hookObj = SetWinEventHook(EVENT_OBJECT_CREATE, EVENT_OBJECT_HIDE, nullptr,
                                WinEventProc, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    m_hookFg = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr,
                               WinEventProc, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    m_hookMin = SetWinEventHook(EVENT_SYSTEM_MINIMIZESTART, EVENT_SYSTEM_MINIMIZEEND, nullptr,
                                WinEventProc, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);

    m_dockVisible = !m_cfg.autoHide;
    m_dockTargetVisible = m_dockVisible;
    m_showT = m_dockVisible ? 1.0f : 0.0f;

    RefreshDxgiOutput();
    RefreshWindows();
    m_dirtyLayout = false;
    UpdateTriggerWindow();
    ShowWindow(m_hwnd, m_dockVisible ? SW_SHOWNA : SW_HIDE);
    return true;
}

void StandaloneDock::Stop() {
    if (m_hookObj) { UnhookWinEvent(m_hookObj); m_hookObj = nullptr; }
    if (m_hookFg) { UnhookWinEvent(m_hookFg); m_hookFg = nullptr; }
    if (m_hookMin) { UnhookWinEvent(m_hookMin); m_hookMin = nullptr; }
    StopAnimTimer();
    m_vsyncStop.store(true);
    if (m_animWakeEvent) {
        SetEvent(m_animWakeEvent);
    }
    if (m_vsyncThread.joinable()) {
        m_vsyncThread.join();
    }
    if (m_animWakeEvent) {
        CloseHandle(m_animWakeEvent);
        m_animWakeEvent = nullptr;
    }
    if (m_hwnd) {
        KillTimer(m_hwnd, kHideDelayTimerId);
        KillTimer(m_hwnd, kRefreshDebounceTimerId);
        KillTimer(m_hwnd, kTriggerHidePollId);
        DestroyWindow(m_hwnd);
        m_hwnd = nullptr;
    }
    for (HWND th : m_triggerHwnds) {
        if (th && IsWindow(th)) DestroyWindow(th);
    }
    m_triggerHwnds.clear();
    if (m_tooltipHwnd) { DestroyWindow(m_tooltipHwnd); m_tooltipHwnd = nullptr; }
    DiscardDeviceResources();
    m_gfx.reset();
    if (g_dockInstance == this) {
        g_dockInstance = nullptr;
    }
}

void StandaloneDock::ReloadSettings() {
    LoadSettings();
    m_dockTargetVisible = !m_cfg.autoHide || m_mouseInside;
    if (m_dockTargetVisible) {
        m_dockVisible = true;
        ShowWindow(m_hwnd, SW_SHOWNA);
    }
    RebuildItems();
    UpdateTriggerWindow();
    StartAnimTimer();
    UpdateGeometryAndRender(true);
}

void StandaloneDock::OnDisplayChange() {
    m_monitor = TargetMonitor();
    RefreshDxgiOutput();
    UpdateTriggerWindow();
    UpdateGeometryAndRender(true);
}

void StandaloneDock::LoadSettings() {
    m_cfg.iconSize = std::clamp(WhShim_GetSettingInt(L"dock.iconSize", 44), 24, 64);
    m_cfg.iconGap = std::clamp(WhShim_GetSettingInt(L"dock.iconGap", 10), 0, 32);
    m_cfg.bottomGap = std::clamp(WhShim_GetSettingInt(L"dock.bottomGap", 2), 0, 24);
    m_cfg.cornerRadius = std::clamp(WhShim_GetSettingInt(L"dock.cornerRadius", 22), 0, 32);
    m_cfg.background = WhShim_GetSettingInt(L"dock.background", 1) != 0;
    m_cfg.backgroundOpacity = std::clamp(WhShim_GetSettingInt(L"dock.backgroundOpacity", 50), 0, 100) / 100.0f;
    m_cfg.dotIndicator = WhShim_GetSettingInt(L"dock.dotIndicator", 1) != 0;
    m_cfg.separator = WhShim_GetSettingInt(L"dock.separator", 1) != 0;
    m_cfg.magnification = std::clamp(WhShim_GetSettingInt(L"icons.magnification", 125), 100, 200) / 100.0f;
    m_cfg.magnificationRange = static_cast<float>(std::clamp(WhShim_GetSettingInt(L"icons.magnificationRange", 150), 40, 300));
    m_cfg.bounceOnLaunch = WhShim_GetSettingInt(L"icons.bounceOnLaunch", 1) != 0;
    m_cfg.replaceStartButton = WhShim_GetSettingInt(L"icons.replaceStartButton", 1) != 0;
    m_cfg.autoHide = WhShim_GetSettingInt(L"hiding.autoHide", 1) != 0;
    m_cfg.hideDelayMs = std::clamp(WhShim_GetSettingInt(L"hiding.hideDelay", 400), 0, 5000);
    m_cfg.showDurationMs = std::clamp(WhShim_GetSettingInt(L"hiding.showDuration", 260), 0, 1000);
    m_cfg.hideDurationMs = std::clamp(WhShim_GetSettingInt(L"hiding.hideDuration", 220), 0, 1000);
    m_cfg.fullscreenGuard = WhShim_GetSettingInt(L"hiding.fullscreenGuard", 1) != 0;
}

void StandaloneDock::LoadOrImportPins() {
    m_pins.clear();
    std::wstring pinsPath = GetAppDataFolder() + L"\\dock_pins.json";

    HANDLE hFile = CreateFileW(pinsPath.c_str(), GENERIC_READ, FILE_SHARE_READ,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile != INVALID_HANDLE_VALUE) {
        DWORD sz = GetFileSize(hFile, nullptr);
        if (sz > 0 && sz < 2 * 1024 * 1024) {
            std::string raw(sz, '\0');
            DWORD read = 0;
            if (ReadFile(hFile, raw.data(), sz, &read, nullptr) && read > 0) {
                int wlen = MultiByteToWideChar(CP_UTF8, 0, raw.data(), (int)read, nullptr, 0);
                if (wlen > 0) {
                    std::wstring wjson(wlen, L'\0');
                    MultiByteToWideChar(CP_UTF8, 0, raw.data(), (int)read, wjson.data(), wlen);
                    size_t pos = 0;
                    while ((pos = wjson.find(L'{', pos)) != std::wstring::npos) {
                        size_t end = wjson.find(L'}', pos);
                        if (end == std::wstring::npos) break;
                        std::wstring obj = wjson.substr(pos, end - pos + 1);
                        DockPin pin;
                        ParseJsonStringField(obj, L"name", pin.name);
                        ParseJsonStringField(obj, L"target", pin.target);
                        ParseJsonStringField(obj, L"args", pin.args);
                        ParseJsonStringField(obj, L"iconPath", pin.iconPath);
                        ParseJsonIntField(obj, L"iconIndex", pin.iconIndex);
                        if (!pin.target.empty()) {
                            m_pins.push_back(std::move(pin));
                        }
                        pos = end + 1;
                    }
                }
            }
        }
        CloseHandle(hFile);
        if (!m_pins.empty()) {
            return;
        }
    }

    // Import Windows User Pinned TaskBar shortcuts once
    PWSTR appData = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &appData)) && appData) {
        std::wstring pinDir = std::wstring(appData) +
            L"\\Microsoft\\Internet Explorer\\Quick Launch\\User Pinned\\TaskBar";
        CoTaskMemFree(appData);

        WIN32_FIND_DATAW fd{};
        HANDLE hFind = FindFirstFileW((pinDir + L"\\*.lnk").c_str(), &fd);
        if (hFind != INVALID_HANDLE_VALUE) {
            ComPtr<IShellLinkW> sl;
            if (SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                                           IID_PPV_ARGS(&sl)))) {
                ComPtr<IPersistFile> pf;
                sl.As(&pf);
                do {
                    std::wstring lnk = pinDir + L"\\" + fd.cFileName;
                    if (pf && SUCCEEDED(pf->Load(lnk.c_str(), STGM_READ))) {
                        WCHAR target[MAX_PATH * 2]{};
                        WCHAR args[1024]{};
                        WCHAR iconLoc[MAX_PATH * 2]{};
                        int iconIdx = 0;
                        sl->GetPath(target, ARRAYSIZE(target), nullptr, SLGP_RAWPATH);
                        sl->GetArguments(args, ARRAYSIZE(args));
                        sl->GetIconLocation(iconLoc, ARRAYSIZE(iconLoc), &iconIdx);
                        if (target[0]) {
                            DockPin pin;
                            pin.name = StripExeExt(fd.cFileName);
                            pin.target = target;
                            pin.args = args;
                            pin.iconPath = iconLoc[0] ? iconLoc : target;
                            pin.iconIndex = iconIdx;
                            m_pins.push_back(std::move(pin));
                        }
                    }
                } while (FindNextFileW(hFind, &fd));
            }
            FindClose(hFind);
        }
    }

    if (m_pins.empty()) {
        DockPin explorerPin;
        explorerPin.name = L"File Explorer";
        explorerPin.target = L"C:\\Windows\\explorer.exe";
        explorerPin.iconPath = L"C:\\Windows\\explorer.exe";
        m_pins.push_back(explorerPin);
    }
    SavePins();
}

void StandaloneDock::SavePins() {
    std::wstring pinsPath = GetAppDataFolder() + L"\\dock_pins.json";
    std::wstring wjson = L"[\n";
    for (size_t i = 0; i < m_pins.size(); i++) {
        const auto& p = m_pins[i];
        wjson += L"  {\"name\": \"" + JsonEscape(p.name) +
                 L"\", \"target\": \"" + JsonEscape(p.target) +
                 L"\", \"args\": \"" + JsonEscape(p.args) +
                 L"\", \"iconPath\": \"" + JsonEscape(p.iconPath) +
                 L"\", \"iconIndex\": " + std::to_wstring(p.iconIndex) + L"}";
        wjson += (i + 1 < m_pins.size()) ? L",\n" : L"\n";
    }
    wjson += L"]\n";
    int utf8Len = WideCharToMultiByte(CP_UTF8, 0, wjson.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (utf8Len > 1) {
        std::string utf8(utf8Len - 1, '\0');
        WideCharToMultiByte(CP_UTF8, 0, wjson.c_str(), -1, utf8.data(), utf8Len - 1, nullptr, nullptr);
        HANDLE hFile = CreateFileW(pinsPath.c_str(), GENERIC_WRITE, 0, nullptr,
                                   CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hFile != INVALID_HANDLE_VALUE) {
            DWORD written = 0;
            WriteFile(hFile, utf8.data(), (DWORD)utf8.size(), &written, nullptr);
            CloseHandle(hFile);
        }
    }
}

void StandaloneDock::RefreshWindows() {
    RebuildItems();
    UpdateGeometryAndRender(true);
}

void StandaloneDock::RebuildItems() {
    struct EnumCtx {
        DWORD selfPid;
        struct WinEntry {
            HWND hwnd;
            std::wstring key;
            std::wstring exePath;
            std::wstring title;
        };
        std::vector<WinEntry> list;
    } ctx{GetCurrentProcessId(), {}};

    EnumWindows([](HWND hwnd, LPARAM lParam) -> BOOL {
        auto* c = reinterpret_cast<EnumCtx*>(lParam);
        if (!IsTaskbarWindow(hwnd, c->selfPid)) {
            return TRUE;
        }
        DWORD pid = 0;
        GetWindowThreadProcessId(hwnd, &pid);
        std::wstring exe = GetProcessExePath(pid);
        if (exe.empty()) {
            return TRUE;
        }
        std::wstring key = ToLower(exe);
        // Handle UWP ApplicationFrameHost by AppUserModelID or title
        if (ToLower(FileNameFromPath(exe)) == L"applicationframehost.exe") {
            std::wstring aumid = GetWindowAppUserModelId(hwnd);
            if (!aumid.empty()) {
                key = L"uwp:" + ToLower(aumid);
            }
        }
        WCHAR titleBuf[256]{};
        GetWindowTextW(hwnd, titleBuf, ARRAYSIZE(titleBuf));
        c->list.push_back({hwnd, std::move(key), std::move(exe), titleBuf});
        return TRUE;
    }, reinterpret_cast<LPARAM>(&ctx));

    // Preserve previous smooth animation scales/bounce by key
    std::unordered_map<std::wstring, std::pair<float, double>> prevAnim;
    for (const auto& it : m_items) {
        prevAnim[it.key] = {it.currentScale, it.bounceStart};
    }

    m_items.clear();

    if (m_cfg.replaceStartButton) {
        DockItem startItem;
        startItem.key = L"__start__";
        startItem.name = L"Apps / Launcher";
        startItem.isStartButton = true;
        startItem.isPinned = true;
        if (auto it = prevAnim.find(startItem.key); it != prevAnim.end()) {
            startItem.currentScale = it->second.first;
        }
        m_items.push_back(std::move(startItem));
    }

    std::vector<bool> winMatched(ctx.list.size(), false);
    for (const auto& pin : m_pins) {
        DockItem di;
        di.key = ToLower(pin.target);
        di.name = pin.name;
        di.target = pin.target;
        di.args = pin.args;
        di.iconPath = pin.iconPath.empty() ? pin.target : pin.iconPath;
        di.iconIndex = pin.iconIndex;
        di.isPinned = true;

        std::wstring pinFile = ToLower(FileNameFromPath(pin.target));
        const bool isExplorerPin = (pinFile == L"explorer.exe");
        for (size_t i = 0; i < ctx.list.size(); i++) {
            if (winMatched[i]) continue;
            std::wstring winFile = ToLower(FileNameFromPath(ctx.list[i].exePath));
            if (ctx.list[i].key == di.key ||
                winFile == pinFile ||
                (isExplorerPin && winFile == L"macfinder.exe")) {
                di.windows.push_back(ctx.list[i].hwnd);
                winMatched[i] = true;
            }
        }
        di.isActive = !di.windows.empty();
        if (auto it = prevAnim.find(di.key); it != prevAnim.end()) {
            di.currentScale = it->second.first;
            di.bounceStart = it->second.second;
        }
        m_items.push_back(std::move(di));
    }

    // Group unmatched running windows
    std::unordered_map<std::wstring, size_t> runningIdx;
    for (size_t i = 0; i < ctx.list.size(); i++) {
        if (winMatched[i]) continue;
        const auto& w = ctx.list[i];
        auto it = runningIdx.find(w.key);
        if (it == runningIdx.end()) {
            DockItem di;
            di.key = w.key;
            di.name = StripExeExt(FileNameFromPath(w.exePath));
            di.target = w.exePath;
            di.iconPath = w.exePath;
            di.isPinned = false;
            di.isActive = true;
            di.windows.push_back(w.hwnd);
            if (auto pa = prevAnim.find(di.key); pa != prevAnim.end()) {
                di.currentScale = pa->second.first;
                di.bounceStart = pa->second.second;
            }
            runningIdx[w.key] = m_items.size();
            m_items.push_back(std::move(di));
        } else {
            m_items[it->second].windows.push_back(w.hwnd);
        }
    }
}

bool StandaloneDock::InitDeviceResources() {
    if (!m_gfx) return false;
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    D3D_FEATURE_LEVEL fl{};
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
                                 nullptr, 0, D3D11_SDK_VERSION,
                                 &m_gfx->d3dDevice, &fl, nullptr))) {
        if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags,
                                     nullptr, 0, D3D11_SDK_VERSION,
                                     &m_gfx->d3dDevice, &fl, nullptr))) {
            return false;
        }
    }
    if (FAILED(m_gfx->d3dDevice.As(&m_gfx->dxgiDevice))) return false;
    ComPtr<IDXGIAdapter> adapter;
    if (FAILED(m_gfx->dxgiDevice->GetAdapter(&adapter))) return false;
    if (FAILED(adapter->GetParent(IID_PPV_ARGS(&m_gfx->dxgiFactory)))) return false;

    D2D1_FACTORY_OPTIONS fopts{};
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, fopts, m_gfx->d2dFactory.GetAddressOf()))) {
        return false;
    }
    if (FAILED(m_gfx->d2dFactory->CreateDevice(m_gfx->dxgiDevice.Get(), &m_gfx->d2dDevice))) return false;
    if (FAILED(m_gfx->d2dDevice->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &m_gfx->d2dCtx))) return false;

    if (FAILED(DCompositionCreateDevice(m_gfx->dxgiDevice.Get(), IID_PPV_ARGS(&m_gfx->dcompDevice)))) return false;
    if (FAILED(m_gfx->dcompDevice->CreateTargetForHwnd(m_hwnd, TRUE, &m_gfx->dcompTarget))) return false;
    if (FAILED(m_gfx->dcompDevice->CreateVisual(&m_gfx->dcompVisual))) return false;
    if (FAILED(m_gfx->dcompTarget->SetRoot(m_gfx->dcompVisual.Get()))) return false;

    DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                        reinterpret_cast<IUnknown**>(m_gfx->dwrite.GetAddressOf()));
    CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                     IID_PPV_ARGS(&m_gfx->wic));

    m_gfx->d2dCtx->CreateSolidColorBrush(D2D1::ColorF(0.11f, 0.12f, 0.14f, 0.5f), &m_gfx->bgBrush);
    m_gfx->d2dCtx->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.16f), &m_gfx->borderBrush);
    m_gfx->d2dCtx->CreateSolidColorBrush(D2D1::ColorF(0.95f, 0.96f, 0.98f, 0.92f), &m_gfx->dotBrush);
    m_gfx->d2dCtx->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.20f), &m_gfx->sepBrush);
    m_gfx->d2dCtx->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 1.0f), &m_gfx->tileBrush);
    return true;
}

void StandaloneDock::RefreshDxgiOutput() {
    if (!m_gfx || !m_gfx->dxgiDevice) return;
    HMONITOR mon = m_monitor ? m_monitor : TargetMonitor();
    if (m_gfx->dxgiOutput && m_gfx->dxgiOutputMonitor == mon) return;

    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIOutput> matched;
    if (SUCCEEDED(m_gfx->dxgiDevice->GetAdapter(&adapter)) && adapter) {
        for (UINT i = 0; ; i++) {
            ComPtr<IDXGIOutput> out;
            if (adapter->EnumOutputs(i, &out) == DXGI_ERROR_NOT_FOUND) break;
            DXGI_OUTPUT_DESC od{};
            if (out && SUCCEEDED(out->GetDesc(&od)) && od.Monitor == mon) {
                matched = std::move(out);
                break;
            }
        }
    }
    AcquireSRWLockExclusive(&m_gfx->dxgiLock);
    m_gfx->dxgiOutput = std::move(matched);
    m_gfx->dxgiOutputMonitor = mon;
    ReleaseSRWLockExclusive(&m_gfx->dxgiLock);
}

void StandaloneDock::VSyncLoop() {
    while (!m_vsyncStop.load(std::memory_order_relaxed)) {
        WaitForSingleObject(m_animWakeEvent, INFINITE);
        if (m_vsyncStop.load(std::memory_order_relaxed)) break;
        if (!m_animating.load(std::memory_order_acquire)) {
            continue;
        }

        ComPtr<IDXGIOutput> out;
        if (m_gfx) {
            AcquireSRWLockShared(&m_gfx->dxgiLock);
            out = m_gfx->dxgiOutput;
            ReleaseSRWLockShared(&m_gfx->dxgiLock);
        }

        HRESULT hr = E_FAIL;
        if (out) {
            hr = out->WaitForVBlank();
        }
        if (FAILED(hr)) {
            hr = DwmFlush();
        }
        if (FAILED(hr)) {
            Sleep(5);
        }

        if (m_vsyncStop.load(std::memory_order_relaxed)) break;
        if (m_animating.load(std::memory_order_acquire) && m_hwnd &&
            !m_framePending.exchange(true, std::memory_order_acq_rel)) {
            PostMessageW(m_hwnd, WM_APP_DOCK_VSYNC, 0, 0);
        }
    }
}

void StandaloneDock::DiscardDeviceResources() {
    if (!m_gfx) return;
    AcquireSRWLockExclusive(&m_gfx->dxgiLock);
    m_gfx->dxgiOutput.Reset();
    m_gfx->dxgiOutputMonitor = nullptr;
    ReleaseSRWLockExclusive(&m_gfx->dxgiLock);
    m_gfx->bgBrush.Reset();
    m_gfx->borderBrush.Reset();
    m_gfx->dotBrush.Reset();
    m_gfx->sepBrush.Reset();
    m_gfx->tileBrush.Reset();
    m_gfx->iconCache.clear();
    m_gfx->targetBitmap.Reset();
    m_gfx->swapChain.Reset();
    m_gfx->dcompVisual.Reset();
    m_gfx->dcompTarget.Reset();
    m_gfx->dcompDevice.Reset();
    m_gfx->d2dCtx.Reset();
    m_gfx->d2dDevice.Reset();
    m_gfx->d2dFactory.Reset();
    m_gfx->dxgiFactory.Reset();
    m_gfx->dxgiDevice.Reset();
    m_gfx->d3dDevice.Reset();
    m_gfx->swapW = 0;
    m_gfx->swapH = 0;
}

bool StandaloneDock::EnsureSwapChain(int width, int height) {
    if (!m_gfx || !m_gfx->d2dCtx) return false;
    width = std::max(width, 16);
    height = std::max(height, 16);
    if (m_gfx->swapChain && m_gfx->swapW == width && m_gfx->swapH == height) {
        return true;
    }

    m_gfx->d2dCtx->SetTarget(nullptr);
    m_gfx->targetBitmap.Reset();

    if (!m_gfx->swapChain) {
        DXGI_SWAP_CHAIN_DESC1 desc{};
        desc.Width = static_cast<UINT>(width);
        desc.Height = static_cast<UINT>(height);
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.BufferCount = 2;
        desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        desc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
        if (FAILED(m_gfx->dxgiFactory->CreateSwapChainForComposition(
                m_gfx->dxgiDevice.Get(), &desc, nullptr, &m_gfx->swapChain))) {
            return false;
        }
        m_gfx->dcompVisual->SetContent(m_gfx->swapChain.Get());
    } else {
        if (FAILED(m_gfx->swapChain->ResizeBuffers(2, static_cast<UINT>(width), static_cast<UINT>(height),
                                                   DXGI_FORMAT_B8G8R8A8_UNORM, 0))) {
            return false;
        }
    }

    ComPtr<IDXGISurface> surface;
    if (FAILED(m_gfx->swapChain->GetBuffer(0, IID_PPV_ARGS(&surface)))) return false;

    D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        96.0f * m_dpiScale, 96.0f * m_dpiScale);
    if (FAILED(m_gfx->d2dCtx->CreateBitmapFromDxgiSurface(surface.Get(), &bp, &m_gfx->targetBitmap))) {
        return false;
    }
    m_gfx->swapW = width;
    m_gfx->swapH = height;
    return true;
}

HICON StandaloneDock::ExtractItemHicon(const DockItem& item, int pxSize) {
    if (!item.iconPath.empty()) {
        HICON hIcon = nullptr;
        UINT id = 0;
        if (PrivateExtractIconsW(item.iconPath.c_str(), item.iconIndex, pxSize, pxSize,
                                 &hIcon, &id, 1, LR_LOADFROMFILE) > 0 && hIcon) {
            return hIcon;
        }
        SHFILEINFOW sfi{};
        if (SHGetFileInfoW(item.iconPath.c_str(), 0, &sfi, sizeof(sfi),
                           SHGFI_ICON | SHGFI_LARGEICON) && sfi.hIcon) {
            return sfi.hIcon;
        }
    }
    for (HWND w : item.windows) {
        HICON h = reinterpret_cast<HICON>(SendMessageW(w, WM_GETICON, ICON_BIG, 0));
        if (!h) h = reinterpret_cast<HICON>(GetClassLongPtrW(w, GCLP_HICON));
        if (!h) h = reinterpret_cast<HICON>(SendMessageW(w, WM_GETICON, ICON_SMALL2, 0));
        if (h) return CopyIcon(h);
    }
    return LoadIconW(nullptr, IDI_APPLICATION);
}

ID2D1Bitmap* StandaloneDock::CreateBitmapFromHicon(HICON hIcon) {
    if (!hIcon || !m_gfx || !m_gfx->wic || !m_gfx->d2dCtx) return nullptr;
    ComPtr<IWICBitmap> wicBmp;
    if (FAILED(m_gfx->wic->CreateBitmapFromHICON(hIcon, &wicBmp))) return nullptr;
    ComPtr<IWICFormatConverter> conv;
    if (FAILED(m_gfx->wic->CreateFormatConverter(&conv))) return nullptr;
    if (FAILED(conv->Initialize(wicBmp.Get(), GUID_WICPixelFormat32bppPBGRA,
                                WICBitmapDitherTypeNone, nullptr, 0.0,
                                WICBitmapPaletteTypeMedianCut))) {
        return nullptr;
    }
    ComPtr<ID2D1Bitmap> bmp;
    if (FAILED(m_gfx->d2dCtx->CreateBitmapFromWicBitmap(conv.Get(), nullptr, &bmp))) {
        return nullptr;
    }
    return bmp.Detach();
}

ID2D1Bitmap* StandaloneDock::GetItemBitmap(const DockItem& item) {
    if (!m_gfx) return nullptr;
    auto it = m_gfx->iconCache.find(item.key);
    if (it != m_gfx->iconCache.end()) {
        return it->second.Get();
    }
    int px = static_cast<int>(std::ceil(m_cfg.iconSize * m_cfg.magnification * m_dpiScale));
    px = std::clamp(px, 48, 128);
    HICON hIcon = ExtractItemHicon(item, px);
    ComPtr<ID2D1Bitmap> bmp;
    if (hIcon) {
        bmp.Attach(CreateBitmapFromHicon(hIcon));
        DestroyIcon(hIcon);
    }
    if (bmp) {
        m_gfx->iconCache[item.key] = bmp;
    }
    return bmp.Get();
}

HMONITOR StandaloneDock::TargetMonitor() const {
    POINT pt{};
    if (GetCursorPos(&pt)) {
        if (HMONITOR m = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST)) {
            return m;
        }
    }
    return MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY);
}

bool StandaloneDock::IsFullscreenOnMonitor(HMONITOR mon) const {
    if (!m_cfg.fullscreenGuard || !mon) return false;
    if (IsIslandPanelOpen()) return false;

    HWND fg = GetForegroundWindow();
    if (fg) {
        WCHAR fgCls[64]{};
        if (GetClassNameW(fg, fgCls, ARRAYSIZE(fgCls)) &&
            (wcsncmp(fgCls, L"MacIslandDock_", 14) == 0 ||
             wcsncmp(fgCls, L"WindhawkMacIslandDock", 21) == 0)) {
            return false;
        }
    }

    MONITORINFO mi{sizeof(mi)};
    if (!GetMonitorInfoW(mon, &mi)) return false;

    auto isFullscreenCandidate = [&](HWND w) -> bool {
        if (!w || !IsWindowVisible(w) || IsIconic(w) || w == m_hwnd || w == m_tooltipHwnd) {
            return false;
        }
        for (HWND th : m_triggerHwnds) {
            if (w == th) return false;
        }
        WCHAR cls[64]{};
        GetClassNameW(w, cls, ARRAYSIZE(cls));
        if (_wcsicmp(cls, L"Progman") == 0 || _wcsicmp(cls, L"WorkerW") == 0 ||
            _wcsicmp(cls, L"Shell_TrayWnd") == 0 ||
            wcsncmp(cls, L"MacIslandDock_", 14) == 0 ||
            wcsncmp(cls, L"WindhawkMacIslandDock", 21) == 0) {
            return false;
        }
        if (MonitorFromWindow(w, MONITOR_DEFAULTTONEAREST) != mon) return false;
        RECT wr{};
        if (!GetWindowRect(w, &wr)) return false;
        return wr.left <= mi.rcMonitor.left && wr.top <= mi.rcMonitor.top &&
               wr.right >= mi.rcMonitor.right && wr.bottom >= mi.rcMonitor.bottom;
    };

    if (isFullscreenCandidate(fg)) return true;
    POINT mid{(mi.rcMonitor.left + mi.rcMonitor.right) / 2,
              (mi.rcMonitor.top + mi.rcMonitor.bottom) / 2};
    HWND midWnd = WindowFromPoint(mid);
    if (midWnd) {
        midWnd = GetAncestor(midWnd, GA_ROOT);
        if (isFullscreenCandidate(midWnd)) return true;
    }
    return false;
}

void StandaloneDock::UpdateTriggerWindow() {
    for (HWND th : m_triggerHwnds) {
        if (th && IsWindow(th)) DestroyWindow(th);
    }
    m_triggerHwnds.clear();
    if (!m_cfg.autoHide) return;

    struct TrigCtx {
        HINSTANCE hInst;
        StandaloneDock* self;
        std::vector<HWND>* out;
    } ctx{GetModuleHandleW(nullptr), this, &m_triggerHwnds};

    EnumDisplayMonitors(
        nullptr, nullptr,
        [](HMONITOR hMon, HDC, LPRECT rc, LPARAM lp) -> BOOL {
            if (!rc) return TRUE;
            auto* c = reinterpret_cast<TrigCtx*>(lp);
            UINT dx = 96, dy = 96;
            if (FAILED(GetDpiForMonitor(hMon, MDT_EFFECTIVE_DPI, &dx, &dy))) {
                dx = 96;
            }
            int trigH = std::max(2, static_cast<int>(std::round(2.0f * (dx / 96.0f))));
            int w = rc->right - rc->left;
            if (w <= 0) return TRUE;
            HWND th = CreateWindowExW(
                WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED,
                L"MacIslandDock_Trigger", L"", WS_POPUP,
                rc->left, rc->bottom - trigH, w, trigH,
                nullptr, nullptr, c->hInst, c->self);
            if (th) {
                SetLayeredWindowAttributes(th, 0, 1, LWA_ALPHA);
                SetWindowPos(th, HWND_TOPMOST, rc->left, rc->bottom - trigH, w, trigH,
                             SWP_NOACTIVATE | SWP_SHOWWINDOW);
                c->out->push_back(th);
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&ctx));
}

void StandaloneDock::OnStartKeyPressed() {
    if (!m_hwnd) return;
    if (IsIslandPanelOpen()) {
        // Launcher is currently open and about to toggle closed
        m_startSummonUntil = 0.0;
        if (m_cfg.autoHide && !m_mouseInside && !m_menuOpen) {
            KillTimer(m_hwnd, kHideDelayTimerId);
            KillTimer(m_hwnd, kTriggerHidePollId);
            m_dockTargetVisible = false;
            StartAnimTimer();
        }
        return;
    }
    // Launcher is about to open: force-show Dock over fullscreen games and hold while panel stays open
    m_startSummonUntil = QpcSeconds() + 1.2;
    ShowDock(true);
}

void StandaloneDock::ShowDock(bool bypassFullscreen) {
    KillTimer(m_hwnd, kHideDelayTimerId);
    HMONITOR prevMon = m_monitor;
    m_monitor = TargetMonitor();
    if (!bypassFullscreen && IsFullscreenOnMonitor(m_monitor)) {
        return;
    }
    RefreshDxgiOutput();
    if (m_dirtyLayout || m_monitor != prevMon) {
        if (m_dirtyLayout) RebuildItems();
        ResizeWindowEnvelope();
        m_dirtyLayout = false;
    }
    m_dockTargetVisible = true;
    if (!m_dockVisible) {
        m_dockVisible = true;
        ShowWindow(m_hwnd, SW_SHOWNA);
    }
    SetWindowPos(m_hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    StartAnimTimer();
    if (m_cfg.autoHide) {
        SetTimer(m_hwnd, kTriggerHidePollId, 180, nullptr);
    }
}

void StandaloneDock::ScheduleHide() {
    if (!m_cfg.autoHide || m_menuOpen) return;
    SetTimer(m_hwnd, kHideDelayTimerId, static_cast<UINT>(m_cfg.hideDelayMs), nullptr);
}

void StandaloneDock::StartAnimTimer() {
    if (m_hwnd) {
        m_lastTick = QpcSeconds();
        m_animating.store(true, std::memory_order_release);
        if (m_animWakeEvent) {
            SetEvent(m_animWakeEvent);
        }
    }
}

void StandaloneDock::StopAnimTimer() {
    m_animating.store(false, std::memory_order_release);
    if (m_animWakeEvent) {
        ResetEvent(m_animWakeEvent);
    }
    m_framePending.store(false, std::memory_order_release);
}

void StandaloneDock::StepAnimation() {
    double now = QpcSeconds();
    float dt = static_cast<float>(std::clamp(now - m_lastTick, 0.0005, 0.05));
    m_lastTick = now;

    bool stillMoving = false;

    float targetShow = m_dockTargetVisible ? 1.0f : 0.0f;
    if (std::fabs(m_showT - targetShow) > 0.002f) {
        float dur = std::max(0.05f, (m_dockTargetVisible ? m_cfg.showDurationMs : m_cfg.hideDurationMs) / 1000.0f);
        float step = dt / dur;
        m_showT = m_dockTargetVisible ? std::min(1.0f, m_showT + step) : std::max(0.0f, m_showT - step);
        stillMoving = true;
    } else {
        m_showT = targetShow;
        if (!m_dockTargetVisible && m_dockVisible) {
            m_dockVisible = false;
            KillTimer(m_hwnd, kTriggerHidePollId);
            ShowWindow(m_hwnd, SW_HIDE);
            HideTooltip();
        }
    }

    // Frame-rate independent exponential smoothing for 180 Hz+ displays
    const float alpha = 1.0f - std::exp(-24.0f * dt);
    for (auto& item : m_items) {
        float targetScale = 1.0f;
        if (m_hoverIdx >= 0 && m_cfg.magnification > 1.01f && item.centerX > 0.0f) {
            float dist = std::fabs(m_mouseX - item.centerX);
            float range = m_cfg.magnificationRange;
            if (dist < range) {
                float u = 0.5f * (1.0f + std::cos(3.14159265f * dist / range));
                targetScale = 1.0f + (m_cfg.magnification - 1.0f) * u;
            }
        }
        item.targetScale = targetScale;
        float diff = item.targetScale - item.currentScale;
        if (std::fabs(diff) > 0.0015f) {
            item.currentScale += diff * alpha;
            stillMoving = true;
        } else {
            item.currentScale = item.targetScale;
        }
        if (item.bounceStart >= 0.0) {
            if (now - item.bounceStart < 0.75) {
                stillMoving = true;
            } else {
                item.bounceStart = -1.0;
            }
        }
    }

    LayoutItemsInWindow();
    Render();
    if (!stillMoving) {
        StopAnimTimer();
    }
}

void StandaloneDock::ResizeWindowEnvelope() {
    if (!m_hwnd) return;
    HMONITOR mon = m_monitor ? m_monitor : TargetMonitor();
    MONITORINFO mi{sizeof(mi)};
    if (!GetMonitorInfoW(mon, &mi)) return;

    UINT dpi = 96, dy = 96;
    if (FAILED(GetDpiForMonitor(mon, MDT_EFFECTIVE_DPI, &dpi, &dy)) || dpi == 0) {
        dpi = GetDpiForWindow(m_hwnd);
    }
    m_dpiScale = dpi ? dpi / 96.0f : 1.0f;

    const float padX = 12.0f;
    const float padY = 8.0f;
    const float sepWidth = 14.0f;
    const float maxScale = std::max(1.0f, m_cfg.magnification);
    const float extraHeadroom = m_cfg.iconSize * (maxScale - 1.0f) + 20.0f;

    bool hasUnpinned = false, hasPinned = false;
    for (const auto& it : m_items) {
        if (it.isPinned) hasPinned = true; else hasUnpinned = true;
    }
    bool drawSep = m_cfg.separator && hasPinned && hasUnpinned;

    // Worst-case horizontal envelope with magnification so we never ResizeBuffers during hover
    float unscaledW = padX * 2.0f + (drawSep ? sepWidth : 0.0f);
    for (size_t i = 0; i < m_items.size(); i++) {
        unscaledW += m_cfg.iconSize;
        if (i + 1 < m_items.size()) unscaledW += m_cfg.iconGap;
    }
    float extraMagW = std::max(0.0f, m_cfg.iconSize * (maxScale - 1.0f)) * 3.5f;
    float pillH = m_cfg.iconSize + padY * 2.0f + 4.0f;
    float marginSide = 36.0f;

    int monW = mi.rcMonitor.right - mi.rcMonitor.left;
    float dipW = std::min(unscaledW + extraMagW + marginSide * 2.0f, monW / m_dpiScale);
    float dipH = std::ceil(pillH + extraHeadroom + m_cfg.bottomGap + 6.0f);

    int pxW = std::min(monW, static_cast<int>(std::ceil(dipW * m_dpiScale)));
    int pxH = static_cast<int>(std::ceil(dipH * m_dpiScale));
    int x = mi.rcMonitor.left + (monW - pxW) / 2;
    int y = mi.rcMonitor.bottom - pxH;

    if (pxW != m_winWidth || pxH != m_winHeight || x != m_winX || y != m_winY) {
        m_winWidth = pxW;
        m_winHeight = pxH;
        m_winX = x;
        m_winY = y;
        SetWindowPos(m_hwnd, HWND_TOPMOST, x, y, pxW, pxH, SWP_NOACTIVATE);
    }
    EnsureSwapChain(m_winWidth, m_winHeight);
    LayoutItemsInWindow();
}

void StandaloneDock::LayoutItemsInWindow() {
    if (!m_hwnd || m_winWidth <= 0) return;

    const float padX = 12.0f;
    const float padY = 8.0f;
    const float sepWidth = 14.0f;

    bool hasUnpinned = false, hasPinned = false;
    for (const auto& it : m_items) {
        if (it.isPinned) hasPinned = true; else hasUnpinned = true;
    }
    bool drawSep = m_cfg.separator && hasPinned && hasUnpinned;

    float contentW = padX * 2.0f;
    bool placedSep = false;
    for (size_t i = 0; i < m_items.size(); i++) {
        if (drawSep && !placedSep && !m_items[i].isPinned) {
            contentW += sepWidth;
            placedSep = true;
        }
        float sz = m_cfg.iconSize * m_items[i].currentScale;
        m_items[i].drawSize = sz;
        contentW += sz;
        if (i + 1 < m_items.size()) {
            contentW += m_cfg.iconGap;
        }
    }

    float pillW = std::max(80.0f, contentW);
    float pillH = m_cfg.iconSize + padY * 2.0f + 4.0f;
    m_baseWidth = static_cast<int>(std::round(pillW));
    m_baseHeight = static_cast<int>(std::round(pillH));

    float dipW = m_winWidth / m_dpiScale;
    float dipH = m_winHeight / m_dpiScale;
    m_pillLeft = (dipW - m_baseWidth) * 0.5f;
    m_pillRight = m_pillLeft + m_baseWidth;
    m_pillBottom = dipH - m_cfg.bottomGap;
    m_pillTop = m_pillBottom - m_baseHeight;

    float curX = m_pillLeft + padX;
    placedSep = false;
    for (size_t i = 0; i < m_items.size(); i++) {
        if (drawSep && !placedSep && !m_items[i].isPinned) {
            curX += sepWidth;
            placedSep = true;
        }
        float sz = m_items[i].drawSize;
        m_items[i].centerX = curX + sz * 0.5f;
        curX += sz + m_cfg.iconGap;
    }
}

void StandaloneDock::UpdateGeometryAndRender(bool forceResize) {
    if (!m_hwnd) return;
    if (forceResize || m_winWidth <= 0) {
        ResizeWindowEnvelope();
    } else {
        LayoutItemsInWindow();
    }
    Render();
}

void StandaloneDock::Render() {
    if (!m_dockVisible || !m_gfx || m_winWidth <= 0 || m_winHeight <= 0) return;
    if (!EnsureSwapChain(m_winWidth, m_winHeight)) return;

    auto* ctx = m_gfx->d2dCtx.Get();
    ctx->SetTarget(m_gfx->targetBitmap.Get());
    ctx->SetDpi(96.0f * m_dpiScale, 96.0f * m_dpiScale);
    ctx->BeginDraw();
    ctx->Clear(D2D1::ColorF(0, 0, 0, 0));

    float dipW = m_winWidth / m_dpiScale;
    float dipH = m_winHeight / m_dpiScale;

    // Smooth ease for auto-hide slide
    float eased = m_showT * m_showT * (3.0f - 2.0f * m_showT);
    float slideOffsetY = (1.0f - eased) * (m_baseHeight + m_cfg.bottomGap + 12.0f);

    float pillLeft = (dipW - m_baseWidth) * 0.5f;
    float pillBottom = dipH - m_cfg.bottomGap + slideOffsetY;
    float pillTop = pillBottom - m_baseHeight;
    float pillRight = pillLeft + m_baseWidth;

    if (m_cfg.background && eased > 0.01f) {
        float cr = std::min(static_cast<float>(m_cfg.cornerRadius), m_baseHeight * 0.5f);
        D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(
            D2D1::RectF(pillLeft, pillTop, pillRight, pillBottom), cr, cr);

        if (m_gfx->bgBrush) {
            m_gfx->bgBrush->SetColor(D2D1::ColorF(0.11f, 0.12f, 0.14f, m_cfg.backgroundOpacity * eased));
            ctx->FillRoundedRectangle(rr, m_gfx->bgBrush.Get());
        }
        if (m_gfx->borderBrush) {
            m_gfx->borderBrush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.16f * eased));
            ctx->DrawRoundedRectangle(rr, m_gfx->borderBrush.Get(), 1.0f);
        }
    }

    // Separator & icons
    bool hasPinned = false, hasUnpinned = false;
    for (const auto& it : m_items) {
        if (it.isPinned) hasPinned = true; else hasUnpinned = true;
    }
    bool drawSep = m_cfg.separator && hasPinned && hasUnpinned;
    bool sepDrawn = false;

    double now = QpcSeconds();
    if (m_gfx->dotBrush) m_gfx->dotBrush->SetColor(D2D1::ColorF(0.95f, 0.96f, 0.98f, 0.92f * eased));
    if (m_gfx->sepBrush) m_gfx->sepBrush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.20f * eased));

    for (size_t i = 0; i < m_items.size(); i++) {
        const auto& item = m_items[i];
        if (drawSep && !sepDrawn && !item.isPinned && m_gfx->sepBrush) {
            float sx = item.centerX - item.drawSize * 0.5f - 7.0f;
            ctx->DrawLine(D2D1::Point2F(sx, pillTop + 10.0f),
                          D2D1::Point2F(sx, pillBottom - 10.0f), m_gfx->sepBrush.Get(), 1.0f);
            sepDrawn = true;
        }

        float bounceOffset = 0.0f;
        if (item.bounceStart >= 0.0) {
            double bt = now - item.bounceStart;
            if (bt >= 0.0 && bt < 0.75) {
                bounceOffset = -14.0f * static_cast<float>(std::fabs(std::sin(bt * 3.14159265 / 0.375)) * (1.0 - bt / 0.75));
            }
        }

        float sz = item.drawSize;
        float iconLeft = item.centerX - sz * 0.5f;
        float iconBottom = pillBottom - 10.0f + bounceOffset;
        float iconTop = iconBottom - sz;
        D2D1_RECT_F iconRect = D2D1::RectF(iconLeft, iconTop, iconLeft + sz, iconBottom);

        if (item.isStartButton) {
            // Draw crisp macOS-style 9-dot Launchpad / Start icon
            float cx = (iconRect.left + iconRect.right) * 0.5f;
            float cy = (iconRect.top + iconRect.bottom) * 0.5f;
            float tile = sz * 0.16f;
            float step = sz * 0.25f;
            const D2D1_COLOR_F colors[3][3] = {
                {D2D1::ColorF(0.35f, 0.78f, 1.0f, eased), D2D1::ColorF(0.45f, 0.65f, 1.0f, eased), D2D1::ColorF(0.70f, 0.50f, 1.0f, eased)},
                {D2D1::ColorF(0.30f, 0.88f, 0.72f, eased), D2D1::ColorF(0.98f, 0.84f, 0.35f, eased), D2D1::ColorF(1.0f, 0.48f, 0.52f, eased)},
                {D2D1::ColorF(0.55f, 0.90f, 0.45f, eased), D2D1::ColorF(1.0f, 0.68f, 0.28f, eased), D2D1::ColorF(0.95f, 0.38f, 0.75f, eased)},
            };
            if (m_gfx->tileBrush) {
                for (int r = -1; r <= 1; r++) {
                    for (int c = -1; c <= 1; c++) {
                        m_gfx->tileBrush->SetColor(colors[r + 1][c + 1]);
                        float tx = cx + c * step - tile * 0.5f;
                        float ty = cy + r * step - tile * 0.5f;
                        ctx->FillRoundedRectangle(
                            D2D1::RoundedRect(D2D1::RectF(tx, ty, tx + tile, ty + tile),
                                              tile * 0.32f, tile * 0.32f),
                            m_gfx->tileBrush.Get());
                    }
                }
            }
        } else if (ID2D1Bitmap* bmp = GetItemBitmap(item)) {
            ctx->DrawBitmap(bmp, iconRect, eased, D2D1_INTERPOLATION_MODE_LINEAR);
        }

        if (m_cfg.dotIndicator && item.isActive && m_gfx->dotBrush) {
            float dotR = item.windows.size() > 1 ? 2.6f : 2.1f;
            ctx->FillEllipse(
                D2D1::Ellipse(D2D1::Point2F(item.centerX, pillBottom - 4.5f), dotR, dotR),
                m_gfx->dotBrush.Get());
        }
    }

    HRESULT hr = ctx->EndDraw();
    if (hr == D2DERR_RECREATE_TARGET) {
        DiscardDeviceResources();
        InitDeviceResources();
        return;
    }
    if (SUCCEEDED(hr)) {
        m_gfx->swapChain->Present(0, 0);
        m_gfx->dcompDevice->Commit();
    }
}

void StandaloneDock::RenderTooltip() {
    if (!m_tooltipHwnd || m_hoverIdx < 0 || m_hoverIdx >= static_cast<int>(m_items.size()) || !m_dockVisible) {
        HideTooltip();
        return;
    }
    if (m_tooltipIdx == m_hoverIdx && IsWindowVisible(m_tooltipHwnd)) {
        return;
    }
    m_tooltipIdx = m_hoverIdx;
    const auto& item = m_items[m_hoverIdx];
    std::wstring label = item.name;
    if (label.empty()) {
        HideTooltip();
        return;
    }

    if (!m_gfx || !m_gfx->dwrite) return;
    ComPtr<IDWriteTextFormat> fmt;
    m_gfx->dwrite->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_MEDIUM,
                                    DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                    12.5f, L"", &fmt);
    if (!fmt) return;
    fmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    fmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);

    ComPtr<IDWriteTextLayout> layout;
    m_gfx->dwrite->CreateTextLayout(label.c_str(), static_cast<UINT32>(label.size()),
                                    fmt.Get(), 300.0f, 30.0f, &layout);
    DWRITE_TEXT_METRICS tm{};
    if (layout) layout->GetMetrics(&tm);

    int dipW = std::clamp(static_cast<int>(std::ceil(tm.width + 22.0f)), 48, 280);
    int dipH = 26;
    int pxW = static_cast<int>(std::ceil(dipW * m_dpiScale));
    int pxH = static_cast<int>(std::ceil(dipH * m_dpiScale));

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
    if (hBmp && memDc) {
        HGDIOBJ old = SelectObject(memDc, hBmp);
        ComPtr<ID2D1DCRenderTarget> dcRt;
        D2D1_RENDER_TARGET_PROPERTIES rtp = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_DEFAULT,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
            96.0f * m_dpiScale, 96.0f * m_dpiScale);
        if (SUCCEEDED(m_gfx->d2dFactory->CreateDCRenderTarget(&rtp, &dcRt)) && dcRt) {
            RECT rc{0, 0, pxW, pxH};
            if (SUCCEEDED(dcRt->BindDC(memDc, &rc))) {
                dcRt->BeginDraw();
                dcRt->Clear(D2D1::ColorF(0, 0, 0, 0));
                ComPtr<ID2D1SolidColorBrush> bg, brd, txt;
                dcRt->CreateSolidColorBrush(D2D1::ColorF(0.12f, 0.13f, 0.15f, 0.88f), &bg);
                dcRt->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 0.16f), &brd);
                dcRt->CreateSolidColorBrush(D2D1::ColorF(0.97f, 0.97f, 0.99f, 1.0f), &txt);
                D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(
                    D2D1::RectF(0.5f, 0.5f, dipW - 0.5f, dipH - 0.5f), 8.0f, 8.0f);
                if (bg) dcRt->FillRoundedRectangle(rr, bg.Get());
                if (brd) dcRt->DrawRoundedRectangle(rr, brd.Get(), 1.0f);
                if (txt) {
                    dcRt->DrawText(label.c_str(), static_cast<UINT32>(label.size()),
                                   fmt.Get(), D2D1::RectF(4, 0, dipW - 4.0f, (float)dipH), txt.Get());
                }
                dcRt->EndDraw();

                int cx = m_winX + static_cast<int>(std::round(item.centerX * m_dpiScale));
                int tx = cx - pxW / 2;
                int pillTopPx = m_winY + m_winHeight - static_cast<int>(std::round((m_baseHeight + m_cfg.bottomGap) * m_dpiScale));
                int iconTopPx = pillTopPx - static_cast<int>(std::round((item.drawSize - m_cfg.iconSize) * m_dpiScale));
                int ty = iconTopPx - pxH - static_cast<int>(std::round(8.0f * m_dpiScale));
                POINT dst{tx, ty};
                SIZE sz{pxW, pxH};
                POINT src{0, 0};
                BLENDFUNCTION bf{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
                UpdateLayeredWindow(m_tooltipHwnd, nullptr, &dst, &sz, memDc, &src, 0, &bf, ULW_ALPHA);
                ShowWindow(m_tooltipHwnd, SW_SHOWNA);
                SetWindowPos(m_tooltipHwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            }
        }
        SelectObject(memDc, old);
        DeleteObject(hBmp);
    }
    if (memDc) DeleteDC(memDc);
}

void StandaloneDock::HideTooltip() {
    m_tooltipIdx = -1;
    if (m_tooltipHwnd && IsWindowVisible(m_tooltipHwnd)) {
        ShowWindow(m_tooltipHwnd, SW_HIDE);
    }
}

int StandaloneDock::HitTestItem(int x, int y) const {
    float dipX = x / m_dpiScale;
    float dipY = y / m_dpiScale;
    float dipH = m_winHeight / m_dpiScale;
    float pillBottom = dipH - m_cfg.bottomGap;
    float pillTop = pillBottom - m_baseHeight - 28.0f;
    if (dipY < pillTop || dipY > pillBottom) return -1;

    float bestDist = 1e9f;
    int best = -1;
    for (size_t i = 0; i < m_items.size(); i++) {
        float half = m_items[i].drawSize * 0.5f + m_cfg.iconGap * 0.5f;
        float d = std::fabs(dipX - m_items[i].centerX);
        if (d <= half && d < bestDist) {
            bestDist = d;
            best = static_cast<int>(i);
        }
    }
    return best;
}

void StandaloneDock::OnMouseMove(int x, int y) {
    if (!m_trackingMouse) {
        TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, m_hwnd, 0};
        TrackMouseEvent(&tme);
        m_trackingMouse = true;
    }
    m_mouseInside = true;
    KillTimer(m_hwnd, kHideDelayTimerId);
    if (m_cfg.autoHide) {
        SetTimer(m_hwnd, kTriggerHidePollId, 180, nullptr);
    }
    m_mouseX = x / m_dpiScale;
    m_hoverIdx = HitTestItem(x, y);
    if (m_hoverIdx >= 0) {
        RenderTooltip();
    } else {
        HideTooltip();
    }
    StartAnimTimer();
}

void StandaloneDock::OnMouseLeave() {
    m_trackingMouse = false;
    m_mouseInside = false;
    m_hoverIdx = -1;
    m_mouseX = -10000.0f;
    HideTooltip();
    StartAnimTimer();
    if (!IsIslandPanelOpen() && QpcSeconds() >= m_startSummonUntil) {
        ScheduleHide();
    } else if (m_cfg.autoHide) {
        SetTimer(m_hwnd, kTriggerHidePollId, 180, nullptr);
    }
}

void StandaloneDock::LaunchTarget(const std::wstring& target, const std::wstring& args, int itemIdx, bool asAdmin) {
    if (target.empty()) return;
    if (m_cfg.bounceOnLaunch && itemIdx >= 0 && itemIdx < static_cast<int>(m_items.size())) {
        m_items[itemIdx].bounceStart = QpcSeconds();
        StartAnimTimer();
    }
    std::wstring effectiveTarget = target;
    if (!asAdmin && args.empty() && ToLower(FileNameFromPath(target)) == L"explorer.exe") {
        std::wstring finder = ResolveSiblingMacFinder();
        if (!finder.empty()) effectiveTarget = std::move(finder);
    }
    SHELLEXECUTEINFOW sei{sizeof(sei)};
    sei.lpVerb = asAdmin ? L"runas" : L"open";
    sei.lpFile = effectiveTarget.c_str();
    sei.lpParameters = args.empty() ? nullptr : args.c_str();
    sei.nShow = SW_SHOWNORMAL;
    ShellExecuteExW(&sei);
}

void StandaloneDock::OnClick(int x, int y, bool middleButton) {
    int idx = HitTestItem(x, y);
    if (idx < 0 || idx >= static_cast<int>(m_items.size())) return;
    auto& item = m_items[idx];
    if (item.isStartButton) {
        StandaloneIslandTriggerLauncher();
        return;
    }
    m_startSummonUntil = 0.0;
    if (middleButton || item.windows.empty()) {
        LaunchTarget(item.target, item.args, idx);
        return;
    }
    if (item.windows.size() == 1) {
        HWND target = item.windows[0];
        if (GetForegroundWindow() == target && !IsIconic(target)) {
            ShowWindow(target, SW_MINIMIZE);
        } else {
            if (IsIconic(target)) ShowWindow(target, SW_RESTORE);
            SetForegroundWindow(target);
        }
        return;
    }
    item.cycleIndex = (item.cycleIndex + 1) % item.windows.size();
    HWND target = item.windows[item.cycleIndex];
    if (IsIconic(target)) ShowWindow(target, SW_RESTORE);
    SetForegroundWindow(target);
}

void StandaloneDock::OnRightClick(int x, int y) {
    int idx = HitTestItem(x, y);
    HMENU menu = CreatePopupMenu();
    if (!menu) return;

    enum Cmd {
        kCmdLaunch = 1,
        kCmdLaunchAdmin = 7,
        kCmdTogglePin = 2,
        kCmdCloseAll = 3,
        kCmdAutoHide = 4,
        kCmdReload = 5,
        kCmdQuit = 6
    };

    if (idx >= 0 && idx < static_cast<int>(m_items.size()) && !m_items[idx].isStartButton) {
        const auto& item = m_items[idx];
        AppendMenuW(menu, MF_STRING, kCmdLaunch, item.name.c_str());
        AppendMenuW(menu, MF_STRING, kCmdLaunchAdmin, L"Ex\u00e9cuter en tant qu'administrateur");
        AppendMenuW(menu, MF_STRING, kCmdTogglePin,
                    item.isPinned ? L"Unpin from Dock" : L"Pin to Dock");
        if (!item.windows.empty()) {
            AppendMenuW(menu, MF_STRING, kCmdCloseAll, L"Close window");
        }
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    }
    AppendMenuW(menu, MF_STRING | (m_cfg.autoHide ? MF_CHECKED : 0),
                kCmdAutoHide, L"Auto-hide Dock");
    AppendMenuW(menu, MF_STRING, kCmdReload, L"Reload settings");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kCmdQuit, L"Quit MacIslandDock");

    POINT pt{x, y};
    ClientToScreen(m_hwnd, &pt);
    m_menuOpen = true;
    SetForegroundWindow(m_hwnd);
    int cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, m_hwnd, nullptr);
    m_menuOpen = false;
    DestroyMenu(menu);

    switch (cmd) {
        case kCmdLaunch:
            if (idx >= 0 && idx < static_cast<int>(m_items.size())) {
                LaunchTarget(m_items[idx].target, m_items[idx].args, idx, false);
            }
            break;
        case kCmdLaunchAdmin:
            if (idx >= 0 && idx < static_cast<int>(m_items.size())) {
                LaunchTarget(m_items[idx].target, m_items[idx].args, idx, true);
            }
            break;
        case kCmdTogglePin:
            if (idx >= 0 && idx < static_cast<int>(m_items.size())) {
                const auto& item = m_items[idx];
                if (item.isPinned) {
                    std::erase_if(m_pins, [&](const DockPin& p) { return ToLower(p.target) == item.key; });
                } else {
                    DockPin p;
                    p.name = item.name;
                    p.target = item.target;
                    p.args = item.args;
                    p.iconPath = item.iconPath;
                    m_pins.push_back(std::move(p));
                }
                SavePins();
                RebuildItems();
                UpdateGeometryAndRender(true);
            }
            break;
        case kCmdCloseAll:
            if (idx >= 0 && idx < static_cast<int>(m_items.size())) {
                for (HWND w : m_items[idx].windows) {
                    PostMessageW(w, WM_CLOSE, 0, 0);
                }
            }
            break;
        case kCmdAutoHide:
            m_cfg.autoHide = !m_cfg.autoHide;
            WhShim_SetSettingInt(L"hiding.autoHide", m_cfg.autoHide ? 1 : 0);
            ReloadSettings();
            break;
        case kCmdReload:
            StandaloneIslandReloadSettings();
            ReloadSettings();
            break;
        case kCmdQuit:
            PostQuitMessage(0);
            break;
    }
    if (m_cfg.autoHide && !m_mouseInside) {
        ScheduleHide();
    }
}

void CALLBACK StandaloneDock::WinEventProc(HWINEVENTHOOK, DWORD event, HWND hwnd,
                                           LONG idObject, LONG idChild, DWORD, DWORD) {
    if (!g_dockInstance || !g_dockInstance->m_hwnd) return;
    bool relevant = (event == EVENT_SYSTEM_FOREGROUND ||
                     event == EVENT_SYSTEM_MINIMIZESTART ||
                     event == EVENT_SYSTEM_MINIMIZEEND) ||
                    (idObject == OBJID_WINDOW && idChild == CHILDID_SELF &&
                     hwnd && GetAncestor(hwnd, GA_ROOT) == hwnd);
    if (!relevant) return;
    SetTimer(g_dockInstance->m_hwnd, kRefreshDebounceTimerId, 120, nullptr);
}

LRESULT CALLBACK StandaloneDock::WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* self = reinterpret_cast<StandaloneDock*>(GetWindowLongPtrW(hWnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = reinterpret_cast<StandaloneDock*>(cs->lpCreateParams);
        SetWindowLongPtrW(hWnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        return TRUE;
    }
    if (!self) return DefWindowProcW(hWnd, msg, wParam, lParam);

    switch (msg) {
        case WM_NCHITTEST: {
            POINT pt{static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam))};
            ScreenToClient(hWnd, &pt);
            float dipX = pt.x / self->m_dpiScale;
            float dipY = pt.y / self->m_dpiScale;
            if (!self->m_dockVisible ||
                dipX < self->m_pillLeft - 14.0f || dipX > self->m_pillRight + 14.0f ||
                dipY < self->m_pillTop - 28.0f || dipY > self->m_pillBottom + self->m_cfg.bottomGap + 4.0f) {
                return HTTRANSPARENT;
            }
            return HTCLIENT;
        }
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;
        case WM_DPICHANGED:
            return 0;
        case WM_APP_DOCK_VSYNC:
            self->m_framePending.store(false, std::memory_order_release);
            if (self->m_animating.load(std::memory_order_acquire)) {
                self->StepAnimation();
            }
            return 0;
        case WM_MOUSEMOVE:
            self->OnMouseMove(static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam)));
            return 0;
        case WM_MOUSELEAVE:
            self->OnMouseLeave();
            return 0;
        case WM_LBUTTONUP:
            self->OnClick(static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam)), false);
            return 0;
        case WM_MBUTTONUP:
            self->OnClick(static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam)), true);
            return 0;
        case WM_RBUTTONUP:
            self->OnRightClick(static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam)));
            return 0;
        case WM_TIMER:
            if (wParam == kHideDelayTimerId) {
                KillTimer(hWnd, kHideDelayTimerId);
                if (IsIslandPanelOpen() || QpcSeconds() < self->m_startSummonUntil) {
                    if (self->m_cfg.autoHide) {
                        SetTimer(hWnd, kTriggerHidePollId, 180, nullptr);
                    }
                    return 0;
                }
                if (!self->m_mouseInside && !self->m_menuOpen && self->m_cfg.autoHide) {
                    self->m_dockTargetVisible = false;
                    self->StartAnimTimer();
                }
                return 0;
            }
            if (wParam == kRefreshDebounceTimerId) {
                KillTimer(hWnd, kRefreshDebounceTimerId);
                if (!self->m_dockVisible) {
                    self->m_dirtyLayout = true;
                    return 0;
                }
                self->RebuildItems();
                self->UpdateGeometryAndRender(true);
                self->m_dirtyLayout = false;
                return 0;
            }
            if (wParam == kTriggerHidePollId) {
                POINT pt{};
                if (GetCursorPos(&pt) && self->m_dockVisible) {
                    bool heldOpen = IsIslandPanelOpen() || QpcSeconds() < self->m_startSummonUntil;
                    RECT activeRc{
                        self->m_winX + static_cast<int>(std::floor((self->m_pillLeft - 16.0f) * self->m_dpiScale)),
                        self->m_winY + static_cast<int>(std::floor((self->m_pillTop - 32.0f) * self->m_dpiScale)),
                        self->m_winX + static_cast<int>(std::ceil((self->m_pillRight + 16.0f) * self->m_dpiScale)),
                        self->m_winY + self->m_winHeight
                    };
                    if (!PtInRect(&activeRc, pt) && !self->m_menuOpen) {
                        self->m_mouseInside = false;
                        self->m_hoverIdx = -1;
                        self->m_mouseX = -10000.0f;
                        self->HideTooltip();
                        self->StartAnimTimer();
                        if (!heldOpen) {
                            KillTimer(hWnd, kTriggerHidePollId);
                            self->ScheduleHide();
                        }
                    }
                } else {
                    KillTimer(hWnd, kTriggerHidePollId);
                }
                return 0;
            }
            break;
        case WM_DISPLAYCHANGE:
            self->OnDisplayChange();
            return 0;
    }
    return DefWindowProcW(hWnd, msg, wParam, lParam);
}

LRESULT CALLBACK StandaloneDock::TriggerWndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* self = reinterpret_cast<StandaloneDock*>(GetWindowLongPtrW(hWnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = reinterpret_cast<StandaloneDock*>(cs->lpCreateParams);
        SetWindowLongPtrW(hWnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        return TRUE;
    }
    if (self && msg == WM_DPICHANGED) {
        return 0;
    }
    if (self && msg == WM_MOUSEMOVE) {
        self->ShowDock();
        return 0;
    }
    return DefWindowProcW(hWnd, msg, wParam, lParam);
}

LRESULT CALLBACK StandaloneDock::TooltipWndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    return DefWindowProcW(hWnd, msg, wParam, lParam);
}
