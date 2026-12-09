#include "windhawk_shim.h"
#include "windhawk_api.h"

#include <shlobj.h>
#include <shlwapi.h>
#include <winhttp.h>
#include <cwchar>
#include <cstdio>
#include <string>
#include <vector>

namespace {

constexpr PCWSTR kRegBase = L"Software\\MacIslandDock";
constexpr PCWSTR kRegLocalStorage = L"Software\\MacIslandDock\\LocalStorage";
constexpr PCWSTR kRegSettings = L"Software\\MacIslandDock\\Settings";

constexpr PCWSTR kOldWhLocalStorage =
    L"SOFTWARE\\Windhawk\\Engine\\ModsWritable\\local@mac-island-dock\\LocalStorage";
constexpr PCWSTR kOldWhSettings =
    L"SOFTWARE\\Windhawk\\Engine\\Mods\\local@mac-island-dock\\Settings";
constexpr PCWSTR kOldWhIconPacksDir =
    L"C:\\ProgramData\\Windhawk\\Engine\\ModsWritable\\mod-storage\\local@mac-island-dock\\icon-packs";

SRWLOCK g_logLock = SRWLOCK_INIT;
bool g_logEnabled = false;
std::wstring g_appDataDir;
std::wstring g_storageDir;
std::wstring g_logPath;

void EnsureDirs() {
    if (!g_appDataDir.empty()) {
        return;
    }
    PWSTR localAppData = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &localAppData)) &&
        localAppData) {
        g_appDataDir = std::wstring(localAppData) + L"\\MacIslandDock";
        CoTaskMemFree(localAppData);
    } else {
        WCHAR buf[MAX_PATH]{};
        GetEnvironmentVariableW(L"LOCALAPPDATA", buf, ARRAYSIZE(buf));
        g_appDataDir = std::wstring(buf[0] ? buf : L".") + L"\\MacIslandDock";
    }
    g_storageDir = g_appDataDir + L"\\storage";
    g_logPath = g_appDataDir + L"\\island.log";
    SHCreateDirectoryExW(nullptr, g_storageDir.c_str(), nullptr);
}

void CopyRegistryTreeValues(HKEY srcRoot, PCWSTR srcSubkey, HKEY dstRoot, PCWSTR dstSubkey) {
    HKEY hSrc = nullptr;
    if (RegOpenKeyExW(srcRoot, srcSubkey, 0, KEY_READ | KEY_WOW64_64KEY, &hSrc) != ERROR_SUCCESS) {
        return;
    }
    HKEY hDst = nullptr;
    if (RegCreateKeyExW(dstRoot, dstSubkey, 0, nullptr, 0, KEY_WRITE, nullptr, &hDst, nullptr) == ERROR_SUCCESS) {
        DWORD maxNameLen = 0, maxDataLen = 0, valueCount = 0;
        if (RegQueryInfoKeyW(hSrc, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                             &valueCount, &maxNameLen, &maxDataLen, nullptr, nullptr) == ERROR_SUCCESS) {
            std::vector<WCHAR> nameBuf(maxNameLen + 2);
            std::vector<BYTE> dataBuf(maxDataLen + 4);
            for (DWORD i = 0; i < valueCount; i++) {
                DWORD nameLen = (DWORD)nameBuf.size();
                DWORD dataLen = (DWORD)dataBuf.size();
                DWORD type = 0;
                if (RegEnumValueW(hSrc, i, nameBuf.data(), &nameLen, nullptr, &type,
                                  dataBuf.data(), &dataLen) == ERROR_SUCCESS) {
                    RegSetValueExW(hDst, nameBuf.data(), 0, type, dataBuf.data(), dataLen);
                }
            }
        }
        RegCloseKey(hDst);
    }
    RegCloseKey(hSrc);
}

void CopyDirectoryRecursive(const std::wstring& srcDir, const std::wstring& dstDir) {
    if (GetFileAttributesW(srcDir.c_str()) == INVALID_FILE_ATTRIBUTES) {
        return;
    }
    SHCreateDirectoryExW(nullptr, dstDir.c_str(), nullptr);
    WIN32_FIND_DATAW fd{};
    HANDLE hFind = FindFirstFileW((srcDir + L"\\*").c_str(), &fd);
    if (hFind == INVALID_HANDLE_VALUE) {
        return;
    }
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) {
            continue;
        }
        std::wstring srcPath = srcDir + L"\\" + fd.cFileName;
        std::wstring dstPath = dstDir + L"\\" + fd.cFileName;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            CopyDirectoryRecursive(srcPath, dstPath);
        } else {
            CopyFileW(srcPath.c_str(), dstPath.c_str(), TRUE);
        }
    } while (FindNextFileW(hFind, &fd));
    FindClose(hFind);
}

void EnsureSettingDefaults() {
    if (WhShim_GetSettingInt(L"showIsland", -1) == -1) {
        WhShim_SetSettingInt(L"showIsland", 1);
    }
    WCHAR modeBuf[64]{};
    WhShim_GetSettingString(L"taskbarMode", modeBuf, ARRAYSIZE(modeBuf), L"");
    if (!modeBuf[0]) {
        WhShim_SetSettingString(L"taskbarMode", L"dock");
    }
    if (WhShim_GetSettingInt(L"hiding.autoHide", -1) == -1) {
        WhShim_SetSettingInt(L"hiding.autoHide", 1);
    }
    if (WhShim_GetSettingInt(L"dock.iconSize", -1) == -1) {
        WhShim_SetSettingInt(L"dock.iconSize", 44);
    }
    if (WhShim_GetSettingInt(L"dock.iconGap", -1) == -1) {
        WhShim_SetSettingInt(L"dock.iconGap", 10);
    }
    if (WhShim_GetSettingInt(L"dock.bottomGap", -1) == -1) {
        WhShim_SetSettingInt(L"dock.bottomGap", 2);
    }
    if (WhShim_GetSettingInt(L"dock.cornerRadius", -1) == -1) {
        WhShim_SetSettingInt(L"dock.cornerRadius", 22);
    }
    if (WhShim_GetSettingInt(L"dock.background", -1) == -1) {
        WhShim_SetSettingInt(L"dock.background", 1);
    }
    if (WhShim_GetSettingInt(L"dock.backgroundOpacity", -1) == -1) {
        WhShim_SetSettingInt(L"dock.backgroundOpacity", 50);
    }
    if (WhShim_GetSettingInt(L"dock.dotIndicator", -1) == -1) {
        WhShim_SetSettingInt(L"dock.dotIndicator", 1);
    }
    if (WhShim_GetSettingInt(L"dock.separator", -1) == -1) {
        WhShim_SetSettingInt(L"dock.separator", 1);
    }
    if (WhShim_GetSettingInt(L"icons.magnification", -1) == -1) {
        WhShim_SetSettingInt(L"icons.magnification", 125);
    }
    if (WhShim_GetSettingInt(L"icons.magnificationRange", -1) == -1) {
        WhShim_SetSettingInt(L"icons.magnificationRange", 150);
    }
    if (WhShim_GetSettingInt(L"icons.replaceStartButton", -1) == -1) {
        WhShim_SetSettingInt(L"icons.replaceStartButton", 1);
    }
    if (WhShim_GetSettingInt(L"hiding.fullscreenGuard", -1) == -1) {
        WhShim_SetSettingInt(L"hiding.fullscreenGuard", 1);
    }
    if (WhShim_GetSettingInt(L"hiding.hideDelay", -1) == -1) {
        WhShim_SetSettingInt(L"hiding.hideDelay", 400);
    }
    if (WhShim_GetSettingInt(L"hiding.showDuration", -1) == -1) {
        WhShim_SetSettingInt(L"hiding.showDuration", 260);
    }
    if (WhShim_GetSettingInt(L"hiding.hideDuration", -1) == -1) {
        WhShim_SetSettingInt(L"hiding.hideDuration", 220);
    }
    if (WhShim_GetSettingInt(L"dock.locked", -1) == -1) {
        WhShim_SetSettingInt(L"dock.locked", 0);
    }
    if (WhShim_GetSettingInt(L"dock.squircleIcons", -1) == -1) {
        WhShim_SetSettingInt(L"dock.squircleIcons", 1);
    }
}

struct UrlContentOwned {
    WH_URL_CONTENT pub;
    std::string payload;
};

}  // namespace

void WhShim_Init(bool enableLog) {
    g_logEnabled = enableLog;
    EnsureDirs();
}

void WhShim_MigrateFromWindhawkIfNeeded() {
    EnsureDirs();
    HKEY hBase = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRegBase, 0, nullptr, 0,
                          KEY_READ | KEY_WRITE, nullptr, &hBase, nullptr) != ERROR_SUCCESS) {
        return;
    }
    DWORD migrated = 0;
    DWORD sz = sizeof(migrated);
    if (RegGetValueW(hBase, nullptr, L"MigratedFromWindhawk", RRF_RT_REG_DWORD,
                     nullptr, &migrated, &sz) != ERROR_SUCCESS || migrated == 0) {
        CopyRegistryTreeValues(HKEY_LOCAL_MACHINE, kOldWhLocalStorage,
                               HKEY_CURRENT_USER, kRegLocalStorage);
        CopyRegistryTreeValues(HKEY_LOCAL_MACHINE, kOldWhSettings,
                               HKEY_CURRENT_USER, kRegSettings);
        CopyDirectoryRecursive(kOldWhIconPacksDir, g_storageDir + L"\\icon-packs");
        migrated = 1;
        RegSetValueExW(hBase, L"MigratedFromWindhawk", 0, REG_DWORD,
                       reinterpret_cast<const BYTE*>(&migrated), sizeof(migrated));
    }
    RegCloseKey(hBase);
    EnsureSettingDefaults();
}

void WhShim_Shutdown() {}

void WhShim_Log(int line, PCSTR function, PCWSTR format, ...) {
    if (!g_logEnabled || !format) {
        return;
    }
    EnsureDirs();
    WCHAR msg[1024]{};
    va_list args;
    va_start(args, format);
    _vsnwprintf_s(msg, ARRAYSIZE(msg), _TRUNCATE, format, args);
    va_end(args);

    SYSTEMTIME st{};
    GetLocalTime(&st);
    WCHAR full[1280]{};
    swprintf_s(full, L"%02u:%02u:%02u.%03u [%d:%S]: %s\r\n",
               st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
               line, function ? function : "", msg);

    AcquireSRWLockExclusive(&g_logLock);
    HANDLE hFile = CreateFileW(g_logPath.c_str(), FILE_APPEND_DATA,
                               FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                               OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile != INVALID_HANDLE_VALUE) {
        int utf8Len = WideCharToMultiByte(CP_UTF8, 0, full, -1, nullptr, 0, nullptr, nullptr);
        if (utf8Len > 1) {
            std::string utf8(utf8Len - 1, '\0');
            WideCharToMultiByte(CP_UTF8, 0, full, -1, utf8.data(), utf8Len - 1, nullptr, nullptr);
            DWORD written = 0;
            WriteFile(hFile, utf8.data(), (DWORD)utf8.size(), &written, nullptr);
        }
        CloseHandle(hFile);
    }
    ReleaseSRWLockExclusive(&g_logLock);
}

int WhShim_GetIntValue(PCWSTR valueName, int defaultValue) {
    if (!valueName) return defaultValue;
    DWORD val = 0;
    DWORD sz = sizeof(val);
    DWORD type = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, kRegLocalStorage, valueName,
                     RRF_RT_REG_DWORD | RRF_RT_REG_SZ, &type, &val, &sz) == ERROR_SUCCESS) {
        if (type == REG_DWORD) {
            return static_cast<int>(val);
        }
    }
    WCHAR strBuf[64]{};
    DWORD strSz = sizeof(strBuf);
    if (RegGetValueW(HKEY_CURRENT_USER, kRegLocalStorage, valueName,
                     RRF_RT_REG_SZ, nullptr, strBuf, &strSz) == ERROR_SUCCESS) {
        return _wtoi(strBuf);
    }
    return defaultValue;
}

BOOL WhShim_SetIntValue(PCWSTR valueName, int value) {
    if (!valueName) return FALSE;
    HKEY hKey = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRegLocalStorage, 0, nullptr, 0,
                          KEY_WRITE, nullptr, &hKey, nullptr) != ERROR_SUCCESS) {
        return FALSE;
    }
    DWORD dw = static_cast<DWORD>(value);
    LSTATUS st = RegSetValueExW(hKey, valueName, 0, REG_DWORD,
                                reinterpret_cast<const BYTE*>(&dw), sizeof(dw));
    RegCloseKey(hKey);
    return st == ERROR_SUCCESS;
}

size_t WhShim_GetStringValue(PCWSTR valueName, PWSTR stringBuffer, size_t bufferChars) {
    if (!stringBuffer || bufferChars == 0) return 0;
    stringBuffer[0] = L'\0';
    if (!valueName) return 0;

    DWORD bytes = static_cast<DWORD>(bufferChars * sizeof(WCHAR));
    DWORD type = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, kRegLocalStorage, valueName,
                     RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ, &type,
                     stringBuffer, &bytes) == ERROR_SUCCESS) {
        size_t len = wcslen(stringBuffer);
        return len < bufferChars ? len : 0;
    }
    stringBuffer[0] = L'\0';
    return 0;
}

BOOL WhShim_SetStringValue(PCWSTR valueName, PCWSTR value) {
    if (!valueName || !value) return FALSE;
    HKEY hKey = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRegLocalStorage, 0, nullptr, 0,
                          KEY_WRITE, nullptr, &hKey, nullptr) != ERROR_SUCCESS) {
        return FALSE;
    }
    DWORD bytes = static_cast<DWORD>((wcslen(value) + 1) * sizeof(WCHAR));
    LSTATUS st = RegSetValueExW(hKey, valueName, 0, REG_SZ,
                                reinterpret_cast<const BYTE*>(value), bytes);
    RegCloseKey(hKey);
    return st == ERROR_SUCCESS;
}

size_t WhShim_GetBinaryValue(PCWSTR valueName, void* buffer, size_t bufferSize) {
    if (!valueName || !buffer || bufferSize == 0) return 0;
    DWORD bytes = static_cast<DWORD>(bufferSize);
    if (RegGetValueW(HKEY_CURRENT_USER, kRegLocalStorage, valueName,
                     RRF_RT_REG_BINARY, nullptr, buffer, &bytes) == ERROR_SUCCESS) {
        return bytes;
    }
    return 0;
}

BOOL WhShim_SetBinaryValue(PCWSTR valueName, const void* buffer, size_t bufferSize) {
    if (!valueName || !buffer) return FALSE;
    HKEY hKey = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRegLocalStorage, 0, nullptr, 0,
                          KEY_WRITE, nullptr, &hKey, nullptr) != ERROR_SUCCESS) {
        return FALSE;
    }
    LSTATUS st = RegSetValueExW(hKey, valueName, 0, REG_BINARY,
                                reinterpret_cast<const BYTE*>(buffer),
                                static_cast<DWORD>(bufferSize));
    RegCloseKey(hKey);
    return st == ERROR_SUCCESS;
}

BOOL WhShim_DeleteValue(PCWSTR valueName) {
    if (!valueName) return FALSE;
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRegLocalStorage, 0, KEY_SET_VALUE, &hKey) != ERROR_SUCCESS) {
        return FALSE;
    }
    LSTATUS st = RegDeleteValueW(hKey, valueName);
    RegCloseKey(hKey);
    return st == ERROR_SUCCESS;
}

size_t WhShim_GetModStoragePath(PWSTR pathBuffer, size_t bufferChars) {
    if (!pathBuffer || bufferChars == 0) return 0;
    EnsureDirs();
    if (g_storageDir.size() + 1 > bufferChars) {
        pathBuffer[0] = L'\0';
        return 0;
    }
    wcscpy_s(pathBuffer, bufferChars, g_storageDir.c_str());
    return g_storageDir.size();
}

int WhShim_GetSettingInt(PCWSTR name, int fallback) {
    if (!name) return fallback;
    DWORD val = 0;
    DWORD sz = sizeof(val);
    if (RegGetValueW(HKEY_CURRENT_USER, kRegSettings, name,
                     RRF_RT_REG_DWORD, nullptr, &val, &sz) == ERROR_SUCCESS) {
        return static_cast<int>(val);
    }
    WCHAR sbuf[64]{};
    DWORD ssz = sizeof(sbuf);
    if (RegGetValueW(HKEY_CURRENT_USER, kRegSettings, name,
                     RRF_RT_REG_SZ, nullptr, sbuf, &ssz) == ERROR_SUCCESS) {
        return _wtoi(sbuf);
    }
    return fallback;
}

bool WhShim_SetSettingInt(PCWSTR name, int value) {
    if (!name) return false;
    HKEY hKey = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRegSettings, 0, nullptr, 0,
                          KEY_WRITE, nullptr, &hKey, nullptr) != ERROR_SUCCESS) {
        return false;
    }
    DWORD dw = static_cast<DWORD>(value);
    LSTATUS st = RegSetValueExW(hKey, name, 0, REG_DWORD,
                                reinterpret_cast<const BYTE*>(&dw), sizeof(dw));
    RegCloseKey(hKey);
    return st == ERROR_SUCCESS;
}

void WhShim_GetSettingString(PCWSTR name, PWSTR buf, size_t bufChars, PCWSTR fallback) {
    if (!buf || bufChars == 0) return;
    buf[0] = L'\0';
    if (name) {
        DWORD sz = static_cast<DWORD>(bufChars * sizeof(WCHAR));
        if (RegGetValueW(HKEY_CURRENT_USER, kRegSettings, name,
                         RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ, nullptr,
                         buf, &sz) == ERROR_SUCCESS) {
            return;
        }
    }
    if (fallback) {
        wcsncpy_s(buf, bufChars, fallback, _TRUNCATE);
    }
}

bool WhShim_SetSettingString(PCWSTR name, PCWSTR value) {
    if (!name || !value) return false;
    HKEY hKey = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRegSettings, 0, nullptr, 0,
                          KEY_WRITE, nullptr, &hKey, nullptr) != ERROR_SUCCESS) {
        return false;
    }
    DWORD bytes = static_cast<DWORD>((wcslen(value) + 1) * sizeof(WCHAR));
    LSTATUS st = RegSetValueExW(hKey, name, 0, REG_SZ,
                                reinterpret_cast<const BYTE*>(value), bytes);
    RegCloseKey(hKey);
    return st == ERROR_SUCCESS;
}

int WhShim_GetIntSetting(PCWSTR valueName, va_list args) {
    if (!valueName) return 0;
    WCHAR formatted[256]{};
    _vsnwprintf_s(formatted, ARRAYSIZE(formatted), _TRUNCATE, valueName, args);
    return WhShim_GetSettingInt(formatted, 0);
}

PCWSTR WhShim_GetStringSetting(PCWSTR valueName, va_list args) {
    WCHAR formatted[256]{};
    if (valueName) {
        _vsnwprintf_s(formatted, ARRAYSIZE(formatted), _TRUNCATE, valueName, args);
    }
    WCHAR val[2048]{};
    if (formatted[0]) {
        DWORD sz = sizeof(val);
        if (RegGetValueW(HKEY_CURRENT_USER, kRegSettings, formatted,
                         RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ, nullptr,
                         val, &sz) != ERROR_SUCCESS) {
            val[0] = L'\0';
        }
    }
    size_t len = wcslen(val);
    WCHAR* heapStr = new WCHAR[len + 1];
    memcpy(heapStr, val, (len + 1) * sizeof(WCHAR));
    return heapStr;
}

void WhShim_FreeStringSetting(PCWSTR string) {
    delete[] string;
}

const WH_URL_CONTENT* WhShim_GetUrlContent(PCWSTR url, const WH_GET_URL_CONTENT_OPTIONS* options) {
    if (!url) return nullptr;
    URL_COMPONENTS uc{sizeof(uc)};
    WCHAR host[256]{};
    WCHAR path[2048]{};
    uc.lpszHostName = host;
    uc.dwHostNameLength = ARRAYSIZE(host);
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = ARRAYSIZE(path);
    if (!WinHttpCrackUrl(url, 0, 0, &uc)) {
        return nullptr;
    }

    HINTERNET hSession = WinHttpOpen(L"MacIslandDock/3.4.1",
                                     WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                     WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) return nullptr;

    HINTERNET hConnect = WinHttpConnect(hSession, host, uc.nPort, 0);
    if (!hConnect) {
        WinHttpCloseHandle(hSession);
        return nullptr;
    }
    DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET hReq = WinHttpOpenRequest(hConnect, L"GET", path[0] ? path : L"/",
                                        nullptr, WINHTTP_NO_REFERER,
                                        WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (!hReq) {
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        return nullptr;
    }

    std::string body;
    DWORD statusCode = 0;
    BOOL ok = WinHttpSendRequest(hReq, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                 WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
              WinHttpReceiveResponse(hReq, nullptr);
    if (ok) {
        DWORD sz = sizeof(statusCode);
        WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            nullptr, &statusCode, &sz, nullptr);
        DWORD avail = 0;
        while (WinHttpQueryDataAvailable(hReq, &avail) && avail > 0) {
            size_t oldSz = body.size();
            body.resize(oldSz + avail);
            DWORD read = 0;
            if (!WinHttpReadData(hReq, body.data() + oldSz, avail, &read)) {
                ok = FALSE;
                break;
            }
            body.resize(oldSz + read);
        }
    }

    WinHttpCloseHandle(hReq);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);

    if (!ok) return nullptr;

    if (options && options->targetFilePath && options->targetFilePath[0]) {
        HANDLE hOut = CreateFileW(options->targetFilePath, GENERIC_WRITE, 0, nullptr,
                                  CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hOut == INVALID_HANDLE_VALUE) return nullptr;
        DWORD written = 0;
        WriteFile(hOut, body.data(), (DWORD)body.size(), &written, nullptr);
        CloseHandle(hOut);
        auto* owned = new UrlContentOwned{};
        owned->pub.data = nullptr;
        owned->pub.length = body.size();
        owned->pub.statusCode = static_cast<int>(statusCode);
        return &owned->pub;
    }

    auto* owned = new UrlContentOwned{};
    owned->payload = std::move(body);
    owned->pub.data = owned->payload.data();
    owned->pub.length = owned->payload.size();
    owned->pub.statusCode = static_cast<int>(statusCode);
    return &owned->pub;
}

void WhShim_FreeUrlContent(const WH_URL_CONTENT* content) {
    if (!content) return;
    auto* owned = reinterpret_cast<const UrlContentOwned*>(content);
    delete owned;
}
