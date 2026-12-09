#include "shell_host.h"
#include "island_core.h"

#include <shlobj.h>
#include <shobjidl.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <shellscalingapi.h>
#include <dwmapi.h>
#include <mmdeviceapi.h>
#include <endpointvolume.h>
#include <tlhelp32.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <string>
#include <thread>

using Microsoft::WRL::ComPtr;

namespace {

ShellHost* g_shellHost = nullptr;
std::atomic<bool> g_altTabSwitching{false};

constexpr UINT_PTR kTrayBroadcastTimerId = 1;
constexpr UINT WM_APP_OPEN_START = WM_APP + 211;
constexpr UINT WM_APP_ALTTAB_STEP = WM_APP + 212;
constexpr UINT WM_APP_ALTTAB_DONE = WM_APP + 213;
constexpr UINT WM_APP_ALTTAB_CLOSE = WM_APP + 214;
constexpr UINT WM_APP_OPEN_RUN = WM_APP + 215;
constexpr UINT WM_APP_OPEN_EXPLORER = WM_APP + 216;
constexpr UINT WM_APP_OPEN_SETTINGS = WM_APP + 217;
constexpr UINT WM_APP_TOGGLE_DESKTOP = WM_APP + 218;
constexpr UINT WM_APP_OPEN_SNIP = WM_APP + 219;
constexpr UINT WM_APP_CYCLE_LANG = WM_APP + 220;
constexpr UINT WM_APP_VOLUME_KEY = WM_APP + 221;
constexpr UINT WM_APP_SYNC_WALLPAPER = WM_APP + 222;
constexpr UINT WM_APP_OPEN_MONITOR = WM_APP + 223;

void LaunchSiblingOrFallback(PCWSTR siblingExe, PCWSTR args, PCWSTR fallbackExe, PCWSTR fallbackArgs) {
    WCHAR mod[MAX_PATH]{};
    DWORD n = GetModuleFileNameW(nullptr, mod, ARRAYSIZE(mod));
    if (n > 0 && n < ARRAYSIZE(mod)) {
        if (WCHAR* slash = wcsrchr(mod, L'\\')) {
            *(slash + 1) = L'\0';
            std::wstring cand = std::wstring(mod) + siblingExe;
            if (GetFileAttributesW(cand.c_str()) != INVALID_FILE_ATTRIBUTES) {
                ShellExecuteW(nullptr, L"open", cand.c_str(), args, nullptr, SW_SHOWNORMAL);
                return;
            }
        }
    }
    ShellExecuteW(nullptr, L"open", fallbackExe, fallbackArgs, nullptr, SW_SHOWNORMAL);
}

void SendDummyKey() {
    INPUT inputs[2]{};
    inputs[0].type = INPUT_KEYBOARD;
    inputs[0].ki.wVk = 0xE8;
    inputs[1].type = INPUT_KEYBOARD;
    inputs[1].ki.wVk = 0xE8;
    inputs[1].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(2, inputs, sizeof(INPUT));
}

void SendWinTapRelease(DWORD winVk) {
    INPUT inputs[3]{};
    inputs[0].type = INPUT_KEYBOARD;
    inputs[0].ki.wVk = 0xE8;
    inputs[1].type = INPUT_KEYBOARD;
    inputs[1].ki.wVk = 0xE8;
    inputs[1].ki.dwFlags = KEYEVENTF_KEYUP;
    inputs[2].type = INPUT_KEYBOARD;
    inputs[2].ki.wVk = static_cast<WORD>(winVk);
    inputs[2].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(3, inputs, sizeof(INPUT));
}

bool IsProcessRunningByName(PCWSTR exeName) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W pe{sizeof(pe)};
    bool found = false;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, exeName) == 0) {
                found = true;
                break;
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return found;
}

void KeepDialogInsideMonitor(HWND hWnd) {
    if (!hWnd || !IsWindowVisible(hWnd) || IsIconic(hWnd) || IsZoomed(hWnd)) return;
    if (GetAncestor(hWnd, GA_ROOT) != hWnd) return;
    LONG_PTR ex = GetWindowLongPtrW(hWnd, GWL_EXSTYLE);
    if (ex & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)) return;

    WCHAR cls[64]{};
    GetClassNameW(hWnd, cls, ARRAYSIZE(cls));
    if (_wcsicmp(cls, L"Shell_TrayWnd") == 0 ||
        wcsncmp(cls, L"MacIslandDock", 13) == 0 ||
        wcsncmp(cls, L"WindhawkMacIslandDock", 21) == 0) {
        return;
    }

    RECT r{};
    if (!GetWindowRect(hWnd, &r) || r.right <= r.left || r.bottom <= r.top) return;
    HMONITOR mon = MonitorFromWindow(hWnd, MONITOR_DEFAULTTONULL);
    if (!mon) return;
    MONITORINFO mi{sizeof(mi)};
    if (!GetMonitorInfoW(mon, &mi)) return;

    const RECT& a = mi.rcWork;
    int w = r.right - r.left;
    int h = r.bottom - r.top;
    if (w > (a.right - a.left) || h > (a.bottom - a.top)) return;

    int nx = std::clamp(static_cast<int>(r.left), static_cast<int>(a.left), static_cast<int>(a.right - w));
    int ny = std::clamp(static_cast<int>(r.top), static_cast<int>(a.top), static_cast<int>(a.bottom - h));
    if (nx != r.left || ny != r.top) {
        SetWindowPos(hWnd, nullptr, nx, ny, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
}

bool IsStartupEntryDisabled(HKEY root, PCWSTR approvedSubkey, DWORD samFlags, PCWSTR valueName) {
    if (!valueName || !valueName[0]) return false;
    std::wstring path = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\";
    path += approvedSubkey;
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(root, path.c_str(), 0, KEY_READ | samFlags, &hKey) != ERROR_SUCCESS) {
        return false;
    }
    BYTE buf[64]{};
    DWORD sz = sizeof(buf);
    DWORD type = 0;
    bool disabled = false;
    if (RegQueryValueExW(hKey, valueName, nullptr, &type, buf, &sz) == ERROR_SUCCESS &&
        type == REG_BINARY && sz >= 1 && (buf[0] & 1) != 0) {
        disabled = true;
    }
    RegCloseKey(hKey);
    return disabled;
}

void SplitCommandFallback(const std::wstring& s, std::wstring& file, std::wstring& params) {
    if (s.empty()) return;
    if (s[0] == L'"') {
        size_t q2 = s.find(L'"', 1);
        if (q2 != std::wstring::npos) {
            file = s.substr(1, q2 - 1);
            if (q2 + 1 < s.size()) params = s.substr(q2 + 1);
        } else {
            file = s;
        }
        return;
    }
    if (GetFileAttributesW(s.c_str()) != INVALID_FILE_ATTRIBUTES) {
        file = s;
        return;
    }
    // Scan known executable/shortcut extension boundaries before falling back to first space
    std::wstring lower = s;
    for (auto& ch : lower) ch = static_cast<WCHAR>(towlower(ch));
    for (PCWSTR ext : {L".exe ", L".cmd ", L".bat ", L".lnk "}) {
        size_t pos = lower.find(ext);
        if (pos != std::wstring::npos) {
            size_t split = pos + wcslen(ext) - 1;
            file = s.substr(0, split);
            params = s.substr(split + 1);
            return;
        }
    }
    size_t sp = s.find(L' ');
    if (sp != std::wstring::npos) {
        file = s.substr(0, sp);
        params = s.substr(sp + 1);
    } else {
        file = s;
    }
}

void ExecuteShellTarget(PCWSTR cmdLine) {
    if (!cmdLine || !cmdLine[0]) return;
    WCHAR buf[2048]{};
    ExpandEnvironmentStringsW(cmdLine, buf, ARRAYSIZE(buf));
    std::wstring s = buf;
    size_t first = s.find_first_not_of(L" \t");
    if (first == std::wstring::npos) return;
    size_t last = s.find_last_not_of(L" \t");
    s = s.substr(first, last - first + 1);

    // Let CreateProcessW handle both quoted and unquoted paths containing spaces natively
    std::wstring mutableCmd = s;
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(nullptr, mutableCmd.data(), nullptr, nullptr, FALSE,
                       CREATE_DEFAULT_ERROR_MODE, nullptr, nullptr, &si, &pi)) {
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
        return;
    }

    std::wstring file, params;
    SplitCommandFallback(s, file, params);
    SHELLEXECUTEINFOW sei{sizeof(sei)};
    sei.fMask = SEE_MASK_FLAG_NO_UI | SEE_MASK_ASYNCOK;
    sei.lpVerb = L"open";
    sei.lpFile = file.c_str();
    sei.lpParameters = params.empty() ? nullptr : params.c_str();
    sei.nShow = SW_SHOWDEFAULT;
    ShellExecuteExW(&sei);
}

void RunRegistryRunKey(HKEY root, PCWSTR subkey, PCWSTR approvedSubkey, DWORD samFlags) {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(root, subkey, 0, KEY_READ | samFlags, &hKey) != ERROR_SUCCESS) {
        return;
    }
    DWORD count = 0, maxName = 0, maxData = 0;
    if (RegQueryInfoKeyW(hKey, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                         &count, &maxName, &maxData, nullptr, nullptr) == ERROR_SUCCESS) {
        std::vector<WCHAR> name(maxName + 2);
        std::vector<BYTE> data(maxData + 4);
        for (DWORD i = 0; i < count; i++) {
            DWORD nl = static_cast<DWORD>(name.size());
            DWORD dl = static_cast<DWORD>(data.size());
            DWORD type = 0;
            if (RegEnumValueW(hKey, i, name.data(), &nl, nullptr, &type, data.data(), &dl) == ERROR_SUCCESS &&
                (type == REG_SZ || type == REG_EXPAND_SZ) && dl >= sizeof(WCHAR)) {
                if (IsStartupEntryDisabled(root, approvedSubkey, samFlags, name.data())) {
                    continue;
                }
                ExecuteShellTarget(reinterpret_cast<PCWSTR>(data.data()));
            }
        }
    }
    RegCloseKey(hKey);
}

void RunStartupFolder(REFKNOWNFOLDERID folderId, HKEY approvedRoot) {
    PWSTR path = nullptr;
    if (FAILED(SHGetKnownFolderPath(folderId, 0, nullptr, &path)) || !path) return;
    std::wstring dir(path);
    CoTaskMemFree(path);
    WIN32_FIND_DATAW fd{};
    HANDLE hFind = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (hFind == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        if (_wcsicmp(fd.cFileName, L"desktop.ini") == 0) continue;
        if (IsStartupEntryDisabled(approvedRoot, L"StartupFolder", 0, fd.cFileName)) {
            continue;
        }
        std::wstring full = dir + L"\\" + fd.cFileName;
        SHELLEXECUTEINFOW sei{sizeof(sei)};
        sei.fMask = SEE_MASK_FLAG_NO_UI | SEE_MASK_ASYNCOK;
        sei.lpVerb = L"open";
        sei.lpFile = full.c_str();
        sei.nShow = SW_SHOWDEFAULT;
        ShellExecuteExW(&sei);
    } while (FindNextFileW(hFind, &fd));
    FindClose(hFind);
}

}  // namespace

ShellHost::~ShellHost() {
    Stop();
}

bool ShellHost::Start(bool shellMode, bool hideStockTaskbar) {
    g_shellHost = this;
    m_shellMode = shellMode;
    m_hideTaskbar = hideStockTaskbar;
    m_taskbarBroadcastDone = false;
    m_msgSendTrayIcons = RegisterWindowMessageW(L"WindhawkMacIslandDock_SendTrayIcons");
    m_msgTaskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");

    if (HWND existing = FindWindowW(L"Shell_TrayWnd", nullptr)) {
        DWORD pid = 0;
        GetWindowThreadProcessId(existing, &pid);
        if (pid && pid != GetCurrentProcessId()) {
            m_realExplorerTrayWnd = existing;
        }
    }

    if (m_shellMode) {
        if (!StartShellWindows()) {
            return false;
        }
        m_altTab.Init(&g_altTabSwitching);
        RegisterShellHotkeys();
        m_kbHook = SetWindowsHookExW(WH_KEYBOARD_LL, LowLevelKeyboardProc,
                                     GetModuleHandleW(nullptr), 0);
        m_strayHook = SetWinEventHook(EVENT_OBJECT_SHOW, EVENT_OBJECT_SHOW, nullptr,
                                      StrayWindowProc, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
        EnsureInputMethodHostAsync();
    } else {
        if (m_hideTaskbar) {
            HideStockTaskbars();
        }
        CreateTrayProxyWindow();
    }
    return true;
}

void ShellHost::Stop() {
    StandaloneIslandKeepTrayIcons();
    ReleaseWallpaperCache();
    g_altTabSwitching.store(false, std::memory_order_release);
    if (m_strayHook) {
        UnhookWinEvent(m_strayHook);
        m_strayHook = nullptr;
    }
    if (m_kbHook) {
        UnhookWindowsHookEx(m_kbHook);
        m_kbHook = nullptr;
    }
    m_altTab.Shutdown();
    m_runDialog.Shutdown();
    if (m_startupMutex) {
        CloseHandle(m_startupMutex);
        m_startupMutex = nullptr;
    }
    if (m_trayWnd) {
        KillTimer(m_trayWnd, kTrayBroadcastTimerId);
    }
    if (m_shellMode) {
        UnregisterShellHotkeys();
        if (m_trayNotifyWnd) { DestroyWindow(m_trayNotifyWnd); m_trayNotifyWnd = nullptr; }
        if (m_trayWnd) { DestroyWindow(m_trayWnd); m_trayWnd = nullptr; }
        DestroyWallpaperWindows();
    } else {
        if (m_trayNotifyWnd) { DestroyWindow(m_trayNotifyWnd); m_trayNotifyWnd = nullptr; }
        if (m_trayWnd) { DestroyWindow(m_trayWnd); m_trayWnd = nullptr; }
        RestoreStockTaskbars();
        if (m_realExplorerTrayWnd && IsWindow(m_realExplorerTrayWnd) && m_msgTaskbarCreated) {
            PostMessageW(HWND_BROADCAST, m_msgTaskbarCreated, 0, 0);
        }
    }
    if (g_shellHost == this) {
        g_shellHost = nullptr;
    }
}

void ShellHost::HideStockTaskbars() {
    m_hiddenTaskbars.clear();
    if (HWND mainBar = FindWindowW(L"Shell_TrayWnd", nullptr)) {
        if (IsWindowVisible(mainBar)) {
            ShowWindow(mainBar, SW_HIDE);
            m_hiddenTaskbars.push_back(mainBar);
        }
    }
    EnumWindows([](HWND hwnd, LPARAM lParam) -> BOOL {
        auto* list = reinterpret_cast<std::vector<HWND>*>(lParam);
        WCHAR cls[64]{};
        if (GetClassNameW(hwnd, cls, ARRAYSIZE(cls)) &&
            _wcsicmp(cls, L"Shell_SecondaryTrayWnd") == 0 &&
            IsWindowVisible(hwnd)) {
            ShowWindow(hwnd, SW_HIDE);
            list->push_back(hwnd);
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&m_hiddenTaskbars));
}

void ShellHost::RestoreStockTaskbars() {
    for (HWND hwnd : m_hiddenTaskbars) {
        if (hwnd && IsWindow(hwnd)) {
            ShowWindow(hwnd, SW_SHOWNA);
        }
    }
    m_hiddenTaskbars.clear();
}

void ShellHost::BroadcastTaskbarCreated() {
    if (m_taskbarBroadcastDone) return;
    m_taskbarBroadcastDone = true;
    if (m_trayWnd) {
        KillTimer(m_trayWnd, kTrayBroadcastTimerId);
        // Ensure our Shell_TrayWnd stays top of Z-order so FindWindowW("Shell_TrayWnd") hits us first
        SetWindowPos(m_trayWnd, HWND_TOPMOST, -32000, -32000, 0, 0,
                     SWP_NOSIZE | SWP_NOACTIVATE);
    }
    if (m_msgTaskbarCreated) {
        PostMessageW(HWND_BROADCAST, m_msgTaskbarCreated, 0, 0);
    }
}

void ShellHost::CreateTrayProxyWindow() {
    HINSTANCE hInst = GetModuleHandleW(nullptr);
    WNDCLASSEXW tc{sizeof(tc)};
    tc.lpfnWndProc = TrayWndProc;
    tc.hInstance = hInst;
    tc.lpszClassName = L"Shell_TrayWnd";
    RegisterClassExW(&tc);

    WNDCLASSEXW tnc{sizeof(tnc)};
    tnc.lpfnWndProc = DefWindowProcW;
    tnc.hInstance = hInst;
    tnc.lpszClassName = L"TrayNotifyWnd";
    RegisterClassExW(&tnc);

    m_trayWnd = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        L"Shell_TrayWnd", L"", WS_POPUP,
        -32000, -32000, 1, 1, nullptr, nullptr, hInst, this);
    if (m_trayWnd) {
        m_trayNotifyWnd = CreateWindowExW(
            0, L"TrayNotifyWnd", L"", WS_CHILD,
            0, 0, 1, 1, m_trayWnd, nullptr, hInst, nullptr);
        SetWindowPos(m_trayWnd, HWND_TOPMOST, -32000, -32000, 0, 0, SWP_NOACTIVATE);
        ChangeWindowMessageFilterEx(m_trayWnd, WM_COPYDATA, MSGFLT_ALLOW, nullptr);
        if (m_msgSendTrayIcons) {
            ChangeWindowMessageFilterEx(m_trayWnd, m_msgSendTrayIcons, MSGFLT_ALLOW, nullptr);
        }
        StandaloneIslandTakeBackTrayIcons();
        SetTimer(m_trayWnd, kTrayBroadcastTimerId, 1200, nullptr);
    }
}

void ShellHost::DestroyWallpaperWindows() {
    m_desktopIcons.Detach();
    m_primaryWallpaperWnd = nullptr;
    for (HWND hw : m_wallpaperWnds) {
        if (hw && IsWindow(hw)) {
            DestroyWindow(hw);
        }
    }
    m_wallpaperWnds.clear();
    m_monitorLayouts.clear();
}

void ShellHost::SyncWallpaperWindows() {
    std::vector<WallpaperMonitorLayout> current;
    EnumDisplayMonitors(
        nullptr, nullptr,
        [](HMONITOR hMon, HDC, LPRECT rc, LPARAM lp) -> BOOL {
            if (!rc) return TRUE;
            int w = rc->right - rc->left;
            int h = rc->bottom - rc->top;
            if (w <= 0 || h <= 0) return TRUE;
            auto* out = reinterpret_cast<std::vector<WallpaperMonitorLayout>*>(lp);
            UINT dx = 96, dy = 96;
            if (FAILED(GetDpiForMonitor(hMon, MDT_EFFECTIVE_DPI, &dx, &dy)) || dx == 0) {
                dx = 96;
            }
            MONITORINFO mi{sizeof(mi)};
            bool isPrimary = (GetMonitorInfoW(hMon, &mi) && (mi.dwFlags & MONITORINFOF_PRIMARY));
            out->push_back(WallpaperMonitorLayout{hMon, *rc, dx, isPrimary});
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&current));

    if (!m_wallpaperWnds.empty() && current.size() == m_monitorLayouts.size()) {
        bool same = true;
        for (size_t i = 0; i < current.size(); i++) {
            const auto& a = current[i];
            const auto& b = m_monitorLayouts[i];
            if (a.monitor != b.monitor || a.dpi != b.dpi || a.primary != b.primary ||
                !EqualRect(&a.rect, &b.rect)) {
                same = false;
                break;
            }
        }
        if (same) {
            return;
        }
    }

    DestroyWallpaperWindows();
    ReleaseWallpaperCache();
    EnsureWallpaperLoaded();

    HINSTANCE hInst = GetModuleHandleW(nullptr);
    HWND primaryHwnd = nullptr;
    float primaryDpi = 1.0f;
    HWND fallbackHwnd = nullptr;
    float fallbackDpi = 1.0f;

    for (const auto& mon : current) {
        int x = mon.rect.left;
        int y = mon.rect.top;
        int w = mon.rect.right - mon.rect.left;
        int h = mon.rect.bottom - mon.rect.top;
        HWND hw = CreateWindowExW(
            WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
            L"MacIslandDock_Wallpaper", L"", WS_POPUP | WS_CLIPCHILDREN,
            x, y, w, h, nullptr, nullptr, hInst, this);
        if (hw) {
            // Re-assert exact physical coordinates under mixed-DPI setups before first paint
            SetWindowPos(hw, HWND_BOTTOM, x, y, w, h, SWP_NOACTIVATE);
            ShowWindow(hw, SW_SHOWNA);
            UpdateWindow(hw);
            m_wallpaperWnds.push_back(hw);

            float dpiScale = mon.dpi / 96.0f;
            if (mon.primary) {
                primaryHwnd = hw;
                primaryDpi = dpiScale;
            } else if (!fallbackHwnd) {
                fallbackHwnd = hw;
                fallbackDpi = dpiScale;
            }
        }
    }
    m_monitorLayouts = std::move(current);

    HWND target = primaryHwnd ? primaryHwnd : fallbackHwnd;
    float targetDpi = primaryHwnd ? primaryDpi : fallbackDpi;
    if (target) {
        m_primaryWallpaperWnd = target;
        m_desktopIcons.Attach(target, targetDpi);
    }
}

bool ShellHost::StartShellWindows() {
    HINSTANCE hInst = GetModuleHandleW(nullptr);

    // Register & create one wallpaper host window per monitor (mixed-DPI safe)
    WNDCLASSEXW wpc{sizeof(wpc)};
    wpc.lpfnWndProc = WallpaperWndProc;
    wpc.hInstance = hInst;
    wpc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wpc.hbrBackground = CreateSolidBrush(RGB(18, 20, 26));
    wpc.lpszClassName = L"MacIslandDock_Wallpaper";
    RegisterClassExW(&wpc);

    SyncWallpaperWindows();

    // Hide gray minimized stubs on the desktop since the Dock tracks minimized windows
    MINIMIZEDMETRICS mm{sizeof(mm)};
    mm.iArrange = ARW_HIDE;
    SystemParametersInfoW(SPI_SETMINIMIZEDMETRICS, mm.cbSize, &mm, 0);

    // Only create Shell_TrayWnd if Explorer isn't already hosting one
    if (!m_realExplorerTrayWnd) {
        CreateTrayProxyWindow();
        if (m_trayWnd) {
            BroadcastTaskbarCreated();
        }
    }
    return true;
}

void ShellHost::RegisterShellHotkeys() {
    // Win+* and Alt+Tab are handled cleanly in LowLevelKeyboardProc in shell mode.
}

void ShellHost::UnregisterShellHotkeys() {
}

void ShellHost::LaunchStartupAppsAsync() {
    if (!m_shellMode) return;
    WCHAR sysDir[MAX_PATH]{};
    if (GetSystemDirectoryW(sysDir, ARRAYSIZE(sysDir))) {
        std::wstring sar = std::wstring(sysDir) + L"\\ShellAppRuntime.exe";
        if (GetFileAttributesW(sar.c_str()) != INVALID_FILE_ATTRIBUTES ||
            IsProcessRunningByName(L"ShellAppRuntime.exe")) {
            // On Windows 11 24H2+, ShellAppRuntime.exe (started in EnsureInputMethodHostAsync)
            // already executes Windows' native Run/Startup entries; running our own copy
            // causes duplicate startup apps (2x Weixin, 2x QQ, 2x SecurityHealthSystray, etc.).
            return;
        }
    }
    if (m_startupMutex) return;
    m_startupMutex = CreateMutexW(nullptr, TRUE, L"Local\\MacIslandDockStartupDone");
    if (!m_startupMutex || GetLastError() == ERROR_ALREADY_EXISTS) {
        if (m_startupMutex) {
            CloseHandle(m_startupMutex);
            m_startupMutex = nullptr;
        }
        return;
    }
    std::thread([this]() {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        Sleep(400);
        LaunchStartupAppsOnce();
        CoUninitialize();
    }).detach();
}

void ShellHost::LaunchStartupAppsOnce() {
    RunRegistryRunKey(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", L"Run", 0);
    RunRegistryRunKey(HKEY_LOCAL_MACHINE, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", L"Run", KEY_WOW64_64KEY);
    RunRegistryRunKey(HKEY_LOCAL_MACHINE, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", L"Run32", KEY_WOW64_32KEY);
    RunStartupFolder(FOLDERID_Startup, HKEY_CURRENT_USER);
    RunStartupFolder(FOLDERID_CommonStartup, HKEY_LOCAL_MACHINE);
}

void ShellHost::ReleaseWallpaperCache() {
    if (m_wpBitmap) {
        DeleteObject(m_wpBitmap);
        m_wpBitmap = nullptr;
    }
    m_wpLoadedPath.clear();
    m_wpWidth = 0;
    m_wpHeight = 0;
}

bool ShellHost::EnsureWallpaperLoaded() {
    WCHAR wpPath[MAX_PATH * 2]{};
    DWORD sz = sizeof(wpPath);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Control Panel\\Desktop", L"WallPaper",
                     RRF_RT_REG_SZ, nullptr, wpPath, &sz) != ERROR_SUCCESS ||
        !wpPath[0] || GetFileAttributesW(wpPath) == INVALID_FILE_ATTRIBUTES) {
        PWSTR appData = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &appData)) && appData) {
            std::wstring transcoded = std::wstring(appData) + L"\\Microsoft\\Windows\\Themes\\TranscodedWallpaper";
            CoTaskMemFree(appData);
            if (GetFileAttributesW(transcoded.c_str()) != INVALID_FILE_ATTRIBUTES) {
                wcsncpy_s(wpPath, transcoded.c_str(), _TRUNCATE);
            }
        }
    }
    if (!wpPath[0]) return false;

    if (m_wpBitmap && m_wpLoadedPath == wpPath && m_wpWidth > 0 && m_wpHeight > 0) {
        return true;
    }

    ReleaseWallpaperCache();

    ComPtr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&wic)))) {
        return false;
    }
    ComPtr<IWICBitmapDecoder> dec;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> conv;
    if (FAILED(wic->CreateDecoderFromFilename(wpPath, nullptr, GENERIC_READ,
                                              WICDecodeMetadataCacheOnLoad, &dec)) ||
        FAILED(dec->GetFrame(0, &frame)) ||
        FAILED(wic->CreateFormatConverter(&conv))) {
        return false;
    }
    UINT iw = 0, ih = 0;
    if (FAILED(frame->GetSize(&iw, &ih)) || iw == 0 || ih == 0) return false;

    // Downscale wallpaper to the largest active monitor resolution so RAM stays tiny
    struct MaxMonCtx { int maxW = 0; int maxH = 0; } monMax{};
    EnumDisplayMonitors(
        nullptr, nullptr,
        [](HMONITOR, HDC, LPRECT rc, LPARAM lp) -> BOOL {
            if (rc) {
                auto* m = reinterpret_cast<MaxMonCtx*>(lp);
                m->maxW = std::max(m->maxW, static_cast<int>(rc->right - rc->left));
                m->maxH = std::max(m->maxH, static_cast<int>(rc->bottom - rc->top));
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&monMax));
    if (monMax.maxW <= 0) monMax.maxW = GetSystemMetrics(SM_CXSCREEN);
    if (monMax.maxH <= 0) monMax.maxH = GetSystemMetrics(SM_CYSCREEN);

    ComPtr<IWICBitmapSource> srcBmp = frame;
    double scale = std::max(static_cast<double>(monMax.maxW) / static_cast<double>(iw),
                            static_cast<double>(monMax.maxH) / static_cast<double>(ih));
    if (scale > 0.0 && scale < 1.0) {
        UINT dstW = std::max<UINT>(1, static_cast<UINT>(std::lround(iw * scale)));
        UINT dstH = std::max<UINT>(1, static_cast<UINT>(std::lround(ih * scale)));
        ComPtr<IWICBitmapScaler> scaler;
        if (SUCCEEDED(wic->CreateBitmapScaler(&scaler)) && scaler &&
            SUCCEEDED(scaler->Initialize(frame.Get(), dstW, dstH, WICBitmapInterpolationModeFant))) {
            srcBmp = scaler;
            iw = dstW;
            ih = dstH;
        }
    }

    if (FAILED(conv->Initialize(srcBmp.Get(), GUID_WICPixelFormat32bppBGRA,
                                WICBitmapDitherTypeNone, nullptr, 0.0,
                                WICBitmapPaletteTypeMedianCut))) {
        return false;
    }

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = static_cast<LONG>(iw);
    bmi.bmiHeader.biHeight = -static_cast<LONG>(ih);  // top-down DIB
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HDC screen = GetDC(nullptr);
    HBITMAP hBmp = CreateDIBSection(screen, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, screen);
    if (!hBmp || !bits) {
        if (hBmp) DeleteObject(hBmp);
        return false;
    }

    if (FAILED(conv->CopyPixels(nullptr, iw * 4, iw * ih * 4, static_cast<BYTE*>(bits)))) {
        DeleteObject(hBmp);
        return false;
    }

    m_wpBitmap = hBmp;
    m_wpWidth = iw;
    m_wpHeight = ih;
    m_wpLoadedPath = wpPath;
    return true;
}

void ShellHost::PaintWallpaper(HWND hwnd, HDC hdc) {
    RECT rc{};
    GetClientRect(hwnd, &rc);
    int dstW = rc.right - rc.left;
    int dstH = rc.bottom - rc.top;
    if (dstW <= 0 || dstH <= 0) return;

    HBRUSH dark = CreateSolidBrush(RGB(18, 20, 26));
    FillRect(hdc, &rc, dark);
    DeleteObject(dark);

    if (!EnsureWallpaperLoaded() || !m_wpBitmap || m_wpWidth == 0 || m_wpHeight == 0) {
        return;
    }

    HDC memDc = CreateCompatibleDC(hdc);
    if (!memDc) return;
    HGDIOBJ oldBmp = SelectObject(memDc, m_wpBitmap);
    SetStretchBltMode(hdc, HALFTONE);
    SetBrushOrgEx(hdc, 0, 0, nullptr);

    // Aspect-fill (cover, centered crop) for this monitor window
    double imgAspect = static_cast<double>(m_wpWidth) / static_cast<double>(m_wpHeight);
    double monAspect = static_cast<double>(dstW) / static_cast<double>(dstH);
    int srcX = 0, srcY = 0;
    int srcW = static_cast<int>(m_wpWidth);
    int srcH = static_cast<int>(m_wpHeight);
    if (imgAspect > monAspect) {
        srcW = std::max(1, static_cast<int>(std::lround(m_wpHeight * monAspect)));
        srcX = std::max(0, (static_cast<int>(m_wpWidth) - srcW) / 2);
    } else if (monAspect > imgAspect) {
        srcH = std::max(1, static_cast<int>(std::lround(m_wpWidth / monAspect)));
        srcY = std::max(0, (static_cast<int>(m_wpHeight) - srcH) / 2);
    }
    StretchBlt(hdc, 0, 0, dstW, dstH, memDc, srcX, srcY, srcW, srcH, SRCCOPY);

    SelectObject(memDc, oldBmp);
    DeleteDC(memDc);
}

void CALLBACK ShellHost::StrayWindowProc(HWINEVENTHOOK, DWORD, HWND hwnd,
                                         LONG idObject, LONG idChild, DWORD, DWORD) {
    if (idObject == OBJID_WINDOW && idChild == CHILDID_SELF && hwnd) {
        KeepDialogInsideMonitor(hwnd);
    }
}

void ShellHost::OpenRunDialog() {
    ClipCursor(nullptr);
    AllowSetForegroundWindow(GetCurrentProcessId());
    m_runDialog.Show();
}

void ShellHost::ToggleDesktop() {
    bool hadLiveVisible = false;
    struct CheckCtx { bool* any; } chk{&hadLiveVisible};
    EnumWindows([](HWND h, LPARAM lp) -> BOOL {
        if (!IsWindowVisible(h) || IsIconic(h)) return TRUE;
        if (GetAncestor(h, GA_ROOT) != h) return TRUE;
        LONG_PTR ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
        if ((ex & WS_EX_TOOLWINDOW) && !(ex & WS_EX_APPWINDOW)) return TRUE;
        if (GetWindow(h, GW_OWNER) && !(ex & WS_EX_APPWINDOW)) return TRUE;
        DWORD cloaked = 0;
        if (SUCCEEDED(DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0) return TRUE;
        WCHAR cls[64]{};
        GetClassNameW(h, cls, ARRAYSIZE(cls));
        if (_wcsicmp(cls, L"Progman") == 0 || _wcsicmp(cls, L"WorkerW") == 0 ||
            _wcsicmp(cls, L"Shell_TrayWnd") == 0 || _wcsicmp(cls, L"Windows.UI.Core.CoreWindow") == 0 ||
            wcsncmp(cls, L"MacIslandDock", 13) == 0 || wcsncmp(cls, L"WindhawkMacIslandDock", 21) == 0) {
            return TRUE;
        }
        if (GetWindowTextLengthW(h) > 0) {
            *reinterpret_cast<CheckCtx*>(lp)->any = true;
            return FALSE;
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&chk));

    if (!hadLiveVisible && !m_desktopMinimized.empty()) {
        for (auto it = m_desktopMinimized.rbegin(); it != m_desktopMinimized.rend(); ++it) {
            if (*it && IsWindow(*it) && IsIconic(*it)) {
                ShowWindowAsync(*it, SW_RESTORE);
            }
        }
        m_desktopMinimized.clear();
        return;
    }

    m_desktopMinimized.clear();
    EnumWindows([](HWND h, LPARAM lp) -> BOOL {
        auto* list = reinterpret_cast<std::vector<HWND>*>(lp);
        if (!IsWindowVisible(h) || IsIconic(h)) return TRUE;
        if (GetAncestor(h, GA_ROOT) != h) return TRUE;
        LONG_PTR ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
        if ((ex & WS_EX_TOOLWINDOW) && !(ex & WS_EX_APPWINDOW)) return TRUE;
        if (GetWindow(h, GW_OWNER) && !(ex & WS_EX_APPWINDOW)) return TRUE;
        DWORD cloaked = 0;
        if (SUCCEEDED(DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0) return TRUE;
        WCHAR cls[64]{};
        GetClassNameW(h, cls, ARRAYSIZE(cls));
        if (_wcsicmp(cls, L"Progman") == 0 || _wcsicmp(cls, L"WorkerW") == 0 ||
            _wcsicmp(cls, L"Shell_TrayWnd") == 0 || _wcsicmp(cls, L"Windows.UI.Core.CoreWindow") == 0 ||
            wcsncmp(cls, L"MacIslandDock", 13) == 0 || wcsncmp(cls, L"WindhawkMacIslandDock", 21) == 0) {
            return TRUE;
        }
        if (GetWindowTextLengthW(h) > 0) {
            list->push_back(h);
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&m_desktopMinimized));

    for (HWND h : m_desktopMinimized) {
        ShowWindowAsync(h, SW_MINIMIZE);
    }
}

void ShellHost::CycleKeyboardLayout(bool backwards) {
    HKL list[32]{};
    int n = GetKeyboardLayoutList(ARRAYSIZE(list), list);
    if (n < 2) return;

    HWND fg = GetForegroundWindow();
    DWORD tid = fg ? GetWindowThreadProcessId(fg, nullptr) : 0;
    HKL cur = GetKeyboardLayout(tid);

    int idx = -1;
    for (int i = 0; i < n; i++) {
        if (list[i] == cur) {
            idx = i;
            break;
        }
    }
    int nextIdx = (idx < 0) ? 0 : (backwards ? (idx + n - 1) % n : (idx + 1) % n);
    HKL nextHkl = list[nextIdx];

    HWND target = fg;
    if (tid) {
        GUITHREADINFO gti{sizeof(gti)};
        if (GetGUIThreadInfo(tid, &gti) && gti.hwndFocus) {
            target = gti.hwndFocus;
        }
    }
    if (target) {
        PostMessageW(target, WM_INPUTLANGCHANGEREQUEST, 0, reinterpret_cast<LPARAM>(nextHkl));
    }
}

void ShellHost::AdjustSystemVolume(int action) {
    static const CLSID kClsidMMDeviceEnumerator = {
        0xBCDE0395, 0xE52F, 0x467C, {0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E}};
    static const IID kIidIMMDeviceEnumerator = {
        0xA95664D2, 0x9614, 0x4F35, {0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6}};
    static const IID kIidIAudioEndpointVolume = {
        0x5CDF2C82, 0x841E, 0x4546, {0x97, 0x22, 0x0C, 0xF7, 0x40, 0x78, 0x22, 0x9A}};

    ComPtr<IMMDeviceEnumerator> devEnum;
    if (FAILED(CoCreateInstance(kClsidMMDeviceEnumerator, nullptr, CLSCTX_INPROC_SERVER,
                                kIidIMMDeviceEnumerator, &devEnum)) || !devEnum) {
        return;
    }
    ComPtr<IMMDevice> device;
    if (FAILED(devEnum->GetDefaultAudioEndpoint(eRender, eConsole, &device)) || !device) {
        return;
    }
    ComPtr<IAudioEndpointVolume> epVol;
    if (FAILED(device->Activate(kIidIAudioEndpointVolume, CLSCTX_INPROC_SERVER, nullptr, &epVol)) || !epVol) {
        return;
    }

    if (action == 2) {
        BOOL muted = FALSE;
        if (SUCCEEDED(epVol->GetMute(&muted))) {
            epVol->SetMute(!muted, nullptr);
        }
    } else {
        float vol = 0.0f;
        if (SUCCEEDED(epVol->GetMasterVolumeLevelScalar(&vol))) {
            if (action == 0) {
                epVol->SetMute(FALSE, nullptr);
                vol = std::min(1.0f, vol + 0.02f);
            } else {
                vol = std::max(0.0f, vol - 0.02f);
            }
            epVol->SetMasterVolumeLevelScalar(vol, nullptr);
        }
    }
}

void ShellHost::EnsureInputMethodHostAsync() {
    if (!m_shellMode) return;
    std::thread([]() {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        Sleep(150);

        WCHAR sysDir[MAX_PATH]{};
        if (GetSystemDirectoryW(sysDir, ARRAYSIZE(sysDir))) {
            // 1. Start ShellAppRuntime.exe when Explorer is absent: unlocks TextInputHost.exe (Pinyin UI) & Store apps
            if (!GetShellWindow() && !IsProcessRunningByName(L"ShellAppRuntime.exe")) {
                std::wstring sar = std::wstring(sysDir) + L"\\ShellAppRuntime.exe";
                if (GetFileAttributesW(sar.c_str()) != INVALID_FILE_ATTRIBUTES) {
                    STARTUPINFOW si{sizeof(si)};
                    PROCESS_INFORMATION pi{};
                    if (CreateProcessW(sar.c_str(), nullptr, nullptr, nullptr, FALSE,
                                       CREATE_DEFAULT_ERROR_MODE, nullptr, nullptr, &si, &pi)) {
                        CloseHandle(pi.hProcess);
                        CloseHandle(pi.hThread);
                    }
                }
            }

            // 2. Ensure CTF Text Services Framework loader is running
            if (!FindWindowW(L"CicLoaderWndClass", nullptr) && !IsProcessRunningByName(L"ctfmon.exe")) {
                std::wstring ctf = std::wstring(sysDir) + L"\\ctfmon.exe";
                STARTUPINFOW si{sizeof(si)};
                PROCESS_INFORMATION pi{};
                if (CreateProcessW(ctf.c_str(), nullptr, nullptr, nullptr, FALSE,
                                   CREATE_DEFAULT_ERROR_MODE, nullptr, nullptr, &si, &pi)) {
                    CloseHandle(pi.hProcess);
                    CloseHandle(pi.hThread);
                }
            }
        }
        CoUninitialize();
    }).detach();
}

LRESULT CALLBACK ShellHost::LowLevelKeyboardProc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode == HC_ACTION && lParam && g_shellHost && g_shellHost->m_trayWnd) {
        const auto* kb = reinterpret_cast<const KBDLLHOOKSTRUCT*>(lParam);
        const HWND tray = g_shellHost->m_trayWnd;
        const bool down = (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN);

        if ((kb->flags & LLKHF_INJECTED) == 0) {
            static bool s_winDown = false;
            static bool s_winCombo = false;

            auto held = [](int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; };
            bool shiftHeld = held(VK_SHIFT);
            bool ctrlHeld = held(VK_CONTROL);
            bool winHeld = s_winDown || held(VK_LWIN) || held(VK_RWIN);
            bool altHeld = (kb->flags & LLKHF_ALTDOWN) != 0;

            // Volume keys (no Explorer to intercept hardware volume keys)
            if (kb->vkCode == VK_VOLUME_UP || kb->vkCode == VK_VOLUME_DOWN || kb->vkCode == VK_VOLUME_MUTE) {
                if (down) {
                    int act = (kb->vkCode == VK_VOLUME_UP) ? 0 : (kb->vkCode == VK_VOLUME_DOWN ? 1 : 2);
                    PostMessageW(tray, WM_APP_VOLUME_KEY, act, 0);
                }
                return 1;
            }

            // Ctrl+Shift+Esc -> Activity Monitor
            if (kb->vkCode == VK_ESCAPE && ctrlHeld && shiftHeld && !altHeld && !winHeld) {
                if (down) {
                    SendDummyKey();
                    PostMessageW(tray, WM_APP_OPEN_MONITOR, 0, 0);
                }
                return 1;
            }

            // Alt+Tab live preview switcher
            if (kb->vkCode == VK_TAB && altHeld && !ctrlHeld) {
                if (down) {
                    g_altTabSwitching.store(true, std::memory_order_release);
                    PostMessageW(tray, WM_APP_ALTTAB_STEP, shiftHeld ? 1 : 0, 0);
                }
                return 1;
            }

            if (g_altTabSwitching.load(std::memory_order_acquire)) {
                if (kb->vkCode == VK_ESCAPE && down) {
                    g_altTabSwitching.store(false, std::memory_order_release);
                    PostMessageW(tray, WM_APP_ALTTAB_DONE, 1, 0);
                    return 1;
                }
                if (kb->vkCode == VK_LEFT || kb->vkCode == VK_UP ||
                    kb->vkCode == VK_RIGHT || kb->vkCode == VK_DOWN ||
                    kb->vkCode == VK_DELETE || kb->vkCode == VK_RETURN) {
                    if (down) {
                        if (kb->vkCode == VK_LEFT || kb->vkCode == VK_UP) {
                            PostMessageW(tray, WM_APP_ALTTAB_STEP, 1, 0);
                        } else if (kb->vkCode == VK_RIGHT || kb->vkCode == VK_DOWN) {
                            PostMessageW(tray, WM_APP_ALTTAB_STEP, 0, 0);
                        } else if (kb->vkCode == VK_DELETE) {
                            PostMessageW(tray, WM_APP_ALTTAB_CLOSE, 0, 0);
                        } else {
                            g_altTabSwitching.store(false, std::memory_order_release);
                            SendDummyKey();
                            PostMessageW(tray, WM_APP_ALTTAB_DONE, 0, 0);
                        }
                    }
                    return 1;
                }
                if ((kb->vkCode == VK_LMENU || kb->vkCode == VK_RMENU || kb->vkCode == VK_MENU) && !down) {
                    g_altTabSwitching.store(false, std::memory_order_release);
                    SendDummyKey();
                    PostMessageW(tray, WM_APP_ALTTAB_DONE, 0, 0);
                }
            }

            bool isWin = (kb->vkCode == VK_LWIN || kb->vkCode == VK_RWIN);
            if (isWin) {
                if (down) {
                    if (!s_winDown) {
                        s_winDown = true;
                        s_winCombo = (ctrlHeld || altHeld || shiftHeld);
                    }
                } else if (s_winDown) {
                    bool cleanTap = !s_winCombo;
                    s_winDown = false;
                    s_winCombo = false;
                    if (cleanTap) {
                        // Atomically inject dummy key + Win key-up while Win is already down in Win32k,
                        // and swallow the raw hardware key-up so Windows never sees a solo Win tap
                        // and never opens StartMenuExperienceHost, while Win+Arrow/Win+L/etc. still work.
                        SendWinTapRelease(kb->vkCode);
                        PostMessageW(tray, WM_APP_OPEN_START, 0, 0);
                        return 1;
                    }
                }
            } else if (winHeld) {
                if (down) s_winCombo = true;

                if (kb->vkCode == VK_SPACE && !ctrlHeld && !altHeld) {
                    if (down) {
                        SendDummyKey();
                        PostMessageW(tray, WM_APP_CYCLE_LANG, shiftHeld ? 1 : 0, 0);
                    }
                    return 1;
                }
                if (!ctrlHeld && !altHeld) {
                    UINT msg = 0;
                    if (kb->vkCode == 'R' && !shiftHeld) msg = WM_APP_OPEN_RUN;
                    else if (kb->vkCode == 'E' && !shiftHeld) msg = WM_APP_OPEN_EXPLORER;
                    else if (kb->vkCode == 'I' && !shiftHeld) msg = WM_APP_OPEN_SETTINGS;
                    else if (kb->vkCode == 'D' && !shiftHeld) msg = WM_APP_TOGGLE_DESKTOP;
                    else if (kb->vkCode == 'S' && shiftHeld) msg = WM_APP_OPEN_SNIP;
                    if (msg) {
                        if (down) {
                            SendDummyKey();
                            PostMessageW(tray, msg, 0, 0);
                        }
                        return 1;
                    }
                }
            }
        }
    }
    return CallNextHookEx(nullptr, nCode, wParam, lParam);
}

LRESULT CALLBACK ShellHost::TrayWndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* self = reinterpret_cast<ShellHost*>(GetWindowLongPtrW(hWnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = reinterpret_cast<ShellHost*>(cs->lpCreateParams);
        SetWindowLongPtrW(hWnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        return TRUE;
    }
    if (!self) return DefWindowProcW(hWnd, msg, wParam, lParam);

    if (msg == self->m_msgSendTrayIcons && self->m_msgSendTrayIcons) {
        StandaloneIslandSendTrayIcons();
        return 0;
    }

    switch (msg) {
        case WM_APP_OPEN_START:
            ClipCursor(nullptr);
            AllowSetForegroundWindow(GetCurrentProcessId());
            if (self->m_onStartKey) {
                self->m_onStartKey();
            }
            StandaloneIslandTriggerLauncher();
            return 0;
        case WM_APP_ALTTAB_STEP:
            self->m_altTab.Step(wParam != 0);
            return 0;
        case WM_APP_ALTTAB_DONE:
            self->m_altTab.Commit(wParam != 0);
            return 0;
        case WM_APP_ALTTAB_CLOSE:
            self->m_altTab.CloseSelected();
            return 0;
        case WM_APP_OPEN_RUN:
            self->OpenRunDialog();
            return 0;
        case WM_APP_OPEN_EXPLORER:
            LaunchSiblingOrFallback(L"MacFinder.exe", nullptr, L"explorer.exe", nullptr);
            return 0;
        case WM_APP_OPEN_MONITOR:
            LaunchSiblingOrFallback(L"MacActivityMonitor.exe", nullptr, L"Taskmgr.exe", nullptr);
            return 0;
        case WM_APP_OPEN_SETTINGS:
            ShellExecuteW(nullptr, L"open", L"ms-settings:", nullptr, nullptr, SW_SHOWNORMAL);
            return 0;
        case WM_APP_TOGGLE_DESKTOP:
            self->ToggleDesktop();
            return 0;
        case WM_APP_OPEN_SNIP:
            ShellExecuteW(nullptr, L"open", L"ms-screenclip:", nullptr, nullptr, SW_SHOWNORMAL);
            return 0;
        case WM_APP_CYCLE_LANG:
            self->CycleKeyboardLayout(wParam != 0);
            return 0;
        case WM_APP_VOLUME_KEY:
            self->AdjustSystemVolume(static_cast<int>(wParam));
            return 0;
        case WM_APP_SYNC_WALLPAPER:
            self->SyncWallpaperWindows();
            return 0;
        case WM_TIMER:
            if (wParam == kTrayBroadcastTimerId) {
                KillTimer(hWnd, kTrayBroadcastTimerId);
                self->BroadcastTaskbarCreated();
                return 0;
            }
            break;
        case WM_COPYDATA: {
            const auto* cds = reinterpret_cast<const COPYDATASTRUCT*>(lParam);
            LRESULT ipcRes = 0;
            bool shouldBroadcast = false;
            if (StandaloneIslandHandleTaskbarIpc(reinterpret_cast<HWND>(wParam), cds,
                                                 &ipcRes, &shouldBroadcast)) {
                if (shouldBroadcast) {
                    self->BroadcastTaskbarCreated();
                }
                return ipcRes;
            }
            HWND realTb = self->m_realExplorerTrayWnd;
            if (realTb && !IsWindow(realTb)) {
                realTb = nullptr;
                self->m_realExplorerTrayWnd = nullptr;
            }
            if (cds && cds->dwData == 3) {
                if (LRESULT r = StandaloneIslandHandleTrayRect(cds, true, false)) {
                    return r;
                }
                DWORD_PTR fwdRes = 0;
                if (realTb && SendMessageTimeoutW(realTb, WM_COPYDATA, wParam, lParam,
                                                  SMTO_ABORTIFHUNG | SMTO_NORMAL, 100, &fwdRes) &&
                    fwdRes) {
                    return static_cast<LRESULT>(fwdRes);
                }
                if (LRESULT r = StandaloneIslandHandleTrayRect(cds, false, false)) {
                    return r;
                }
                if (LRESULT r = StandaloneIslandHandleTrayRect(cds, false, true)) {
                    return r;
                }
                return 0;
            }
            if (cds && cds->dwData == 1) {
                DWORD_PTR fwdRes = TRUE;
                BOOL fwdOk = FALSE;
                if (realTb) {
                    fwdOk = SendMessageTimeoutW(realTb, WM_COPYDATA, wParam, lParam,
                                                SMTO_ABORTIFHUNG | SMTO_NORMAL, 100, &fwdRes);
                }
                StandaloneIslandHandleTrayCopyData(cds);
                return (realTb && fwdOk) ? static_cast<LRESULT>(fwdRes) : TRUE;
            }
            if (realTb && cds) {
                DWORD_PTR fwdRes = 0;
                if (SendMessageTimeoutW(realTb, WM_COPYDATA, wParam, lParam,
                                        SMTO_ABORTIFHUNG | SMTO_NORMAL, 100, &fwdRes)) {
                    return static_cast<LRESULT>(fwdRes);
                }
            }
            break;
        }
    }
    return DefWindowProcW(hWnd, msg, wParam, lParam);
}

LRESULT CALLBACK ShellHost::WallpaperWndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* self = reinterpret_cast<ShellHost*>(GetWindowLongPtrW(hWnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = reinterpret_cast<ShellHost*>(cs->lpCreateParams);
        SetWindowLongPtrW(hWnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        return TRUE;
    }
    if (!self) return DefWindowProcW(hWnd, msg, wParam, lParam);

    if (hWnd == self->m_primaryWallpaperWnd) {
        LRESULT iconRes = 0;
        if (self->m_desktopIcons.HandleParentMessage(hWnd, msg, wParam, lParam, &iconRes)) {
            return iconRes;
        }
    }

    switch (msg) {
        case WM_MOUSEACTIVATE:
            return (hWnd == self->m_primaryWallpaperWnd) ? MA_ACTIVATE : MA_NOACTIVATE;
        case WM_ERASEBKGND:
            if (WindowFromDC(reinterpret_cast<HDC>(wParam)) != hWnd) {
                self->PaintWallpaper(hWnd, reinterpret_cast<HDC>(wParam));
            }
            return 1;
        case WM_PRINTCLIENT:
            self->PaintWallpaper(hWnd, reinterpret_cast<HDC>(wParam));
            return 0;
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC hdc = BeginPaint(hWnd, &ps);
            self->PaintWallpaper(hWnd, hdc);
            EndPaint(hWnd, &ps);
            return 0;
        }
        case WM_SIZE:
            if (hWnd == self->m_primaryWallpaperWnd) {
                self->m_desktopIcons.Resize();
            }
            return 0;
        case WM_DPICHANGED:
            return 0;
        case WM_DISPLAYCHANGE:
            if (!self->m_wallpaperWnds.empty() && hWnd == self->m_wallpaperWnds[0] && self->m_trayWnd) {
                PostMessageW(self->m_trayWnd, WM_APP_SYNC_WALLPAPER, 0, 0);
            }
            return 0;
        case WM_SETTINGCHANGE:
            self->ReleaseWallpaperCache();
            for (HWND hw : self->m_wallpaperWnds) {
                if (hw && IsWindow(hw)) InvalidateRect(hw, nullptr, TRUE);
            }
            return 0;
        case WM_WINDOWPOSCHANGING: {
            auto* wp = reinterpret_cast<WINDOWPOS*>(lParam);
            wp->hwndInsertAfter = HWND_BOTTOM;
            return 0;
        }
    }
    return DefWindowProcW(hWnd, msg, wParam, lParam);
}
