#pragma once

#include <windows.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <cstdint>
#include <functional>
#include <string>
#include <thread>
#include <vector>

namespace finder {

inline constexpr PCWSTR kPathThisPc = L"finder://thispc";
inline constexpr PCWSTR kPathRecycleBin = L"finder://recyclebin";
inline constexpr UINT WM_APP_DIR_CHANGED = WM_APP + 310;

class UniquePidl {
public:
    UniquePidl() = default;
    explicit UniquePidl(LPITEMIDLIST p) : m_ptr(p) {}
    ~UniquePidl() { Reset(); }

    UniquePidl(const UniquePidl& other) {
        if (other.m_ptr) m_ptr = ILClone(other.m_ptr);
    }
    UniquePidl& operator=(const UniquePidl& other) {
        if (this != &other) {
            Reset();
            if (other.m_ptr) m_ptr = ILClone(other.m_ptr);
        }
        return *this;
    }
    UniquePidl(UniquePidl&& other) noexcept : m_ptr(other.m_ptr) {
        other.m_ptr = nullptr;
    }
    UniquePidl& operator=(UniquePidl&& other) noexcept {
        if (this != &other) {
            Reset();
            m_ptr = other.m_ptr;
            other.m_ptr = nullptr;
        }
        return *this;
    }

    void Reset(LPITEMIDLIST p = nullptr) {
        if (m_ptr) {
            CoTaskMemFree(m_ptr);
        }
        m_ptr = p;
    }

    LPITEMIDLIST* OutParam() {
        Reset();
        return &m_ptr;
    }

    LPITEMIDLIST Get() const { return m_ptr; }
    bool Valid() const { return m_ptr != nullptr; }

private:
    LPITEMIDLIST m_ptr = nullptr;
};

struct FinderItem {
    std::wstring name;
    std::wstring fullPath;
    std::wstring typeLabel;
    std::wstring extraColumn;  // Recycle Bin original location or drive capacity summary
    uint64_t sizeBytes = 0;
    uint64_t freeBytes = 0;
    FILETIME modifiedTime{};
    bool isDir = false;
    bool isHidden = false;
    bool isDrive = false;
    bool isRecycleItem = false;
    int iconIndex = -1;
    UniquePidl recyclePidl;
};

struct DriveInfo {
    std::wstring root;         // e.g. L"C:\\"
    std::wstring displayName;  // e.g. L"\u672c\u5730\u78c1\u76d8 (C:)"
    std::wstring typeLabel;
    uint64_t totalBytes = 0;
    uint64_t freeBytes = 0;
    int iconIndex = -1;
};

struct SidebarPlace {
    std::wstring label;
    std::wstring targetPath;
    WCHAR iconGlyph = L'\uE8B7';
};

bool IsVirtualThisPc(const std::wstring& path);
bool IsVirtualRecycleBin(const std::wstring& path);
bool IsRealDirectoryPath(const std::wstring& path);

std::vector<SidebarPlace> GetSidebarPlaces();
std::wstring GetParentNavigationPath(const std::wstring& path);
std::wstring NormalizeDirectoryPath(const std::wstring& path);

bool EnumerateDirectory(const std::wstring& path, bool showHidden, std::vector<FinderItem>& out);
bool EnumerateThisPc(std::vector<FinderItem>& itemsOut, std::vector<DriveInfo>& drivesOut);
bool EnumerateRecycleBin(std::vector<FinderItem>& out);

bool ShowNativeShellContextMenu(
    HWND owner,
    const std::wstring& currentDir,
    const std::vector<FinderItem>& selectedItems,
    POINT screenPt,
    IContextMenu2** activeMenu2,
    IContextMenu3** activeMenu3);

bool OpenItemDefault(HWND owner, const FinderItem& item);
bool ShowItemProperties(HWND owner, const std::wstring& fullPath);

bool SetClipboardFiles(HWND owner, const std::vector<std::wstring>& paths, bool isCut);
bool HasClipboardFiles();
bool PasteClipboardFiles(HWND owner, const std::wstring& destDir);
bool DeleteFiles(HWND owner, const std::vector<std::wstring>& paths, bool permanent);
bool RenameFileOrFolder(HWND owner, const std::wstring& fullPath, const std::wstring& newName);
bool CopyFilesToFolder(HWND owner, const std::vector<std::wstring>& srcPaths, const std::wstring& destDir, bool move);
bool EmptyRecycleBin(HWND owner);

std::wstring CreateNewFolder(const std::wstring& dir);
std::wstring CreateNewTextFile(const std::wstring& dir);

void OpenPathInTerminal(const std::wstring& dir);
void OpenInStockExplorer(const std::wstring& dir);

// Watches a single real filesystem directory and posts WM_APP_DIR_CHANGED on changes.
class DirWatcher {
public:
    DirWatcher() = default;
    ~DirWatcher();

    DirWatcher(const DirWatcher&) = delete;
    DirWatcher& operator=(const DirWatcher&) = delete;

    void Watch(HWND notifyWnd, const std::wstring& dirPath);
    void Stop();

private:
    std::wstring m_watchedDir;
    HWND m_notifyWnd = nullptr;
    HANDLE m_stopEvent = nullptr;
    std::thread m_thread;
};

}  // namespace finder
