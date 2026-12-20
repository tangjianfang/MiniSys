#pragma once
#include <windows.h>
#include <string>

namespace minisys {

// v2.29: the two registry reads both install-list scanners need — AppScanner
// (应用迁移) and SoftwareInventory (软件清单). Inline helpers, so the test
// project links nothing extra.

// REG_SZ / REG_EXPAND_SZ value as a wide string; "" when the value is absent
// or has another type. REG_EXPAND_SZ is expanded with the process environment.
inline std::wstring RegReadString(HKEY key, const wchar_t* name) {
    DWORD type = 0, cb = 0;
    if (RegQueryValueExW(key, name, nullptr, &type, nullptr, &cb) != ERROR_SUCCESS) return {};
    if ((type != REG_SZ && type != REG_EXPAND_SZ) || cb == 0) return {};
    std::wstring s(cb / sizeof(wchar_t), L'\0');
    if (RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<LPBYTE>(s.data()), &cb)
        != ERROR_SUCCESS) {
        return {};
    }
    s.resize(cb / sizeof(wchar_t));
    while (!s.empty() && s.back() == L'\0') s.pop_back();
    if (type == REG_EXPAND_SZ) {
        // Ask for the real length first — %ProgramFiles% paths in REG_EXPAND_SZ
        // exceed a MAX_PATH buffer on long user names.
        DWORD need = ExpandEnvironmentStringsW(s.c_str(), nullptr, 0);
        if (need > 1) {
            std::wstring buf(need, L'\0');
            DWORD n = ExpandEnvironmentStringsW(s.c_str(), buf.data(), need);
            if (n > 0 && n <= need) {
                buf.resize(n - 1);   // n counts the terminating NUL
                s.swap(buf);
            }
        }
    }
    return s;
}

// REG_DWORD value, `def` when the value is absent or has another type.
inline DWORD RegReadDword(HKEY key, const wchar_t* name, DWORD def = 0) {
    DWORD type = 0, cb = sizeof(DWORD), v = 0;
    if (RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<LPBYTE>(&v), &cb)
        != ERROR_SUCCESS) {
        return def;
    }
    if (type != REG_DWORD) return def;
    return v;
}

} // namespace minisys
