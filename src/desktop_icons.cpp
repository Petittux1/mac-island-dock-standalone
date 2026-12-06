#include "desktop_icons.h"
#include "windhawk_shim.h"

#include <commoncontrols.h>
#include <shlobj.h>
#include <shellapi.h>
#include <uxtheme.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cwctype>
#include <fstream>
#include <set>
#include <sstream>

using Microsoft::WRL::ComPtr;

namespace {

#ifndef LVS_EX_TRANSPARENTBKGND
constexpr DWORD kLvExTransparentBkgnd = 0x00400000;
#else
constexpr DWORD kLvExTransparentBkgnd = LVS_EX_TRANSPARENTBKGND;
#endif

#ifndef LVS_EX_TRANSPARENTSHADOWTEXT
constexpr DWORD kLvExTransparentShadowText = 0x00800000;
#else
constexpr DWORD kLvExTransparentShadowText = LVS_EX_TRANSPARENTSHADOWTEXT;
#endif

std::wstring ToLower(std::wstring s) {
    for (auto& ch : s) {
        ch = static_cast<wchar_t>(std::towlower(ch));
    }
    return s;
}

bool EndsWithCaseInsensitive(const std::wstring& s, PCWSTR suffix) {
    size_t slen = wcslen(suffix);
    if (s.size() < slen) return false;
    return _wcsicmp(s.c_str() + (s.size() - slen), suffix) == 0;
}

std::wstring ParentDirOf(const std::wstring& path) {
    size_t pos = path.find_last_of(L"\\/");
    if (pos == std::wstring::npos) return L"";
    return path.substr(0, pos);
}

std::wstring KnownDirPath(REFKNOWNFOLDERID id) {
    PWSTR p = nullptr;
    std::wstring res;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p)) && p) {
        res = p;
        CoTaskMemFree(p);
    }
    return res;
}

std::wstring BuildUniquePath(const std::wstring& dir, const std::wstring& base, const std::wstring& ext) {
    std::wstring candidate = dir + L"\\" + base + ext;
    if (GetFileAttributesW(candidate.c_str()) == INVALID_FILE_ATTRIBUTES) {
        return candidate;
    }
    for (int i = 2; i < 1000; i++) {
        candidate = dir + L"\\" + base + L" (" + std::to_wstring(i) + L")" + ext;
        if (GetFileAttributesW(candidate.c_str()) == INVALID_FILE_ATTRIBUTES) {
            return candidate;
        }
    }
    return dir + L"\\" + base + ext;
}

}  // namespace

DesktopIcons::~DesktopIcons() {
    Detach();
}

std::wstring DesktopIcons::PositionsFilePath() const {
    std::wstring local = KnownDirPath(FOLDERID_LocalAppData);
    if (local.empty()) return L"desktop_icons.tsv";
    std::wstring dir = local + L"\\MacIslandDock";
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir + L"\\desktop_icons.tsv";
}

void DesktopIcons::LoadSavedPositions() {
    m_savedPos.clear();
    std::ifstream in(PositionsFilePath().c_str(), std::ios::binary);
    if (!in) return;
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        size_t t1 = line.find('\t');
        if (t1 == std::string::npos) continue;
        size_t t2 = line.find('\t', t1 + 1);
        if (t2 == std::string::npos) continue;
        try {
            int x = std::stoi(line.substr(0, t1));
            int y = std::stoi(line.substr(t1 + 1, t2 - t1 - 1));
            std::string utf8Key = line.substr(t2 + 1);
            int wlen = MultiByteToWideChar(CP_UTF8, 0, utf8Key.data(), static_cast<int>(utf8Key.size()), nullptr, 0);
            if (wlen > 0) {
                std::wstring key(wlen, L'\0');
                MultiByteToWideChar(CP_UTF8, 0, utf8Key.data(), static_cast<int>(utf8Key.size()), key.data(), wlen);
                m_savedPos[key] = POINT{x, y};
            }
        } catch (...) {
        }
    }
}

void DesktopIcons::SavePositions() const {
    if (!m_list || m_items.empty()) return;
    std::unordered_map<std::wstring, POINT> merged = m_savedPos;
    for (size_t i = 0; i < m_items.size(); i++) {
        POINT pt{};
        if (ListView_GetItemPosition(m_list, static_cast<int>(i), &pt)) {
            std::wstring key = m_items[i].isRecycleBin ? L"::recycle_bin::" : ToLower(m_items[i].fullPath);
            merged[key] = pt;
        }
    }

    std::ofstream out(PositionsFilePath().c_str(), std::ios::binary | std::ios::trunc);
    if (!out) return;
    for (const auto& [k, pt] : merged) {
        int ulen = WideCharToMultiByte(CP_UTF8, 0, k.data(), static_cast<int>(k.size()), nullptr, 0, nullptr, nullptr);
        if (ulen <= 0) continue;
        std::string utf8(ulen, '\0');
        WideCharToMultiByte(CP_UTF8, 0, k.data(), static_cast<int>(k.size()), utf8.data(), ulen, nullptr, nullptr);
        out << pt.x << '\t' << pt.y << '\t' << utf8 << '\n';
    }
}

void DesktopIcons::ComputeWorkMargins(int* left, int* top, int* right, int* bottom) const {
    *left = static_cast<int>(std::lround(8.0f * m_dpiScale));
    *top = static_cast<int>(std::lround(56.0f * m_dpiScale));
    *right = static_cast<int>(std::lround(8.0f * m_dpiScale));
    *bottom = static_cast<int>(std::lround(12.0f * m_dpiScale));
}

void DesktopIcons::CreateFontAndImageList() {
    DestroyFontAndImageList();
    m_iconPx = std::clamp(static_cast<int>(std::lround(44.0f * m_dpiScale)), 24, 128);
    m_cellW = static_cast<int>(std::lround(88.0f * m_dpiScale));
    m_cellH = static_cast<int>(std::lround(92.0f * m_dpiScale));

    m_imageList = ImageList_Create(m_iconPx, m_iconPx, ILC_COLOR32 | ILC_MASK, 64, 32);
    int fontPx = -static_cast<int>(std::lround(12.0f * m_dpiScale));
    // ANTIALIASED_QUALITY avoids ClearType color fringes on transparent desktop shadow labels
    m_font = CreateFontW(
        fontPx, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
}

void DesktopIcons::DestroyFontAndImageList() {
    if (m_list) {
        ListView_SetImageList(m_list, nullptr, LVSIL_NORMAL);
    }
    if (m_imageList) {
        ImageList_Destroy(m_imageList);
        m_imageList = nullptr;
    }
    if (m_font) {
        DeleteObject(m_font);
        m_font = nullptr;
    }
}

bool DesktopIcons::Attach(HWND parentWallpaperWnd, float dpiScale) {
    Detach();
    if (!parentWallpaperWnd || !IsWindow(parentWallpaperWnd)) return false;

    m_parent = parentWallpaperWnd;
    m_dpiScale = std::max(1.0f, dpiScale);
    m_userDesktop = KnownDirPath(FOLDERID_Desktop);
    m_publicDesktop = KnownDirPath(FOLDERID_PublicDesktop);
    m_iconsHidden = (WhShim_GetSettingInt(L"desktop.hideIcons", 0) != 0);

    LoadSavedPositions();
    CreateFontAndImageList();

    RECT rc{};
    GetClientRect(m_parent, &rc);
    int ml = 0, mt = 0, mr = 0, mb = 0;
    ComputeWorkMargins(&ml, &mt, &mr, &mb);
    int w = std::max(100, static_cast<int>(rc.right - rc.left) - ml - mr);
    int h = std::max(100, static_cast<int>(rc.bottom - rc.top) - mt - mb);

    DWORD style = WS_CHILD | WS_CLIPSIBLINGS | LVS_ICON | LVS_ALIGNLEFT | LVS_EDITLABELS | LVS_SHOWSELALWAYS;
    if (!m_iconsHidden) {
        style |= WS_VISIBLE;
    }
    m_list = CreateWindowExW(
        0, WC_LISTVIEWW, L"", style,
        ml, mt, w, h,
        m_parent, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(101)),
        GetModuleHandleW(nullptr), nullptr);
    if (!m_list) {
        DestroyFontAndImageList();
        m_parent = nullptr;
        return false;
    }

    constexpr DWORD kExStyle = LVS_EX_DOUBLEBUFFER | LVS_EX_SNAPTOGRID |
                               kLvExTransparentBkgnd | kLvExTransparentShadowText;
    ListView_SetExtendedListViewStyleEx(m_list, kExStyle, kExStyle);
    SetWindowTheme(m_list, L"Explorer", nullptr);
    ListView_SetBkColor(m_list, CLR_NONE);
    ListView_SetTextBkColor(m_list, CLR_NONE);
    ListView_SetTextColor(m_list, RGB(255, 255, 255));
    if (m_font) {
        SendMessageW(m_list, WM_SETFONT, reinterpret_cast<WPARAM>(m_font), TRUE);
    }
    if (m_imageList) {
        ListView_SetImageList(m_list, m_imageList, LVSIL_NORMAL);
    }
    ListView_SetIconSpacing(m_list, m_cellW, m_cellH);

    DragAcceptFiles(m_parent, TRUE);
    DragAcceptFiles(m_list, TRUE);

    Refresh();
    StartWatcher();
    return true;
}

void DesktopIcons::Detach() {
    StopWatcher();
    if (m_parent) {
        KillTimer(m_parent, kRefreshDebounceTimerId);
        KillTimer(m_parent, kSavePositionsTimerId);
    }
    if (m_list) {
        SavePositions();
        DestroyWindow(m_list);
        m_list = nullptr;
    }
    DestroyFontAndImageList();
    m_items.clear();
    m_activeCm2 = nullptr;
    m_activeCm3 = nullptr;
    m_parent = nullptr;
}

void DesktopIcons::Resize() {
    if (!m_parent || !m_list) return;
    RECT rc{};
    GetClientRect(m_parent, &rc);
    int ml = 0, mt = 0, mr = 0, mb = 0;
    ComputeWorkMargins(&ml, &mt, &mr, &mb);
    int w = std::max(100, static_cast<int>(rc.right - rc.left) - ml - mr);
    int h = std::max(100, static_cast<int>(rc.bottom - rc.top) - mt - mb);
    SetWindowPos(m_list, nullptr, ml, mt, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
    PlaceItemsOnGrid();
}

int DesktopIcons::ExtractIconIndex(const DesktopItem& item) {
    if (!m_imageList) return -1;
    HICON hIcon = nullptr;
    SHFILEINFOW sfi{};
    PIDLIST_ABSOLUTE pidl = nullptr;

    if (item.isRecycleBin) {
        if (SUCCEEDED(SHGetKnownFolderIDList(FOLDERID_RecycleBinFolder, 0, nullptr, &pidl)) && pidl) {
            if (SHGetFileInfoW(reinterpret_cast<LPCWSTR>(pidl), 0, &sfi, sizeof(sfi),
                               SHGFI_PIDL | SHGFI_SYSICONINDEX)) {
                int shil = (m_iconPx >= 64) ? 0x4 /*SHIL_JUMBO*/ : 0x2 /*SHIL_EXTRALARGE*/;
                ComPtr<IImageList> sysIl;
                if (SUCCEEDED(SHGetImageList(shil, IID_PPV_ARGS(&sysIl))) && sysIl) {
                    sysIl->GetIcon(sfi.iIcon, ILD_TRANSPARENT, &hIcon);
                }
            }
            if (!hIcon && SHGetFileInfoW(reinterpret_cast<LPCWSTR>(pidl), 0, &sfi, sizeof(sfi),
                                         SHGFI_PIDL | SHGFI_ICON | SHGFI_LARGEICON)) {
                hIcon = sfi.hIcon;
            }
            CoTaskMemFree(pidl);
        }
    } else {
        DWORD attr = item.isFolder ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
        if (SHGetFileInfoW(item.fullPath.c_str(), attr, &sfi, sizeof(sfi), SHGFI_SYSICONINDEX)) {
            int shil = (m_iconPx >= 64) ? 0x4 /*SHIL_JUMBO*/ : 0x2 /*SHIL_EXTRALARGE*/;
            ComPtr<IImageList> sysIl;
            if (SUCCEEDED(SHGetImageList(shil, IID_PPV_ARGS(&sysIl))) && sysIl) {
                sysIl->GetIcon(sfi.iIcon, ILD_TRANSPARENT, &hIcon);
            }
        }
        if (!hIcon && SHGetFileInfoW(item.fullPath.c_str(), attr, &sfi, sizeof(sfi),
                                     SHGFI_ICON | SHGFI_LARGEICON)) {
            hIcon = sfi.hIcon;
        }
    }

    if (!hIcon) {
        hIcon = LoadIconW(nullptr, item.isFolder ? IDI_WINLOGO : IDI_APPLICATION);
    }
    int idx = ImageList_AddIcon(m_imageList, hIcon);
    DestroyIcon(hIcon);
    return idx;
}

void DesktopIcons::PlaceItemsOnGrid() {
    if (!m_list || m_items.empty()) return;
    RECT rc{};
    GetClientRect(m_list, &rc);
    int listW = std::max(m_cellW, static_cast<int>(rc.right - rc.left));
    int listH = std::max(m_cellH, static_cast<int>(rc.bottom - rc.top));

    int rowsPerCol = std::max(1, listH / m_cellH);
    int maxX = std::max(0, listW - m_cellW);
    int maxY = std::max(0, listH - m_cellH);

    std::set<std::pair<int, int>> occupied;
    std::vector<POINT> finalPos(m_items.size(), POINT{-1, -1});

    // First pass: place items that have saved positions
    for (size_t i = 0; i < m_items.size(); i++) {
        std::wstring key = m_items[i].isRecycleBin ? L"::recycle_bin::" : ToLower(m_items[i].fullPath);
        auto it = m_savedPos.find(key);
        if (it != m_savedPos.end()) {
            int px = std::clamp(static_cast<int>(it->second.x), 0, maxX);
            int py = std::clamp(static_cast<int>(it->second.y), 0, maxY);
            int gx = std::max(0, static_cast<int>(std::lround(static_cast<double>(px) / m_cellW)));
            int gy = std::max(0, static_cast<int>(std::lround(static_cast<double>(py) / m_cellH)));
            if (occupied.find({gx, gy}) == occupied.end()) {
                occupied.insert({gx, gy});
                finalPos[i] = POINT{px, py};
            }
        }
    }

    // Second pass: place remaining items into first free column-major grid slot
    int col = 0, row = 0;
    for (size_t i = 0; i < m_items.size(); i++) {
        if (finalPos[i].x >= 0) continue;
        while (occupied.find({col, row}) != occupied.end()) {
            row++;
            if (row >= rowsPerCol) {
                row = 0;
                col++;
            }
        }
        occupied.insert({col, row});
        finalPos[i] = POINT{col * m_cellW + static_cast<int>(std::lround(6.0f * m_dpiScale)),
                            row * m_cellH + static_cast<int>(std::lround(4.0f * m_dpiScale))};
    }

    for (size_t i = 0; i < m_items.size(); i++) {
        ListView_SetItemPosition32(m_list, static_cast<int>(i), finalPos[i].x, finalPos[i].y);
    }
}

void DesktopIcons::Refresh() {
    if (!m_list) return;

    // Preserve current positions before clearing
    if (!m_items.empty() && ListView_GetItemCount(m_list) == static_cast<int>(m_items.size())) {
        for (size_t i = 0; i < m_items.size(); i++) {
            POINT pt{};
            if (ListView_GetItemPosition(m_list, static_cast<int>(i), &pt)) {
                std::wstring key = m_items[i].isRecycleBin ? L"::recycle_bin::" : ToLower(m_items[i].fullPath);
                m_savedPos[key] = pt;
            }
        }
    }

    std::vector<DesktopItem> nextItems;
    DesktopItem bin;
    bin.displayName = L"Corbeille";
    bin.fileName = L"Corbeille";
    bin.isRecycleBin = true;
    bin.isFolder = true;
    nextItems.push_back(std::move(bin));

    auto scanDir = [&](const std::wstring& dir) {
        if (dir.empty()) return;
        std::wstring pattern = dir + L"\\*";
        WIN32_FIND_DATAW fd{};
        HANDLE hFind = FindFirstFileW(pattern.c_str(), &fd);
        if (hFind == INVALID_HANDLE_VALUE) return;
        do {
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
            if (_wcsicmp(fd.cFileName, L"desktop.ini") == 0) continue;
            if (fd.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) continue;

            DesktopItem it;
            it.fileName = fd.cFileName;
            it.fullPath = dir + L"\\" + fd.cFileName;
            it.isFolder = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            if (!it.isFolder && EndsWithCaseInsensitive(it.fileName, L".lnk")) {
                it.hiddenExt = it.fileName.substr(it.fileName.size() - 4);
                it.displayName = it.fileName.substr(0, it.fileName.size() - 4);
            } else if (!it.isFolder && EndsWithCaseInsensitive(it.fileName, L".url")) {
                it.hiddenExt = it.fileName.substr(it.fileName.size() - 4);
                it.displayName = it.fileName.substr(0, it.fileName.size() - 4);
            } else {
                it.displayName = it.fileName;
            }
            nextItems.push_back(std::move(it));
        } while (FindNextFileW(hFind, &fd));
        FindClose(hFind);
    };

    scanDir(m_userDesktop);
    if (!m_publicDesktop.empty() && _wcsicmp(m_publicDesktop.c_str(), m_userDesktop.c_str()) != 0) {
        scanDir(m_publicDesktop);
    }

    if (nextItems.size() > 1) {
        std::sort(nextItems.begin() + 1, nextItems.end(), [](const DesktopItem& a, const DesktopItem& b) {
            if (a.isFolder != b.isFolder) return a.isFolder > b.isFolder;
            return _wcsicmp(a.displayName.c_str(), b.displayName.c_str()) < 0;
        });
    }

    SendMessageW(m_list, WM_SETREDRAW, FALSE, 0);
    ListView_DeleteAllItems(m_list);
    if (m_imageList) {
        ImageList_RemoveAll(m_imageList);
    }

    m_items = std::move(nextItems);
    for (size_t i = 0; i < m_items.size(); i++) {
        int imgIdx = ExtractIconIndex(m_items[i]);
        LVITEMW lvi{};
        lvi.mask = LVIF_TEXT | LVIF_IMAGE;
        lvi.iItem = static_cast<int>(i);
        lvi.pszText = const_cast<LPWSTR>(m_items[i].displayName.c_str());
        lvi.iImage = imgIdx;
        ListView_InsertItem(m_list, &lvi);
    }

    PlaceItemsOnGrid();
    SendMessageW(m_list, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(m_list, nullptr, TRUE);
}

void DesktopIcons::OpenItem(const DesktopItem& item) {
    if (item.isRecycleBin) {
        ShellExecuteW(m_parent, L"open", L"explorer.exe", L"shell:RecycleBinFolder", nullptr, SW_SHOWNORMAL);
        return;
    }
    SHELLEXECUTEINFOW sei{sizeof(sei)};
    sei.hwnd = m_parent;
    sei.lpVerb = L"open";
    sei.lpFile = item.fullPath.c_str();
    std::wstring dir = ParentDirOf(item.fullPath);
    sei.lpDirectory = dir.empty() ? nullptr : dir.c_str();
    sei.nShow = SW_SHOWNORMAL;
    ShellExecuteExW(&sei);
}

void DesktopIcons::OpenSelectedItems() {
    if (!m_list) return;
    int idx = -1;
    while ((idx = ListView_GetNextItem(m_list, idx, LVNI_SELECTED)) != -1) {
        if (idx >= 0 && idx < static_cast<int>(m_items.size())) {
            OpenItem(m_items[idx]);
        }
    }
}

void DesktopIcons::DeleteSelectedItems(bool permanent) {
    if (!m_list) return;
    std::vector<std::wstring> paths;
    int idx = -1;
    while ((idx = ListView_GetNextItem(m_list, idx, LVNI_SELECTED)) != -1) {
        if (idx >= 0 && idx < static_cast<int>(m_items.size()) && !m_items[idx].isRecycleBin) {
            paths.push_back(m_items[idx].fullPath);
        }
    }
    if (paths.empty()) return;

    std::wstring multi;
    for (const auto& p : paths) {
        multi += p;
        multi.push_back(L'\0');
    }
    multi.push_back(L'\0');

    SHFILEOPSTRUCTW op{};
    op.hwnd = m_parent;
    op.wFunc = FO_DELETE;
    op.pFrom = multi.c_str();
    op.fFlags = permanent ? 0 : FOF_ALLOWUNDO;
    if (SHFileOperationW(&op) == 0 && !op.fAnyOperationsAborted) {
        Refresh();
    }
}

void DesktopIcons::BeginRenameSelected() {
    if (!m_list) return;
    int idx = ListView_GetNextItem(m_list, -1, LVNI_SELECTED);
    if (idx >= 0 && idx < static_cast<int>(m_items.size()) && !m_items[idx].isRecycleBin) {
        SetFocus(m_list);
        ListView_EditLabel(m_list, idx);
    }
}

void DesktopIcons::ShowRecycleBinMenu(POINT screenPt) {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    AppendMenuW(menu, MF_STRING, 1, L"Ouvrir la Corbeille");
    AppendMenuW(menu, MF_STRING, 2, L"Vider la Corbeille");
    int cmd = TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, screenPt.x, screenPt.y, m_parent, nullptr);
    DestroyMenu(menu);
    if (cmd == 1) {
        ShellExecuteW(m_parent, L"open", L"explorer.exe", L"shell:RecycleBinFolder", nullptr, SW_SHOWNORMAL);
    } else if (cmd == 2) {
        SHEmptyRecycleBinW(m_parent, nullptr, 0);
        Refresh();
    }
}

void DesktopIcons::ShowItemContextMenu(const std::vector<int>& indices, POINT screenPt) {
    if (indices.empty()) return;
    if (indices.size() == 1 && m_items[indices[0]].isRecycleBin) {
        ShowRecycleBinMenu(screenPt);
        return;
    }

    // IContextMenu requires items sharing one parent folder
    std::wstring baseDir;
    std::vector<PIDLIST_ABSOLUTE> fullPidls;
    std::vector<PCUITEMID_CHILD> childPidls;
    ComPtr<IShellFolder> parentFolder;

    for (int idx : indices) {
        if (idx < 0 || idx >= static_cast<int>(m_items.size()) || m_items[idx].isRecycleBin) continue;
        std::wstring pdir = ToLower(ParentDirOf(m_items[idx].fullPath));
        if (baseDir.empty()) {
            baseDir = pdir;
        } else if (baseDir != pdir) {
            continue;
        }
        PIDLIST_ABSOLUTE pidl = nullptr;
        if (FAILED(SHParseDisplayName(m_items[idx].fullPath.c_str(), nullptr, &pidl, 0, nullptr)) || !pidl) {
            continue;
        }
        if (!parentFolder) {
            PCUITEMID_CHILD child = nullptr;
            if (FAILED(SHBindToParent(pidl, IID_PPV_ARGS(&parentFolder), &child)) || !parentFolder) {
                CoTaskMemFree(pidl);
                continue;
            }
            fullPidls.push_back(pidl);
            childPidls.push_back(ILFindLastID(pidl));
        } else {
            fullPidls.push_back(pidl);
            childPidls.push_back(ILFindLastID(pidl));
        }
    }

    auto freePidls = [&]() {
        for (PIDLIST_ABSOLUTE p : fullPidls) CoTaskMemFree(p);
    };

    if (!parentFolder || childPidls.empty()) {
        freePidls();
        return;
    }

    ComPtr<IContextMenu> cm;
    if (FAILED(parentFolder->GetUIObjectOf(m_parent, static_cast<UINT>(childPidls.size()),
                                           childPidls.data(), IID_IContextMenu, nullptr,
                                           reinterpret_cast<void**>(cm.GetAddressOf()))) ||
        !cm) {
        freePidls();
        return;
    }

    HMENU menu = CreatePopupMenu();
    if (!menu) {
        freePidls();
        return;
    }

    bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
    UINT flags = CMF_NORMAL | CMF_CANRENAME | (shift ? CMF_EXTENDEDVERBS : 0);
    if (SUCCEEDED(cm->QueryContextMenu(menu, 0, 1, 0x7FFF, flags))) {
        ComPtr<IContextMenu2> cm2;
        ComPtr<IContextMenu3> cm3;
        cm.As(&cm2);
        cm.As(&cm3);
        m_activeCm2 = cm2.Get();
        m_activeCm3 = cm3.Get();

        int cmd = TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, screenPt.x, screenPt.y, m_parent, nullptr);

        m_activeCm2 = nullptr;
        m_activeCm3 = nullptr;

        if (cmd > 0) {
            char verbA[128]{};
            bool isRename = false;
            if (SUCCEEDED(cm->GetCommandString(static_cast<UINT_PTR>(cmd - 1), GCS_VERBA, nullptr,
                                               verbA, ARRAYSIZE(verbA)))) {
                isRename = (_stricmp(verbA, "rename") == 0);
            }
            if (isRename && indices.size() == 1) {
                DestroyMenu(menu);
                freePidls();
                SetFocus(m_list);
                ListView_EditLabel(m_list, indices[0]);
                return;
            }

            CMINVOKECOMMANDINFOEX ci{};
            ci.cbSize = sizeof(ci);
            ci.fMask = CMIC_MASK_PTINVOKE | CMIC_MASK_UNICODE;
            ci.hwnd = m_parent;
            ci.lpVerb = MAKEINTRESOURCEA(cmd - 1);
            ci.lpVerbW = MAKEINTRESOURCEW(cmd - 1);
            ci.nShow = SW_SHOWNORMAL;
            ci.ptInvoke = screenPt;
            cm->InvokeCommand(reinterpret_cast<LPCMINVOKECOMMANDINFO>(&ci));
        }
    }

    DestroyMenu(menu);
    freePidls();
}

void DesktopIcons::CreateNewFolder() {
    if (m_userDesktop.empty()) return;
    std::wstring path = BuildUniquePath(m_userDesktop, L"Nouveau dossier", L"");
    if (CreateDirectoryW(path.c_str(), nullptr)) {
        Refresh();
        std::wstring lower = ToLower(path);
        for (size_t i = 0; i < m_items.size(); i++) {
            if (ToLower(m_items[i].fullPath) == lower) {
                SetFocus(m_list);
                ListView_SetItemState(m_list, static_cast<int>(i), LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
                ListView_EditLabel(m_list, static_cast<int>(i));
                break;
            }
        }
    }
}

void DesktopIcons::CreateNewTextFile() {
    if (m_userDesktop.empty()) return;
    std::wstring path = BuildUniquePath(m_userDesktop, L"Nouveau document texte", L".txt");
    HANDLE hf = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hf != INVALID_HANDLE_VALUE) {
        CloseHandle(hf);
        Refresh();
        std::wstring lower = ToLower(path);
        for (size_t i = 0; i < m_items.size(); i++) {
            if (ToLower(m_items[i].fullPath) == lower) {
                SetFocus(m_list);
                ListView_SetItemState(m_list, static_cast<int>(i), LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
                ListView_EditLabel(m_list, static_cast<int>(i));
                break;
            }
        }
    }
}

void DesktopIcons::ToggleIconsVisible() {
    m_iconsHidden = !m_iconsHidden;
    WhShim_SetSettingInt(L"desktop.hideIcons", m_iconsHidden ? 1 : 0);
    if (m_list) {
        ShowWindow(m_list, m_iconsHidden ? SW_HIDE : SW_SHOWNA);
    }
}

void DesktopIcons::ResetIconLayout() {
    m_savedPos.clear();
    DeleteFileW(PositionsFilePath().c_str());
    PlaceItemsOnGrid();
    SavePositions();
    if (m_list) InvalidateRect(m_list, nullptr, TRUE);
}

void DesktopIcons::ShowBackgroundMenu(POINT screenPt) {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;

    enum Cmd {
        kCmdRefresh = 1,
        kCmdToggleIcons = 2,
        kCmdResetGrid = 3,
        kCmdNewFolder = 4,
        kCmdNewText = 5,
        kCmdOpenDesktopFolder = 6,
        kCmdDisplaySettings = 7,
        kCmdPersonalize = 8,
    };

    AppendMenuW(menu, MF_STRING, kCmdRefresh, L"Actualiser");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kCmdNewFolder, L"Nouveau dossier");
    AppendMenuW(menu, MF_STRING, kCmdNewText, L"Nouveau document texte");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (m_iconsHidden ? 0 : MF_CHECKED), kCmdToggleIcons, L"Afficher les ic\u00f4nes du bureau");
    AppendMenuW(menu, MF_STRING, kCmdResetGrid, L"R\u00e9organiser les ic\u00f4nes automatiquement");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kCmdOpenDesktopFolder, L"Ouvrir le dossier Bureau");
    AppendMenuW(menu, MF_STRING, kCmdDisplaySettings, L"Param\u00e8tres d'affichage");
    AppendMenuW(menu, MF_STRING, kCmdPersonalize, L"Personnaliser");

    int cmd = TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, screenPt.x, screenPt.y, m_parent, nullptr);
    DestroyMenu(menu);

    switch (cmd) {
        case kCmdRefresh:
            Refresh();
            break;
        case kCmdToggleIcons:
            ToggleIconsVisible();
            break;
        case kCmdResetGrid:
            ResetIconLayout();
            break;
        case kCmdNewFolder:
            CreateNewFolder();
            break;
        case kCmdNewText:
            CreateNewTextFile();
            break;
        case kCmdOpenDesktopFolder:
            if (!m_userDesktop.empty()) {
                ShellExecuteW(m_parent, L"open", L"explorer.exe", m_userDesktop.c_str(), nullptr, SW_SHOWNORMAL);
            }
            break;
        case kCmdDisplaySettings:
            ShellExecuteW(m_parent, L"open", L"ms-settings:display", nullptr, nullptr, SW_SHOWNORMAL);
            break;
        case kCmdPersonalize:
            ShellExecuteW(m_parent, L"open", L"ms-settings:personalization-background", nullptr, nullptr, SW_SHOWNORMAL);
            break;
    }
}

bool DesktopIcons::HandleParentMessage(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam, LRESULT* outResult) {
    if (!m_parent || hWnd != m_parent) return false;

    if (m_activeCm3) {
        if (msg == WM_INITMENUPOPUP || msg == WM_DRAWITEM || msg == WM_MEASUREITEM || msg == WM_MENUCHAR) {
            LRESULT res = 0;
            if (SUCCEEDED(m_activeCm3->HandleMenuMsg2(msg, wParam, lParam, &res))) {
                if (outResult) *outResult = res;
                return true;
            }
        }
    } else if (m_activeCm2) {
        if (msg == WM_INITMENUPOPUP || msg == WM_DRAWITEM || msg == WM_MEASUREITEM) {
            if (SUCCEEDED(m_activeCm2->HandleMenuMsg(msg, wParam, lParam))) {
                if (outResult) *outResult = (msg == WM_MEASUREITEM || msg == WM_DRAWITEM) ? TRUE : 0;
                return true;
            }
        }
    }

    switch (msg) {
        case WM_APP_DESKTOP_REFRESH:
            SetTimer(m_parent, kRefreshDebounceTimerId, 250, nullptr);
            if (outResult) *outResult = 0;
            return true;

        case WM_TIMER:
            if (wParam == kRefreshDebounceTimerId) {
                KillTimer(m_parent, kRefreshDebounceTimerId);
                Refresh();
                if (outResult) *outResult = 0;
                return true;
            }
            if (wParam == kSavePositionsTimerId) {
                KillTimer(m_parent, kSavePositionsTimerId);
                SavePositions();
                if (outResult) *outResult = 0;
                return true;
            }
            return false;

        case WM_DROPFILES: {
            HDROP hDrop = reinterpret_cast<HDROP>(wParam);
            if (!m_userDesktop.empty() && hDrop) {
                UINT count = DragQueryFileW(hDrop, 0xFFFFFFFF, nullptr, 0);
                std::wstring multi;
                for (UINT i = 0; i < count; i++) {
                    UINT len = DragQueryFileW(hDrop, i, nullptr, 0);
                    if (len > 0) {
                        std::wstring p(len, L'\0');
                        DragQueryFileW(hDrop, i, p.data(), len + 1);
                        multi += p;
                        multi.push_back(L'\0');
                    }
                }
                if (!multi.empty()) {
                    multi.push_back(L'\0');
                    std::wstring dst = m_userDesktop + L'\0' + L'\0';
                    SHFILEOPSTRUCTW op{};
                    op.hwnd = m_parent;
                    op.wFunc = FO_COPY;
                    op.pFrom = multi.c_str();
                    op.pTo = dst.c_str();
                    op.fFlags = FOF_RENAMEONCOLLISION;
                    if (SHFileOperationW(&op) == 0 && !op.fAnyOperationsAborted) {
                        Refresh();
                    }
                }
            }
            if (hDrop) DragFinish(hDrop);
            if (outResult) *outResult = 0;
            return true;
        }

        case WM_CONTEXTMENU: {
            POINT pt{static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam))};
            if (pt.x == -1 && pt.y == -1) {
                GetCursorPos(&pt);
            }
            ShowBackgroundMenu(pt);
            if (outResult) *outResult = 0;
            return true;
        }

        case WM_NOTIFY: {
            auto* nm = reinterpret_cast<NMHDR*>(lParam);
            if (!nm || nm->hwndFrom != m_list) return false;

            switch (nm->code) {
                case NM_DBLCLK:
                    OpenSelectedItems();
                    if (outResult) *outResult = 0;
                    return true;

                case NM_RELEASEDCAPTURE:
                    SetTimer(m_parent, kSavePositionsTimerId, 300, nullptr);
                    return false;

                case NM_RCLICK: {
                    POINT pt{};
                    GetCursorPos(&pt);
                    POINT clientPt = pt;
                    ScreenToClient(m_list, &clientPt);
                    LVHITTESTINFO ht{};
                    ht.pt = clientPt;
                    int hit = ListView_HitTest(m_list, &ht);
                    std::vector<int> sel;
                    if (hit >= 0) {
                        if (!(ListView_GetItemState(m_list, hit, LVIS_SELECTED) & LVIS_SELECTED)) {
                            ListView_SetItemState(m_list, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
                            ListView_SetItemState(m_list, hit, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
                        }
                        int idx = -1;
                        while ((idx = ListView_GetNextItem(m_list, idx, LVNI_SELECTED)) != -1) {
                            sel.push_back(idx);
                        }
                    }
                    if (!sel.empty()) {
                        ShowItemContextMenu(sel, pt);
                    } else {
                        ShowBackgroundMenu(pt);
                    }
                    if (outResult) *outResult = 0;
                    return true;
                }

                case LVN_KEYDOWN: {
                    auto* kd = reinterpret_cast<NMLVKEYDOWN*>(lParam);
                    bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
                    bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
                    if (kd->wVKey == VK_RETURN) {
                        OpenSelectedItems();
                    } else if (kd->wVKey == VK_F2) {
                        BeginRenameSelected();
                    } else if (kd->wVKey == VK_DELETE) {
                        DeleteSelectedItems(shift);
                    } else if (kd->wVKey == VK_F5) {
                        Refresh();
                    } else if (ctrl && kd->wVKey == 'A') {
                        ListView_SetItemState(m_list, -1, LVIS_SELECTED, LVIS_SELECTED);
                    }
                    if (outResult) *outResult = 0;
                    return true;
                }

                case LVN_ENDLABELEDITW: {
                    auto* di = reinterpret_cast<NMLVDISPINFOW*>(lParam);
                    if (!di || !di->item.pszText || !di->item.pszText[0]) {
                        if (outResult) *outResult = FALSE;
                        return true;
                    }
                    int idx = di->item.iItem;
                    if (idx < 0 || idx >= static_cast<int>(m_items.size()) || m_items[idx].isRecycleBin) {
                        if (outResult) *outResult = FALSE;
                        return true;
                    }
                    DesktopItem& item = m_items[idx];
                    std::wstring newDisplay = di->item.pszText;
                    if (newDisplay == item.displayName) {
                        if (outResult) *outResult = FALSE;
                        return true;
                    }
                    std::wstring newFile = newDisplay + item.hiddenExt;
                    std::wstring newPath = ParentDirOf(item.fullPath) + L"\\" + newFile;
                    if (MoveFileW(item.fullPath.c_str(), newPath.c_str())) {
                        std::wstring oldKey = ToLower(item.fullPath);
                        if (auto it = m_savedPos.find(oldKey); it != m_savedPos.end()) {
                            POINT pt = it->second;
                            m_savedPos.erase(it);
                            m_savedPos[ToLower(newPath)] = pt;
                        }
                        item.fullPath = newPath;
                        item.fileName = newFile;
                        item.displayName = newDisplay;
                        SavePositions();
                        if (outResult) *outResult = TRUE;
                    } else {
                        if (outResult) *outResult = FALSE;
                    }
                    return true;
                }
            }
            return false;
        }
    }
    return false;
}

void DesktopIcons::StartWatcher() {
    StopWatcher();
    m_watchStop.store(false, std::memory_order_release);
    m_watchStopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!m_watchStopEvent) return;

    std::wstring uDir = m_userDesktop;
    std::wstring pDir = m_publicDesktop;
    HWND parent = m_parent;
    HANDLE stopEvt = m_watchStopEvent;

    m_watchThread = std::thread([this, uDir, pDir, parent, stopEvt]() {
        struct WatchSlot {
            HANDLE dir = INVALID_HANDLE_VALUE;
            HANDLE evt = nullptr;
            OVERLAPPED ov{};
            alignas(DWORD) BYTE buf[8192]{};
            bool pending = false;
        };

        std::vector<WatchSlot> slots(2);
        auto openSlot = [](WatchSlot& s, const std::wstring& path) {
            if (path.empty()) return false;
            s.dir = CreateFileW(path.c_str(), FILE_LIST_DIRECTORY,
                                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                nullptr, OPEN_EXISTING,
                                FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
            if (s.dir == INVALID_HANDLE_VALUE) return false;
            s.evt = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            if (!s.evt) {
                CloseHandle(s.dir);
                s.dir = INVALID_HANDLE_VALUE;
                return false;
            }
            s.ov.hEvent = s.evt;
            return true;
        };

        auto armSlot = [](WatchSlot& s) {
            if (s.dir == INVALID_HANDLE_VALUE) return;
            ResetEvent(s.evt);
            DWORD bytes = 0;
            BOOL ok = ReadDirectoryChangesW(
                s.dir, s.buf, sizeof(s.buf), FALSE,
                FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_ATTRIBUTES,
                &bytes, &s.ov, nullptr);
            s.pending = (ok || GetLastError() == ERROR_IO_PENDING);
        };

        openSlot(slots[0], uDir);
        if (!pDir.empty() && _wcsicmp(pDir.c_str(), uDir.c_str()) != 0) {
            openSlot(slots[1], pDir);
        }
        for (auto& s : slots) armSlot(s);

        std::vector<HANDLE> waitHandles{stopEvt};
        std::vector<size_t> slotIdx;
        for (size_t i = 0; i < slots.size(); i++) {
            if (slots[i].pending && slots[i].evt) {
                waitHandles.push_back(slots[i].evt);
                slotIdx.push_back(i);
            }
        }

        while (!m_watchStop.load(std::memory_order_acquire) && waitHandles.size() > 1) {
            DWORD w = WaitForMultipleObjects(static_cast<DWORD>(waitHandles.size()), waitHandles.data(), FALSE, INFINITE);
            if (w == WAIT_OBJECT_0 || m_watchStop.load(std::memory_order_acquire)) break;
            if (w > WAIT_OBJECT_0 && w < WAIT_OBJECT_0 + waitHandles.size()) {
                size_t si = slotIdx[w - WAIT_OBJECT_0 - 1];
                DWORD transferred = 0;
                GetOverlappedResult(slots[si].dir, &slots[si].ov, &transferred, FALSE);
                armSlot(slots[si]);
                if (parent && IsWindow(parent)) {
                    PostMessageW(parent, WM_APP_DESKTOP_REFRESH, 0, 0);
                }
            }
        }

        for (auto& s : slots) {
            if (s.dir != INVALID_HANDLE_VALUE) {
                CancelIoEx(s.dir, &s.ov);
                CloseHandle(s.dir);
            }
            if (s.evt) CloseHandle(s.evt);
        }
    });
}

void DesktopIcons::StopWatcher() {
    m_watchStop.store(true, std::memory_order_release);
    if (m_watchStopEvent) {
        SetEvent(m_watchStopEvent);
    }
    if (m_watchThread.joinable()) {
        m_watchThread.join();
    }
    if (m_watchStopEvent) {
        CloseHandle(m_watchStopEvent);
        m_watchStopEvent = nullptr;
    }
}
