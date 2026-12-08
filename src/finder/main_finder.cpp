#include "finder_window.h"
#include "../mac_ui_theme.h"

#include <commctrl.h>
#include <ole2.h>
#include <shellapi.h>

#include <string>

namespace {

std::wstring UnquoteTrim(std::wstring s) {
    while (!s.empty() && (s.front() == L' ' || s.front() == L'\t' || s.front() == L'"')) {
        s.erase(s.begin());
    }
    while (!s.empty() && (s.back() == L' ' || s.back() == L'\t' || s.back() == L'"')) {
        s.pop_back();
    }
    return s;
}

void ParseInitialLaunchTarget(std::wstring& outDir, std::wstring& outSelectName) {
    outDir = finder::kPathThisPc;
    outSelectName.clear();

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return;

    std::wstring rawArg;
    for (int i = 1; i < argc; i++) {
        if (i > 1) rawArg.push_back(L' ');
        rawArg += argv[i];
    }
    // Re-check single argument when /select,path was passed split across argv
    std::wstring arg1 = (argc >= 2) ? argv[1] : L"";
    LocalFree(argv);

    if (arg1.empty()) return;

    // Handle /select,"path" or /select,path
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
    OleInitialize(nullptr);
    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_LISTVIEW_CLASSES | ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);
    macui::EnableMacDarkModeForApp();

    std::wstring initialDir;
    std::wstring selectName;
    ParseInitialLaunchTarget(initialDir, selectName);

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
