#pragma once

#include <windows.h>
#include <string>
#include <vector>

struct RunSuggestion {
    std::wstring command;
    std::wstring description;
    std::wstring tag;
};

class MacRunDialog {
   public:
    struct RunRectF {
        float left = 0.0f;
        float top = 0.0f;
        float right = 0.0f;
        float bottom = 0.0f;
    };

    MacRunDialog() = default;
    ~MacRunDialog();

    MacRunDialog(const MacRunDialog&) = delete;
    MacRunDialog& operator=(const MacRunDialog&) = delete;

    void Show();
    void Hide();
    void Shutdown();
    bool IsVisible() const;

   private:
    static constexpr UINT_PTR kCaretTimerId = 0x5201;

    bool EnsureWindow();
    void LoadHistory();
    void SaveHistory() const;
    void RememberCommand(const std::wstring& line);
    void RebuildSuggestions();
    void ExecuteCurrent(bool forceAdmin);
    void ExecuteLine(const std::wstring& rawLine, bool asAdmin);

    void Render();
    void ResetCaretBlink();
    int HitTestRow(int dipX, int dipY) const;
    bool HitTestAdminBadge(int dipX, int dipY) const;
    void PasteFromClipboard();

    static LRESULT CALLBACK WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

    HWND m_hwnd = nullptr;
    float m_dpiScale = 1.0f;
    int m_winW = 0;
    int m_winH = 0;
    std::wstring m_text;
    size_t m_caret = 0;
    bool m_allSelected = false;
    bool m_runAsAdmin = false;
    bool m_caretOn = true;
    int m_selected = -1;
    int m_hoverRow = -1;
    bool m_hoverAdmin = false;

    std::vector<std::wstring> m_history;
    std::vector<RunSuggestion> m_suggestions;

    RunRectF m_adminRect{};
    std::vector<RunRectF> m_rowRects;
};
