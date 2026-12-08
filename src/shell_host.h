#pragma once

#include <windows.h>
#include <atomic>
#include <functional>
#include <string>
#include <vector>

#include "alt_tab.h"
#include "desktop_icons.h"
#include "run_dialog.h"

class ShellHost {
   public:
    ShellHost() = default;
    ~ShellHost();

    bool Start(bool shellMode, bool hideStockTaskbar);
    void LaunchStartupAppsAsync();
    void Stop();
    void SetOnStartKey(std::function<void()> cb) { m_onStartKey = std::move(cb); }

   private:
    void HideStockTaskbars();
    void RestoreStockTaskbars();
    bool StartShellWindows();
    void CreateTrayProxyWindow();
    void BroadcastTaskbarCreated();
    void RegisterShellHotkeys();
    void UnregisterShellHotkeys();
    void LaunchStartupAppsOnce();
    void EnsureInputMethodHostAsync();
    void OpenRunDialog();
    void ToggleDesktop();
    void CycleKeyboardLayout(bool backwards);
    void AdjustSystemVolume(int action);
    void SyncWallpaperWindows();
    void DestroyWallpaperWindows();
    void ReleaseWallpaperCache();
    bool EnsureWallpaperLoaded();
    void PaintWallpaper(HWND hwnd, HDC hdc);

    static LRESULT CALLBACK TrayWndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK WallpaperWndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK LowLevelKeyboardProc(int nCode, WPARAM wParam, LPARAM lParam);
    static void CALLBACK StrayWindowProc(HWINEVENTHOOK hook, DWORD event, HWND hwnd,
                                         LONG idObject, LONG idChild,
                                         DWORD dwEventThread, DWORD dwmsEventTime);

    struct WallpaperMonitorLayout {
        HMONITOR monitor = nullptr;
        RECT rect{};
        UINT dpi = 96;
        bool primary = false;
    };

    bool m_shellMode = false;
    bool m_hideTaskbar = false;
    bool m_taskbarBroadcastDone = false;
    std::vector<HWND> m_hiddenTaskbars;
    std::vector<HWND> m_desktopMinimized;
    AltTabSwitcher m_altTab;
    MacRunDialog m_runDialog;
    HWND m_realExplorerTrayWnd = nullptr;
    HWND m_trayWnd = nullptr;
    HWND m_trayNotifyWnd = nullptr;
    std::vector<HWND> m_wallpaperWnds;
    std::vector<WallpaperMonitorLayout> m_monitorLayouts;
    HWND m_primaryWallpaperWnd = nullptr;
    DesktopIcons m_desktopIcons;
    std::function<void()> m_onStartKey;
    HHOOK m_kbHook = nullptr;
    HWINEVENTHOOK m_strayHook = nullptr;
    HANDLE m_startupMutex = nullptr;
    std::wstring m_wpLoadedPath;
    HBITMAP m_wpBitmap = nullptr;
    UINT m_wpWidth = 0;
    UINT m_wpHeight = 0;
    UINT m_msgSendTrayIcons = 0;
    UINT m_msgTaskbarCreated = 0;
};
