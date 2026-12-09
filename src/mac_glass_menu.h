#pragma once

#include <windows.h>

#include <string>
#include <vector>

namespace macui {

struct GlassMenuItem {
    int id = 0;
    std::wstring label;
    std::wstring shortcut;
    bool isSeparator = false;
    bool enabled = true;
    bool checked = false;
    bool isDefault = false;
    bool isDanger = false;
};

// Shows a dark Liquid Glass popup menu synchronously at screenPt.
// Returns the chosen item's id (> 0), or 0 if dismissed without selection.
int ShowMacGlassMenu(HWND owner, POINT screenPt, const std::vector<GlassMenuItem>& items);

}  // namespace macui
