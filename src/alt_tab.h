#pragma once

#include <windows.h>
#include <dwmapi.h>

#include "mac_ui_theme.h"

#include <atomic>
#include <string>
#include <vector>

class AltTabSwitcher {
   public:
    AltTabSwitcher() = default;
    ~AltTabSwitcher();

    bool Init(std::atomic<bool>* switchingFlag);
    void Shutdown();

    void Step(bool backwards);
    void Commit(bool cancel);
    void CloseSelected();
    bool IsOpen() const { return m_open; }

   private:
    struct Entry {
        HWND hwnd = nullptr;
        std::wstring title;
        HICON icon = nullptr;
        bool iconic = false;
        HTHUMBNAIL thumb = nullptr;
        RECT cardRc{};
    };

    void CollectWindows();
    void ClearEntries();
    void UnregisterThumbs();
    void LayoutAndRegister();
    void Paint(HDC hdc);
    int HitTestCard(int x, int y) const;
    RECT CloseButtonRect(const RECT& cardRc) const;
    void CloseCardAt(size_t idx);
    int Sc(int dip) const;

    static LRESULT CALLBACK WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

    HWND m_hwnd = nullptr;
    macui::MacGlassSurface m_surface;
    std::atomic<bool>* m_switchingFlag = nullptr;
    bool m_open = false;
    bool m_hoverArmed = false;
    POINT m_openCursor{};
    float m_dpiScale = 1.0f;
    int m_winW = 0;
    int m_winH = 0;
    size_t m_sel = 0;
    std::vector<Entry> m_entries;
};
