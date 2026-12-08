#include "finder_shell.h"
#include "../mac_ui_theme.h"

#include <ole2.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <cwctype>
#include <unordered_map>

using Microsoft::WRL::ComPtr;

namespace finder {
namespace {

constexpr PROPERTYKEY kPkeySize = {
    {0xB725F130, 0x47EF, 0x101A, {0xA5, 0xF1, 0x02, 0x60, 0x8C, 0x9E, 0xEB, 0xAC}}, 12};
constexpr PROPERTYKEY kPkeyDateModified = {
    {0xB725F130, 0x47EF, 0x101A, {0xA5, 0xF1, 0x02, 0x60, 0x8C, 0x9E, 0xEB, 0xAC}}, 14};

std::wstring ToLower(std::wstring s) {
    for (auto& c : s) {
        c = static_cast<wchar_t>(std::towlower(c));
    }
    return s;
}

std::wstring KnownFolderPath(REFKNOWNFOLDERID id) {
    PWSTR p = nullptr;
    std::wstring res;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p)) && p) {
        res = p;
        CoTaskMemFree(p);
    }
    return res;
}

std::wstring JoinPath(const std::wstring& dir, const std::wstring& child) {
    if (dir.empty()) return child;
    if (dir.back() == L'\\' || dir.back() == L'/') {
        return dir + child;
    }
    return dir + L"\\" + child;
}

bool NeedsPerFileIcon(const std::wstring& extLower) {
    return extLower == L".exe" || extLower == L".lnk" || extLower == L".ico" ||
           extLower == L".url" || extLower == L".scr" || extLower == L".msc";
}

struct ExtTypeCacheEntry {
    int iconIndex = -1;
    std::wstring typeLabel;
};

ExtTypeCacheEntry LookupCachedExtensionMeta(const std::wstring& extLower) {
    static std::unordered_map<std::wstring, ExtTypeCacheEntry> s_cache;
    auto it = s_cache.find(extLower);
    if (it != s_cache.end()) {
        return it->second;
    }
    ExtTypeCacheEntry entry;
    std::wstring sample = L"file" + extLower;
    SHFILEINFOW sfi{};
    DWORD_PTR ok = SHGetFileInfoW(
        sample.c_str(),
        FILE_ATTRIBUTE_NORMAL,
        &sfi,
        sizeof(sfi),
        SHGFI_SYSICONINDEX | SHGFI_TYPENAME | SHGFI_USEFILEATTRIBUTES);
    if (ok) {
        entry.iconIndex = sfi.iIcon;
        entry.typeLabel = sfi.szTypeName;
    }
    if (entry.typeLabel.empty()) {
        entry.typeLabel = L"\u6587\u4ef6";  // 文件
    }
    if (s_cache.size() < 512) {
        s_cache.emplace(extLower, entry);
    }
    return entry;
}

std::wstring BuildDoubleNullList(const std::vector<std::wstring>& paths) {
    std::wstring buf;
    for (const auto& p : paths) {
        if (p.empty()) continue;
        buf.append(p);
        buf.push_back(L'\0');
    }
    buf.push_back(L'\0');
    return buf;
}

bool GetUniquePathInDir(const std::wstring& dir, const std::wstring& baseName,
                        const std::wstring& ext, std::wstring& outPath) {
    std::wstring cand = JoinPath(dir, baseName + ext);
    if (GetFileAttributesW(cand.c_str()) == INVALID_FILE_ATTRIBUTES) {
        outPath = std::move(cand);
        return true;
    }
    for (int i = 2; i < 1000; i++) {
        cand = JoinPath(dir, baseName + L" (" + std::to_wstring(i) + L")" + ext);
        if (GetFileAttributesW(cand.c_str()) == INVALID_FILE_ATTRIBUTES) {
            outPath = std::move(cand);
            return true;
        }
    }
    return false;
}

bool IsDriveRootPath(const std::wstring& p) {
    return p.size() == 3 && iswalpha(p[0]) && p[1] == L':' && (p[2] == L'\\' || p[2] == L'/');
}

}  // namespace

bool IsVirtualThisPc(const std::wstring& path) {
    return _wcsicmp(path.c_str(), kPathThisPc) == 0;
}

bool IsVirtualRecycleBin(const std::wstring& path) {
    return _wcsicmp(path.c_str(), kPathRecycleBin) == 0;
}

bool IsRealDirectoryPath(const std::wstring& path) {
    if (path.empty() || IsVirtualThisPc(path) || IsVirtualRecycleBin(path)) return false;
    DWORD attr = GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

std::wstring NormalizeDirectoryPath(const std::wstring& path) {
    if (path.empty()) return kPathThisPc;
    if (IsVirtualThisPc(path)) return kPathThisPc;
    if (IsVirtualRecycleBin(path)) return kPathRecycleBin;

    std::wstring clean = path;
    for (auto& c : clean) {
        if (c == L'/') c = L'\\';
    }
    if (clean.size() == 2 && iswalpha(clean[0]) && clean[1] == L':') {
        clean.push_back(L'\\');
    }
    while (clean.size() > 3 && clean.back() == L'\\') {
        clean.pop_back();
    }
    return clean;
}

std::wstring GetParentNavigationPath(const std::wstring& path) {
    if (IsVirtualThisPc(path)) return kPathThisPc;
    if (IsVirtualRecycleBin(path)) return kPathThisPc;
    std::wstring norm = NormalizeDirectoryPath(path);
    if (IsDriveRootPath(norm)) {
        return kPathThisPc;
    }
    // UNC root \\server\share -> go to This PC if at top level
    if (norm.size() > 2 && norm[0] == L'\\' && norm[1] == L'\\') {
        size_t sep = norm.find_last_of(L'\\');
        if (sep == std::wstring::npos || sep <= 2) return kPathThisPc;
        std::wstring parent = norm.substr(0, sep);
        if (parent.find(L'\\', 2) == std::wstring::npos) return kPathThisPc;
        return parent;
    }
    size_t pos = norm.find_last_of(L'\\');
    if (pos == std::wstring::npos) return kPathThisPc;
    if (pos == 2 && norm[1] == L':') {
        return norm.substr(0, 3);
    }
    return norm.substr(0, pos);
}

std::vector<SidebarPlace> GetSidebarPlaces() {
    std::vector<SidebarPlace> places;
    places.push_back({L"\u6b64\u7535\u8111", kPathThisPc, L'\uE770'});  // 此电脑

    auto addKnown = [&](PCWSTR label, REFKNOWNFOLDERID id, WCHAR glyph) {
        std::wstring p = KnownFolderPath(id);
        if (!p.empty()) {
            places.push_back({label, std::move(p), glyph});
        }
    };
    addKnown(L"\u684c\u9762", FOLDERID_Desktop, L'\uE8FC');      // 桌面
    addKnown(L"\u4e0b\u8f7d", FOLDERID_Downloads, L'\uE896');    // 下载
    addKnown(L"\u6587\u6863", FOLDERID_Documents, L'\uE8A5');    // 文档
    addKnown(L"\u56fe\u7247", FOLDERID_Pictures, L'\uEB9F');     // 图片
    addKnown(L"\u97f3\u4e50", FOLDERID_Music, L'\uEC4F');        // 音乐
    addKnown(L"\u89c6\u9891", FOLDERID_Videos, L'\uE714');       // 视频
    places.push_back({L"\u56de\u6536\u7ad9", kPathRecycleBin, L'\uE74D'});  // 回收站
    return places;
}

bool EnumerateDirectory(const std::wstring& path, bool showHidden, std::vector<FinderItem>& out) {
    out.clear();
    std::wstring dir = NormalizeDirectoryPath(path);
    std::wstring query = JoinPath(dir, L"*");

    WIN32_FIND_DATAW fd{};
    HANDLE hFind = FindFirstFileExW(
        query.c_str(),
        FindExInfoBasic,
        &fd,
        FindExSearchNameMatch,
        nullptr,
        FIND_FIRST_EX_LARGE_FETCH);
    if (hFind == INVALID_HANDLE_VALUE) {
        return false;
    }

    int genericDirIcon = -1;
    {
        SHFILEINFOW sfi{};
        if (SHGetFileInfoW(L"folder", FILE_ATTRIBUTE_DIRECTORY, &sfi, sizeof(sfi),
                           SHGFI_SYSICONINDEX | SHGFI_USEFILEATTRIBUTES)) {
            genericDirIcon = sfi.iIcon;
        }
    }

    out.reserve(128);
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) {
            continue;
        }
        const bool isHidden = (fd.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) != 0;
        if (!showHidden && isHidden) {
            continue;
        }

        FinderItem item;
        item.name = fd.cFileName;
        item.fullPath = JoinPath(dir, fd.cFileName);
        item.isDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        item.isHidden = isHidden;
        item.modifiedTime = fd.ftLastWriteTime;

        if (item.isDir) {
            item.sizeBytes = 0;
            item.typeLabel = L"\u6587\u4ef6\u5939";  // 文件夹
            SHFILEINFOW sfi{};
            if (SHGetFileInfoW(item.fullPath.c_str(), FILE_ATTRIBUTE_DIRECTORY, &sfi, sizeof(sfi),
                               SHGFI_SYSICONINDEX | SHGFI_TYPENAME)) {
                item.iconIndex = sfi.iIcon;
                if (sfi.szTypeName[0]) item.typeLabel = sfi.szTypeName;
            } else {
                item.iconIndex = genericDirIcon;
            }
        } else {
            ULARGE_INTEGER sz{};
            sz.LowPart = fd.nFileSizeLow;
            sz.HighPart = fd.nFileSizeHigh;
            item.sizeBytes = sz.QuadPart;

            size_t dot = item.name.find_last_of(L'.');
            std::wstring extLower = (dot != std::wstring::npos) ? ToLower(item.name.substr(dot)) : L"";
            if (NeedsPerFileIcon(extLower)) {
                SHFILEINFOW sfi{};
                if (SHGetFileInfoW(item.fullPath.c_str(), FILE_ATTRIBUTE_NORMAL, &sfi, sizeof(sfi),
                                   SHGFI_SYSICONINDEX | SHGFI_TYPENAME)) {
                    item.iconIndex = sfi.iIcon;
                    item.typeLabel = sfi.szTypeName[0] ? sfi.szTypeName : L"\u5e94\u7528\u7a0b\u5e8f";
                }
            } else {
                auto meta = LookupCachedExtensionMeta(extLower);
                item.iconIndex = meta.iconIndex;
                item.typeLabel = meta.typeLabel;
            }
        }

        out.push_back(std::move(item));
    } while (FindNextFileW(hFind, &fd));

    FindClose(hFind);
    return true;
}

bool EnumerateThisPc(std::vector<FinderItem>& itemsOut, std::vector<DriveInfo>& drivesOut) {
    itemsOut.clear();
    drivesOut.clear();

    DWORD mask = GetLogicalDrives();
    for (int i = 0; i < 26; i++) {
        if ((mask & (1u << i)) == 0) continue;
        WCHAR root[4] = {static_cast<WCHAR>(L'A' + i), L':', L'\\', L'\0'};
        UINT dtype = GetDriveTypeW(root);
        if (dtype == DRIVE_UNKNOWN || dtype == DRIVE_NO_ROOT_DIR) continue;

        WCHAR volName[MAX_PATH]{};
        GetVolumeInformationW(root, volName, ARRAYSIZE(volName), nullptr, nullptr, nullptr, nullptr, 0);

        SHFILEINFOW sfi{};
        SHGetFileInfoW(root, FILE_ATTRIBUTE_DIRECTORY, &sfi, sizeof(sfi),
                       SHGFI_SYSICONINDEX | SHGFI_DISPLAYNAME | SHGFI_TYPENAME);

        ULARGE_INTEGER avail{}, total{}, freeB{};
        GetDiskFreeSpaceExW(root, &avail, &total, &freeB);

        WCHAR letterStr[8]{};
        swprintf_s(letterStr, L"(%c:)", static_cast<WCHAR>(L'A' + i));
        std::wstring disp = sfi.szDisplayName[0]
            ? std::wstring(sfi.szDisplayName)
            : (volName[0] ? (std::wstring(volName) + L" " + letterStr)
                          : (std::wstring(L"\u672c\u5730\u78c1\u76d8 ") + letterStr));

        std::wstring typeLabel;
        switch (dtype) {
            case DRIVE_REMOVABLE: typeLabel = L"\u53ef\u79fb\u52a8\u78c1\u76d8"; break;
            case DRIVE_FIXED:     typeLabel = L"\u672c\u5730\u78c1\u76d8"; break;
            case DRIVE_REMOTE:    typeLabel = L"\u7f51\u7edc\u9a71\u52a8\u5668"; break;
            case DRIVE_CDROM:     typeLabel = L"\u5149\u9a71"; break;
            case DRIVE_RAMDISK:   typeLabel = L"RAM \u78c1\u76d8"; break;
            default:              typeLabel = sfi.szTypeName[0] ? sfi.szTypeName : L"\u9a71\u52a8\u5668"; break;
        }

        DriveInfo di;
        di.root = root;
        di.displayName = disp;
        di.typeLabel = typeLabel;
        di.totalBytes = total.QuadPart;
        di.freeBytes = avail.QuadPart;
        di.iconIndex = sfi.iIcon;
        drivesOut.push_back(di);

        FinderItem item;
        item.name = disp;
        item.fullPath = root;
        item.typeLabel = typeLabel;
        item.sizeBytes = total.QuadPart;
        item.freeBytes = avail.QuadPart;
        if (total.QuadPart > 0) {
            item.extraColumn = macui::FormatBytesZh(avail.QuadPart) + L" \u53ef\u7528 / \u5171 " +
                               macui::FormatBytesZh(total.QuadPart);
        }
        item.isDir = true;
        item.isDrive = true;
        item.iconIndex = sfi.iIcon;
        itemsOut.push_back(std::move(item));
    }
    return true;
}

bool EnumerateRecycleBin(std::vector<FinderItem>& out) {
    out.clear();
    UniquePidl binPidl;
    if (FAILED(SHGetKnownFolderIDList(FOLDERID_RecycleBinFolder, 0, nullptr, binPidl.OutParam())) ||
        !binPidl.Valid()) {
        return false;
    }

    ComPtr<IShellFolder> desktop;
    if (FAILED(SHGetDesktopFolder(&desktop)) || !desktop) return false;

    ComPtr<IShellFolder> binFolder;
    if (FAILED(desktop->BindToObject(binPidl.Get(), nullptr, IID_PPV_ARGS(&binFolder))) || !binFolder) {
        return false;
    }

    ComPtr<IShellFolder2> binFolder2;
    binFolder.As(&binFolder2);

    ComPtr<IEnumIDList> enumerator;
    HRESULT hr = binFolder->EnumObjects(nullptr, SHCONTF_FOLDERS | SHCONTF_NONFOLDERS | SHCONTF_INCLUDEHIDDEN,
                                        &enumerator);
    if (FAILED(hr) || !enumerator) return false;

    int genericIcon = -1;
    {
        SHFILEINFOW sfi{};
        if (SHGetFileInfoW(L"file", FILE_ATTRIBUTE_NORMAL, &sfi, sizeof(sfi),
                           SHGFI_SYSICONINDEX | SHGFI_USEFILEATTRIBUTES)) {
            genericIcon = sfi.iIcon;
        }
    }

    LPITEMIDLIST rawChild = nullptr;
    ULONG fetched = 0;
    while (enumerator->Next(1, &rawChild, &fetched) == S_OK && fetched == 1) {
        UniquePidl child(rawChild);
        FinderItem item;
        item.isRecycleItem = true;
        item.recyclePidl = child;

        STRRET sr{};
        if (SUCCEEDED(binFolder->GetDisplayNameOf(child.Get(), SHGDN_NORMAL, &sr))) {
            PWSTR p = nullptr;
            if (SUCCEEDED(StrRetToStrW(&sr, child.Get(), &p)) && p) {
                item.name = p;
                CoTaskMemFree(p);
            }
        }
        if (SUCCEEDED(binFolder->GetDisplayNameOf(child.Get(), SHGDN_FORPARSING, &sr))) {
            PWSTR p = nullptr;
            if (SUCCEEDED(StrRetToStrW(&sr, child.Get(), &p)) && p) {
                item.fullPath = p;
                CoTaskMemFree(p);
            }
        }

        SFGAOF attrs = SFGAO_FOLDER;
        LPCITEMIDLIST pidlArr[1] = {child.Get()};
        if (SUCCEEDED(binFolder->GetAttributesOf(1, pidlArr, &attrs))) {
            item.isDir = (attrs & SFGAO_FOLDER) != 0;
        }

        if (binFolder2) {
            SHELLDETAILS sd{};
            if (SUCCEEDED(binFolder2->GetDetailsOf(child.Get(), 1, &sd))) {
                PWSTR p = nullptr;
                if (SUCCEEDED(StrRetToStrW(&sd.str, child.Get(), &p)) && p) {
                    item.extraColumn = p;
                    CoTaskMemFree(p);
                }
            }
            VARIANT v{};
            VariantInit(&v);
            if (SUCCEEDED(binFolder2->GetDetailsEx(child.Get(), &kPkeySize, &v))) {
                if (V_VT(&v) == VT_UI8) item.sizeBytes = V_UI8(&v);
                else if (V_VT(&v) == VT_UI4) item.sizeBytes = V_UI4(&v);
                else if (V_VT(&v) == VT_I8 && V_I8(&v) > 0) item.sizeBytes = static_cast<uint64_t>(V_I8(&v));
                VariantClear(&v);
            }
            VariantInit(&v);
            if (SUCCEEDED(binFolder2->GetDetailsEx(child.Get(), &kPkeyDateModified, &v))) {
                if (V_VT(&v) == VT_DATE) {
                    SYSTEMTIME st{};
                    FILETIME ftLocal{};
                    if (VariantTimeToSystemTime(V_DATE(&v), &st) &&
                        SystemTimeToFileTime(&st, &ftLocal)) {
                        LocalFileTimeToFileTime(&ftLocal, &item.modifiedTime);
                    }
                }
                VariantClear(&v);
            }
        }

        item.typeLabel = item.isDir ? L"\u6587\u4ef6\u5939" : L"\u5df2\u5220\u9664\u9879\u76ee";
        item.iconIndex = genericIcon;
        if (!item.name.empty()) {
            SHFILEINFOW sfi{};
            DWORD fileAttr = item.isDir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
            if (SHGetFileInfoW(item.name.c_str(), fileAttr, &sfi, sizeof(sfi),
                               SHGFI_SYSICONINDEX | SHGFI_TYPENAME | SHGFI_USEFILEATTRIBUTES)) {
                item.iconIndex = sfi.iIcon;
                if (sfi.szTypeName[0]) item.typeLabel = sfi.szTypeName;
            }
        }

        out.push_back(std::move(item));
    }
    return true;
}

bool ShowNativeShellContextMenu(
    HWND owner,
    const std::wstring& currentDir,
    const std::vector<FinderItem>& selectedItems,
    POINT screenPt,
    IContextMenu2** activeMenu2,
    IContextMenu3** activeMenu3) {
    if (!owner || selectedItems.empty()) return false;

    ComPtr<IShellFolder> desktop;
    if (FAILED(SHGetDesktopFolder(&desktop)) || !desktop) return false;

    ComPtr<IShellFolder> parentFolder;
    std::vector<UniquePidl> ownedPidls;
    std::vector<LPCITEMIDLIST> rawPidls;

    if (IsVirtualRecycleBin(currentDir)) {
        UniquePidl binPidl;
        if (FAILED(SHGetKnownFolderIDList(FOLDERID_RecycleBinFolder, 0, nullptr, binPidl.OutParam())) ||
            !binPidl.Valid()) {
            return false;
        }
        if (FAILED(desktop->BindToObject(binPidl.Get(), nullptr, IID_PPV_ARGS(&parentFolder))) ||
            !parentFolder) {
            return false;
        }
        for (const auto& item : selectedItems) {
            if (item.recyclePidl.Valid()) {
                rawPidls.push_back(item.recyclePidl.Get());
            }
        }
    } else if (IsVirtualThisPc(currentDir)) {
        UniquePidl pcPidl;
        if (FAILED(SHGetKnownFolderIDList(FOLDERID_ComputerFolder, 0, nullptr, pcPidl.OutParam())) ||
            !pcPidl.Valid()) {
            return false;
        }
        if (FAILED(desktop->BindToObject(pcPidl.Get(), nullptr, IID_PPV_ARGS(&parentFolder))) ||
            !parentFolder) {
            return false;
        }
        for (const auto& item : selectedItems) {
            LPITEMIDLIST rel = nullptr;
            if (SUCCEEDED(parentFolder->ParseDisplayName(
                    owner, nullptr, const_cast<LPWSTR>(item.fullPath.c_str()), nullptr, &rel, nullptr)) &&
                rel) {
                ownedPidls.emplace_back(rel);
                rawPidls.push_back(rel);
            }
        }
    } else {
        std::wstring dir = NormalizeDirectoryPath(currentDir);
        UniquePidl dirPidl;
        if (FAILED(SHParseDisplayName(dir.c_str(), nullptr, dirPidl.OutParam(), 0, nullptr)) ||
            !dirPidl.Valid()) {
            return false;
        }
        if (FAILED(desktop->BindToObject(dirPidl.Get(), nullptr, IID_PPV_ARGS(&parentFolder))) ||
            !parentFolder) {
            return false;
        }
        for (const auto& item : selectedItems) {
            LPITEMIDLIST rel = nullptr;
            if (SUCCEEDED(parentFolder->ParseDisplayName(
                    owner, nullptr, const_cast<LPWSTR>(item.name.c_str()), nullptr, &rel, nullptr)) &&
                rel) {
                ownedPidls.emplace_back(rel);
                rawPidls.push_back(rel);
            }
        }
    }

    if (rawPidls.empty()) return false;

    ComPtr<IContextMenu> cm;
    if (FAILED(parentFolder->GetUIObjectOf(
            owner, static_cast<UINT>(rawPidls.size()), rawPidls.data(),
            IID_IContextMenu, nullptr, reinterpret_cast<void**>(cm.GetAddressOf()))) ||
        !cm) {
        return false;
    }

    HMENU hMenu = CreatePopupMenu();
    if (!hMenu) return false;

    UINT flags = CMF_NORMAL | CMF_EXPLORE;
    if ((GetKeyState(VK_SHIFT) & 0x8000) != 0) {
        flags |= CMF_EXTENDEDVERBS;
    }
    if (FAILED(cm->QueryContextMenu(hMenu, 0, 1, 0x7FFF, flags))) {
        DestroyMenu(hMenu);
        return false;
    }

    ComPtr<IContextMenu2> cm2;
    ComPtr<IContextMenu3> cm3;
    cm.As(&cm2);
    cm.As(&cm3);
    if (activeMenu2) *activeMenu2 = cm2.Get();
    if (activeMenu3) *activeMenu3 = cm3.Get();

    UINT cmd = TrackPopupMenuEx(
        hMenu,
        TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_LEFTALIGN,
        screenPt.x,
        screenPt.y,
        owner,
        nullptr);

    if (activeMenu2) *activeMenu2 = nullptr;
    if (activeMenu3) *activeMenu3 = nullptr;

    if (cmd >= 1 && cmd <= 0x7FFF) {
        CMINVOKECOMMANDINFOEX ici{};
        ici.cbSize = sizeof(ici);
        ici.fMask = CMIC_MASK_UNICODE | CMIC_MASK_PTINVOKE;
        if ((GetKeyState(VK_CONTROL) & 0x8000) != 0) ici.fMask |= CMIC_MASK_CONTROL_DOWN;
        if ((GetKeyState(VK_SHIFT) & 0x8000) != 0) ici.fMask |= CMIC_MASK_SHIFT_DOWN;
        ici.hwnd = owner;
        ici.lpVerb = MAKEINTRESOURCEA(cmd - 1);
        ici.lpVerbW = MAKEINTRESOURCEW(cmd - 1);
        ici.nShow = SW_SHOWNORMAL;
        ici.ptInvoke = screenPt;
        if (IsRealDirectoryPath(currentDir)) {
            ici.lpDirectoryW = currentDir.c_str();
        }
        cm->InvokeCommand(reinterpret_cast<CMINVOKECOMMANDINFO*>(&ici));
    }

    DestroyMenu(hMenu);
    return true;
}

bool OpenItemDefault(HWND owner, const FinderItem& item) {
    if (item.isRecycleItem) {
        if (item.fullPath.empty()) return false;
        return ShowNativeShellContextMenu(owner, kPathRecycleBin, {item}, POINT{0, 0}, nullptr, nullptr);
    }
    if (item.fullPath.empty()) return false;
    SHELLEXECUTEINFOW sei{sizeof(sei)};
    sei.hwnd = owner;
    sei.lpVerb = L"open";
    sei.lpFile = item.fullPath.c_str();
    sei.nShow = SW_SHOWNORMAL;
    return ShellExecuteExW(&sei) != FALSE;
}

bool ShowItemProperties(HWND owner, const std::wstring& fullPath) {
    if (fullPath.empty()) return false;
    SHELLEXECUTEINFOW sei{sizeof(sei)};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_INVOKEIDLIST;
    sei.hwnd = owner;
    sei.lpVerb = L"properties";
    sei.lpFile = fullPath.c_str();
    sei.nShow = SW_SHOW;
    return ShellExecuteExW(&sei) != FALSE;
}

bool SetClipboardFiles(HWND owner, const std::vector<std::wstring>& paths, bool isCut) {
    std::wstring list = BuildDoubleNullList(paths);
    if (list.size() <= 1) return false;

    const SIZE_T dropSize = sizeof(DROPFILES) + list.size() * sizeof(WCHAR);
    HGLOBAL hDrop = GlobalAlloc(GHND | GMEM_SHARE, dropSize);
    if (!hDrop) return false;
    auto* df = static_cast<DROPFILES*>(GlobalLock(hDrop));
    df->pFiles = sizeof(DROPFILES);
    df->fWide = TRUE;
    memcpy(reinterpret_cast<BYTE*>(df) + sizeof(DROPFILES), list.data(), list.size() * sizeof(WCHAR));
    GlobalUnlock(hDrop);

    HGLOBAL hEffect = GlobalAlloc(GHND | GMEM_SHARE, sizeof(DWORD));
    if (!hEffect) {
        GlobalFree(hDrop);
        return false;
    }
    auto* eff = static_cast<DWORD*>(GlobalLock(hEffect));
    *eff = isCut ? DROPEFFECT_MOVE : DROPEFFECT_COPY;
    GlobalUnlock(hEffect);

    if (!OpenClipboard(owner)) {
        GlobalFree(hDrop);
        GlobalFree(hEffect);
        return false;
    }
    EmptyClipboard();
    if (!SetClipboardData(CF_HDROP, hDrop)) GlobalFree(hDrop);
    UINT fmtEffect = RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT);
    if (!SetClipboardData(fmtEffect, hEffect)) GlobalFree(hEffect);
    CloseClipboard();
    return true;
}

bool HasClipboardFiles() {
    return IsClipboardFormatAvailable(CF_HDROP) != FALSE;
}

bool PasteClipboardFiles(HWND owner, const std::wstring& destDir) {
    if (!IsRealDirectoryPath(destDir)) return false;
    if (!OpenClipboard(owner)) return false;

    std::vector<std::wstring> paths;
    bool isCut = false;
    if (HANDLE hDrop = GetClipboardData(CF_HDROP)) {
        auto* df = reinterpret_cast<HDROP>(hDrop);
        UINT count = DragQueryFileW(df, 0xFFFFFFFF, nullptr, 0);
        for (UINT i = 0; i < count; i++) {
            UINT len = DragQueryFileW(df, i, nullptr, 0);
            if (len > 0) {
                std::wstring p(len, L'\0');
                DragQueryFileW(df, i, p.data(), len + 1);
                paths.push_back(std::move(p));
            }
        }
    }
    UINT fmtEffect = RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT);
    if (HANDLE hEff = GetClipboardData(fmtEffect)) {
        if (const auto* eff = static_cast<const DWORD*>(GlobalLock(hEff))) {
            isCut = ((*eff & DROPEFFECT_MOVE) != 0);
            GlobalUnlock(hEff);
        }
    }
    CloseClipboard();

    if (paths.empty()) return false;
    bool ok = CopyFilesToFolder(owner, paths, destDir, isCut);
    if (ok && isCut && OpenClipboard(owner)) {
        EmptyClipboard();
        CloseClipboard();
    }
    return ok;
}

bool CopyFilesToFolder(HWND owner, const std::vector<std::wstring>& srcPaths, const std::wstring& destDir, bool move) {
    if (srcPaths.empty() || !IsRealDirectoryPath(destDir)) return false;
    std::wstring from = BuildDoubleNullList(srcPaths);
    std::wstring to = NormalizeDirectoryPath(destDir);
    to.push_back(L'\0');
    to.push_back(L'\0');

    SHFILEOPSTRUCTW op{};
    op.hwnd = owner;
    op.wFunc = move ? FO_MOVE : FO_COPY;
    op.pFrom = from.c_str();
    op.pTo = to.c_str();
    op.fFlags = FOF_ALLOWUNDO | FOF_RENAMEONCOLLISION;
    return SHFileOperationW(&op) == 0 && !op.fAnyOperationsAborted;
}

bool DeleteFiles(HWND owner, const std::vector<std::wstring>& paths, bool permanent) {
    if (paths.empty()) return false;
    std::wstring from = BuildDoubleNullList(paths);
    SHFILEOPSTRUCTW op{};
    op.hwnd = owner;
    op.wFunc = FO_DELETE;
    op.pFrom = from.c_str();
    op.fFlags = permanent ? 0 : FOF_ALLOWUNDO;
    return SHFileOperationW(&op) == 0 && !op.fAnyOperationsAborted;
}

bool RenameFileOrFolder(HWND owner, const std::wstring& fullPath, const std::wstring& newName) {
    if (fullPath.empty() || newName.empty()) return false;
    if (newName.find_first_of(L"\\/:*?\"<>|") != std::wstring::npos) return false;

    size_t sep = fullPath.find_last_of(L'\\');
    if (sep == std::wstring::npos) return false;
    std::wstring dest = fullPath.substr(0, sep + 1) + newName;
    if (_wcsicmp(dest.c_str(), fullPath.c_str()) == 0) return false;

    std::wstring from = fullPath;
    from.push_back(L'\0');
    from.push_back(L'\0');
    std::wstring to = dest;
    to.push_back(L'\0');
    to.push_back(L'\0');

    SHFILEOPSTRUCTW op{};
    op.hwnd = owner;
    op.wFunc = FO_RENAME;
    op.pFrom = from.c_str();
    op.pTo = to.c_str();
    op.fFlags = FOF_ALLOWUNDO;
    return SHFileOperationW(&op) == 0 && !op.fAnyOperationsAborted;
}

bool EmptyRecycleBin(HWND owner) {
    HRESULT hr = SHEmptyRecycleBinW(owner, nullptr, 0);
    return SUCCEEDED(hr);
}

std::wstring CreateNewFolder(const std::wstring& dir) {
    if (!IsRealDirectoryPath(dir)) return L"";
    std::wstring target;
    if (!GetUniquePathInDir(dir, L"\u65b0\u5efa\u6587\u4ef6\u5939", L"", target)) return L"";
    if (!CreateDirectoryW(target.c_str(), nullptr)) return L"";
    size_t pos = target.find_last_of(L'\\');
    return pos != std::wstring::npos ? target.substr(pos + 1) : target;
}

std::wstring CreateNewTextFile(const std::wstring& dir) {
    if (!IsRealDirectoryPath(dir)) return L"";
    std::wstring target;
    if (!GetUniquePathInDir(dir, L"\u65b0\u5efa\u6587\u672c\u6587\u6863", L".txt", target)) return L"";
    HANDLE h = CreateFileW(target.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return L"";
    CloseHandle(h);
    size_t pos = target.find_last_of(L'\\');
    return pos != std::wstring::npos ? target.substr(pos + 1) : target;
}

void OpenPathInTerminal(const std::wstring& dir) {
    std::wstring target = IsRealDirectoryPath(dir) ? dir : KnownFolderPath(FOLDERID_UserProfiles);
    std::wstring wtArgs = L"-d \"" + target + L"\"";
    SHELLEXECUTEINFOW sei{sizeof(sei)};
    sei.lpVerb = L"open";
    sei.lpFile = L"wt.exe";
    sei.lpParameters = wtArgs.c_str();
    sei.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&sei)) {
        std::wstring psArgs = L"-NoExit -Command \"Set-Location -LiteralPath '" + target + L"'\"";
        sei.lpFile = L"powershell.exe";
        sei.lpParameters = psArgs.c_str();
        ShellExecuteExW(&sei);
    }
}

void OpenInStockExplorer(const std::wstring& dir) {
    std::wstring arg = IsVirtualRecycleBin(dir)
        ? L"shell:RecycleBinFolder"
        : (IsVirtualThisPc(dir) ? L"::{20D04FE0-3AEA-1069-A2D8-08002B30309D}" : dir);
    ShellExecuteW(nullptr, L"open", L"explorer.exe", arg.c_str(), nullptr, SW_SHOWNORMAL);
}

DirWatcher::~DirWatcher() {
    Stop();
}

void DirWatcher::Stop() {
    if (m_stopEvent) {
        SetEvent(m_stopEvent);
    }
    if (m_thread.joinable()) {
        m_thread.join();
    }
    if (m_stopEvent) {
        CloseHandle(m_stopEvent);
        m_stopEvent = nullptr;
    }
    m_watchedDir.clear();
    m_notifyWnd = nullptr;
}

void DirWatcher::Watch(HWND notifyWnd, const std::wstring& dirPath) {
    if (!notifyWnd) return;
    if (!IsRealDirectoryPath(dirPath)) {
        Stop();
        return;
    }
    if (m_notifyWnd == notifyWnd && _wcsicmp(m_watchedDir.c_str(), dirPath.c_str()) == 0 &&
        m_thread.joinable()) {
        return;
    }
    Stop();

    m_notifyWnd = notifyWnd;
    m_watchedDir = dirPath;
    m_stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!m_stopEvent) return;

    HANDLE stopEv = m_stopEvent;
    std::wstring dir = m_watchedDir;
    m_thread = std::thread([notifyWnd, dir, stopEv]() {
        HANDLE hDir = CreateFileW(
            dir.c_str(),
            FILE_LIST_DIRECTORY,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr,
            OPEN_EXISTING,
            FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED,
            nullptr);
        if (hDir == INVALID_HANDLE_VALUE) return;

        HANDLE ioEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!ioEvent) {
            CloseHandle(hDir);
            return;
        }

        BYTE buffer[4096];
        const DWORD filter = FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME |
                             FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE;
        HANDLE waits[2] = {stopEv, ioEvent};

        while (true) {
            OVERLAPPED ov{};
            ov.hEvent = ioEvent;
            ResetEvent(ioEvent);
            DWORD bytes = 0;
            BOOL ok = ReadDirectoryChangesW(hDir, buffer, sizeof(buffer), FALSE, filter, &bytes, &ov, nullptr);
            if (!ok && GetLastError() != ERROR_IO_PENDING) break;

            DWORD w = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
            if (w == WAIT_OBJECT_0) {
                CancelIoEx(hDir, &ov);
                break;
            }
            if (w == WAIT_OBJECT_0 + 1) {
                DWORD transferred = 0;
                if (GetOverlappedResult(hDir, &ov, &transferred, FALSE) && transferred > 0) {
                    PostMessageW(notifyWnd, WM_APP_DIR_CHANGED, 0, 0);
                }
                // Brief coalesce delay so burst writes don't spam UI refreshes
                if (WaitForSingleObject(stopEv, 120) == WAIT_OBJECT_0) {
                    break;
                }
            } else {
                break;
            }
        }
        CloseHandle(ioEvent);
        CloseHandle(hDir);
    });
}

}  // namespace finder
