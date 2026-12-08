#pragma once

#include "finder_shell.h"

#include <d2d1.h>
#include <dwrite.h>
#include <commctrl.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <string>
#include <vector>

namespace finder {

enum class ViewMode {
    Details,
    Grid,
};

struct BreadcrumbSegment {
    std::wstring label;
    std::wstring targetPath;
    D2D1_RECT_F rect{};
};

struct FinderTab {
    std::wstring currentPath;
    std::wstring title;
    std::vector<std::wstring> history;
    int historyIndex = -1;
    std::wstring searchQuery;
    int sortColumn = 0;
    bool sortAscending = true;
    ViewMode viewMode = ViewMode::Details;
    bool showHidden = false;

    std::vector<FinderItem> items;
    std::vector<int> visibleIndices;
    D2D1_RECT_F tabRect{};
    D2D1_RECT_F closeRect{};
};

class MacFinderWindow {
public:
    MacFinderWindow() = default;
    ~MacFinderWindow();

    MacFinderWindow(const MacFinderWindow&) = delete;
    MacFinderWindow& operator=(const MacFinderWindow&) = delete;

    bool Create(const std::wstring& initialPath, const std::wstring& initialSelectName = L"");
    HWND Hwnd() const { return m_hwnd; }

    // Called from message loop before TranslateMessage / DispatchMessage
    bool HandleAccelerator(const MSG& msg);

private:
    enum class ChromeHitKind {
        None,
        TrafficClose,
        TrafficMin,
        TrafficMax,
        Tab,
        TabClose,
        NewTab,
        NavBack,
        NavForward,
        NavUp,
        NavRefresh,
        BreadcrumbSegment,
        BreadcrumbArea,
        ViewDetails,
        ViewGrid,
        ToggleHidden,
        SidebarPlace,
        SidebarDrive,
    };

    struct ChromeHit {
        ChromeHitKind kind = ChromeHitKind::None;
        int index = -1;
        bool operator==(const ChromeHit& o) const {
            return kind == o.kind && index == o.index;
        }
        bool operator!=(const ChromeHit& o) const { return !(*this == o); }
    };

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK AddressEditProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK SearchEditProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    LRESULT OnMessage(UINT msg, WPARAM wParam, LPARAM lParam);
    void CreateChildControls();
    void LayoutChildren();
    void EnsureD2D();
    void DiscardD2D();
    void RenderChrome();

    // Navigation & tabs
    void AddTab(const std::wstring& path, bool switchTo = true);
    void CloseTab(int index);
    void SwitchToTab(int index);
    void NavigateCurrent(const std::wstring& path, bool recordHistory = true,
                         const std::wstring& selectName = L"");
    void NavigateBack();
    void NavigateForward();
    void NavigateUp();
    void RefreshCurrent(const std::wstring& preserveOrSelectName = L"");

    // Listing & ListView synchronization
    void RebuildVisibleItems();
    void SetupListViewColumns();
    void PopulateListView(const std::wstring& selectName = L"");
    void ApplyViewMode(ViewMode mode);
    void SelectItemByName(const std::wstring& name);

    // Inline editing / commands
    void BeginAddressEdit();
    void CommitAddressEdit();
    void CancelAddressEdit();
    void FocusSearchBox();

    std::vector<FinderItem> GetSelectedItems() const;
    std::vector<std::wstring> GetSelectedPaths() const;
    void OpenSelection();
    void CopySelection(bool cut);
    void PasteIntoCurrent();
    void DeleteSelection(bool permanent);
    void RenameSelection();
    void CreateFolderAndRename();
    void CreateTextFileAndSelect();
    void ShowSelectionProperties();
    void ShowContextMenuAt(POINT screenPt);
    void ShowEmptyAreaMenuAt(POINT screenPt);
    void ComputeGeometry(float winW, float winH);
    ChromeHit HitTestChrome(float dipX, float dipY) const;
    void UpdateCursorForHit(const ChromeHit& hit);

    FinderTab* ActiveTab();
    const FinderTab* ActiveTab() const;

    HWND m_hwnd = nullptr;
    HWND m_list = nullptr;
    HWND m_addressEdit = nullptr;
    HWND m_searchEdit = nullptr;
    HFONT m_editFont = nullptr;
    HBRUSH m_editBgBrush = nullptr;
    HBRUSH m_canvasBrush = nullptr;
    WNDPROC m_origAddrProc = nullptr;
    WNDPROC m_origSearchProc = nullptr;

    float m_dpiScale = 1.0f;
    bool m_active = true;
    bool m_addressEditing = false;
    bool m_suppressSearchChange = false;
    bool m_trackingMouse = false;
    ChromeHit m_hoverHit{};

    std::vector<FinderTab> m_tabs;
    int m_activeTab = 0;

    std::vector<SidebarPlace> m_places;
    std::vector<DriveInfo> m_drives;
    std::vector<D2D1_RECT_F> m_placeRects;
    std::vector<D2D1_RECT_F> m_driveRects;
    std::vector<BreadcrumbSegment> m_breadcrumbs;

    D2D1_RECT_F m_newTabRect{};
    D2D1_RECT_F m_backRect{};
    D2D1_RECT_F m_fwdRect{};
    D2D1_RECT_F m_upRect{};
    D2D1_RECT_F m_refreshRect{};
    D2D1_RECT_F m_pathBarRect{};
    D2D1_RECT_F m_viewDetailsRect{};
    D2D1_RECT_F m_viewGridRect{};
    D2D1_RECT_F m_hiddenRect{};
    D2D1_RECT_F m_searchRect{};

    IContextMenu2* m_activeMenu2 = nullptr;
    IContextMenu3* m_activeMenu3 = nullptr;
    DirWatcher m_watcher;

    Microsoft::WRL::ComPtr<ID2D1Factory> m_d2dFactory;
    Microsoft::WRL::ComPtr<ID2D1HwndRenderTarget> m_rt;
    Microsoft::WRL::ComPtr<IDWriteFactory> m_dwFactory;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_fontUi12;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_fontUi12Semi;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_fontUi11;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_fontGlyph11;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_fontGlyph14;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_fontGlyph10;
};

}  // namespace finder
