// v2.30: the read-only "what is running and registered" snapshot behind the
// 软件清单 page's 参考 column. Official sources: Run and RunOnce Registry
// Keys, GetPackageFamilyName, EnumServicesStatusEx (see the design doc).
#include "platform/SystemSignals.h"

#include <appmodel.h>
#include <psapi.h>
#include <tlhelp32.h>
#include <winver.h>

#include <algorithm>

#pragma comment(lib, "version.lib")

namespace minisys {

namespace {

std::wstring ReadEnv(const wchar_t* name) {
    const DWORD n = GetEnvironmentVariableW(name, nullptr, 0);
    if (n <= 1) return {};
    std::wstring buf(n, L'\0');
    const DWORD got = GetEnvironmentVariableW(name, buf.data(), n);
    if (got == 0 || got >= n) return {};
    buf.resize(got);
    return buf;
}

// A service binary is stored as a command line, often with environment
// variables and sometimes relative to System32 ("System32\drivers\x.sys").
std::wstring NormalizeServiceBinary(const std::wstring& raw) {
    std::wstring s = raw;
    // Strip the quotes some installers put around the path.
    s.erase(std::remove(s.begin(), s.end(), L'"'), s.end());
    const size_t b = s.find_first_not_of(L" \t");
    if (b == std::wstring::npos) return {};
    s.erase(0, b);
    const DWORD need = ExpandEnvironmentStringsW(s.c_str(), nullptr, 0);
    if (need > 1) {
        std::wstring buf(need, L'\0');
        const DWORD n = ExpandEnvironmentStringsW(s.c_str(), buf.data(), need);
        if (n > 0 && n <= need) {
            buf.resize(n - 1);
            s.swap(buf);
        }
    }
    const bool hasRoot = s.size() >= 3 && s[1] == L':' && (s[2] == L'\\' || s[2] == L'/');
    const bool isUnc = s.rfind(L"\\\\", 0) == 0;
    if (!hasRoot && !isUnc) {
        s = ReadEnv(L"SystemRoot") + L"\\" + s;
    }
    std::replace(s.begin(), s.end(), L'/', L'\\');
    return s;
}

} // namespace

std::wstring LocalAppDataPath() {
    return ReadEnv(L"LOCALAPPDATA");
}

bool IsProcessElevated() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    TOKEN_ELEVATION elev{};
    DWORD cb = sizeof(elev);
    const BOOL ok = GetTokenInformation(token, TokenElevation, &elev, sizeof(elev), &cb);
    CloseHandle(token);
    return ok && elev.TokenIsElevated != 0;
}

SystemSnapshot CollectSystemSnapshot() {
    SystemSnapshot out;

    // ---- processes ----
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W pe{};
        pe.dwSize = sizeof(pe);
        for (BOOL more = Process32FirstW(snap, &pe); more; more = Process32NextW(snap, &pe)) {
            ProcessInfo p;
            p.pid = pe.th32ProcessID;
            p.name = pe.szExeFile;
            // Processes of other users / protected processes cannot be opened;
            // they cannot be this user's software either.
            HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, p.pid);
            if (h) {
                wchar_t buf[1024] = {};
                DWORD n = 1024;
                if (QueryFullProcessImageNameW(h, 0, buf, &n) && n > 0 && n < 1024) {
                    p.image.assign(buf, n);
                }
                UINT32 len = 0;
                LONG rc = GetPackageFamilyName(h, &len, nullptr);
                if (rc == ERROR_INSUFFICIENT_BUFFER) {
                    std::wstring fam(len, L'\0');
                    rc = GetPackageFamilyName(h, &len, fam.data());
                    if (rc == ERROR_SUCCESS) {
                        fam.resize(len > 0 ? len - 1 : 0);   // len counts the NUL
                        p.packageFamily = fam;
                    }
                }
                PROCESS_MEMORY_COUNTERS pmc{};
                pmc.cb = sizeof(pmc);
                if (K32GetProcessMemoryInfo(h, &pmc, sizeof(pmc))) {
                    p.workingSetBytes = pmc.WorkingSetSize;
                }
                CloseHandle(h);
            }
            if (!p.image.empty() || !p.packageFamily.empty()) out.processes.push_back(std::move(p));
        }
        CloseHandle(snap);
    }

    // ---- services and drivers ----
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_ENUMERATE_SERVICE);
    if (scm) {
        std::vector<BYTE> buf(256 * 1024);
        DWORD returned = 0;
        for (int attempt = 0;; ++attempt) {
            DWORD needed = 0;
            DWORD resume = 0;
            // A resumed call returns only the REMAINING page, so a too-small
            // buffer means "start over with a bigger one", never "continue".
            if (EnumServicesStatusExW(scm, SC_ENUM_PROCESS_INFO, SERVICE_DRIVER | SERVICE_WIN32,
                                      SERVICE_STATE_ALL, buf.data(), static_cast<DWORD>(buf.size()),
                                      &needed, &returned, &resume, nullptr)) {
                break;
            }
            returned = 0;
            if (GetLastError() != ERROR_MORE_DATA || attempt >= 8) break;
            buf.resize(buf.size() + (needed > 0 ? needed : 64 * 1024));
        }
        const auto* svc = reinterpret_cast<const ENUM_SERVICE_STATUS_PROCESSW*>(buf.data());
        for (DWORD i = 0; i < returned; ++i) {
            ServiceInfo s;
            s.name = svc[i].lpServiceName ? svc[i].lpServiceName : L"";
            s.displayName = svc[i].lpDisplayName ? svc[i].lpDisplayName : L"";
            s.driver = (svc[i].ServiceStatusProcess.dwServiceType & SERVICE_DRIVER) != 0;
            s.running = svc[i].ServiceStatusProcess.dwCurrentState == SERVICE_RUNNING;
            SC_HANDLE h = OpenServiceW(scm, s.name.c_str(), SERVICE_QUERY_CONFIG);
            if (h) {
                DWORD need = 0;
                QueryServiceConfigW(h, nullptr, 0, &need);
                if (need > 0) {
                    std::vector<BYTE> cfg(need);
                    auto* q = reinterpret_cast<LPQUERY_SERVICE_CONFIGW>(cfg.data());
                    if (QueryServiceConfigW(h, q, need, &need) && q->lpBinaryPathName) {
                        s.binaryPath = NormalizeServiceBinary(q->lpBinaryPathName);
                    }
                }
                // An SC_HANDLE is an RPC context handle, not a kernel handle:
                // CloseServiceHandle, never CloseHandle.
                CloseServiceHandle(h);
            }
            out.services.push_back(std::move(s));
        }
        CloseServiceHandle(scm);
    }


    // ---- Run / RunOnce: the four keys the shell reads at logon ----
    struct RunKey { HKEY root; const wchar_t* sub; const wchar_t* label; };
    const RunKey keys[] = {
        { HKEY_LOCAL_MACHINE, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",     L"HKLM" },
        { HKEY_LOCAL_MACHINE, L"Software\\Microsoft\\Windows\\CurrentVersion\\RunOnce", L"HKLM" },
        { HKEY_CURRENT_USER,  L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",     L"HKCU" },
        { HKEY_CURRENT_USER,  L"Software\\Microsoft\\Windows\\CurrentVersion\\RunOnce", L"HKCU" },
    };
    for (const RunKey& k : keys) {
        HKEY hive = nullptr;
        if (RegOpenKeyExW(k.root, k.sub, 0, KEY_READ, &hive) != ERROR_SUCCESS) continue;
        for (DWORD i = 0;; ++i) {
            wchar_t name[1024] = {};
            DWORD nameLen = 1024;
            DWORD type = 0, cb = 0;
            LSTATUS st = RegEnumValueW(hive, i, name, &nameLen, nullptr, &type, nullptr, &cb);
            if (st == ERROR_NO_MORE_ITEMS) break;
            if (st != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ) || cb == 0) continue;
            std::wstring data(cb / sizeof(wchar_t) + 1, L'\0');
            // The second call needs both sizes again: the name buffer's, and
            // the data size in BYTES.
            nameLen = 1024;
            DWORD dataBytes = static_cast<DWORD>(data.size() * sizeof(wchar_t));
            st = RegEnumValueW(hive, i, name, &nameLen, nullptr, &type,
                               reinterpret_cast<LPBYTE>(data.data()), &dataBytes);
            if (st != ERROR_SUCCESS) continue;
            data.resize(dataBytes / sizeof(wchar_t));
            while (!data.empty() && data.back() == L'\0') data.pop_back();
            if (data.empty()) continue;
            AutostartEntry a;
            a.key = std::wstring(k.label) + L"\\" + k.sub;
            a.name = name;
            a.command = data;
            out.autostart.push_back(std::move(a));
        }
        RegCloseKey(hive);
    }
    return out;
}

std::wstring FileVersionText(const std::wstring& path) {
    DWORD handle = 0;
    const DWORD cb = GetFileVersionInfoSizeW(path.c_str(), &handle);
    if (cb == 0) return {};
    std::vector<BYTE> data(cb);
    if (!GetFileVersionInfoW(path.c_str(), 0, cb, data.data())) return {};
    struct LANGANDCODEPAGE { WORD lang; WORD cp; }* lcp = nullptr;
    UINT n = 0;
    if (!VerQueryValueW(data.data(), L"\\VarFileInfo\\Translation",
                        reinterpret_cast<void**>(&lcp), &n) || n < sizeof(LANGANDCODEPAGE)) {
        return {};
    }
    wchar_t sub[64] = {};
    swprintf_s(sub, L"\\StringFileInfo\\%04x%04x\\", lcp[0].lang, lcp[0].cp);
    auto read = [&](const wchar_t* what) -> std::wstring {
        wchar_t* value = nullptr;
        UINT len = 0;
        if (!VerQueryValueW(data.data(), (std::wstring(sub) + what).c_str(),
                            reinterpret_cast<void**>(&value), &len) || !value) {
            return {};
        }
        return value;
    };
    std::wstring out = read(L"FileVersion");
    const std::wstring company = read(L"CompanyName");
    if (!company.empty()) out += (out.empty() ? L"" : L" · ") + company;
    return out;
}

} // namespace minisys
