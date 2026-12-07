#include <windows.h>
#include <commctrl.h>
#include <objbase.h>
#include <shellapi.h>
#include <cstring>
#include <memory>

#include "windhawk_shim.h"
#include "island_core.h"
#include "standalone_dock.h"
#include "shell_host.h"

namespace {

constexpr PCWSTR kSingleInstanceMutex = L"Local\\MacIslandDockStandalone_SingleInstance";
constexpr PCWSTR kCtrlClassName = L"MacIslandDock_Control";
constexpr UINT WM_APP_QUERY_TRAY_COUNT = WM_APP + 205;

ShellHost* g_activeShell = nullptr;
StandaloneDock* g_activeDock = nullptr;

void CleanupAtExit() {
    if (g_activeDock) {
        g_activeDock->Stop();
    }
    if (g_activeShell) {
        g_activeShell->Stop();
    }
}

LRESULT CALLBACK ControlWndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_APP_QUERY_TRAY_COUNT:
            return static_cast<LRESULT>(StandaloneIslandGetTrayIconCount());
        case WM_CLOSE:
        case WM_ENDSESSION:
            PostQuitMessage(0);
            return 0;
        case WM_DISPLAYCHANGE:
            if (g_activeDock) {
                g_activeDock->OnDisplayChange();
            }
            return 0;
    }
    return DefWindowProcW(hWnd, msg, wParam, lParam);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    INITCOMMONCONTROLSEX icce{sizeof(icce), ICC_LISTVIEW_CLASSES | ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icce);

    bool shellMode = false;
    bool hideTaskbar = false;
    bool noDock = false;
    bool noStartup = false;
    bool enableLog = false;
    bool quitExisting = false;

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv) {
        for (int i = 1; i < argc; i++) {
            if (_wcsicmp(argv[i], L"--shell") == 0) shellMode = true;
            else if (_wcsicmp(argv[i], L"--hide-taskbar") == 0) hideTaskbar = true;
            else if (_wcsicmp(argv[i], L"--no-dock") == 0) noDock = true;
            else if (_wcsicmp(argv[i], L"--no-startup") == 0) noStartup = true;
            else if (_wcsicmp(argv[i], L"--log") == 0) enableLog = true;
            else if (_wcsicmp(argv[i], L"--quit") == 0) quitExisting = true;
        }
        LocalFree(argv);
    }

    if (quitExisting) {
        HWND prev = nullptr;
        while (HWND ctrl = FindWindowExW(HWND_MESSAGE, prev, kCtrlClassName, nullptr)) {
            PostMessageW(ctrl, WM_CLOSE, 0, 0);
            prev = ctrl;
        }
        return 0;
    }

    HANDLE hMutex = CreateMutexW(nullptr, TRUE, kSingleInstanceMutex);
    if (!hMutex || GetLastError() == ERROR_ALREADY_EXISTS) {
        if (hMutex) CloseHandle(hMutex);
        return 0;
    }

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    WhShim_Init(enableLog);
    WhShim_MigrateFromWindhawkIfNeeded();

    WNDCLASSEXW ctrlWc{sizeof(ctrlWc)};
    ctrlWc.lpfnWndProc = ControlWndProc;
    ctrlWc.hInstance = hInstance;
    ctrlWc.lpszClassName = kCtrlClassName;
    RegisterClassExW(&ctrlWc);
    HWND hCtrl = CreateWindowExW(0, kCtrlClassName, L"MacIslandDockControl",
                                 WS_OVERLAPPED, 0, 0, 0, 0, HWND_MESSAGE,
                                 nullptr, hInstance, nullptr);

    std::atexit(CleanupAtExit);

    ShellHost shell;
    g_activeShell = &shell;
    shell.Start(shellMode, hideTaskbar);

    StandaloneIslandInit();

    StandaloneDock dock;
    if (!noDock) {
        g_activeDock = &dock;
        dock.Start();
        shell.SetOnStartKey([&dock]() { dock.OnStartKeyPressed(); });
    }

    if (shellMode && !noStartup) {
        shell.LaunchStartupAppsAsync();
    }

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (!noDock) {
        dock.Stop();
        g_activeDock = nullptr;
    }
    StandaloneIslandUninit();
    shell.Stop();
    g_activeShell = nullptr;

    if (hCtrl) DestroyWindow(hCtrl);
    WhShim_Shutdown();
    CoUninitialize();
    CloseHandle(hMutex);
    return 0;
}
