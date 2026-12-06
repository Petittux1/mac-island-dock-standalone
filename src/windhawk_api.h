#pragma once

#include <windows.h>
#include <stdarg.h>
#include <stddef.h>

#ifndef WH_MOD_ID
#define WH_MOD_ID L"mac-island-dock-standalone"
#endif

#ifndef WH_MOD_VERSION
#define WH_MOD_VERSION L"3.4.1-standalone"
#endif

typedef struct tagWH_FIND_SYMBOL_OPTIONS {
    size_t optionsSize;
    PCWSTR symbolServer;
    BOOL noUndecoratedSymbols;
} WH_FIND_SYMBOL_OPTIONS;

typedef struct tagWH_FIND_SYMBOL {
    void* address;
    PCWSTR symbol;
    PCWSTR symbolDecorated;
} WH_FIND_SYMBOL;

typedef struct tagWH_HOOK_SYMBOLS_OPTIONS {
    size_t optionsSize;
    PCWSTR symbolServer;
    BOOL noUndecoratedSymbols;
    PCWSTR onlineCacheUrl;
} WH_HOOK_SYMBOLS_OPTIONS;

typedef struct tagWH_DISASM_RESULT {
    size_t length;
    char text[96];
} WH_DISASM_RESULT;

typedef struct tagWH_GET_URL_CONTENT_OPTIONS {
    size_t optionsSize;
    PCWSTR targetFilePath;
} WH_GET_URL_CONTENT_OPTIONS;

typedef struct tagWH_URL_CONTENT {
    const char* data;
    size_t length;
    int statusCode;
} WH_URL_CONTENT;

// Shim backend functions implemented in windhawk_shim.cpp
void WhShim_Log(int line, PCSTR function, PCWSTR format, ...);
int WhShim_GetIntValue(PCWSTR valueName, int defaultValue);
BOOL WhShim_SetIntValue(PCWSTR valueName, int value);
size_t WhShim_GetStringValue(PCWSTR valueName, PWSTR stringBuffer, size_t bufferChars);
BOOL WhShim_SetStringValue(PCWSTR valueName, PCWSTR value);
size_t WhShim_GetBinaryValue(PCWSTR valueName, void* buffer, size_t bufferSize);
BOOL WhShim_SetBinaryValue(PCWSTR valueName, const void* buffer, size_t bufferSize);
BOOL WhShim_DeleteValue(PCWSTR valueName);
size_t WhShim_GetModStoragePath(PWSTR pathBuffer, size_t bufferChars);
int WhShim_GetIntSetting(PCWSTR valueName, va_list args);
PCWSTR WhShim_GetStringSetting(PCWSTR valueName, va_list args);
void WhShim_FreeStringSetting(PCWSTR string);
const WH_URL_CONTENT* WhShim_GetUrlContent(PCWSTR url, const WH_GET_URL_CONTENT_OPTIONS* options);
void WhShim_FreeUrlContent(const WH_URL_CONTENT* content);

#ifdef WH_MOD

#define Wh_Log(message, ...) \
    WhShim_Log(__LINE__, __FUNCTION__, message, ##__VA_ARGS__)

inline int Wh_GetIntValue(PCWSTR valueName, int defaultValue) {
    return WhShim_GetIntValue(valueName, defaultValue);
}

inline BOOL Wh_SetIntValue(PCWSTR valueName, int value) {
    return WhShim_SetIntValue(valueName, value);
}

inline size_t Wh_GetStringValue(PCWSTR valueName,
                                PWSTR stringBuffer,
                                size_t bufferChars) {
    return WhShim_GetStringValue(valueName, stringBuffer, bufferChars);
}

inline BOOL Wh_SetStringValue(PCWSTR valueName, PCWSTR value) {
    return WhShim_SetStringValue(valueName, value);
}

inline size_t Wh_GetBinaryValue(PCWSTR valueName,
                                void* buffer,
                                size_t bufferSize) {
    return WhShim_GetBinaryValue(valueName, buffer, bufferSize);
}

inline BOOL Wh_SetBinaryValue(PCWSTR valueName,
                              const void* buffer,
                              size_t bufferSize) {
    return WhShim_SetBinaryValue(valueName, buffer, bufferSize);
}

inline BOOL Wh_DeleteValue(PCWSTR valueName) {
    return WhShim_DeleteValue(valueName);
}

inline size_t Wh_GetModStoragePath(PWSTR pathBuffer, size_t bufferChars) {
    return WhShim_GetModStoragePath(pathBuffer, bufferChars);
}

inline int Wh_GetIntSetting(PCWSTR valueName, ...) {
    va_list args;
    va_start(args, valueName);
    int result = WhShim_GetIntSetting(valueName, args);
    va_end(args);
    return result;
}

inline PCWSTR Wh_GetStringSetting(PCWSTR valueName, ...) {
    va_list args;
    va_start(args, valueName);
    PCWSTR result = WhShim_GetStringSetting(valueName, args);
    va_end(args);
    return result;
}

inline void Wh_FreeStringSetting(PCWSTR string) {
    WhShim_FreeStringSetting(string);
}

inline BOOL Wh_SetFunctionHook(void*, void*, void**) {
    return FALSE;
}

inline BOOL Wh_RemoveFunctionHook(void*) {
    return FALSE;
}

inline BOOL Wh_ApplyHookOperations() {
    return TRUE;
}

inline HANDLE Wh_FindFirstSymbol(HMODULE, const WH_FIND_SYMBOL_OPTIONS*, WH_FIND_SYMBOL*) {
    return NULL;
}

inline BOOL Wh_FindNextSymbol(HANDLE, WH_FIND_SYMBOL*) {
    return FALSE;
}

inline void Wh_FindCloseSymbol(HANDLE) {}

inline BOOL Wh_Disasm(void*, WH_DISASM_RESULT*) {
    return FALSE;
}

inline const WH_URL_CONTENT* Wh_GetUrlContent(
    PCWSTR url,
    const WH_GET_URL_CONTENT_OPTIONS* options) {
    return WhShim_GetUrlContent(url, options);
}

inline void Wh_FreeUrlContent(const WH_URL_CONTENT* content) {
    WhShim_FreeUrlContent(content);
}

#endif  // WH_MOD
