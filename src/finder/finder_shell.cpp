#include "finder_shell.h"
#include "../mac_ui_theme.h"

#include <ole2.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstring>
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

std::wstring GetExtensionLower(const std::wstring& name) {
    size_t dot = name.find_last_of(L'.');
    if (dot == std::wstring::npos) return L"";
    return ToLower(name.substr(dot));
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

HBITMAP DecodeImageViaWic(const std::wstring& path, int maxDim) {
    ComPtr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&wic))) || !wic) {
        return nullptr;
    }
    ComPtr<IWICBitmapDecoder> dec;
    if (FAILED(wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
                                              WICDecodeMetadataCacheOnDemand, &dec)) || !dec) {
        return nullptr;
    }
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(dec->GetFrame(0, &frame)) || !frame) return nullptr;

    UINT srcW = 0, srcH = 0;
    if (FAILED(frame->GetSize(&srcW, &srcH)) || srcW == 0 || srcH == 0) return nullptr;

    UINT dstW = srcW, dstH = srcH;
    if (maxDim > 0 && (srcW > static_cast<UINT>(maxDim) || srcH > static_cast<UINT>(maxDim))) {
        double scale = static_cast<double>(maxDim) / static_cast<double>(std::max(srcW, srcH));
        dstW = std::max<UINT>(1, static_cast<UINT>(srcW * scale + 0.5));
        dstH = std::max<UINT>(1, static_cast<UINT>(srcH * scale + 0.5));
    }

    ComPtr<IWICBitmapSource> source = frame;
    if (dstW != srcW || dstH != srcH) {
        ComPtr<IWICBitmapScaler> scaler;
        if (SUCCEEDED(wic->CreateBitmapScaler(&scaler)) && scaler &&
            SUCCEEDED(scaler->Initialize(frame.Get(), dstW, dstH, WICBitmapInterpolationModeFant))) {
            source = scaler;
        }
    }

    ComPtr<IWICFormatConverter> conv;
    if (FAILED(wic->CreateFormatConverter(&conv)) || !conv) return nullptr;
    if (FAILED(conv->Initialize(source.Get(), GUID_WICPixelFormat32bppPBGRA,
                                WICBitmapDitherTypeNone, nullptr, 0.0,
                                WICBitmapPaletteTypeCustom))) {
        return nullptr;
    }

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = static_cast<LONG>(dstW);
    bmi.bmiHeader.biHeight = -static_cast<LONG>(dstH);
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP hBmp = CreateDIBSection(nullptr, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!hBmp || !bits) {
        if (hBmp) DeleteObject(hBmp);
        return nullptr;
    }

    UINT stride = dstW * 4;
    if (FAILED(conv->CopyPixels(nullptr, stride, stride * dstH, static_cast<BYTE*>(bits)))) {
        DeleteObject(hBmp);
        return nullptr;
    }
    return hBmp;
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

bool IsImageExt(const std::wstring& nameOrPath) {
    std::wstring ext = GetExtensionLower(nameOrPath);
    return ext == L".jpg" || ext == L".jpeg" || ext == L".png" || ext == L".webp" ||
           ext == L".bmp" || ext == L".gif" || ext == L".tif" || ext == L".tiff" ||
           ext == L".heic" || ext == L".avif" || ext == L".ico" || ext == L".jfif";
}

bool IsPreviewableMediaExt(const std::wstring& nameOrPath) {
    if (IsImageExt(nameOrPath)) return true;
    std::wstring ext = GetExtensionLower(nameOrPath);
    return ext == L".mp4" || ext == L".mkv" || ext == L".mov" || ext == L".avi" ||
           ext == L".webm" || ext == L".wmv" || ext == L".m4v" || ext == L".pdf";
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

    static int s_genericDirIcon = -1;
    if (s_genericDirIcon < 0) {
        SHFILEINFOW sfi{};
        if (SHGetFileInfoW(L"folder", FILE_ATTRIBUTE_DIRECTORY, &sfi, sizeof(sfi),
                           SHGFI_SYSICONINDEX | SHGFI_USEFILEATTRIBUTES)) {
            s_genericDirIcon = sfi.iIcon;
        }
    }

    // Pure zero-disk-seek fast pass: NO per-file SHGetFileInfo without SHGFI_USEFILEATTRIBUTES!
    out.reserve(256);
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
            item.iconIndex = s_genericDirIcon;
            item.needsAsyncIcon = (fd.dwFileAttributes & FILE_ATTRIBUTE_READONLY) != 0;
        } else {
            ULARGE_INTEGER sz{};
            sz.LowPart = fd.nFileSizeLow;
            sz.HighPart = fd.nFileSizeHigh;
            item.sizeBytes = sz.QuadPart;

            std::wstring extLower = GetExtensionLower(item.name);
            auto meta = LookupCachedExtensionMeta(extLower);
            item.iconIndex = meta.iconIndex;
            item.typeLabel = meta.typeLabel;
            item.isPreviewable = IsPreviewableMediaExt(item.name);
            item.needsAsyncIcon = NeedsPerFileIcon(extLower) || item.isPreviewable;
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

int FetchExactSystemIconIndex(const std::wstring& fullPath, bool isDir) {
    if (fullPath.empty()) return -1;
    SHFILEINFOW sfi{};
    if (SHGetFileInfoW(fullPath.c_str(),
                       isDir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL,
                       &sfi, sizeof(sfi), SHGFI_SYSICONINDEX)) {
        return sfi.iIcon;
    }
    return -1;
}

HBITMAP LoadShellThumbnailHBitmap(const std::wstring& fullPath, int targetPx) {
    if (fullPath.empty() || targetPx <= 0) return nullptr;

    ComPtr<IShellItem> shellItem;
    if (SUCCEEDED(SHCreateItemFromParsingName(fullPath.c_str(), nullptr, IID_PPV_ARGS(&shellItem))) &&
        shellItem) {
        ComPtr<IShellItemImageFactory> imgFactory;
        if (SUCCEEDED(shellItem.As(&imgFactory)) && imgFactory) {
            HBITMAP hBmp = nullptr;
            SIZE sz{targetPx, targetPx};
            if (SUCCEEDED(imgFactory->GetImage(sz, SIIGBF_THUMBNAILONLY | SIIGBF_BIGGERSIZEOK, &hBmp)) &&
                hBmp) {
                return hBmp;
            }
            if (IsImageExt(fullPath)) {
                if (SUCCEEDED(imgFactory->GetImage(sz, SIIGBF_RESIZETOFIT | SIIGBF_BIGGERSIZEOK, &hBmp)) &&
                    hBmp) {
                    return hBmp;
                }
            }
        }
    }

    if (IsImageExt(fullPath)) {
        return DecodeImageViaWic(fullPath, targetPx);
    }
    return nullptr;
}

bool QueryImageDimensions(const std::wstring& fullPath, int& widthOut, int& heightOut) {
    widthOut = 0;
    heightOut = 0;
    if (!IsImageExt(fullPath)) return false;

    ComPtr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&wic))) || !wic) {
        return false;
    }
    ComPtr<IWICBitmapDecoder> dec;
    if (FAILED(wic->CreateDecoderFromFilename(fullPath.c_str(), nullptr, GENERIC_READ,
                                              WICDecodeMetadataCacheOnDemand, &dec)) || !dec) {
        return false;
    }
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(dec->GetFrame(0, &frame)) || !frame) return false;
    UINT w = 0, h = 0;
    if (SUCCEEDED(frame->GetSize(&w, &h)) && w > 0 && h > 0) {
        widthOut = static_cast<int>(w);
        heightOut = static_cast<int>(h);
        return true;
    }
    return false;
}

std::vector<uint8_t> ExtractBgraPixels(HBITMAP hBmp, int& wOut, int& hOut) {
    wOut = 0;
    hOut = 0;
    if (!hBmp) return {};
    BITMAP bm{};
    if (!GetObjectW(hBmp, sizeof(bm), &bm) || bm.bmWidth <= 0 || bm.bmHeight == 0) {
        return {};
    }
    const int w = bm.bmWidth;
    const int h = std::abs(bm.bmHeight);

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h;  // top-down
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    std::vector<uint8_t> pixels(static_cast<size_t>(w) * h * 4);
    HDC hdc = GetDC(nullptr);
    int scan = GetDIBits(hdc, hBmp, 0, static_cast<UINT>(h), pixels.data(), &bmi, DIB_RGB_COLORS);
    ReleaseDC(nullptr, hdc);
    if (scan == 0) return {};

    // Fix XRGB thumbnails whose alpha byte was left at 0 by shell handlers
    bool anyAlphaNonZero = false;
    for (size_t i = 3; i < pixels.size(); i += 4) {
        if (pixels[i] != 0) {
            anyAlphaNonZero = true;
            break;
        }
    }
    if (!anyAlphaNonZero) {
        for (size_t i = 3; i < pixels.size(); i += 4) {
            pixels[i] = 255;
        }
    } else {
        // Ensure premultiplied/saturated RGB never exceeds alpha if straight vs premul ambiguous
        for (size_t i = 0; i < pixels.size(); i += 4) {
            uint8_t a = pixels[i + 3];
            uint8_t mx = std::max({pixels[i], pixels[i + 1], pixels[i + 2]});
            if (mx > a) {
                pixels[i] = static_cast<uint8_t>((static_cast<unsigned>(pixels[i]) * a) / 255);
                pixels[i + 1] = static_cast<uint8_t>((static_cast<unsigned>(pixels[i + 1]) * a) / 255);
                pixels[i + 2] = static_cast<uint8_t>((static_cast<unsigned>(pixels[i + 2]) * a) / 255);
            }
        }
    }

    wOut = w;
    hOut = h;
    return pixels;
}

HBITMAP ComposeThumbnailTile(HBITMAP srcBmp, int tileSize) {
    if (!srcBmp || tileSize <= 0) return nullptr;
    int srcW = 0, srcH = 0;
    std::vector<uint8_t> src = ExtractBgraPixels(srcBmp, srcW, srcH);
    if (src.empty() || srcW <= 0 || srcH <= 0) return nullptr;

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = tileSize;
    bmi.bmiHeader.biHeight = -tileSize;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void* dstBits = nullptr;
    HBITMAP dstBmp = CreateDIBSection(nullptr, &bmi, DIB_RGB_COLORS, &dstBits, nullptr, 0);
    if (!dstBmp || !dstBits) {
        if (dstBmp) DeleteObject(dstBmp);
        return nullptr;
    }

    auto* dst = static_cast<uint32_t*>(dstBits);
    const uint32_t bgPx = 0xFF1B1D24;
    const uint32_t borderPx = 0xFF2D313C;

    const int pad = std::max(4, tileSize / 16);
    const int avail = std::max(8, tileSize - pad * 2);
    double scale = std::min(static_cast<double>(avail) / srcW, static_cast<double>(avail) / srcH);
    int drawW = std::max(1, static_cast<int>(srcW * scale + 0.5));
    int drawH = std::max(1, static_cast<int>(srcH * scale + 0.5));
    int offX = (tileSize - drawW) / 2;
    int offY = (tileSize - drawH) / 2;

    for (int y = 0; y < tileSize; y++) {
        for (int x = 0; x < tileSize; x++) {
            bool onFrame = (x == offX - 1 || x == offX + drawW) && (y >= offY - 1 && y <= offY + drawH);
            bool onFrameH = (y == offY - 1 || y == offY + drawH) && (x >= offX - 1 && x <= offX + drawW);
            dst[y * tileSize + x] = (onFrame || onFrameH) ? borderPx : bgPx;
        }
    }

    for (int dy = 0; dy < drawH; dy++) {
        float sy = (drawH > 1) ? (static_cast<float>(dy) * (srcH - 1) / (drawH - 1)) : 0.0f;
        int y0 = static_cast<int>(sy);
        int y1 = std::min(y0 + 1, srcH - 1);
        float fy = sy - y0;

        for (int dx = 0; dx < drawW; dx++) {
            float sx = (drawW > 1) ? (static_cast<float>(dx) * (srcW - 1) / (drawW - 1)) : 0.0f;
            int x0 = static_cast<int>(sx);
            int x1 = std::min(x0 + 1, srcW - 1);
            float fx = sx - x0;

            auto sampleChan = [&](int ch) -> float {
                float p00 = src[(y0 * srcW + x0) * 4 + ch];
                float p10 = src[(y0 * srcW + x1) * 4 + ch];
                float p01 = src[(y1 * srcW + x0) * 4 + ch];
                float p11 = src[(y1 * srcW + x1) * 4 + ch];
                float top = p00 + (p10 - p00) * fx;
                float bot = p01 + (p11 - p01) * fx;
                return top + (bot - top) * fy;
            };

            float sa = sampleChan(3) / 255.0f;
            float invA = 1.0f - sa;
            uint32_t outB = std::clamp<int>(static_cast<int>(sampleChan(0) + 0x24 * invA + 0.5f), 0, 255);
            uint32_t outG = std::clamp<int>(static_cast<int>(sampleChan(1) + 0x1D * invA + 0.5f), 0, 255);
            uint32_t outR = std::clamp<int>(static_cast<int>(sampleChan(2) + 0x1B * invA + 0.5f), 0, 255);
            dst[(offY + dy) * tileSize + (offX + dx)] = 0xFF000000u | (outR << 16) | (outG << 8) | outB;
        }
    }

    return dstBmp;
}

HBITMAP ComposeIconTile(HIMAGELIST sysLargeIcons, int sysIconIdx, int tileSize) {
    if (!sysLargeIcons || sysIconIdx < 0 || tileSize <= 0) return nullptr;

    HDC screen = GetDC(nullptr);
    HDC memDc = CreateCompatibleDC(screen);
    ReleaseDC(nullptr, screen);
    if (!memDc) return nullptr;

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = tileSize;
    bmi.bmiHeader.biHeight = -tileSize;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP hBmp = CreateDIBSection(memDc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!hBmp || !bits) {
        if (hBmp) DeleteObject(hBmp);
        DeleteDC(memDc);
        return nullptr;
    }

    auto* px = static_cast<uint32_t*>(bits);
    for (int i = 0; i < tileSize * tileSize; i++) px[i] = 0xFF14151A;

    HBITMAP old = static_cast<HBITMAP>(SelectObject(memDc, hBmp));
    int iconW = 48, iconH = 48;
    ImageList_GetIconSize(sysLargeIcons, &iconW, &iconH);
    int drawW = std::min(iconW, tileSize - 8);
    int drawH = std::min(iconH, tileSize - 8);
    int x = (tileSize - drawW) / 2;
    int y = (tileSize - drawH) / 2;
    ImageList_DrawEx(sysLargeIcons, sysIconIdx, memDc, x, y, drawW, drawH,
                     macui::kCanvasColorRef, CLR_NONE, ILD_NORMAL);
    SelectObject(memDc, old);
    DeleteDC(memDc);
    return hBmp;
}

namespace {
struct CtxMenuHostState {
    IContextMenu2* cm2 = nullptr;
    IContextMenu3* cm3 = nullptr;
};

LRESULT CALLBACK CtxMenuHostWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* st = reinterpret_cast<CtxMenuHostState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        return TRUE;
    }
    if (st) {
        if (st->cm3 && (msg == WM_INITMENUPOPUP || msg == WM_DRAWITEM ||
                        msg == WM_MEASUREITEM || msg == WM_MENUCHAR)) {
            LRESULT res = 0;
            if (SUCCEEDED(st->cm3->HandleMenuMsg2(msg, wParam, lParam, &res))) {
                return (msg == WM_MENUCHAR) ? res : (msg == WM_INITMENUPOPUP ? 0 : TRUE);
            }
        } else if (st->cm2 && (msg == WM_INITMENUPOPUP || msg == WM_DRAWITEM ||
                               msg == WM_MEASUREITEM)) {
            if (SUCCEEDED(st->cm2->HandleMenuMsg(msg, wParam, lParam))) {
                return (msg == WM_INITMENUPOPUP ? 0 : TRUE);
            }
        }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

HWND CreateEphemeralCtxHost(HWND owner, CtxMenuHostState* state) {
    static const PCWSTR kCls = L"MacFinder_CtxHost";
    static bool s_registered = false;
    HINSTANCE hInst = GetModuleHandleW(nullptr);
    if (!s_registered) {
        WNDCLASSEXW wc{sizeof(wc)};
        wc.lpfnWndProc = CtxMenuHostWndProc;
        wc.hInstance = hInst;
        wc.lpszClassName = kCls;
        RegisterClassExW(&wc);
        s_registered = true;
    }
    return CreateWindowExW(
        WS_EX_TOOLWINDOW, kCls, L"", WS_POPUP,
        0, 0, 1, 1, owner, nullptr, hInst, state);
}
}  // namespace

bool ShowNativeShellContextMenu(
    HWND owner,
    const std::wstring& currentDir,
    const std::vector<FinderItem>& selectedItems,
    POINT screenPt,
    bool* commandInvokedOut,
    bool* renameRequestedOut) {
    if (commandInvokedOut) *commandInvokedOut = false;
    if (renameRequestedOut) *renameRequestedOut = false;
    if (!owner || selectedItems.empty()) return false;

    ComPtr<IShellFolder> desktop;
    if (FAILED(SHGetDesktopFolder(&desktop)) || !desktop) return false;

    ComPtr<IShellFolder> parentFolder;
    std::vector<UniquePidl> ownedAbsPidls;
    std::vector<LPCITEMIDLIST> childPidls;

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
                childPidls.push_back(item.recyclePidl.Get());
            }
        }
    } else {
        for (const auto& item : selectedItems) {
            if (item.fullPath.empty()) continue;
            UniquePidl abs;
            if (FAILED(SHParseDisplayName(item.fullPath.c_str(), nullptr, abs.OutParam(), 0, nullptr)) ||
                !abs.Valid()) {
                continue;
            }
            PCUITEMID_CHILD relChild = nullptr;
            if (!parentFolder) {
                if (FAILED(SHBindToParent(abs.Get(), IID_PPV_ARGS(&parentFolder), &relChild)) ||
                    !parentFolder || !relChild) {
                    continue;
                }
            } else {
                relChild = ILFindLastID(abs.Get());
                if (!relChild) continue;
            }
            childPidls.push_back(relChild);
            ownedAbsPidls.push_back(std::move(abs));
        }
    }

    if (!parentFolder || childPidls.empty()) return false;

    ComPtr<IContextMenu> cm;
    if (FAILED(parentFolder->GetUIObjectOf(
            owner, static_cast<UINT>(childPidls.size()), childPidls.data(),
            IID_IContextMenu, nullptr, reinterpret_cast<void**>(cm.GetAddressOf()))) ||
        !cm) {
        return false;
    }

    HMENU hMenu = CreatePopupMenu();
    if (!hMenu) return false;

    UINT flags = CMF_NORMAL | CMF_EXPLORE;
    if (selectedItems.size() == 1 && IsRealDirectoryPath(currentDir)) {
        flags |= CMF_CANRENAME;
    }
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

    CtxMenuHostState hostState{cm2.Get(), cm3.Get()};
    HWND ctxHost = CreateEphemeralCtxHost(owner, &hostState);
    HWND menuTarget = ctxHost ? ctxHost : owner;

    SetForegroundWindow(menuTarget);
    UINT cmd = TrackPopupMenuEx(
        hMenu,
        TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_LEFTALIGN,
        screenPt.x,
        screenPt.y,
        menuTarget,
        nullptr);

    hostState.cm2 = nullptr;
    hostState.cm3 = nullptr;

    if (cmd >= 1 && cmd <= 0x7FFF) {
        WCHAR verbW[128]{};
        CHAR verbA[128]{};
        bool isRename = false;
        if (SUCCEEDED(cm->GetCommandString(cmd - 1, GCS_VERBW, nullptr,
                                         reinterpret_cast<LPSTR>(verbW), ARRAYSIZE(verbW))) &&
            _wcsicmp(verbW, L"rename") == 0) {
            isRename = true;
        } else if (SUCCEEDED(cm->GetCommandString(cmd - 1, GCS_VERBA, nullptr,
                                                  verbA, ARRAYSIZE(verbA))) &&
                   _stricmp(verbA, "rename") == 0) {
            isRename = true;
        }

        if (isRename && renameRequestedOut) {
            *renameRequestedOut = true;
        } else {
            if (commandInvokedOut) *commandInvokedOut = true;
            std::string ansiDir;
            if (IsRealDirectoryPath(currentDir)) {
                int n = WideCharToMultiByte(CP_ACP, 0, currentDir.c_str(), -1, nullptr, 0, nullptr, nullptr);
                if (n > 1) {
                    ansiDir.resize(static_cast<size_t>(n));
                    WideCharToMultiByte(CP_ACP, 0, currentDir.c_str(), -1, ansiDir.data(), n, nullptr, nullptr);
                }
            }

            CMINVOKECOMMANDINFOEX ici{};
            ici.cbSize = sizeof(ici);
            ici.fMask = CMIC_MASK_UNICODE | CMIC_MASK_PTINVOKE | CMIC_MASK_ASYNCOK;
            if ((GetKeyState(VK_CONTROL) & 0x8000) != 0) ici.fMask |= CMIC_MASK_CONTROL_DOWN;
            if ((GetKeyState(VK_SHIFT) & 0x8000) != 0) ici.fMask |= CMIC_MASK_SHIFT_DOWN;
            ici.hwnd = owner;
            ici.lpVerb = MAKEINTRESOURCEA(cmd - 1);
            ici.lpVerbW = MAKEINTRESOURCEW(cmd - 1);
            ici.nShow = SW_SHOWNORMAL;
            ici.ptInvoke = screenPt;
            if (!ansiDir.empty()) ici.lpDirectory = ansiDir.c_str();
            if (IsRealDirectoryPath(currentDir)) ici.lpDirectoryW = currentDir.c_str();
            cm->InvokeCommand(reinterpret_cast<CMINVOKECOMMANDINFO*>(&ici));
        }
    }

    if (ctxHost) DestroyWindow(ctxHost);
    DestroyMenu(hMenu);
    return true;
}

bool TestNativeShellContextMenu(const std::wstring& fullPath) {
    if (fullPath.empty()) return false;
    UniquePidl abs;
    if (FAILED(SHParseDisplayName(fullPath.c_str(), nullptr, abs.OutParam(), 0, nullptr)) ||
        !abs.Valid()) {
        return false;
    }
    ComPtr<IShellFolder> parentFolder;
    PCUITEMID_CHILD relChild = nullptr;
    if (FAILED(SHBindToParent(abs.Get(), IID_PPV_ARGS(&parentFolder), &relChild)) ||
        !parentFolder || !relChild) {
        return false;
    }
    ComPtr<IContextMenu> cm;
    LPCITEMIDLIST pidls[1] = {relChild};
    if (FAILED(parentFolder->GetUIObjectOf(nullptr, 1, pidls, IID_IContextMenu, nullptr,
                                           reinterpret_cast<void**>(cm.GetAddressOf()))) ||
        !cm) {
        return false;
    }
    HMENU hMenu = CreatePopupMenu();
    if (!hMenu) return false;
    HRESULT hr = cm->QueryContextMenu(hMenu, 0, 1, 0x7FFF, CMF_NORMAL | CMF_EXPLORE | CMF_CANRENAME);
    bool hasRename = false;
    if (SUCCEEDED(hr)) {
        int cnt = GetMenuItemCount(hMenu);
        for (int i = 0; i < cnt; i++) {
            UINT id = GetMenuItemID(hMenu, i);
            if (id < 1 || id > 0x7FFF) continue;
            WCHAR caption[128]{};
            if (GetMenuStringW(hMenu, i, caption, ARRAYSIZE(caption), MF_BYPOSITION) > 0 &&
                (wcsstr(caption, L"\u91cd\u547d\u540d") || wcsstr(caption, L"Rename"))) {
                WCHAR vw[64]{};
                if (SUCCEEDED(cm->GetCommandString(id - 1, GCS_VERBW, nullptr,
                                                 reinterpret_cast<LPSTR>(vw), ARRAYSIZE(vw))) &&
                    _wcsicmp(vw, L"rename") == 0) {
                    hasRename = true;
                    break;
                }
            }
        }
    }
    DestroyMenu(hMenu);
    return SUCCEEDED(hr) && hasRename;
}

bool OpenItemDefault(HWND owner, const FinderItem& item) {
    if (item.isRecycleItem) {
        if (item.fullPath.empty()) return false;
        return ShowNativeShellContextMenu(owner, kPathRecycleBin, {item}, POINT{0, 0}, nullptr);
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
