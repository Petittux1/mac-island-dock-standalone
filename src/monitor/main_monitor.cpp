#include "monitor_window.h"
#include "../mac_ui_theme.h"

#include <commctrl.h>
#include <objbase.h>

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    HANDLE singleMutex = CreateMutexW(nullptr, FALSE, L"Local\\MacActivityMonitor_SingleInstance");
    if (singleMutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        if (HWND existing = FindWindowW(L"MacActivityMonitor_Wnd", nullptr)) {
            if (IsIconic(existing)) ShowWindow(existing, SW_RESTORE);
            SetForegroundWindow(existing);
        }
        CloseHandle(singleMutex);
        return 0;
    }

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_LISTVIEW_CLASSES | ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);
    macui::EnableMacDarkModeForApp();

    monitor::MacMonitorWindow win;
    if (!win.Create()) {
        CoUninitialize();
        if (singleMutex) CloseHandle(singleMutex);
        return 1;
    }

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (win.HandleAccelerator(msg)) {
            continue;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    CoUninitialize();
    if (singleMutex) CloseHandle(singleMutex);
    return static_cast<int>(msg.wParam);
}
