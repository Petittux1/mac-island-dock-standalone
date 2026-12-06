#pragma once

#include <windows.h>

void WhShim_Init(bool enableLog);
void WhShim_MigrateFromWindhawkIfNeeded();
void WhShim_Shutdown();

// Helpers for standalone settings access
int WhShim_GetSettingInt(PCWSTR name, int fallback);
bool WhShim_SetSettingInt(PCWSTR name, int value);
void WhShim_GetSettingString(PCWSTR name, PWSTR buf, size_t bufChars, PCWSTR fallback);
bool WhShim_SetSettingString(PCWSTR name, PCWSTR value);
