#pragma once
#include <windows.h>

#include <string>
#include <vector>

namespace minisys {

// v2.30 (docs/DESIGN-v2.30-software-uninstall.md): one read-only look at what
// is running and registered right now, for the 参考 column of the 软件清单
// page. Nothing here changes system state.
struct ProcessInfo {
    DWORD pid = 0;
    std::wstring image;             // full path when the process can be opened, else the image name
    std::wstring name;              // image name
    std::wstring packageFamily;     // MSIX package family name of the process ("" = no package identity)
    unsigned long long workingSetBytes = 0;
};

struct ServiceInfo {
    std::wstring name;
    std::wstring displayName;
    std::wstring binaryPath;        // expanded: environment variables resolved, System32 prepended to relative paths
    bool running = false;
    bool driver = false;            // SERVICE_DRIVER (kernel / file system)
};

struct AutostartEntry {
    std::wstring key;               // "HKCU\Software\Microsoft\Windows\CurrentVersion\Run"
    std::wstring name;              // the value name — the description the vendor wrote
    std::wstring command;           // the command line
};

struct SystemSnapshot {
    std::vector<ProcessInfo> processes;
    std::vector<ServiceInfo> services;
    std::vector<AutostartEntry> autostart;
};

// Processes (those this user can open with PROCESS_QUERY_LIMITED_INFORMATION),
// services and drivers, and the four Run / RunOnce keys. Best effort: a part
// that cannot be read is left empty.
SystemSnapshot CollectSystemSnapshot();

// Whether this process runs elevated (decides whether a machine-wide MSI
// uninstall needs the "runas" prompt).
bool IsProcessElevated();

// %LOCALAPPDATA%, "" when unset.
std::wstring LocalAppDataPath();

// "<file version> · <company>" of a file's version resource (either part may
// be missing); "" when the file has none.
std::wstring FileVersionText(const std::wstring& path);

} // namespace minisys
