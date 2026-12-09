#include <windows.h>
#include <commctrl.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "windhawk_shim.h"
#include "island_core.h"
#include "standalone_dock.h"
#include "shell_host.h"

namespace {

constexpr PCWSTR kSingleInstanceMutex = L"Local\\MacIslandDockStandalone_SingleInstance";
constexpr PCWSTR kSupervisorMutex = L"Local\\MacIslandDock_Supervisor";
constexpr PCWSTR kStopSupervisorEvent = L"Local\\MacIslandDock_StopSupervisor";
constexpr PCWSTR kCtrlClassName = L"MacIslandDock_Control";
constexpr UINT WM_APP_QUERY_TRAY_COUNT = WM_APP + 205;
std::atomic<bool> g_cleanExiting{false};

void LogCrashLine(const std::wstring& line) {
    PWSTR appData = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &appData)) || !appData) {
        return;
    }
    std::wstring dir = std::wstring(appData) + L"\\MacIslandDock";
    CoTaskMemFree(appData);
    CreateDirectoryW(dir.c_str(), nullptr);
    std::wstring path = dir + L"\\crash.log";

    FILE* f = _wfopen(path.c_str(), L"a, ccs=UTF-8");
    if (!f) return;
    SYSTEMTIME st{};
    GetLocalTime(&st);
    fwprintf(f, L"[%04u-%02u-%02u %02u:%02u:%02u.%03u] %ls\n",
             st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
             line.c_str());
    fclose(f);
}

LONG WINAPI CrashFilter(EXCEPTION_POINTERS* ep) {
    if (g_cleanExiting.load(std::memory_order_acquire)) {
        TerminateProcess(GetCurrentProcess(), 0);
    }
    DWORD code = (ep && ep->ExceptionRecord) ? ep->ExceptionRecord->ExceptionCode : 0;
    void* addr = (ep && ep->ExceptionRecord) ? ep->ExceptionRecord->ExceptionAddress : nullptr;
    WCHAR buf[192]{};
    swprintf_s(buf, L"Unhandled exception code=0x%08X addr=0x%p",
               static_cast<unsigned>(code), addr);
    LogCrashLine(buf);
    return EXCEPTION_EXECUTE_HANDLER;
}

int RunSupervisor(bool noStartup, bool noDock, bool enableLog) {
    HANDLE hSupMutex = CreateMutexW(nullptr, TRUE, kSupervisorMutex);
    if (!hSupMutex || GetLastError() == ERROR_ALREADY_EXISTS) {
        if (hSupMutex) CloseHandle(hSupMutex);
        return 0;
    }

    HANDLE hStopEvt = CreateEventW(nullptr, TRUE, FALSE, kStopSupervisorEvent);
    if (!hStopEvt) {
        CloseHandle(hSupMutex);
        return 1;
    }
    ResetEvent(hStopEvt);

    WCHAR selfPath[MAX_PATH * 2]{};
    if (!GetModuleFileNameW(nullptr, selfPath, ARRAYSIZE(selfPath))) {
        CloseHandle(hStopEvt);
        CloseHandle(hSupMutex);
        return 1;
    }

    std::vector<ULONGLONG> recentCrashes;
    bool firstLaunch = true;

    for (;;) {
        if (WaitForSingleObject(hStopEvt, 0) == WAIT_OBJECT_0) {
            break;
        }

        std::wstring cmd = std::wstring(L"\"") + selfPath + L"\" --shell --supervised-child";
        if (!firstLaunch || noStartup) cmd += L" --no-startup";
        if (noDock) cmd += L" --no-dock";
        if (enableLog) cmd += L" --log";
        firstLaunch = false;

        STARTUPINFOW si{sizeof(si)};
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(selfPath, cmd.data(), nullptr, nullptr, FALSE,
                            CREATE_DEFAULT_ERROR_MODE, nullptr, nullptr, &si, &pi)) {
            LogCrashLine(L"Supervisor failed to spawn child process");
            break;
        }

        HANDLE waitHandles[2] = {pi.hProcess, hStopEvt};
        DWORD w = WaitForMultipleObjects(2, waitHandles, FALSE, INFINITE);
        if (w == WAIT_OBJECT_0 + 1) {
            WaitForSingleObject(pi.hProcess, 5000);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            break;
        }

        DWORD exitCode = 0;
        GetExitCodeProcess(pi.hProcess, &exitCode);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);

        if (exitCode == 0) {
            break;
        }

        WCHAR msg[160]{};
        swprintf_s(msg, L"Shell child exited unexpectedly (exit=0x%08X), restarting...",
                   static_cast<unsigned>(exitCode));
        LogCrashLine(msg);

        ULONGLONG now = GetTickCount64();
        recentCrashes.push_back(now);
        std::erase_if(recentCrashes, [now](ULONGLONG t) { return (now - t) > 60000ULL; });
        if (recentCrashes.size() >= 5) {
            LogCrashLine(L"Too many crashes in 60s (>=5); launching explorer.exe fallback.");
            ShellExecuteW(nullptr, L"open", L"explorer.exe", nullptr, nullptr, SW_SHOWNORMAL);
            CloseHandle(hStopEvt);
            CloseHandle(hSupMutex);
            return 1;
        }

        if (WaitForSingleObject(hStopEvt, 400) == WAIT_OBJECT_0) {
            break;
        }
    }

    CloseHandle(hStopEvt);
    CloseHandle(hSupMutex);
    return 0;
}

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
    bool supervisedChild = false;
    bool noSupervise = false;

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
            else if (_wcsicmp(argv[i], L"--supervised-child") == 0) supervisedChild = true;
            else if (_wcsicmp(argv[i], L"--no-supervise") == 0) noSupervise = true;
        }
        LocalFree(argv);
    }

    if (quitExisting) {
        if (HANDLE hStop = OpenEventW(EVENT_MODIFY_STATE, FALSE, kStopSupervisorEvent)) {
            SetEvent(hStop);
            CloseHandle(hStop);
        }
        HWND prev = nullptr;
        while (HWND ctrl = FindWindowExW(HWND_MESSAGE, prev, kCtrlClassName, nullptr)) {
            PostMessageW(ctrl, WM_CLOSE, 0, 0);
            prev = ctrl;
        }
        return 0;
    }

    if (shellMode && !supervisedChild && !noSupervise) {
        return RunSupervisor(noStartup, noDock, enableLog);
    }

    SetErrorMode(SEM_NOGPFAULTERRORBOX | SEM_FAILCRITICALERRORS);
    SetUnhandledExceptionFilter(CrashFilter);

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

    g_cleanExiting.store(true, std::memory_order_release);
    if (!noDock) {
        dock.Stop();
        g_activeDock = nullptr;
    }
    shell.Stop();
    g_activeShell = nullptr;
    StandaloneIslandUninit();

    if (hCtrl) DestroyWindow(hCtrl);
    WhShim_Shutdown();
    CoUninitialize();
    CloseHandle(hMutex);
    // Avoid MinGW static libc++abi/libunwind teardown crash in scan_eh_tab on clean exit
    TerminateProcess(GetCurrentProcess(), 0);
    return 0;
}
