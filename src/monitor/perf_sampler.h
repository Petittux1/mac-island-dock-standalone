#pragma once

#include <windows.h>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace monitor {

inline constexpr int kHistoryLen = 60;
inline constexpr UINT WM_APP_SNAPSHOT_READY = WM_APP + 410;

struct ProcessRow {
    uint32_t pid = 0;
    uint32_t parentPid = 0;
    std::wstring name;
    std::wstring exePath;
    double cpuPercent = 0.0;
    uint64_t workingSetPrivateBytes = 0;
    double gpuPercent = 0.0;
    double diskBytesPerSec = 0.0;
    uint32_t threadCount = 0;
    uint32_t handleCount = 0;
    int iconIndex = -1;
    bool isSuspended = false;
};

struct GpuAdapterSnapshot {
    std::wstring name;
    std::wstring shortName;
    LUID luid{};
    double utilTotal = 0.0;
    double util3D = 0.0;
    double utilCopy = 0.0;
    double utilVideo = 0.0;
    uint64_t vramUsedBytes = 0;
    uint64_t vramTotalBytes = 0;
    uint64_t sharedUsedBytes = 0;
    uint64_t sharedTotalBytes = 0;
    std::array<float, kHistoryLen> history{};
};

struct SystemSnapshot {
    // CPU
    std::wstring cpuName;
    uint32_t logicalCores = 0;
    uint32_t baseMhz = 0;
    double cpuTotalPercent = 0.0;
    std::vector<float> corePercents;
    std::array<float, kHistoryLen> cpuHistory{};
    uint32_t processCount = 0;
    uint32_t threadCount = 0;
    uint32_t handleCount = 0;
    uint64_t uptimeSeconds = 0;

    // Memory
    uint64_t ramTotalBytes = 0;
    uint64_t ramUsedBytes = 0;
    uint64_t ramAvailBytes = 0;
    uint64_t ramCommitBytes = 0;
    uint64_t ramCommitLimitBytes = 0;
    uint64_t ramCachedBytes = 0;
    uint64_t ramPagedPoolBytes = 0;
    uint64_t ramNonPagedPoolBytes = 0;
    double ramPercent = 0.0;
    std::array<float, kHistoryLen> ramHistory{};

    // GPUs
    std::vector<GpuAdapterSnapshot> gpus;

    // Disk
    double diskActivePercent = 0.0;
    double diskReadBps = 0.0;
    double diskWriteBps = 0.0;
    std::array<float, kHistoryLen> diskHistory{};
    std::array<float, kHistoryLen> diskReadHistory{};
    std::array<float, kHistoryLen> diskWriteHistory{};

    // Network
    std::wstring netAdapterName;
    uint64_t netLinkMbps = 0;
    double netRecvBps = 0.0;
    double netSendBps = 0.0;
    std::array<float, kHistoryLen> netRecvHistory{};
    std::array<float, kHistoryLen> netSendHistory{};

    // Processes
    std::vector<ProcessRow> processes;
};

struct StartupItem {
    std::wstring name;
    std::wstring command;
    std::wstring exePath;
    std::wstring scopeLabel;  // e.g. HKCU / HKLM / 启动文件夹
    bool enabled = true;

    bool isRegistry = true;
    HKEY regRoot = nullptr;
    std::wstring runSubkey;
    std::wstring approvedSubkey;
    DWORD samFlags = 0;
    std::wstring folderFilePath;
};

class PerfSampler {
public:
    PerfSampler();
    ~PerfSampler();

    PerfSampler(const PerfSampler&) = delete;
    PerfSampler& operator=(const PerfSampler&) = delete;

    void Start(HWND notifyWnd);
    void Stop();
    void SetMinimized(bool minimized);

    std::shared_ptr<const SystemSnapshot> Latest() const;

private:
    void WorkerLoop();

    HWND m_notifyWnd = nullptr;
    std::atomic<bool> m_stop{false};
    std::atomic<bool> m_minimized{false};
    std::mutex m_cvMu;
    std::condition_variable m_cv;
    std::thread m_thread;

    mutable std::mutex m_snapMu;
    std::shared_ptr<const SystemSnapshot> m_latest;
};

std::vector<StartupItem> EnumerateStartupItems();
bool SetStartupItemEnabled(const StartupItem& item, bool enable, DWORD* lastErrOut = nullptr);

bool TerminateProcessByPid(uint32_t pid, DWORD* errOut = nullptr);
bool TerminateProcessTree(uint32_t rootPid, const std::vector<ProcessRow>& rows, DWORD* errOut = nullptr);
bool RestartProcessAsAdmin(const std::wstring& exePath);
void OpenProcessFileLocation(const std::wstring& exePath);
void ShowFilePropertiesDialog(HWND owner, const std::wstring& exePath);

}  // namespace monitor
