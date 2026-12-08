#include "finder_window.h"
#include "../mac_ui_theme.h"

#include <commctrl.h>
#include <ole2.h>
#include <psapi.h>
#include <shellapi.h>
#include <shlobj.h>

#include <cstdio>
#include <string>

namespace {

LONG WINAPI FinderCrashFilter(EXCEPTION_POINTERS* ep) {
    if (ep && ep->ExceptionRecord) {
        PWSTR local = nullptr;
        std::wstring logPath = L"finder_crash.log";
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local)) && local) {
            std::wstring dir = std::wstring(local) + L"\\MacIslandDock";
            CreateDirectoryW(dir.c_str(), nullptr);
            logPath = dir + L"\\finder_crash.log";
            CoTaskMemFree(local);
        }

        WCHAR modName[MAX_PATH] = L"<unknown>";
        uintptr_t rva = reinterpret_cast<uintptr_t>(ep->ExceptionRecord->ExceptionAddress);
        HMODULE hMod = nullptr;
        if (GetModuleHandleExW(
                GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                reinterpret_cast<PCWSTR>(ep->ExceptionRecord->ExceptionAddress),
                &hMod) &&
            hMod) {
            GetModuleFileNameW(hMod, modName, ARRAYSIZE(modName));
            rva -= reinterpret_cast<uintptr_t>(hMod);
        }

        FILE* fp = _wfopen(logPath.c_str(), L"a+, ccs=UTF-8");
        if (fp) {
            SYSTEMTIME st{};
            GetLocalTime(&st);
            fwprintf(fp, L"[%04u-%02u-%02u %02u:%02u:%02u.%03u] code=0x%08lX mod=%s +0x%llX\n",
                     st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
                     ep->ExceptionRecord->ExceptionCode, modName,
                     static_cast<unsigned long long>(rva));
            fclose(fp);
        }
    }
    return EXCEPTION_EXECUTE_HANDLER;
}

std::wstring UnquoteTrim(std::wstring s) {
    while (!s.empty() && (s.front() == L' ' || s.front() == L'\t' || s.front() == L'"')) {
        s.erase(s.begin());
    }
    while (!s.empty() && (s.back() == L' ' || s.back() == L'\t' || s.back() == L'"')) {
        s.pop_back();
    }
    return s;
}

void ParseInitialLaunchTarget(std::wstring& outDir, std::wstring& outSelectName,
                              std::wstring& testCtxPath) {
    outDir = finder::kPathThisPc;
    outSelectName.clear();
    testCtxPath.clear();

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return;

    if (argc >= 3 && _wcsicmp(argv[1], L"--test-ctxmenu") == 0) {
        testCtxPath = UnquoteTrim(argv[2]);
        LocalFree(argv);
        return;
    }

    std::wstring rawArg;
    for (int i = 1; i < argc; i++) {
        if (i > 1) rawArg.push_back(L' ');
        rawArg += argv[i];
    }
    std::wstring arg1 = (argc >= 2) ? argv[1] : L"";
    LocalFree(argv);

    if (arg1.empty()) return;

    std::wstring trimmed = UnquoteTrim(rawArg);
    if (_wcsnicmp(trimmed.c_str(), L"/select,", 8) == 0) {
        std::wstring target = UnquoteTrim(trimmed.substr(8));
        if (!target.empty()) {
            size_t sep = target.find_last_of(L"\\/");
            if (sep != std::wstring::npos) {
                outDir = (sep == 2 && target[1] == L':') ? target.substr(0, 3) : target.substr(0, sep);
                outSelectName = target.substr(sep + 1);
            }
        }
        return;
    }

    std::wstring single = UnquoteTrim(arg1);
    if (_wcsicmp(single.c_str(), L"shell:RecycleBinFolder") == 0) {
        outDir = finder::kPathRecycleBin;
        return;
    }
    if (_wcsicmp(single.c_str(), L"::{20D04FE0-3AEA-1069-A2D8-08002B30309D}") == 0) {
        outDir = finder::kPathThisPc;
        return;
    }

    DWORD attr = GetFileAttributesW(single.c_str());
    if (attr != INVALID_FILE_ATTRIBUTES) {
        if (attr & FILE_ATTRIBUTE_DIRECTORY) {
            outDir = single;
        } else {
            size_t sep = single.find_last_of(L"\\/");
            if (sep != std::wstring::npos) {
                outDir = (sep == 2 && single[1] == L':') ? single.substr(0, 3) : single.substr(0, sep);
                outSelectName = single.substr(sep + 1);
            }
        }
    }
}

}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    SetUnhandledExceptionFilter(FinderCrashFilter);
    OleInitialize(nullptr);
    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_LISTVIEW_CLASSES | ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);
    macui::EnableMacDarkModeForApp();

    std::wstring initialDir;
    std::wstring selectName;
    std::wstring testCtxPath;
    ParseInitialLaunchTarget(initialDir, selectName, testCtxPath);

    if (!testCtxPath.empty()) {
        bool ok = finder::TestNativeShellContextMenu(testCtxPath);
        OleUninitialize();
        return ok ? 0 : 2;
    }

    finder::MacFinderWindow win;
    if (!win.Create(initialDir, selectName)) {
        OleUninitialize();
        return 1;
    }

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (win.HandleAccelerator(msg)) {
            continue;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    OleUninitialize();
    return static_cast<int>(msg.wParam);
}
