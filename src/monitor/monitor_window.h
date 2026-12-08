#pragma once

#include "perf_sampler.h"
#include "../mac_ui_theme.h"

#include <commctrl.h>
#include <d2d1.h>
#include <dwrite.h>
#include <wrl/client.h>

#include <memory>
#include <string>
#include <vector>

namespace monitor {

enum class MonitorTab {
    Processes,
    Performance,
    Startup,
};

enum class PerfCategory {
    Cpu,
    Memory,
    Gpu,
    Disk,
    Network,
};

struct PerfNavItem {
    PerfCategory category = PerfCategory::Cpu;
    int gpuIndex = -1;
    D2D1_RECT_F rect{};
};

class MacMonitorWindow {
public:
    MacMonitorWindow() = default;
    ~MacMonitorWindow();

    MacMonitorWindow(const MacMonitorWindow&) = delete;
    MacMonitorWindow& operator=(const MacMonitorWindow&) = delete;

    bool Create();
    HWND Hwnd() const { return m_hwnd; }
    bool HandleAccelerator(const MSG& msg);

private:
    enum class HitKind {
        None,
        TrafficClose,
        TrafficMin,
        TrafficMax,
        TabProcesses,
        TabPerformance,
        TabStartup,
        TaskmgrFallback,
        ProcEndTask,
        ProcOpenLocation,
        PerfNavCard,
        StartupToggle,
        StartupOpenLoc,
        StartupRefresh,
    };

    struct Hit {
        HitKind kind = HitKind::None;
        int index = -1;
        bool operator==(const Hit& o) const { return kind == o.kind && index == o.index; }
        bool operator!=(const Hit& o) const { return !(*this == o); }
    };

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK SearchEditProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    LRESULT OnMessage(UINT msg, WPARAM wParam, LPARAM lParam);
    void CreateChildControls();
    void LayoutChildren();
    void EnsureD2D();
    void DiscardD2D();
    void UpdateLiquidGlassMargins();
    void Render(HDC targetDc = nullptr);

    void SwitchTab(MonitorTab tab);
    void RebuildFilteredProcesses();
    void RefreshStartupList();
    void ToggleSelectedStartup();
    void OpenSelectedStartupLocation();

    const ProcessRow* SelectedProcess() const;
    void EndSelectedProcess(bool tree);
    void OpenSelectedProcessLocation();
    void RestartSelectedProcessAdmin();
    void CopySelectedProcessPath();
    void ShowSelectedProcessProperties();
    void ShowProcessContextMenu(POINT screenPt);

    void ComputeGeometry(float winW, float winH);
    Hit HitTest(float dipX, float dipY) const;
    void RenderPerformanceView(float winW, float winH, ID2D1SolidColorBrush* brush);
    void DrawAreaChart(const D2D1_RECT_F& rect, const float* values, int count,
                       float maxScale, const D2D1_COLOR_F& color,
                       const float* secondaryValues = nullptr,
                       const D2D1_COLOR_F& secondaryColor = {});

    HWND m_hwnd = nullptr;
    HWND m_procList = nullptr;
    HWND m_startupList = nullptr;
    HWND m_searchEdit = nullptr;
    HFONT m_editFont = nullptr;
    HBRUSH m_editBgBrush = nullptr;
    WNDPROC m_origSearchProc = nullptr;

    float m_dpiScale = 1.0f;
    bool m_active = true;
    bool m_trackingMouse = false;
    Hit m_hoverHit{};
    float m_tlHoverAnim = 0.0f;
    float m_tlHoverTarget = 0.0f;

    MonitorTab m_tab = MonitorTab::Processes;
    PerfCategory m_perfCategory = PerfCategory::Cpu;
    int m_perfGpuIndex = 0;

    std::shared_ptr<const SystemSnapshot> m_snap;
    std::vector<int> m_procIndices;
    std::wstring m_searchQuery;
    int m_sortCol = 2;       // CPU % by default
    bool m_sortAsc = false;  // Descending by default
    uint32_t m_selectedPid = 0;

    std::vector<StartupItem> m_startupItems;
    std::wstring m_statusBanner;

    PerfSampler m_sampler;

    // Geometry rects (DIP)
    D2D1_RECT_F m_segProcRect{};
    D2D1_RECT_F m_segPerfRect{};
    D2D1_RECT_F m_segStartRect{};
    D2D1_RECT_F m_searchRect{};
    D2D1_RECT_F m_taskmgrRect{};
    D2D1_RECT_F m_procEndRect{};
    D2D1_RECT_F m_procLocRect{};
    D2D1_RECT_F m_startToggleRect{};
    D2D1_RECT_F m_startLocRect{};
    D2D1_RECT_F m_startRefreshRect{};
    std::vector<PerfNavItem> m_perfCards;

    Microsoft::WRL::ComPtr<ID2D1Factory> m_d2dFactory;
    macui::MacGlassSurface m_glassSurface;
    ID2D1DCRenderTarget* m_rt = nullptr;  // valid only during Render()
    Microsoft::WRL::ComPtr<IDWriteFactory> m_dwFactory;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_fontUi11;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_fontUi12;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_fontUi12Semi;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_fontUi18Semi;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_fontUi24Semi;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_fontGlyph10;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_fontGlyph12;
};

}  // namespace monitor
