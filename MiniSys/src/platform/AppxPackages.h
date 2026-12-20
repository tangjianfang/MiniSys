#pragma once
#include <string>
#include <vector>

namespace minisys {

// v2.29 (docs/DESIGN-v2.29-software-inventory.md): the MSIX / Store packages
// registered for the CURRENT user, through
// Windows.Management.Deployment.PackageManager.FindPackagesForUser("").
// That overload needs no administrator privilege (the parameterless
// FindPackages() does — Microsoft Learn), which matters because the exe runs
// asInvoker since v2.17.
struct AppxPackageInfo {
    std::wstring identityName;     // "Microsoft.WindowsTerminal"
    std::wstring familyName;       // "Microsoft.WindowsTerminal_8wekyb3d8bbwe"
    std::wstring fullName;         // "…_1.22.11141.0_x64__8wekyb3d8bbwe" — what RemovePackageAsync takes
    std::wstring installedDate;    // Package.InstalledDate as "yyyy-MM-dd" ("" when unavailable)
    std::wstring displayName;      // Start-menu name; "" when there is no app entry
    std::wstring version;          // "1.22.11141.0"
    std::wstring publisher;        // full signing certificate subject ("CN=..., O=...")
    std::wstring publisherId;      // "8wekyb3d8bbwe"
    std::wstring installLocation;  // C:\Program Files\WindowsApps\<full name> ("" if unknown)
    int signatureKind = 0;         // PackageSignatureKind: 0 None, 1 Developer, 2 Enterprise, 3 Store, 4 System
    bool isFramework = false;
    bool isResourcePackage = false;
    bool isBundle = false;
    bool isDevelopmentMode = false;
    bool hasAppEntry = false;      // at least one AppListEntry (something the user can launch)
};

// Enumerates on a dedicated multi-threaded-apartment thread and joins it: the
// WinRT async call inside must never block an STA caller (the UI thread and
// the SessionService worker are both STA). Returns false and fills errorOut
// when the PackageManager cannot be activated (e.g. Windows Sandbox).
bool EnumerateAppxPackages(std::vector<AppxPackageInfo>& out, std::wstring& errorOut);

// v2.30: PackageManager.RemovePackageAsync(fullName, RemovalOptions::None) —
// for the current user, from a medium-IL process (no administrator). The call
// cannot be canceled and shuts the package's apps down itself; app data goes
// with the package (PreserveApplicationData is only valid for DevelopmentMode
// packages). `installed` tells whether the package is still registered.
bool RemoveAppxPackage(const std::wstring& fullName, std::wstring& errorOut);
bool IsAppxPackageInstalled(const std::wstring& fullName);

} // namespace minisys
