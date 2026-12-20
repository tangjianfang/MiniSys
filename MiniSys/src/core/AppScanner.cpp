#include "core/AppScanner.h"
#include "platform/Registry.h"
#include "util/PathUtils.h"
#include "util/StringUtils.h"
#include "util/Logger.h"

#include <windows.h>
#include <cstdint>
#include <vector>
#include <unordered_set>

namespace fs = std::filesystem;

namespace minisys {

namespace {

struct HiveSpec {
    HKEY        root;
    const wchar_t* sub;
    bool        wow64_64Key; // pass KEY_WOW64_64KEY for 64-bit view
};

const HiveSpec kHives[] = {
    { HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall",            true  },
    { HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Uninstall", true },
    { HKEY_CURRENT_USER,  L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall",            false },
};

// v2.29: RegStr / RegDword moved to platform/Registry.h — SoftwareInventory
// (软件清单) reads the same keys and must not keep a second copy.

void EnumerateHive(const HiveSpec& spec, std::vector<AppInfo>& outApps) {
    HKEY h = nullptr;
    REGSAM sam = KEY_READ | (spec.wow64_64Key ? KEY_WOW64_64KEY : 0);
    if (RegOpenKeyExW(spec.root, spec.sub, 0, sam, &h) != ERROR_SUCCESS) return;
    DWORD i = 0;
    wchar_t name[256];
    while (true) {
        DWORD nameLen = _countof(name);
        LSTATUS st = RegEnumKeyExW(h, i++, name, &nameLen, nullptr, nullptr, nullptr, nullptr);
        if (st == ERROR_NO_MORE_ITEMS) break;
        if (st != ERROR_SUCCESS) continue;
        HKEY sub = nullptr;
        if (RegOpenKeyExW(h, name, 0, sam, &sub) != ERROR_SUCCESS) continue;
        AppInfo app;
        app.displayName     = RegReadString(sub, L"DisplayName");
        app.publisher       = RegReadString(sub, L"Publisher");
        app.installLocation = RegReadString(sub, L"InstallLocation");
        app.uninstallString = RegReadString(sub, L"UninstallString");
        DWORD est = RegReadDword(sub, L"EstimatedSize");
        app.sizeBytesEstimated = static_cast<unsigned long long>(est) * 1024ULL;
        DWORD systemComponent = RegReadDword(sub, L"SystemComponent");
        std::wstring releaseType = RegReadString(sub, L"ReleaseType");
        std::wstring parentKey = RegReadString(sub, L"ParentKeyName");
        RegCloseKey(sub);

        if (app.displayName.empty()) continue;
        if (systemComponent == 1) continue;             // hide system components
        if (!releaseType.empty() && releaseType != L"") {
            if (releaseType == L"Update" || releaseType == L"Hotfix" ||
                releaseType == L"Security Update") continue;
        }
        if (!parentKey.empty()) continue;               // child updates

        if (app.installLocation.empty()) continue;       // skip if no clear location
        // Trim trailing quotes/spaces.
        while (!app.installLocation.empty() &&
               (app.installLocation.back() == L'\\' || app.installLocation.back() == L' ')) {
            app.installLocation.pop_back();
        }
        // UWP / Store apps live under WindowsApps — junction migration would
        // break their signature and licensing (M3: exclude from migration).
        if (IEndsWith(app.installLocation, L"\\WindowsApps") ||
            app.installLocation.find(L"\\WindowsApps\\") != std::wstring::npos) {
            app.isUWP = true;
            continue;
        }
        if (!DirExists(app.installLocation)) continue;
        outApps.push_back(std::move(app));
    }
    RegCloseKey(h);
}

} // namespace

void AppScanner::Scan(std::vector<ScanItem>& out,
                      ProgressFn progress,
                      const std::atomic<bool>& cancel) {
    std::vector<AppInfo> apps;
    apps.reserve(256);
    for (auto& h : kHives) {
        if (cancel.load()) return;
        if (progress) progress(0, 0, h.sub);
        EnumerateHive(h, apps);
    }

    // De-duplicate by install location (case-insensitive)
    std::unordered_set<std::wstring> seen;
    std::vector<AppInfo> unique;
    unique.reserve(apps.size());
    for (auto& a : apps) {
        auto key = ToLower(a.installLocation);
        if (seen.insert(key).second) unique.push_back(std::move(a));
    }

    // v2.25: which drives' apps to list — the user's selection, else the
    // system drive (the tab's original purpose: moving apps off it).
    std::vector<std::wstring> drives = cfg_.drives;
    if (drives.empty()) drives.push_back(SystemDriveRoot());
    for (auto& a : unique) a.isOnScanDrive = IsOnAnyDrive(a.installLocation, drives);

    unsigned long long total = unique.size();
    unsigned long long done = 0;
    for (auto& a : unique) {
        if (cancel.load()) return;
        if (!a.isOnScanDrive) { ++done; continue; }  // not on a selected drive
        if (progress) progress(done++, total, a.displayName);
        a.sizeBytesActual = DirectorySize(a.installLocation);
        if (a.sizeBytesActual == 0) a.sizeBytesActual = a.sizeBytesEstimated;
        if (a.sizeBytesActual < 50ULL * 1024 * 1024) continue;  // skip tiny apps (<50MB)

        ScanItem it;
        it.category = L"App";
        it.title    = a.displayName + (a.publisher.empty() ? L"" : (L" — " + a.publisher));
        it.path     = a.installLocation;
        it.sizeBytes = a.sizeBytesActual;
        it.detail   = L"安装位置: " + a.installLocation;
        if (!a.uninstallString.empty()) {
            it.detail += L"\n卸载命令: " + a.uninstallString;
        }
        it.recommended = false;
        // REVIEW P1-9 (05-T-B5): migration channel mtime snapshot.
        WIN32_FILE_ATTRIBUTE_DATA fad{};
        if (GetFileAttributesExW(LongPath(a.installLocation).c_str(),
                                 GetFileExInfoStandard, &fad)) {
            it.lastWriteFiletime =
                (static_cast<uint64_t>(fad.ftLastWriteTime.dwHighDateTime) << 32) |
                static_cast<uint64_t>(fad.ftLastWriteTime.dwLowDateTime);
            it.createTime = it.lastWriteFiletime;   // 07/r4: 修改时间列数据
        }
        out.push_back(std::move(it));
    }
}

} // namespace minisys
