#include "desktop_icons.h"
#include "mac_glass_menu.h"
#include "windhawk_shim.h"

#include <commoncontrols.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <shellapi.h>
#include <uxtheme.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cwctype>
#include <fstream>
#include <set>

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

bool IsExecutableItem(const DesktopItem& item) {
    if (item.isFolder || item.isRecycleBin) return false;
    return EndsWithCaseInsensitive(item.fullPath, L".exe") ||
           EndsWithCaseInsensitive(item.fullPath, L".lnk") ||
           EndsWithCaseInsensitive(item.fullPath, L".bat") ||
           EndsWithCaseInsensitive(item.fullPath, L".cmd") ||
           EndsWithCaseInsensitive(item.fullPath, L".ps1") ||
           EndsWithCaseInsensitive(item.fullPath, L".msi");
}

std::wstring ResolveShortcutTarget(const std::wstring& lnkPath) {
    ComPtr<IShellLinkW> link;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&link))) || !link) {
        return L"";
    }
    ComPtr<IPersistFile> pf;
    if (FAILED(link.As(&pf)) || !pf) return L"";
    if (FAILED(pf->Load(lnkPath.c_str(), STGM_READ))) return L"";
    WCHAR target[MAX_PATH * 2]{};
    WIN32_FIND_DATAW fd{};
    if (SUCCEEDED(link->GetPath(target, ARRAYSIZE(target), &fd, SLGP_RAWPATH)) && target[0]) {
        return target;
    }
    return L"";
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

std::pair<int, int> DesktopIcons::PixelToCell(POINT pt, int maxCols, int maxRows) const {
    int padX = static_cast<int>(std::lround(6.0f * m_dpiScale));
    int padY = static_cast<int>(std::lround(4.0f * m_dpiScale));
    int col = static_cast<int>(std::lround(static_cast<double>(pt.x - padX) / m_cellW));
    int row = static_cast<int>(std::lround(static_cast<double>(pt.y - padY) / m_cellH));
    col = std::clamp(col, 0, std::max(0, maxCols - 1));
    row = std::clamp(row, 0, std::max(0, maxRows - 1));
    return {col, row};
}

POINT DesktopIcons::CellToPixel(int col, int row) const {
    int padX = static_cast<int>(std::lround(6.0f * m_dpiScale));
    int padY = static_cast<int>(std::lround(4.0f * m_dpiScale));
    return POINT{col * m_cellW + padX, row * m_cellH + padY};
}

void DesktopIcons::CreateFontAndImageList() {
    DestroyFontAndImageList();
    m_iconPx = std::clamp(static_cast<int>(std::lround(44.0f * m_dpiScale)), 24, 128);
    m_cellW = static_cast<int>(std::lround(88.0f * m_dpiScale));
    m_cellH = static_cast<int>(std::lround(92.0f * m_dpiScale));

    m_imageList = ImageList_Create(m_iconPx, m_iconPx, ILC_COLOR32 | ILC_MASK, 64, 32);
    int fontPx = -static_cast<int>(std::lround(12.0f * m_dpiScale));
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
    m_snapToGrid = (WhShim_GetSettingInt(L"desktop.snapToGrid", 0) != 0);

    LoadSavedPositions();
    CreateFontAndImageList();

    RECT rc{};
    GetClientRect(m_parent, &rc);
    int ml = 0, mt = 0, mr = 0, mb = 0;
    ComputeWorkMargins(&ml, &mt, &mr, &mb);
    int w = std::max(100, static_cast<int>(rc.right - rc.left) - ml - mr);
    int h = std::max(100, static_cast<int>(rc.bottom - rc.top) - mt - mb);

    DWORD style = WS_CHILD | WS_CLIPSIBLINGS | LVS_ICON | LVS_ALIGNLEFT | LVS_EDITLABELS;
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

    constexpr DWORD kExStyle = LVS_EX_DOUBLEBUFFER | kLvExTransparentBkgnd | kLvExTransparentShadowText;
    ListView_SetExtendedListViewStyleEx(m_list, kExStyle, kExStyle);
    SetWindowTheme(m_list, L"Explorer", nullptr);
    SendMessageW(m_list, WM_UPDATEUISTATE, MAKEWPARAM(UIS_SET, UISF_HIDEFOCUS), 0);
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
    if (!m_iconsHidden) {
        ShowWindow(m_list, SW_SHOWNA);
    }
    StartWatcher();
    return true;
}

void DesktopIcons::Detach() {
    if (m_dragging) {
        FinishDrag(true);
    }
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

    int maxCols = std::max(1, listW / m_cellW);
    int rowsPerCol = std::max(1, listH / m_cellH);
    int padX = static_cast<int>(std::lround(6.0f * m_dpiScale));
    int padY = static_cast<int>(std::lround(4.0f * m_dpiScale));
    int maxX = std::max(padX, listW - m_cellW);
    int maxY = std::max(padY, listH - m_cellH);

    std::vector<POINT> finalPos(m_items.size(), POINT{-1, -1});

    if (!m_snapToGrid) {
        std::vector<POINT> placed;
        placed.reserve(m_items.size());
        for (size_t i = 0; i < m_items.size(); i++) {
            std::wstring key = m_items[i].isRecycleBin ? L"::recycle_bin::" : ToLower(m_items[i].fullPath);
            auto it = m_savedPos.find(key);
            if (it != m_savedPos.end()) {
                POINT p{std::clamp<int>(it->second.x, padX, maxX),
                        std::clamp<int>(it->second.y, padY, maxY)};
                finalPos[i] = p;
                placed.push_back(p);
            }
        }

        auto overlapsPlaced = [&](POINT cand) {
            int minDx = (m_cellW * 7) / 10;
            int minDy = (m_cellH * 7) / 10;
            for (const POINT& p : placed) {
                if (std::abs(cand.x - p.x) < minDx && std::abs(cand.y - p.y) < minDy) {
                    return true;
                }
            }
            return false;
        };

        int col = 0, row = 0;
        for (size_t i = 0; i < m_items.size(); i++) {
            if (finalPos[i].x >= 0) continue;
            POINT cand = CellToPixel(col, row);
            while (overlapsPlaced(cand)) {
                row++;
                if (row >= rowsPerCol) {
                    row = 0;
                    col++;
                }
                cand = CellToPixel(col, row);
            }
            cand.x = std::clamp<int>(cand.x, padX, maxX);
            cand.y = std::clamp<int>(cand.y, padY, maxY);
            finalPos[i] = cand;
            placed.push_back(cand);
        }
    } else {
        std::set<std::pair<int, int>> occupied;
        for (size_t i = 0; i < m_items.size(); i++) {
            std::wstring key = m_items[i].isRecycleBin ? L"::recycle_bin::" : ToLower(m_items[i].fullPath);
            auto it = m_savedPos.find(key);
            if (it != m_savedPos.end()) {
                auto cell = PixelToCell(it->second, maxCols, rowsPerCol);
                if (occupied.find(cell) == occupied.end()) {
                    occupied.insert(cell);
                    finalPos[i] = CellToPixel(cell.first, cell.second);
                }
            }
        }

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
            finalPos[i] = CellToPixel(col, row);
        }
    }

    for (size_t i = 0; i < m_items.size(); i++) {
        ListView_SetItemPosition32(m_list, static_cast<int>(i), finalPos[i].x, finalPos[i].y);
        std::wstring key = m_items[i].isRecycleBin ? L"::recycle_bin::" : ToLower(m_items[i].fullPath);
        m_savedPos[key] = finalPos[i];
    }
}

void DesktopIcons::Refresh() {
    if (!m_list) return;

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

std::wstring ResolveSiblingExePath(PCWSTR exeName) {
    WCHAR mod[MAX_PATH]{};
    DWORD n = GetModuleFileNameW(nullptr, mod, ARRAYSIZE(mod));
    if (n > 0 && n < ARRAYSIZE(mod)) {
        if (WCHAR* slash = wcsrchr(mod, L'\\')) {
            *(slash + 1) = L'\0';
            std::wstring cand = std::wstring(mod) + exeName;
            if (GetFileAttributesW(cand.c_str()) != INVALID_FILE_ATTRIBUTES) {
                return cand;
            }
        }
    }
    return L"";
}

void LaunchFinderOrExplorer(HWND owner, PCWSTR args) {
    std::wstring finder = ResolveSiblingExePath(L"MacFinder.exe");
    ShellExecuteW(owner, L"open", finder.empty() ? L"explorer.exe" : finder.c_str(),
                  args, nullptr, SW_SHOWNORMAL);
}

void DesktopIcons::OpenItem(const DesktopItem& item) {
    if (item.isRecycleBin) {
        LaunchFinderOrExplorer(m_parent, L"shell:RecycleBinFolder");
        return;
    }
    if (item.isFolder) {
        LaunchFinderOrExplorer(m_parent, item.fullPath.c_str());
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

void DesktopIcons::OpenItemAsAdmin(const DesktopItem& item) {
    if (item.isRecycleBin || item.isFolder) return;
    std::wstring path = item.fullPath;
    std::thread([path]() {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        SHELLEXECUTEINFOW sei{sizeof(sei)};
        sei.lpVerb = L"runas";
        sei.lpFile = path.c_str();
        std::wstring dir = ParentDirOf(path);
        sei.lpDirectory = dir.empty() ? nullptr : dir.c_str();
        sei.nShow = SW_SHOWNORMAL;
        ShellExecuteExW(&sei);
        CoUninitialize();
    }).detach();
}

void DesktopIcons::OpenItemLocation(const DesktopItem& item) {
    if (item.isRecycleBin) return;
    std::wstring target = item.fullPath;
    if (EndsWithCaseInsensitive(item.fullPath, L".lnk")) {
        std::wstring resolved = ResolveShortcutTarget(item.fullPath);
        if (!resolved.empty() && GetFileAttributesW(resolved.c_str()) != INVALID_FILE_ATTRIBUTES) {
            target = resolved;
        }
    }
    std::wstring args = L"/select,\"" + target + L"\"";
    LaunchFinderOrExplorer(m_parent, args.c_str());
}

void DesktopIcons::OpenItemProperties(const DesktopItem& item) {
    if (item.isRecycleBin) return;
    std::wstring path = item.fullPath;
    std::thread([path]() {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        SHELLEXECUTEINFOW sei{sizeof(sei)};
        sei.fMask = SEE_MASK_INVOKEIDLIST | SEE_MASK_NOASYNC;
        sei.lpVerb = L"properties";
        sei.lpFile = path.c_str();
        sei.nShow = SW_SHOWNORMAL;
        ShellExecuteExW(&sei);
        CoUninitialize();
    }).detach();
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

void DesktopIcons::CopySelectedToClipboard(bool cut) {
    if (!m_list) return;
    std::wstring multi;
    int idx = -1;
    while ((idx = ListView_GetNextItem(m_list, idx, LVNI_SELECTED)) != -1) {
        if (idx >= 0 && idx < static_cast<int>(m_items.size()) && !m_items[idx].isRecycleBin) {
            multi += m_items[idx].fullPath;
            multi.push_back(L'\0');
        }
    }
    if (multi.empty()) return;
    multi.push_back(L'\0');

    SIZE_T dropSz = sizeof(DROPFILES) + multi.size() * sizeof(wchar_t);
    HGLOBAL hDrop = GlobalAlloc(GHND, dropSz);
    if (!hDrop) return;
    if (auto* df = static_cast<DROPFILES*>(GlobalLock(hDrop))) {
        df->pFiles = sizeof(DROPFILES);
        df->fWide = TRUE;
        memcpy(reinterpret_cast<BYTE*>(df) + sizeof(DROPFILES), multi.data(), multi.size() * sizeof(wchar_t));
        GlobalUnlock(hDrop);
    }

    HGLOBAL hEff = GlobalAlloc(GHND, sizeof(DWORD));
    if (hEff) {
        if (auto* eff = static_cast<DWORD*>(GlobalLock(hEff))) {
            *eff = cut ? 2 /*DROPEFFECT_MOVE*/ : 1 /*DROPEFFECT_COPY*/;
            GlobalUnlock(hEff);
        }
    }

    if (OpenClipboard(m_parent)) {
        EmptyClipboard();
        if (!SetClipboardData(CF_HDROP, hDrop)) {
            GlobalFree(hDrop);
        }
        UINT cfEff = RegisterClipboardFormatW(L"Preferred DropEffect");
        if (cfEff && hEff) {
            if (!SetClipboardData(cfEff, hEff)) {
                GlobalFree(hEff);
            }
        } else if (hEff) {
            GlobalFree(hEff);
        }
        CloseClipboard();
    } else {
        GlobalFree(hDrop);
        if (hEff) GlobalFree(hEff);
    }
}

bool DesktopIcons::ClipboardHasFiles() const {
    return IsClipboardFormatAvailable(CF_HDROP) != FALSE;
}

void DesktopIcons::PasteFromClipboard() {
    if (m_userDesktop.empty() || !ClipboardHasFiles()) return;
    std::wstring multi;
    bool isCut = false;

    if (!OpenClipboard(m_parent)) return;
    if (HANDLE hDrop = GetClipboardData(CF_HDROP)) {
        HDROP drop = static_cast<HDROP>(hDrop);
        UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
        for (UINT i = 0; i < count; i++) {
            UINT len = DragQueryFileW(drop, i, nullptr, 0);
            if (len > 0) {
                std::wstring p(len, L'\0');
                DragQueryFileW(drop, i, p.data(), len + 1);
                multi += p;
                multi.push_back(L'\0');
            }
        }
    }
    UINT cfEff = RegisterClipboardFormatW(L"Preferred DropEffect");
    if (cfEff) {
        if (HANDLE hEff = GetClipboardData(cfEff)) {
            if (auto* eff = static_cast<const DWORD*>(GlobalLock(hEff))) {
                isCut = (*eff == 2 /*DROPEFFECT_MOVE*/);
                GlobalUnlock(hEff);
            }
        }
    }
    CloseClipboard();

    if (multi.empty()) return;
    multi.push_back(L'\0');
    std::wstring dst = m_userDesktop + L'\0' + L'\0';

    SHFILEOPSTRUCTW op{};
    op.hwnd = m_parent;
    op.wFunc = isCut ? FO_MOVE : FO_COPY;
    op.pFrom = multi.c_str();
    op.pTo = dst.c_str();
    op.fFlags = FOF_RENAMEONCOLLISION;
    if (SHFileOperationW(&op) == 0 && !op.fAnyOperationsAborted) {
        if (isCut && OpenClipboard(m_parent)) {
            EmptyClipboard();
            CloseClipboard();
        }
        Refresh();
    }
}

void DesktopIcons::CopyPathToClipboard(const std::vector<int>& indices) {
    std::wstring text;
    for (int idx : indices) {
        if (idx < 0 || idx >= static_cast<int>(m_items.size()) || m_items[idx].isRecycleBin) continue;
        if (!text.empty()) text += L"\r\n";
        text += L"\"" + m_items[idx].fullPath + L"\"";
    }
    if (text.empty()) return;

    SIZE_T sz = (text.size() + 1) * sizeof(wchar_t);
    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, sz);
    if (!hMem) return;
    if (void* ptr = GlobalLock(hMem)) {
        memcpy(ptr, text.c_str(), sz);
        GlobalUnlock(hMem);
    }
    if (OpenClipboard(m_parent)) {
        EmptyClipboard();
        if (!SetClipboardData(CF_UNICODETEXT, hMem)) {
            GlobalFree(hMem);
        }
        CloseClipboard();
    } else {
        GlobalFree(hMem);
    }
}

void DesktopIcons::ShowRecycleBinMenu(POINT screenPt) {
    std::vector<macui::GlassMenuItem> items;
    items.push_back({1, L"Ouvrir la Corbeille", L"", false, true, false, true, false});
    items.push_back({2, L"Vider la Corbeille", L"", false, true, false, false, true});

    int cmd = macui::ShowMacGlassMenu(m_parent, screenPt, items);
    if (cmd == 1) {
        LaunchFinderOrExplorer(m_parent, L"shell:RecycleBinFolder");
    } else if (cmd == 2) {
        SHEmptyRecycleBinW(m_parent, nullptr, 0);
        Refresh();
    }
}

void DesktopIcons::ShowItemContextMenu(const std::vector<int>& indices, POINT screenPt) {
    if (indices.empty()) return;
    if (indices[0] < 0 || indices[0] >= static_cast<int>(m_items.size())) return;
    if (indices.size() == 1 && m_items[indices[0]].isRecycleBin) {
        ShowRecycleBinMenu(screenPt);
        return;
    }

    enum Cmd {
        kCmdOpen = 1,
        kCmdAdmin = 2,
        kCmdOpenLocation = 3,
        kCmdCut = 4,
        kCmdCopy = 5,
        kCmdCopyPath = 6,
        kCmdRename = 7,
        kCmdDelete = 8,
        kCmdProperties = 9,
    };

    bool single = (indices.size() == 1);
    // Copy, not a reference: m_items can be reloaded by the folder watcher while
    // the (modal) menu is open, which used to leave a dangling reference.
    const DesktopItem lead = m_items[indices[0]];

    std::vector<macui::GlassMenuItem> items;
    items.push_back({kCmdOpen, L"Ouvrir", L"", false, true, false, true, false});
    if (single && IsExecutableItem(lead)) {
        items.push_back({kCmdAdmin, L"Ex\u00e9cuter en tant qu'administrateur"});
    }
    if (single && !lead.isRecycleBin) {
        items.push_back({kCmdOpenLocation, L"Ouvrir l'emplacement du fichier"});
    }
    items.push_back({0, L"", L"", true});
    items.push_back({kCmdCut, L"Couper", L"Ctrl+X"});
    items.push_back({kCmdCopy, L"Copier", L"Ctrl+C"});
    items.push_back({kCmdCopyPath, L"Copier en tant que chemin"});
    items.push_back({0, L"", L"", true});
    if (single && !lead.isRecycleBin) {
        items.push_back({kCmdRename, L"Renommer", L"F2"});
    }
    items.push_back({kCmdDelete, L"Supprimer", L"Suppr", false, true, false, false, true});
    if (single && !lead.isRecycleBin) {
        items.push_back({0, L"", L"", true});
        items.push_back({kCmdProperties, L"Propri\u00e9t\u00e9s"});
    }

    int cmd = macui::ShowMacGlassMenu(m_parent, screenPt, items);

    bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
    switch (cmd) {
        case kCmdOpen:
            OpenSelectedItems();
            break;
        case kCmdAdmin:
            if (single) OpenItemAsAdmin(lead);
            break;
        case kCmdOpenLocation:
            if (single) OpenItemLocation(lead);
            break;
        case kCmdCut:
            CopySelectedToClipboard(true);
            break;
        case kCmdCopy:
            CopySelectedToClipboard(false);
            break;
        case kCmdCopyPath:
            CopyPathToClipboard(indices);
            break;
        case kCmdRename:
            BeginRenameSelected();
            break;
        case kCmdDelete:
            DeleteSelectedItems(shift);
            break;
        case kCmdProperties:
            if (single) OpenItemProperties(lead);
            break;
    }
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

void DesktopIcons::ToggleSnapToGrid() {
    m_snapToGrid = !m_snapToGrid;
    WhShim_SetSettingInt(L"desktop.snapToGrid", m_snapToGrid ? 1 : 0);
    if (m_snapToGrid) {
        if (m_list && !m_items.empty() &&
            ListView_GetItemCount(m_list) == static_cast<int>(m_items.size())) {
            for (size_t i = 0; i < m_items.size(); i++) {
                POINT pt{};
                if (ListView_GetItemPosition(m_list, static_cast<int>(i), &pt)) {
                    std::wstring key = m_items[i].isRecycleBin ? L"::recycle_bin::" : ToLower(m_items[i].fullPath);
                    m_savedPos[key] = pt;
                }
            }
        }
        PlaceItemsOnGrid();
        SavePositions();
        if (m_list) {
            RedrawWindow(m_list, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_UPDATENOW);
        }
    }
}

void DesktopIcons::ResetIconLayout() {
    m_savedPos.clear();
    DeleteFileW(PositionsFilePath().c_str());
    PlaceItemsOnGrid();
    SavePositions();
    if (m_list) {
        RedrawWindow(m_list, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_UPDATENOW);
    }
}

void DesktopIcons::ShowBackgroundMenu(POINT screenPt) {
    enum Cmd {
        kCmdRefresh = 1,
        kCmdPaste = 2,
        kCmdNewFolder = 3,
        kCmdNewText = 4,
        kCmdToggleIcons = 5,
        kCmdToggleSnap = 10,
        kCmdResetGrid = 6,
        kCmdOpenDesktopFolder = 7,
        kCmdDisplaySettings = 8,
        kCmdPersonalize = 9,
    };

    std::vector<macui::GlassMenuItem> items;
    items.push_back({kCmdRefresh, L"Actualiser", L"F5"});
    items.push_back({kCmdPaste, L"Coller", L"Ctrl+V", false, ClipboardHasFiles()});
    items.push_back({0, L"", L"", true});
    items.push_back({kCmdNewFolder, L"Nouveau dossier"});
    items.push_back({kCmdNewText, L"Nouveau document texte"});
    items.push_back({0, L"", L"", true});
    items.push_back({kCmdToggleIcons, L"Afficher les ic\u00f4nes du bureau", L"", false, true, !m_iconsHidden});
    items.push_back({kCmdToggleSnap, L"Aligner sur la grille", L"", false, true, m_snapToGrid});
    items.push_back({kCmdResetGrid, L"R\u00e9organiser les ic\u00f4nes automatiquement"});
    items.push_back({0, L"", L"", true});
    items.push_back({kCmdOpenDesktopFolder, L"Ouvrir le dossier Bureau"});
    items.push_back({kCmdDisplaySettings, L"Param\u00e8tres d'affichage"});
    items.push_back({kCmdPersonalize, L"Personnaliser"});

    int cmd = macui::ShowMacGlassMenu(m_parent, screenPt, items);

    switch (cmd) {
        case kCmdRefresh:
            Refresh();
            break;
        case kCmdPaste:
            PasteFromClipboard();
            break;
        case kCmdNewFolder:
            CreateNewFolder();
            break;
        case kCmdNewText:
            CreateNewTextFile();
            break;
        case kCmdToggleIcons:
            ToggleIconsVisible();
            break;
        case kCmdToggleSnap:
            ToggleSnapToGrid();
            break;
        case kCmdResetGrid:
            ResetIconLayout();
            break;
        case kCmdOpenDesktopFolder:
            if (!m_userDesktop.empty()) {
                LaunchFinderOrExplorer(m_parent, m_userDesktop.c_str());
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

void DesktopIcons::BeginDrag(int leadIndex, POINT startListClientPt) {
    if (!m_list || !m_parent || m_dragging) return;
    if (leadIndex < 0 || leadIndex >= static_cast<int>(m_items.size())) return;

    m_dragIndices.clear();
    int idx = -1;
    while ((idx = ListView_GetNextItem(m_list, idx, LVNI_SELECTED)) != -1) {
        m_dragIndices.push_back(idx);
    }
    if (std::find(m_dragIndices.begin(), m_dragIndices.end(), leadIndex) == m_dragIndices.end()) {
        m_dragIndices.push_back(leadIndex);
    }
    if (m_dragIndices.empty()) return;

    POINT origin{};
    m_dragImage = ListView_CreateDragImage(m_list, leadIndex, &origin);
    if (m_dragImage) {
        int hx = std::clamp(static_cast<int>(startListClientPt.x - origin.x), 0, m_cellW);
        int hy = std::clamp(static_cast<int>(startListClientPt.y - origin.y), 0, m_cellH);
        ImageList_BeginDrag(m_dragImage, 0, hx, hy);
        ImageList_DragEnter(m_list, startListClientPt.x, startListClientPt.y);
    }

    m_dragStartClient = startListClientPt;
    m_dragging = true;
    SetCapture(m_parent);
}

void DesktopIcons::UpdateDrag() {
    if (!m_dragging || !m_list) return;
    POINT spt{};
    if (!GetCursorPos(&spt)) return;
    ScreenToClient(m_list, &spt);
    if (m_dragImage) {
        ImageList_DragMove(spt.x, spt.y);
    }
}

void DesktopIcons::FinishDrag(bool cancel) {
    if (!m_dragging) return;
    m_dragging = false;

    if (m_dragImage) {
        ImageList_DragLeave(m_list);
        ImageList_EndDrag();
        ImageList_Destroy(m_dragImage);
        m_dragImage = nullptr;
    }
    if (GetCapture() == m_parent) {
        ReleaseCapture();
    }

    if (cancel || !m_list || m_dragIndices.empty()) {
        m_dragIndices.clear();
        return;
    }

    POINT dropScreen{};
    GetCursorPos(&dropScreen);
    POINT dropPt = dropScreen;
    ScreenToClient(m_list, &dropPt);

    // Drop onto Recycle Bin or a Folder icon
    LVHITTESTINFO ht{};
    ht.pt = dropPt;
    int targetIdx = ListView_HitTest(m_list, &ht);
    if (targetIdx >= 0 && targetIdx < static_cast<int>(m_items.size()) &&
        std::find(m_dragIndices.begin(), m_dragIndices.end(), targetIdx) == m_dragIndices.end()) {
        const DesktopItem& target = m_items[targetIdx];
        if (target.isRecycleBin) {
            m_dragIndices.clear();
            DeleteSelectedItems((GetKeyState(VK_SHIFT) & 0x8000) != 0);
            return;
        }
        if (target.isFolder) {
            std::wstring multi;
            for (int i : m_dragIndices) {
                if (i >= 0 && i < static_cast<int>(m_items.size()) && !m_items[i].isRecycleBin) {
                    multi += m_items[i].fullPath;
                    multi.push_back(L'\0');
                }
            }
            if (!multi.empty()) {
                multi.push_back(L'\0');
                std::wstring dst = target.fullPath + L'\0' + L'\0';
                SHFILEOPSTRUCTW op{};
                op.hwnd = m_parent;
                op.wFunc = FO_MOVE;
                op.pFrom = multi.c_str();
                op.pTo = dst.c_str();
                op.fFlags = FOF_RENAMEONCOLLISION;
                m_dragIndices.clear();
                if (SHFileOperationW(&op) == 0 && !op.fAnyOperationsAborted) {
                    Refresh();
                }
                return;
            }
        }
    }

    RECT rc{};
    GetClientRect(m_list, &rc);
    int listW = std::max(m_cellW, static_cast<int>(rc.right - rc.left));
    int listH = std::max(m_cellH, static_cast<int>(rc.bottom - rc.top));
    int padX = static_cast<int>(std::lround(6.0f * m_dpiScale));
    int padY = static_cast<int>(std::lround(4.0f * m_dpiScale));
    int maxX = std::max(padX, listW - m_cellW);
    int maxY = std::max(padY, listH - m_cellH);

    int dx = dropPt.x - m_dragStartClient.x;
    int dy = dropPt.y - m_dragStartClient.y;

    if (!m_snapToGrid) {
        for (int i : m_dragIndices) {
            if (i < 0 || i >= static_cast<int>(m_items.size())) continue;
            POINT orig{};
            if (!ListView_GetItemPosition(m_list, i, &orig)) continue;
            int nx = std::clamp<int>(orig.x + dx, padX, maxX);
            int ny = std::clamp<int>(orig.y + dy, padY, maxY);
            ListView_SetItemPosition32(m_list, i, nx, ny);
            std::wstring key = m_items[i].isRecycleBin ? L"::recycle_bin::" : ToLower(m_items[i].fullPath);
            m_savedPos[key] = POINT{nx, ny};
        }
    } else {
        int maxCols = std::max(1, listW / m_cellW);
        int maxRows = std::max(1, listH / m_cellH);

        std::set<int> dragSet(m_dragIndices.begin(), m_dragIndices.end());
        std::set<std::pair<int, int>> occupied;
        for (size_t i = 0; i < m_items.size(); i++) {
            if (dragSet.count(static_cast<int>(i))) continue;
            POINT pt{};
            if (ListView_GetItemPosition(m_list, static_cast<int>(i), &pt)) {
                occupied.insert(PixelToCell(pt, maxCols, maxRows));
            }
        }

        for (int i : m_dragIndices) {
            if (i < 0 || i >= static_cast<int>(m_items.size())) continue;
            POINT orig{};
            if (!ListView_GetItemPosition(m_list, i, &orig)) continue;
            auto wanted = PixelToCell(POINT{orig.x + dx, orig.y + dy}, maxCols, maxRows);

            std::pair<int, int> chosen = wanted;
            if (occupied.count(chosen)) {
                bool found = false;
                int maxRadius = std::max(maxCols, maxRows);
                for (int r = 1; r <= maxRadius && !found; r++) {
                    int bestDist = 1'000'000;
                    for (int dc = -r; dc <= r; dc++) {
                        for (int dr = -r; dr <= r; dr++) {
                            int nc = wanted.first + dc;
                            int nr = wanted.second + dr;
                            if (nc < 0 || nr < 0 || nc >= maxCols || nr >= maxRows) continue;
                            if (!occupied.count({nc, nr})) {
                                int dist2 = dc * dc + dr * dr;
                                if (dist2 < bestDist) {
                                    bestDist = dist2;
                                    chosen = {nc, nr};
                                    found = true;
                                }
                            }
                        }
                    }
                }
            }
            occupied.insert(chosen);
            POINT destPx = CellToPixel(chosen.first, chosen.second);
            ListView_SetItemPosition32(m_list, i, destPx.x, destPx.y);
            std::wstring key = m_items[i].isRecycleBin ? L"::recycle_bin::" : ToLower(m_items[i].fullPath);
            m_savedPos[key] = destPx;
        }
    }

    m_dragIndices.clear();
    SavePositions();
    InvalidateRect(m_list, nullptr, TRUE);
}

bool DesktopIcons::HandleParentMessage(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam, LRESULT* outResult) {
    if (!m_parent || hWnd != m_parent) return false;

    if (m_dragging) {
        switch (msg) {
            case WM_MOUSEMOVE:
                UpdateDrag();
                if (outResult) *outResult = 0;
                return true;
            case WM_LBUTTONUP:
                FinishDrag(false);
                if (outResult) *outResult = 0;
                return true;
            case WM_RBUTTONDOWN:
            case WM_CAPTURECHANGED:
            case WM_CANCELMODE:
                FinishDrag(true);
                if (outResult) *outResult = 0;
                return true;
            case WM_KEYDOWN:
                if (wParam == VK_ESCAPE) {
                    FinishDrag(true);
                    if (outResult) *outResult = 0;
                    return true;
                }
                break;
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
            HWND srcWnd = reinterpret_cast<HWND>(wParam);
            if (m_contextMenuOpen) {
                if (outResult) *outResult = 0;
                return true;
            }
            if (srcWnd == m_list) {
                if (lParam != static_cast<LPARAM>(-1)) {
                    // Mouse right-click already handled by NM_RCLICK; suppress bubbled WM_CONTEXTMENU.
                    if (outResult) *outResult = 0;
                    return true;
                }
                std::vector<int> sel;
                int idx = -1;
                while ((idx = ListView_GetNextItem(m_list, idx, LVNI_SELECTED)) != -1) {
                    sel.push_back(idx);
                }
                POINT pt{};
                if (!sel.empty() && ListView_GetItemPosition(m_list, sel[0], &pt)) {
                    pt.x += m_cellW / 2;
                    pt.y += m_cellH / 2;
                    ClientToScreen(m_list, &pt);
                } else {
                    GetCursorPos(&pt);
                }
                m_contextMenuOpen = true;
                if (!sel.empty()) {
                    ShowItemContextMenu(sel, pt);
                } else {
                    ShowBackgroundMenu(pt);
                }
                m_contextMenuOpen = false;
                m_lastRClickTick = GetTickCount64();
                if (outResult) *outResult = 0;
                return true;
            }
            if ((GetTickCount64() - m_lastRClickTick) < 350) {
                if (outResult) *outResult = 0;
                return true;
            }
            POINT pt{static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam))};
            if (pt.x == -1 && pt.y == -1) {
                GetCursorPos(&pt);
            }
            m_contextMenuOpen = true;
            ShowBackgroundMenu(pt);
            m_contextMenuOpen = false;
            m_lastRClickTick = GetTickCount64();
            if (outResult) *outResult = 0;
            return true;
        }

        case WM_NOTIFY: {
            auto* nm = reinterpret_cast<NMHDR*>(lParam);
            if (!nm || nm->hwndFrom != m_list) return false;

            switch (nm->code) {
                case NM_CLICK: {
                    auto* act = reinterpret_cast<NMITEMACTIVATE*>(lParam);
                    if (!act || act->iItem < 0) {
                        ListView_SetItemState(m_list, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
                        SendMessageW(m_list, WM_UPDATEUISTATE, MAKEWPARAM(UIS_SET, UISF_HIDEFOCUS), 0);
                        InvalidateRect(m_list, nullptr, FALSE);
                    }
                    if (outResult) *outResult = 0;
                    return true;
                }

                case LVN_ITEMCHANGED: {
                    auto* nmlv = reinterpret_cast<NMLISTVIEW*>(lParam);
                    if (nmlv && (nmlv->uChanged & LVIF_STATE) &&
                        (nmlv->uOldState & LVIS_SELECTED) && !(nmlv->uNewState & LVIS_SELECTED) &&
                        ListView_GetSelectedCount(m_list) == 0) {
                        ListView_SetItemState(m_list, -1, 0, LVIS_FOCUSED);
                        InvalidateRect(m_list, nullptr, FALSE);
                    }
                    return false;
                }

                case NM_KILLFOCUS: {
                    if (!m_contextMenuOpen && !ListView_GetEditControl(m_list)) {
                        ListView_SetItemState(m_list, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
                        InvalidateRect(m_list, nullptr, FALSE);
                    }
                    return false;
                }

                case NM_DBLCLK:
                    OpenSelectedItems();
                    ListView_SetItemState(m_list, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
                    if (outResult) *outResult = 0;
                    return true;

                case LVN_BEGINDRAG: {
                    auto* nmlv = reinterpret_cast<NMLISTVIEW*>(lParam);
                    BeginDrag(nmlv->iItem, nmlv->ptAction);
                    if (outResult) *outResult = 0;
                    return true;
                }

                case NM_RELEASEDCAPTURE:
                    SetTimer(m_parent, kSavePositionsTimerId, 300, nullptr);
                    return false;

                case NM_RCLICK: {
                    if (m_contextMenuOpen) {
                        if (outResult) *outResult = 1;
                        return true;
                    }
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
                    } else {
                        ListView_SetItemState(m_list, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
                    }
                    m_contextMenuOpen = true;
                    if (!sel.empty()) {
                        ShowItemContextMenu(sel, pt);
                    } else {
                        ShowBackgroundMenu(pt);
                    }
                    m_contextMenuOpen = false;
                    m_lastRClickTick = GetTickCount64();
                    if (outResult) *outResult = 1;
                    return true;
                }

                case LVN_KEYDOWN: {
                    auto* kd = reinterpret_cast<NMLVKEYDOWN*>(lParam);
                    bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
                    bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
                    if (kd->wVKey == VK_ESCAPE && m_dragging) {
                        FinishDrag(true);
                    } else if (kd->wVKey == VK_RETURN) {
                        OpenSelectedItems();
                    } else if (kd->wVKey == VK_F2) {
                        BeginRenameSelected();
                    } else if (kd->wVKey == VK_DELETE) {
                        DeleteSelectedItems(shift);
                    } else if (kd->wVKey == VK_F5) {
                        Refresh();
                    } else if (ctrl && kd->wVKey == 'A') {
                        ListView_SetItemState(m_list, -1, LVIS_SELECTED, LVIS_SELECTED);
                    } else if (ctrl && kd->wVKey == 'C') {
                        CopySelectedToClipboard(false);
                    } else if (ctrl && kd->wVKey == 'X') {
                        CopySelectedToClipboard(true);
                    } else if (ctrl && kd->wVKey == 'V') {
                        PasteFromClipboard();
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
