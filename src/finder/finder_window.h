#pragma once

#include "finder_shell.h"
#include "../mac_ui_theme.h"

#include <shellapi.h>

#include <d2d1.h>
#include <dwrite.h>
#include <commctrl.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <atomic>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace finder {

enum class ViewMode {
    Details,
    Grid,
};

enum class ColSchema {
    None,
    Normal,
    ThisPc,
    RecycleBin,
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

struct AsyncThumbUpdate {
    uint64_t gen = 0;
    int itemIndex = -1;
    int sysIconIndex = -1;
    HBITMAP tileBitmap = nullptr;
};

struct AsyncPreviewResult {
    uint64_t gen = 0;
    std::wstring fullPath;
    std::vector<uint8_t> bgraPixels;
    int pxW = 0;
    int pxH = 0;
    int origW = 0;
    int origH = 0;
};

class MacFinderWindow {
public:
    MacFinderWindow() = default;
    ~MacFinderWindow();

    MacFinderWindow(const MacFinderWindow&) = delete;
    MacFinderWindow& operator=(const MacFinderWindow&) = delete;

    bool Create(const std::wstring& initialPath, const std::wstring& initialSelectName = L"");
    HWND Hwnd() const { return m_hwnd; }
    bool HandleAccelerator(const MSG& msg);

private:
    enum class PreviewMode {
        Auto,
        ForcedOn,
        ForcedOff,
    };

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
        TogglePreview,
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
    static LRESULT CALLBACK ListWheelSubclassProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam,
                                                  UINT_PTR uIdSubclass, DWORD_PTR dwRefData);

    LRESULT OnMessage(UINT msg, WPARAM wParam, LPARAM lParam);
    void CreateChildControls();
    void LayoutChildren();
    void EnsureD2D();
    void DiscardD2D();
    void RenderChrome(HDC targetDc = nullptr);

    void AddTab(const std::wstring& path, bool switchTo = true);
    void CloseTab(int index);
    void SwitchToTab(int index);
    void NavigateCurrent(const std::wstring& path, bool recordHistory = true,
                         const std::wstring& selectName = L"");
    void NavigateBack();
    void NavigateForward();
    void NavigateUp();
    void RefreshCurrent(const std::wstring& preserveOrSelectName = L"", bool refreshDrives = false);

    void RebuildVisibleItems();
    void SetupListViewColumns(bool force = false);
    void PopulateListView(const std::wstring& selectName = L"");
    void ApplyViewMode(ViewMode mode);
    void AdjustZoom(int wheelDelta);
    void ResetZoom();
    void SelectItemByName(const std::wstring& name);

    // Async icons, grid thumbnails & preview panel
    void ApplyDetailsZoom();
    int GetOrAddDetailsIconTile(int sysIconIdx);
    HIMAGELIST PickIconList(int tilePx, HIMAGELIST& fallback) const;
    void EnsureGridImageList();
    int GetOrAddGridIconTile(int sysIconIdx);
    void StartAsyncItemMediaWorker();
    void ApplyCompletedThumbs();
    bool IsPreviewPaneVisible() const;
    void UpdatePreviewForSelection(bool forceReload = false);
    void ApplyCompletedPreview();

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
    void HandleFileDrop(HDROP hDrop, POINT clientPt, bool fromList);
    void CompressSelectionToZip();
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
    HFONT m_listFont = nullptr;
    HFONT m_headerFont = nullptr;
    HBRUSH m_editBgBrush = nullptr;
    HBRUSH m_canvasBrush = nullptr;
    WNDPROC m_origAddrProc = nullptr;
    WNDPROC m_origSearchProc = nullptr;

    IImageList* m_sysSmallIcons = nullptr;
    IImageList* m_sysLargeIcons = nullptr;
    IImageList* m_sysJumboIcons = nullptr;
    HIMAGELIST m_detailsImageList = nullptr;
    int m_detailsIconPx = 0;
    int m_detailsZoomIdx = 0;  // index into kDetailsZoomLevels (16 DIP default)
    std::unordered_map<int, int> m_detailsIconMap;
    HIMAGELIST m_gridImageList = nullptr;
    int m_gridTilePx = 0;
    int m_gridZoomIdx = 2;  // index into kGridZoomDips (96 DIP default)
    int m_wheelAccum = 0;
    std::unordered_map<int, int> m_gridPlaceholderMap;

    float m_dpiScale = 1.0f;
    bool m_active = true;
    bool m_addressEditing = false;
    bool m_suppressSearchChange = false;
    bool m_trackingMouse = false;
    bool m_inContextMenu = false;
    bool m_pendingDirRefresh = false;
    ChromeHit m_hoverHit{};
    float m_tlHoverAnim = 0.0f;
    float m_tlHoverTarget = 0.0f;

    ColSchema m_colSchema = ColSchema::None;
    int m_lastSortCol = -1;
    bool m_lastSortAsc = true;

    std::vector<FinderTab> m_tabs;
    int m_activeTab = 0;

    std::vector<SidebarPlace> m_places;
    std::vector<DriveInfo> m_drives;
    std::vector<D2D1_RECT_F> m_placeRects;
    std::vector<D2D1_RECT_F> m_driveRects;
    std::vector<BreadcrumbSegment> m_breadcrumbs;

    D2D1_RECT_F m_newTabRect{};
    D2D1_RECT_F m_navGroupRect{};
    D2D1_RECT_F m_backRect{};
    D2D1_RECT_F m_fwdRect{};
    D2D1_RECT_F m_upRect{};
    D2D1_RECT_F m_refreshRect{};
    D2D1_RECT_F m_pathBarRect{};
    D2D1_RECT_F m_viewDetailsRect{};
    D2D1_RECT_F m_viewGridRect{};
    D2D1_RECT_F m_hiddenRect{};
    D2D1_RECT_F m_previewBtnRect{};
    D2D1_RECT_F m_searchRect{};

    // Right preview pane state
    PreviewMode m_previewMode = PreviewMode::Auto;
    std::wstring m_previewPath;
    FinderItem m_previewItemMeta{};
    std::vector<uint8_t> m_previewPixels;
    int m_previewPxW = 0;
    int m_previewPxH = 0;
    int m_previewOrigW = 0;
    int m_previewOrigH = 0;
    bool m_previewLoading = false;
    Microsoft::WRL::ComPtr<ID2D1Bitmap> m_previewBitmap;

    // Async background generation queues
    std::atomic<uint64_t> m_thumbGen{0};
    std::atomic<uint64_t> m_previewGen{0};
    std::mutex m_thumbMu;
    std::vector<AsyncThumbUpdate> m_pendingThumbs;
    std::mutex m_previewMu;
    AsyncPreviewResult m_pendingPreview;

    DirWatcher m_watcher;

    Microsoft::WRL::ComPtr<ID2D1Factory> m_d2dFactory;
    macui::MacGlassSurface m_glassSurface;
    Microsoft::WRL::ComPtr<IDWriteFactory> m_dwFactory;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_fontUi12;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_fontUi12Semi;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_fontUi11;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_fontGlyph11;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_fontGlyph14;
};

}  // namespace finder
