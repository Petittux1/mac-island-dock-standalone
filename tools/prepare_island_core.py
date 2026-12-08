import os
import sys

SRC = (
    sys.argv[1]
    if len(sys.argv) > 1 and sys.argv[1].strip()
    else os.environ.get("MAC_ISLAND_SRC", r"C:\ProgramData\Windhawk\ModsSource\mac-island-dock.wh.cpp")
)
DST = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "build", "island_core_gen.cpp")

if not os.path.isfile(SRC):
    print(
        f"ERROR: Upstream source file not found: {SRC}\n"
        "Install caliberda's 'Mac Island & Dock' (v3.4.1) in Windhawk, or set MAC_ISLAND_SRC "
        "(or pass the path as argv[1]) to mac-island-dock.wh.cpp.",
        file=sys.stderr,
    )
    sys.exit(1)

os.makedirs(os.path.dirname(DST), exist_ok=True)

with open(SRC, "r", encoding="utf-8") as f:
    text = f.read()

def replace_exact(src_text, old, new, label):
    cnt = src_text.count(old)
    assert cnt == 1, f"[{label}] expected 1 occurrence, got {cnt}"
    return src_text.replace(old, new, 1)

# 1. Add WM_APP_TRIGGER_LAUNCHER after WM_APP_BADGES
text = replace_exact(
    text,
    "constexpr UINT WM_APP_BADGES = WM_APP + 51;",
    "constexpr UINT WM_APP_BADGES = WM_APP + 51;\nconstexpr UINT WM_APP_TRIGGER_LAUNCHER = WM_APP + 210;",
    "WM_APP_TRIGGER_LAUNCHER"
)

# 2. Reduce background polling timers
text = replace_exact(
    text,
    "constexpr UINT kMonitorCheckMs = 250;",
    "constexpr UINT kMonitorCheckMs = 1000;",
    "kMonitorCheckMs"
)
text = replace_exact(
    text,
    "constexpr UINT kPlaceRecheckMs = 400;",
    "constexpr UINT kPlaceRecheckMs = 1000;",
    "kPlaceRecheckMs"
)

# 3. Cap "screen" frame rate (limit == 0) at 60 FPS so 120/180 Hz screens don't burn DWM/CPU
text = replace_exact(
    text,
    "const int limit = g_frameRateLimit.load(std::memory_order_relaxed);\r\n"
    "    const double interval =\r\n"
    "        1.0 / (limit ? std::min((double)limit, timer.rate) : timer.rate);",
    "const int limit = g_frameRateLimit.load(std::memory_order_relaxed);\r\n"
    "    const double effectiveLimit = limit ? std::min((double)limit, timer.rate) : std::min(timer.rate, 60.0);\r\n"
    "    const double interval = 1.0 / std::max(15.0, effectiveLimit);",
    "WaitForAnimationFrame_FPSCap_CRLF"
) if "\r\n" in text else replace_exact(
    text,
    "const int limit = g_frameRateLimit.load(std::memory_order_relaxed);\n"
    "    const double interval =\n"
    "        1.0 / (limit ? std::min((double)limit, timer.rate) : timer.rate);",
    "const int limit = g_frameRateLimit.load(std::memory_order_relaxed);\n"
    "    const double effectiveLimit = limit ? std::min((double)limit, timer.rate) : std::min(timer.rate, 60.0);\n"
    "    const double interval = 1.0 / std::max(15.0, effectiveLimit);",
    "WaitForAnimationFrame_FPSCap_LF"
)

# 4. Suppress Windhawk taskbar symbols warning inside standalone mode
text = replace_exact(
    text,
    "void Island::CheckTaskbarNotices() {\n",
    "void Island::CheckTaskbarNotices() {\n    return;\n",
    "CheckTaskbarNotices_LF"
) if "\r\n" not in text else replace_exact(
    text,
    "void Island::CheckTaskbarNotices() {\r\n",
    "void Island::CheckTaskbarNotices() {\r\n    return;\r\n",
    "CheckTaskbarNotices_CRLF"
)

# 5. Handle WM_APP_TRIGGER_LAUNCHER in Island::WndProc
nl = "\r\n" if "\r\n" in text else "\n"

# 4b. Avoid 0.8s continuous 60 FPS morphing animation on every 1s usageCpu/RAM/GPU tick
old_usage_anim = (
    f"        m_usageFrom[i] = shown;{nl}"
    f"        m_usageTo[i] = values[i];{nl}"
    f"        m_usageChangedAt[i] = shown < 0 || values[i] < 0 ? 0 : now;{nl}"
    f"    }}{nl}"
    f"    if (changed) {{{nl}"
    f"        StartAnimating();{nl}"
    f"        Render();{nl}"
    f"    }}"
)
new_usage_anim = (
    f"        m_usageFrom[i] = values[i];{nl}"
    f"        m_usageTo[i] = values[i];{nl}"
    f"        m_usageChangedAt[i] = 0;{nl}"
    f"    }}{nl}"
    f"    if (changed) {{{nl}"
    f"        Render();{nl}"
    f"    }}"
)
text = replace_exact(text, old_usage_anim, new_usage_anim, "OnUsage_NoContinuousAnim")

text = replace_exact(
    text,
    f"        case WM_APP_BADGES: {{{nl}",
    f"        case WM_APP_TRIGGER_LAUNCHER: {{{nl}"
    f"            if (m_minimized) {{{nl}"
    f"                SetMinimized(false);{nl}"
    f"            }}{nl}"
    f"            HideGearBubble();{nl}"
    f"            TogglePanel(m_launcherPanel, IslandItem::Launcher);{nl}"
    f"            return 0;{nl}"
    f"        }}{nl}{nl}"
    f"        case WM_APP_BADGES: {{{nl}",
    "WM_APP_TRIGGER_LAUNCHER_handler"
)

# 6. Force IsExplorerProcess() to return false & route taskbar/tray IPC to our own Shell_TrayWnd
old_is_exp = (
    f"bool IsExplorerProcess() {{{nl}"
    f"    WCHAR path[MAX_PATH];{nl}"
    f"    const DWORD length = GetModuleFileName(nullptr, path, ARRAYSIZE(path));{nl}"
    f"    if (!length || length == ARRAYSIZE(path)) {{{nl}"
    f"        return false;{nl}"
    f"    }}{nl}"
    f"    PCWSTR name = wcsrchr(path, L'\\\\');{nl}"
    f"    return _wcsicmp(name ? name + 1 : path, L\"explorer.exe\") == 0;{nl}"
    f"}}"
)
text = replace_exact(text, old_is_exp, f"bool IsExplorerProcess() {{{nl}    return false;{nl}}}", "IsExplorerProcess")

old_find_tb = (
    f"HWND FindTaskbarWnd() {{{nl}"
    f"    return FindWindow(L\"Shell_TrayWnd\", nullptr);{nl}"
    f"}}"
)
new_find_tb = (
    f"HWND FindTaskbarWnd() {{{nl}"
    f"    if (HWND own = OwnTaskbarWnd()) return own;{nl}"
    f"    return FindWindow(L\"Shell_TrayWnd\", nullptr);{nl}"
    f"}}"
)
text = replace_exact(text, old_find_tb, new_find_tb, "FindTaskbarWnd_PreferOwn")

text = replace_exact(
    text,
    f"    if (changed && !g_trayIconsSendPending.exchange(true)) {{{nl}"
    f"        if (HWND taskbar = FindWindow(L\"Shell_TrayWnd\", nullptr)) {{",
    f"    if (changed && !g_trayIconsSendPending.exchange(true)) {{{nl}"
    f"        if (HWND taskbar = OwnTaskbarWnd()) {{",
    "OnTrayNotify_UseOwnTaskbarWnd"
)

text = replace_exact(
    text,
    "    SendIpc(island, OwnTaskbarWnd(), kIpcTrayIcons,",
    "    HWND fromTray = OwnTaskbarWnd(); if (!fromTray) fromTray = FindTaskbarWnd(); SendIpc(island, fromTray, kIpcTrayIcons,",
    "SendTrayIcons_FallbackSender"
)

# 6b. Add File Explorer, Power actions (Sign out / Restart / Shutdown), and Run as Admin to Island App Launcher
old_start_launcher = (
    f"bool StartLauncherApp(const LauncherApp& app) {{{nl}"
    f"    const std::wstring target = L\"shell:AppsFolder\\\\\" + app.id;{nl}"
    f"    static const bool elevated = ProcessElevated(GetCurrentProcessId());{nl}"
    f"    if (elevated) {{{nl}"
    f"        return ShellExecuteAsUser(target);{nl}"
    f"    }}{nl}"
    f"    UserCommand command;{nl}"
    f"    command.target = target;{nl}"
    f"    return RunUserCommand(command);{nl}"
    f"}}"
)
new_start_launcher = (
    f"struct LauncherNormalArgs {{{nl}"
    f"    std::wstring file;{nl}"
    f"    std::wstring appsTarget;{nl}"
    f"}};{nl}{nl}"
    f"DWORD WINAPI RunNormalThreadProc(LPVOID param) {{{nl}"
    f"    std::unique_ptr<LauncherNormalArgs> a(static_cast<LauncherNormalArgs*>(param));{nl}"
    f"    if (!a) return 0;{nl}"
    f"    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);{nl}"
    f"    static const bool elevated = ProcessElevated(GetCurrentProcessId());{nl}"
    f"    bool ok = false;{nl}"
    f"    if (elevated) {{{nl}"
    f"        ok = ShellExecuteAsUser(a->appsTarget);{nl}"
    f"    }}{nl}"
    f"    if (!ok && !a->file.empty()) {{{nl}"
    f"        SHELLEXECUTEINFOW sei{{sizeof(sei)}};{nl}"
    f"        sei.lpVerb = L\"open\";{nl}"
    f"        sei.lpFile = a->file.c_str();{nl}"
    f"        sei.nShow = SW_SHOWNORMAL;{nl}"
    f"        ok = ShellExecuteExW(&sei) != FALSE;{nl}"
    f"    }}{nl}"
    f"    if (!ok && !a->appsTarget.empty()) {{{nl}"
    f"        SHELLEXECUTEINFOW sei{{sizeof(sei)}};{nl}"
    f"        sei.lpVerb = L\"open\";{nl}"
    f"        sei.lpFile = a->appsTarget.c_str();{nl}"
    f"        sei.nShow = SW_SHOWNORMAL;{nl}"
    f"        ShellExecuteExW(&sei);{nl}"
    f"    }}{nl}"
    f"    if (SUCCEEDED(com)) CoUninitialize();{nl}"
    f"    return 0;{nl}"
    f"}}{nl}{nl}"
    f"bool StartLauncherApp(const LauncherApp& app) {{{nl}"
    f"    auto* args = new LauncherNormalArgs{{app.file, L\"shell:AppsFolder\\\\\" + app.id}};{nl}"
    f"    HANDLE th = CreateThread(nullptr, 0, RunNormalThreadProc, args, 0, nullptr);{nl}"
    f"    if (!th) {{ delete args; return false; }}{nl}"
    f"    CloseHandle(th);{nl}"
    f"    return true;{nl}"
    f"}}"
) + nl + nl + (
    f"DWORD WINAPI RunAsAdminThreadProc(LPVOID param) {{{nl}"
    f"    std::unique_ptr<std::wstring> target(static_cast<std::wstring*>(param));{nl}"
    f"    if (!target || target->empty()) return 0;{nl}"
    f"    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);{nl}"
    f"    SHELLEXECUTEINFOW sei{{sizeof(sei)}};{nl}"
    f"    sei.lpVerb = L\"runas\";{nl}"
    f"    sei.lpFile = target->c_str();{nl}"
    f"    sei.nShow = SW_SHOWNORMAL;{nl}"
    f"    ShellExecuteExW(&sei);{nl}"
    f"    if (SUCCEEDED(com)) CoUninitialize();{nl}"
    f"    return 0;{nl}"
    f"}}"
    f"{nl}{nl}"
    f"bool StartLauncherAppAsAdmin(const LauncherApp& app) {{{nl}"
    f"    std::wstring target = !app.file.empty() ? app.file : (L\"shell:AppsFolder\\\\\" + app.id);{nl}"
    f"    if (target.empty()) return false;{nl}"
    f"    auto* copy = new std::wstring(std::move(target));{nl}"
    f"    HANDLE th = CreateThread(nullptr, 0, RunAsAdminThreadProc, copy, 0, nullptr);{nl}"
    f"    if (!th) {{ delete copy; return false; }}{nl}"
    f"    CloseHandle(th);{nl}"
    f"    return true;{nl}"
    f"}}"
    f"{nl}{nl}"
    f"void LauncherOpenExplorer() {{{nl}"
    f"    WCHAR mod[MAX_PATH]{{}};{nl}"
    f"    if (GetModuleFileNameW(nullptr, mod, ARRAYSIZE(mod)) > 0) {{{nl}"
    f"        if (WCHAR* slash = wcsrchr(mod, L'\\\\')) {{{nl}"
    f"            *(slash + 1) = L'\\0';{nl}"
    f"            std::wstring cand = std::wstring(mod) + L\"MacFinder.exe\";{nl}"
    f"            if (GetFileAttributesW(cand.c_str()) != INVALID_FILE_ATTRIBUTES) {{{nl}"
    f"                ShellExecuteW(nullptr, L\"open\", cand.c_str(), nullptr, nullptr, SW_SHOWNORMAL);{nl}"
    f"                return;{nl}"
    f"            }}{nl}"
    f"        }}{nl}"
    f"    }}{nl}"
    f"    ShellExecuteW(nullptr, L\"open\", L\"explorer.exe\", nullptr, nullptr, SW_SHOWNORMAL);{nl}"
    f"}}"
    f"{nl}{nl}"
    f"void LauncherOpenSettings() {{{nl}"
    f"    ShellExecuteW(nullptr, L\"open\", L\"ms-settings:\", nullptr, nullptr, SW_SHOWNORMAL);{nl}"
    f"}}"
    f"{nl}{nl}"
    f"void LauncherPowerAction(int kind) {{{nl}"
    f"    if (kind == 0) {{{nl}"
    f"        ExitWindowsEx(EWX_LOGOFF, 0);{nl}"
    f"        return;{nl}"
    f"    }}{nl}"
    f"    if (kind == 3) {{{nl}"
    f"        if (HMODULE pm = LoadLibraryW(L\"powrprof.dll\")) {{{nl}"
    f"            using SetSuspendState_t = BOOLEAN(WINAPI*)(BOOLEAN, BOOLEAN, BOOLEAN);{nl}"
    f"            auto fn = reinterpret_cast<SetSuspendState_t>(GetProcAddress(pm, \"SetSuspendState\"));{nl}"
    f"            if (fn) fn(FALSE, FALSE, FALSE);{nl}"
    f"            FreeLibrary(pm);{nl}"
    f"        }}{nl}"
    f"        return;{nl}"
    f"    }}{nl}"
    f"    WCHAR cmd[64];{nl}"
    f"    wcscpy_s(cmd, kind == 1 ? L\"shutdown.exe /r /t 0\" : L\"shutdown.exe /s /t 0\");{nl}"
    f"    STARTUPINFOW si{{sizeof(si)}};{nl}"
    f"    PROCESS_INFORMATION pi{{}};{nl}"
    f"    if (CreateProcessW(nullptr, cmd, nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {{{nl}"
    f"        CloseHandle(pi.hProcess);{nl}"
    f"        CloseHandle(pi.hThread);{nl}"
    f"    }}{nl}"
    f"}}"
)
text = replace_exact(text, old_start_launcher, new_start_launcher, "Launcher_AdminAndPowerHelpers")

old_mouseup = (
    f"    bool OnMouseUp(POINT pt) override {{{nl}"
    f"        const Hit hit = HitTest(pt);{nl}"
    f"        if (hit.entry < 0) {{{nl}"
    f"            return false;{nl}"
    f"        }}{nl}"
    f"        const LauncherApp app = m_apps[m_shown[hit.entry]];{nl}"
    f"        if (hit.part == Part::Star) {{{nl}"
    f"            ToggleFavorite(app.id);{nl}"
    f"        }} else if (hit.part == Part::Folder) {{{nl}"
    f"            // (Its program shown selected in Explorer.){nl}"
    f"            if (ShowFileInExplorer(app.file)) {{{nl}"
    f"                Close();{nl}"
    f"            }}{nl}"
    f"        }} else {{{nl}"
    f"            Open(hit.entry);{nl}"
    f"        }}{nl}"
    f"        return true;{nl}"
    f"    }}"
)
new_mouseup = (
    f"    bool OnMouseUp(POINT pt) override {{{nl}"
    f"        const Hit hit = HitTest(pt);{nl}"
    f"        if (hit.part == Part::Explorer) {{{nl}"
    f"            LauncherOpenExplorer();{nl}"
    f"            Close();{nl}"
    f"            return true;{nl}"
    f"        }}{nl}"
    f"        if (hit.part == Part::Settings) {{{nl}"
    f"            LauncherOpenSettings();{nl}"
    f"            Close();{nl}"
    f"            return true;{nl}"
    f"        }}{nl}"
    f"        if (hit.part == Part::Logoff || hit.part == Part::Restart || hit.part == Part::Shutdown || hit.part == Part::Sleep) {{{nl}"
    f"            const int kind = hit.part == Part::Logoff ? 0 : (hit.part == Part::Restart ? 1 : (hit.part == Part::Sleep ? 3 : 2));{nl}"
    f"            Close();{nl}"
    f"            LauncherPowerAction(kind);{nl}"
    f"            return true;{nl}"
    f"        }}{nl}"
    f"        if (hit.entry < 0) {{{nl}"
    f"            return false;{nl}"
    f"        }}{nl}"
    f"        const LauncherApp app = m_apps[m_shown[hit.entry]];{nl}"
    f"        if (hit.part == Part::Star) {{{nl}"
    f"            ToggleFavorite(app.id);{nl}"
    f"        }} else if (hit.part == Part::Folder) {{{nl}"
    f"            if (ShowFileInExplorer(app.file)) {{{nl}"
    f"                Close();{nl}"
    f"            }}{nl}"
    f"        }} else if (hit.part == Part::Admin) {{{nl}"
    f"            OpenAsAdmin(hit.entry);{nl}"
    f"        }} else {{{nl}"
    f"            Open(hit.entry);{nl}"
    f"        }}{nl}"
    f"        return true;{nl}"
    f"    }}"
)
text = replace_exact(text, old_mouseup, new_mouseup, "Launcher_OnMouseUp")

old_onkey_end = (
    f"        const std::wstring before = m_query;{nl}"
    f"        const bool taken = EditTextKey(m_query, m_queryEdit, key);{nl}"
    f"        if (taken && m_query != before) {{{nl}"
    f"            Filter(false);{nl}"
    f"        }}{nl}"
    f"        return taken;{nl}"
    f"    }}{nl}"
    f"    bool OnChar(WCHAR c) override {{{nl}"
    f"        if (c == L'\\r' || c == 0x0A) {{{nl}"
    f"            Open(m_selected);{nl}"
    f"            return true;{nl}"
    f"        }}"
)
new_onkey_end = (
    f"        if (key == VK_RETURN && (GetKeyState(VK_CONTROL) < 0) && (GetKeyState(VK_SHIFT) < 0)) {{{nl}"
    f"            OpenAsAdmin(m_selected);{nl}"
    f"            return true;{nl}"
    f"        }}{nl}"
    f"        const std::wstring before = m_query;{nl}"
    f"        const bool taken = EditTextKey(m_query, m_queryEdit, key);{nl}"
    f"        if (taken && m_query != before) {{{nl}"
    f"            Filter(false);{nl}"
    f"        }}{nl}"
    f"        return taken;{nl}"
    f"    }}{nl}"
    f"    bool OnChar(WCHAR c) override {{{nl}"
    f"        if (c == L'\\r' || c == 0x0A) {{{nl}"
    f"            if ((GetKeyState(VK_CONTROL) < 0) && (GetKeyState(VK_SHIFT) < 0)) {{{nl}"
    f"                OpenAsAdmin(m_selected);{nl}"
    f"            }} else {{{nl}"
    f"                Open(m_selected);{nl}"
    f"            }}{nl}"
    f"            return true;{nl}"
    f"        }}"
)
text = replace_exact(text, old_onkey_end, new_onkey_end, "Launcher_CtrlShiftEnterAdmin")

old_part_row = (
    f"    enum class Part {{ None, Row, Star, Folder }};{nl}"
    f"    struct Hit {{{nl}"
    f"        Part part = Part::None;{nl}"
    f"        int entry = -1;{nl}"
    f"        bool operator==(const Hit&) const = default;{nl}"
    f"    }};{nl}"
    f"    struct Row {{{nl}"
    f"        // Its place in m_shown.{nl}"
    f"        int entry;{nl}"
    f"        D2D1_RECT_F rect;{nl}"
    f"        D2D1_RECT_F star;{nl}"
    f"        D2D1_RECT_F folder;{nl}"
    f"    }};"
)
new_part_row = (
    f"    enum class Part {{ None, Row, Star, Folder, Admin, Explorer, Settings, Sleep, Logoff, Restart, Shutdown }};{nl}"
    f"    struct Hit {{{nl}"
    f"        Part part = Part::None;{nl}"
    f"        int entry = -1;{nl}"
    f"        bool operator==(const Hit&) const = default;{nl}"
    f"    }};{nl}"
    f"    struct Row {{{nl}"
    f"        // Its place in m_shown.{nl}"
    f"        int entry;{nl}"
    f"        D2D1_RECT_F rect;{nl}"
    f"        D2D1_RECT_F star;{nl}"
    f"        D2D1_RECT_F folder;{nl}"
    f"        D2D1_RECT_F admin;{nl}"
    f"    }};"
)
text = replace_exact(text, old_part_row, new_part_row, "Launcher_PartAndRow")

old_open = (
    f"    void Open(int entry) {{{nl}"
    f"        if (entry < 0 || entry >= (int)m_shown.size()) {{{nl}"
    f"            return;{nl}"
    f"        }}{nl}"
    f"        if (StartLauncherApp(m_apps[m_shown[entry]])) {{{nl}"
    f"            Close();{nl}"
    f"        }} else {{{nl}"
    f"            IslandLog(L\"An app of the launcher couldn't start\");{nl}"
    f"        }}{nl}"
    f"    }}"
)
new_open = old_open + nl + (
    f"    void OpenAsAdmin(int entry) {{{nl}"
    f"        if (entry < 0 || entry >= (int)m_shown.size()) {{{nl}"
    f"            return;{nl}"
    f"        }}{nl}"
    f"        if (StartLauncherAppAsAdmin(m_apps[m_shown[entry]])) {{{nl}"
    f"            Close();{nl}"
    f"        }}{nl}"
    f"    }}"
)
text = replace_exact(text, old_open, new_open, "Launcher_OpenAsAdmin")

old_layout = (
    f"            const D2D1_RECT_F folder{{star.left - gap - button, star.top,{nl}"
    f"                                     star.left - gap, star.bottom}};{nl}"
    f"            m_rows.push_back({{(int)i, rect, star, folder}});{nl}"
    f"            listY += rowHeight;{nl}"
    f"        }}{nl}"
    f"        // (As tall whatever is typed, so the panel doesn't jump while{nl}"
    f"        // typing; up to the room the screen has.){nl}"
    f"        const float room ={nl}"
    f"            std::max(std::round(160 * s),{nl}"
    f"                     std::min(std::round(440 * s),{nl}"
    f"                              ListMaxHeight() - y - padding));{nl}"
    f"        m_listViewport = {{0, y, width, y + room}};{nl}"
    f"        m_scroll.SetSizes(room, listY);{nl}"
    f"        m_size = {{(LONG)width,{nl}"
    f"                  (LONG)std::ceil(m_listViewport.bottom + padding)}};{nl}"
    f"    }}{nl}{nl}"
    f"    Hit HitTest(POINT pt) const {{{nl}"
    f"        POINT inList;{nl}"
    f"        if (!ListPoint(pt, &inList)) {{{nl}"
    f"            return {{}};{nl}"
    f"        }}{nl}"
    f"        for (const auto& row : m_rows) {{{nl}"
    f"            if (!PointInRect(inList, row.rect)) {{{nl}"
    f"                continue;{nl}"
    f"            }}{nl}"
    f"            if (PointInRect(inList, row.star)) {{{nl}"
    f"                return {{Part::Star, row.entry}};{nl}"
    f"            }}{nl}"
    f"            if (!m_apps[m_shown[row.entry]].file.empty() &&{nl}"
    f"                PointInRect(inList, row.folder)) {{{nl}"
    f"                return {{Part::Folder, row.entry}};{nl}"
    f"            }}{nl}"
    f"            return {{Part::Row, row.entry}};{nl}"
    f"        }}{nl}"
    f"        return {{}};{nl}"
    f"    }}"
)
new_layout = (
    f"            const D2D1_RECT_F folder{{star.left - gap - button, star.top,{nl}"
    f"                                     star.left - gap, star.bottom}};{nl}"
    f"            const float adminRight = (!m_apps[m_shown[i]].file.empty() ? folder.left : star.left) - gap;{nl}"
    f"            const D2D1_RECT_F admin{{adminRight - button, star.top, adminRight, star.bottom}};{nl}"
    f"            m_rows.push_back({{(int)i, rect, star, folder, admin}});{nl}"
    f"            listY += rowHeight;{nl}"
    f"        }}{nl}"
    f"        const float footerH = std::round(40 * s);{nl}"
    f"        const float room ={nl}"
    f"            std::max(std::round(160 * s),{nl}"
    f"                     std::min(std::round(440 * s),{nl}"
    f"                              ListMaxHeight() - y - padding - footerH));{nl}"
    f"        m_listViewport = {{0, y, width, y + room}};{nl}"
    f"        m_scroll.SetSizes(room, listY);{nl}"
    f"        m_footerTop = m_listViewport.bottom + std::round(6 * s);{nl}"
    f"        const float btnSq = std::round(28 * s);{nl}"
    f"        const float btnTop = m_footerTop + std::round(6 * s);{nl}"
    f"        const float fgap = std::round(4 * s);{nl}"
    f"        m_btnExplorer = {{padding, btnTop, padding + std::round(82 * s), btnTop + btnSq}};{nl}"
    f"        m_btnSettings = {{m_btnExplorer.right + fgap, btnTop, m_btnExplorer.right + fgap + btnSq, btnTop + btnSq}};{nl}"
    f"        m_btnShutdown = {{width - padding - btnSq, btnTop, width - padding, btnTop + btnSq}};{nl}"
    f"        m_btnRestart = {{m_btnShutdown.left - fgap - btnSq, btnTop, m_btnShutdown.left - fgap, btnTop + btnSq}};{nl}"
    f"        m_btnLogoff = {{m_btnRestart.left - fgap - btnSq, btnTop, m_btnRestart.left - fgap, btnTop + btnSq}};{nl}"
    f"        m_btnSleep = {{m_btnLogoff.left - fgap - btnSq, btnTop, m_btnLogoff.left - fgap, btnTop + btnSq}};{nl}"
    f"        m_size = {{(LONG)width,{nl}"
    f"                  (LONG)std::ceil(m_footerTop + footerH)}};{nl}"
    f"    }}{nl}{nl}"
    f"    Hit HitTest(POINT pt) const {{{nl}"
    f"        if (PointInRect(pt, m_btnExplorer)) return {{Part::Explorer, -1}};{nl}"
    f"        if (PointInRect(pt, m_btnSettings)) return {{Part::Settings, -1}};{nl}"
    f"        if (PointInRect(pt, m_btnSleep)) return {{Part::Sleep, -1}};{nl}"
    f"        if (PointInRect(pt, m_btnLogoff)) return {{Part::Logoff, -1}};{nl}"
    f"        if (PointInRect(pt, m_btnRestart)) return {{Part::Restart, -1}};{nl}"
    f"        if (PointInRect(pt, m_btnShutdown)) return {{Part::Shutdown, -1}};{nl}"
    f"        POINT inList;{nl}"
    f"        if (!ListPoint(pt, &inList)) {{{nl}"
    f"            return {{}};{nl}"
    f"        }}{nl}"
    f"        for (const auto& row : m_rows) {{{nl}"
    f"            if (!PointInRect(inList, row.rect)) {{{nl}"
    f"                continue;{nl}"
    f"            }}{nl}"
    f"            if (PointInRect(inList, row.star)) {{{nl}"
    f"                return {{Part::Star, row.entry}};{nl}"
    f"            }}{nl}"
    f"            if (!m_apps[m_shown[row.entry]].file.empty() &&{nl}"
    f"                PointInRect(inList, row.folder)) {{{nl}"
    f"                return {{Part::Folder, row.entry}};{nl}"
    f"            }}{nl}"
    f"            if (PointInRect(inList, row.admin)) {{{nl}"
    f"                return {{Part::Admin, row.entry}};{nl}"
    f"            }}{nl}"
    f"            return {{Part::Row, row.entry}};{nl}"
    f"        }}{nl}"
    f"        return {{}};{nl}"
    f"    }}"
)
text = replace_exact(text, old_layout, new_layout, "Launcher_LayoutAndHitTest")

old_fields = f"    std::vector<std::pair<D2D1_RECT_F, bool>> m_headers;{nl}}};"
new_fields = (
    f"    std::vector<std::pair<D2D1_RECT_F, bool>> m_headers;{nl}"
    f"    float m_footerTop = 0;{nl}"
    f"    D2D1_RECT_F m_btnExplorer{{}}, m_btnSettings{{}}, m_btnSleep{{}}, m_btnLogoff{{}}, m_btnRestart{{}}, m_btnShutdown{{}};{nl}"
    f"}};"
)
text = replace_exact(text, old_fields, new_fields, "Launcher_FooterFields")

old_draw_row_end = (
    f"        const bool favorite = IsFavorite(app.id);{nl}"
    f"        const bool folder = hover && !app.file.empty();{nl}"
    f"        const float textRight ={nl}"
    f"            (folder              ? row.folder.left{nl}"
    f"             : hover || favorite ? row.star.left{nl}"
    f"                                 : row.rect.right - std::round(4 * s)) -{nl}"
    f"            std::round(4 * s);{nl}"
    f"        brush->SetColor(Fg(0.95f));{nl}"
    f"        target->DrawText(app.name.c_str(), (UINT32)app.name.size(),{nl}"
    f"                         m_textFormat.get(),{nl}"
    f"                         {{icon.right + std::round(10 * s),{nl}"
    f"                          middle - std::round(9 * s), textRight,{nl}"
    f"                          middle + std::round(10 * s)}},{nl}"
    f"                         brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);{nl}"
    f"        // Its star (lit in the accent color while it's a favorite), and a{nl}"
    f"        // shortcut's folder button.{nl}"
    f"        if (hover || favorite) {{{nl}"
    f"            const WCHAR star = favorite ? (WCHAR)0xE735 : (WCHAR)0xE734;{nl}"
    f"            brush->SetColor(favorite ? Accent(0.95f){nl}"
    f"                            : hover && m_hover.part == Part::Star{nl}"
    f"                                ? Fg(0.95f){nl}"
    f"                                : Fg(0.5f));{nl}"
    f"            DrawGlyph(target, &star, 1, m_iconFormat.get(), row.star, brush);{nl}"
    f"        }}{nl}"
    f"        if (folder) {{{nl}"
    f"            DrawIconButton(target, brush, row.folder, kGlyphFolderOpen,{nl}"
    f"                           m_hover.part == Part::Folder);{nl}"
    f"        }}{nl}"
    f"    }}{nl}"
    f"    EndScrollArea(target);{nl}"
    f"    DrawScrollBar(target, brush, m_listViewport, m_scroll);{nl}"
    f"}}"
)
new_draw_row_end = (
    f"        const bool favorite = IsFavorite(app.id);{nl}"
    f"        const bool folder = hover && !app.file.empty();{nl}"
    f"        const float textRight ={nl}"
    f"            (hover ? row.admin.left{nl}"
    f"                   : (favorite ? row.star.left : row.rect.right - std::round(4 * s))) -{nl}"
    f"            std::round(4 * s);{nl}"
    f"        brush->SetColor(Fg(0.95f));{nl}"
    f"        target->DrawText(app.name.c_str(), (UINT32)app.name.size(),{nl}"
    f"                         m_textFormat.get(),{nl}"
    f"                         {{icon.right + std::round(10 * s),{nl}"
    f"                          middle - std::round(9 * s), textRight,{nl}"
    f"                          middle + std::round(10 * s)}},{nl}"
    f"                         brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);{nl}"
    f"        if (hover || favorite) {{{nl}"
    f"            const WCHAR star = favorite ? (WCHAR)0xE735 : (WCHAR)0xE734;{nl}"
    f"            brush->SetColor(favorite ? Accent(0.95f){nl}"
    f"                            : hover && m_hover.part == Part::Star{nl}"
    f"                                ? Fg(0.95f){nl}"
    f"                                : Fg(0.5f));{nl}"
    f"            DrawGlyph(target, &star, 1, m_iconFormat.get(), row.star, brush);{nl}"
    f"        }}{nl}"
    f"        if (folder) {{{nl}"
    f"            DrawIconButton(target, brush, row.folder, kGlyphFolderOpen,{nl}"
    f"                           m_hover.part == Part::Folder);{nl}"
    f"        }}{nl}"
    f"        if (hover) {{{nl}"
    f"            DrawIconButton(target, brush, row.admin, (WCHAR)0xEA18,{nl}"
    f"                           m_hover.part == Part::Admin);{nl}"
    f"        }}{nl}"
    f"    }}{nl}"
    f"    EndScrollArea(target);{nl}"
    f"    DrawScrollBar(target, brush, m_listViewport, m_scroll);{nl}"
    f"    // Footer: File Explorer on left, Sign Out / Restart / Shutdown on right{nl}"
    f"    const float pad = std::round(12 * s);{nl}"
    f"    const float fw = std::round(kLauncherWidth * s);{nl}"
    f"    brush->SetColor(Fg(0.10f));{nl}"
    f"    target->FillRectangle({{pad, m_footerTop, fw - pad, m_footerTop + 1.0f}}, brush);{nl}"
    f"    const bool expHot = m_hover.part == Part::Explorer;{nl}"
    f"    brush->SetColor(Fg(expHot ? 0.14f : 0.07f));{nl}"
    f"    const float rBtn = std::round(8 * s);{nl}"
    f"    GlassFill(target, {{m_btnExplorer, rBtn, rBtn}}, brush);{nl}"
    f"    const float icoW = std::round(24 * s);{nl}"
    f"    brush->SetColor(Fg(expHot ? 0.96f : 0.78f));{nl}"
    f"    DrawGlyph(target, &kGlyphFolderOpen, 1, m_iconFormat.get(),{nl}"
    f"              {{m_btnExplorer.left + std::round(4 * s), m_btnExplorer.top, m_btnExplorer.left + std::round(4 * s) + icoW, m_btnExplorer.bottom}}, brush);{nl}"
    f"    DrawAlignedText(target, brush, m_smallFormat.get(), DWRITE_TEXT_ALIGNMENT_LEADING,{nl}"
    f"                    L\"Fichiers\",{{m_btnExplorer.left + std::round(28 * s), m_btnExplorer.top, m_btnExplorer.right - std::round(4 * s), m_btnExplorer.bottom}},{nl}"
    f"                    D2D1_DRAW_TEXT_OPTIONS_CLIP);{nl}"
    f"    PCWSTR hint = m_hover.part == Part::Settings ? L\"Paramètres\"{nl}"
    f"                : m_hover.part == Part::Sleep    ? L\"Veille\"{nl}"
    f"                : m_hover.part == Part::Logoff   ? L\"Déconnexion\"{nl}"
    f"                : m_hover.part == Part::Restart  ? L\"Redémarrer\"{nl}"
    f"                : m_hover.part == Part::Shutdown ? L\"Éteindre\"{nl}"
    f"                : m_hover.part == Part::Admin    ? L\"Admin\"{nl}"
    f"                                                 : nullptr;{nl}"
    f"    if (hint) {{{nl}"
    f"        brush->SetColor(Fg(0.55f));{nl}"
    f"        DrawAlignedText(target, brush, m_smallFormat.get(), DWRITE_TEXT_ALIGNMENT_CENTER, hint,{nl}"
    f"                        {{m_btnSettings.right + std::round(4 * s), m_btnExplorer.top, m_btnSleep.left - std::round(4 * s), m_btnExplorer.bottom}},{nl}"
    f"                        D2D1_DRAW_TEXT_OPTIONS_CLIP);{nl}"
    f"    }}{nl}"
    f"    DrawIconButton(target, brush, m_btnSettings, (WCHAR)0xE713, m_hover.part == Part::Settings);{nl}"
    f"    DrawIconButton(target, brush, m_btnSleep, (WCHAR)0xE708, m_hover.part == Part::Sleep);{nl}"
    f"    DrawIconButton(target, brush, m_btnLogoff, (WCHAR)0xE8AC, m_hover.part == Part::Logoff);{nl}"
    f"    DrawIconButton(target, brush, m_btnRestart, (WCHAR)0xE777, m_hover.part == Part::Restart);{nl}"
    f"    const bool shutHot = m_hover.part == Part::Shutdown;{nl}"
    f"    if (shutHot) {{{nl}"
    f"        brush->SetColor(D2D1::ColorF(0.92f, 0.28f, 0.28f, 0.24f));{nl}"
    f"        GlassFill(target, {{m_btnShutdown, rBtn, rBtn}}, brush);{nl}"
    f"    }}{nl}"
    f"    brush->SetColor(shutHot ? D2D1::ColorF(0.98f, 0.40f, 0.40f, 0.98f) : Fg(0.75f));{nl}"
    f"    DrawGlyph(target, &kGlyphPower, 1, m_iconFormat.get(), m_btnShutdown, brush);{nl}"
    f"}}"
)
text = replace_exact(text, old_draw_row_end, new_draw_row_end, "Launcher_DrawFooter")

# 7. Strip Windhawk launcher / Wh_ModInit..Wh_ModUninit at bottom and expose Standalone API
marker = f"bool g_isToolModProcessLauncher;{nl}"
idx = text.find(marker)
assert idx != -1, "Could not find Windhawk tool-mod launcher block"

standalone_tail = f"""
// ============================================================================
// Standalone Entrypoints (replaces Windhawk launcher/hooks)
// ============================================================================
HANDLE g_toolModProcessMutex = nullptr;

bool StandaloneIslandInit() {{
    g_isExplorer = false;
    g_module = GetModuleHandleW(nullptr);
    const BOOL ok = WhTool_ModInit();
    g_keepLog = true;
    return ok != FALSE;
}}

void StandaloneIslandUninit() {{
    WhTool_ModUninit();
}}

void StandaloneIslandReloadSettings() {{
    WhTool_ModSettingsChanged();
}}

HWND StandaloneIslandGetMainHwnd() {{
    return g_islandWnd.load();
}}

void StandaloneIslandTriggerLauncher() {{
    HWND hwnd = g_islandWnd.load();
    if (hwnd && IsWindow(hwnd)) {{
        PostMessageW(hwnd, WM_APP_TRIGGER_LAUNCHER, 0, 0);
    }}
}}

void StandaloneIslandHandleTrayCopyData(const COPYDATASTRUCT* cds) {{
    if (!cds) return;
    OnTrayNotify(cds);
}}

void StandaloneIslandSendTrayIcons() {{
    g_trayIconsSendPending = false;
    HWND island = g_islandWnd.load();
    if (island && IsWindow(island)) {{
        PostMessageW(island, WM_APP_TRAY, 0, 0);
    }}
}}

bool StandaloneIslandHandleTaskbarIpc(HWND sender,
                                      const COPYDATASTRUCT* cds,
                                      LRESULT* outResult,
                                      bool* outShouldBroadcastTaskbarCreated) {{
    if (outResult) *outResult = 0;
    if (outShouldBroadcastTaskbarCreated) *outShouldBroadcastTaskbarCreated = false;
    if (!cds || !(IsIpcSender(sender, kIslandClassName) || IsIpcSender(sender, kNotifierClassName))) {{
        return false;
    }}
    switch (cds->dwData) {{
        case kIpcHello:
            g_settings.islandTray = Wh_GetIntValue(L"islandTray", 1) != 0;
            g_settings.showIsland = true;
            TakeBackTrayIcons();
            if (HWND island = g_islandWnd.load(); island && IsWindow(island)) {{
                PostMessageW(island, WM_APP_TRAY, 0, 0);
            }}
            if (outShouldBroadcastTaskbarCreated) {{
                *outShouldBroadcastTaskbarCreated = !g_trayIconsRequested.exchange(true);
            }}
            if (outResult) *outResult = TRUE;
            return true;
        case kIpcTrayPlaces:
            ReceiveTrayPlaces(cds);
            if (outResult) *outResult = TRUE;
            return true;
        case kIpcTrayClick:
            PostTrayClick(cds);
            if (outResult) *outResult = TRUE;
            return true;
        case kIpcNotifiedApps:
        case kIpcProgressWanted:
            if (outResult) *outResult = TRUE;
            return true;
    }}
    return false;
}}

LRESULT StandaloneIslandHandleTrayRect(const COPYDATASTRUCT* cds,
                                       bool underMouse,
                                       bool meanwhile) {{
    if (!cds) return 0;
    return meanwhile ? TrayIconRectMeanwhile(cds) : OnTrayIconRectRequest(cds, underMouse);
}}

void StandaloneIslandKeepTrayIcons() {{
    KeepTrayIcons();
}}

void StandaloneIslandTakeBackTrayIcons() {{
    TakeBackTrayIcons();
}}

int StandaloneIslandGetTrayIconCount() {{
    AcquireSRWLockShared(&g_trayIconsLock);
    int n = static_cast<int>(g_trayIcons.size());
    ReleaseSRWLockShared(&g_trayIconsLock);
    return n;
}}
"""

text = text[:idx] + standalone_tail

with open(DST, "w", encoding="utf-8") as f:
    f.write(text)

print(f"Generated {DST} ({len(text)} chars)")
