#pragma once

#include <windhawk_api.h>

#include <commctrl.h>

#include <algorithm>
#include <initializer_list>
#include <memory>
#include <string_view>
#include <type_traits>

namespace WindhawkUtils {

struct SYMBOL_HOOK {
    template <typename Prototype>
    SYMBOL_HOOK(std::initializer_list<std::wstring_view> symbols,
                Prototype** originalFunction,
                std::type_identity_t<Prototype*> hookFunction = nullptr,
                bool optional = false)
        : symbols(CopySymbols(symbols)),
          symbolsCount(symbols.size()),
          originalFunction(reinterpret_cast<void**>(originalFunction)),
          hookFunction(reinterpret_cast<void*>(hookFunction)),
          optional(optional) {}

    template <typename Prototype>
    SYMBOL_HOOK(std::initializer_list<std::wstring_view> symbols,
                nullptr_t,
                Prototype* hookFunction = nullptr,
                bool optional = false)
        : symbols(CopySymbols(symbols)),
          symbolsCount(symbols.size()),
          originalFunction(nullptr),
          hookFunction(reinterpret_cast<void*>(hookFunction)),
          optional(optional) {}

    SYMBOL_HOOK() = default;

   private:
    struct SymbolString {
        std::unique_ptr<WCHAR[]> string;
        size_t length = 0;
        static_assert(sizeof(string) == sizeof(string.get()));
    };

    std::unique_ptr<SymbolString[]> CopySymbols(
        std::initializer_list<std::wstring_view> symbols) {
        auto result = std::make_unique<SymbolString[]>(symbols.size());
        SymbolString* p = result.get();
        for (const auto& symbol : symbols) {
            p->string = std::make_unique<WCHAR[]>(symbol.size());
            std::copy(symbol.begin(), symbol.end(), p->string.get());
            p->length = symbol.size();
            p++;
        }
        return result;
    }

    std::unique_ptr<SymbolString[]> symbols;
    size_t symbolsCount = 0;
    void** originalFunction = nullptr;
    void* hookFunction = nullptr;
    bool optional = false;
};

inline bool HookSymbols(HMODULE,
                        const SYMBOL_HOOK*,
                        size_t,
                        const WH_HOOK_SYMBOLS_OPTIONS* = nullptr) {
    return false;
}

using WH_SUBCLASSPROC = LRESULT(CALLBACK*)(HWND hWnd,
                                           UINT uMsg,
                                           WPARAM wParam,
                                           LPARAM lParam,
                                           DWORD_PTR dwRefData);

inline BOOL SetWindowSubclassFromAnyThread(HWND, WH_SUBCLASSPROC, DWORD_PTR) {
    return FALSE;
}

inline void RemoveWindowSubclassFromAnyThread(HWND, WH_SUBCLASSPROC) {}

template <typename Prototype>
BOOL SetFunctionHook(Prototype*, Prototype*, Prototype**) {
    return FALSE;
}

template <typename Prototype>
BOOL SetFunctionHook(Prototype*, Prototype*, nullptr_t) {
    return FALSE;
}

class StringSetting {
   public:
    StringSetting() = default;
    explicit StringSetting(PCWSTR valueName) : m_stringSetting(valueName) {}
    operator PCWSTR() const { return m_stringSetting.get(); }
    PCWSTR get() const { return m_stringSetting.get(); }

    template <typename... Args>
    static StringSetting make(PCWSTR valueName, Args... args) {
        return StringSetting(Wh_GetStringSetting(valueName, args...));
    }

   private:
    template <auto fn>
    struct deleter_from_fn {
        template <typename T>
        constexpr void operator()(T* arg) const {
            fn(arg);
        }
    };
    using string_setting_unique_ptr =
        std::unique_ptr<const WCHAR[], deleter_from_fn<Wh_FreeStringSetting>>;

    string_setting_unique_ptr m_stringSetting;
};

}  // namespace WindhawkUtils
