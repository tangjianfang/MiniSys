#pragma once
#include "core/Scanner.h"   // ProgressFn

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace minisys {

class Json;

// v2.29 (docs/DESIGN-v2.29-software-inventory.md): the installed-software
// inventory behind the 软件清单 page, `MiniSys.exe inventory` and the
// migration compare. READ-ONLY: nothing here writes the registry or touches a
// file, beyond measuring an install directory's size.
//
// Sources (all official, see the design doc's appendix A):
//   • the three Uninstall registry roots (HKLM 64-bit view, WOW6432Node, HKCU)
//   • PackageManager.FindPackagesForUser("") — the current user's MSIX packages
// By default only what "设置 → 应用 → 已安装的应用" shows is kept:
// SystemComponent=1 entries and packages without an app entry are components
// and need Config::includeHidden.

enum class SoftwareSource { Arp64 = 0, Arp32 = 1, ArpUser = 2, Appx = 3 };
enum class SizeSource { Unknown = 0, Estimated = 1, Measured = 2 };

// v2.30 (docs/DESIGN-v2.30-software-uninstall.md): how an entry can be
// uninstalled — decided by SoftwareUninstall::BuildPlan, stored here so every
// serializer and the report read it without touching the disk again.
enum class UninstallMethod { None = 0, Msi, InnoSetup, Quiet, Vendor, Store };

// v2.30: what the entry's Uninstall registry key says about removing it. Read
// by the scan; never written back.
struct UninstallInfo {
    std::wstring keyPath;          // HKLM\SOFTWARE\…\Uninstall\{ProductCode}; "" for a package-only entry
    std::wstring uninstallString;  // the registered UninstallString, verbatim
    std::wstring quietString;      // QuietUninstallString the vendor registered ("" = none)
    std::wstring productCode;      // MSI product code — the subkey name "{…}"
    std::wstring packageFullName;  // MSIX: what PackageManager.RemovePackageAsync takes
    std::wstring packageFamilyName;
    std::wstring helpLink;         // HelpLink
    bool windowsInstaller = false; // WindowsInstaller=1
    bool innoSetup = false;        // subkey name ends in "_is1" — Inno Setup's AppId suffix
    bool noRemove = false;         // NoRemove=1 (ARPNOREMOVE): Windows offers no Remove either
    bool userScope = false;        // registered under HKCU only (a per-user install)
};

// v2.30: the machine as it was while the scan ran. Volatile, so it stays out
// of the migration snapshot — only the hint tags derived from it travel.
struct RuntimeSignals {
    std::vector<std::wstring> processes;       // running image names under the install location
    unsigned long long processMemoryBytes = 0; // their working set, 0 when unreadable
    std::vector<std::wstring> services;        // services / drivers whose binary lives under the install location
    bool hasDriver = false;
    std::vector<std::wstring> autostart;       // Run / RunOnce value names pointing into the install location
    std::wstring appDataPath;                  // MSIX: %LOCALAPPDATA%\Packages\<family name>
    unsigned long long appDataBytes = 0;
    bool appDataKnown = false;
};

struct SoftwareEntry {
    std::wstring matchKey;       // cross-machine identity: NormalizeMatchKey(name)
    std::wstring alias;          // second identity for compare: lowercased package identity name
    std::wstring name;
    std::wstring version;
    std::wstring publisher;
    std::wstring category;       // category id ("dev", "u_我的工具", "other")
    std::wstring installLocation;
    std::wstring installDate;    // "yyyy-MM-dd", "" when unknown or unparseable
    std::wstring urlInfo;        // URLInfoAbout — where to get the product
    std::wstring reparseTarget;  // install location is a junction (MiniSys 迁移) → its target
    std::vector<SoftwareSource> sources;
    unsigned long long sizeBytes = 0;
    SizeSource sizeSource = SizeSource::Unknown;
    bool isInbox = false;        // preinstalled with Windows — skipped by compare
    bool isUpdate = false;       // ReleaseType Update/Hotfix or child of another product
    bool isHidden = false;       // component; only present with Config::includeHidden
    bool categoryFromUser = false;
    // v2.30
    int installedDays = -1;      // InstallDate → the day of the scan; -1 unknown
    UninstallMethod uninstallMethod = UninstallMethod::None;
    UninstallInfo uninstall;
    RuntimeSignals signals;
    std::vector<std::wstring> hints;   // 参考 tags (SoftwareUninstall::HintTags), most important first
};

struct DriveInfo {
    std::wstring root;           // "C:\\"
    std::wstring label;
    std::wstring fileSystem;
    unsigned long long totalBytes = 0;
    unsigned long long freeBytes = 0;
};

// What the migration report shows side by side: the two machines differ in
// more than software (a missing D: drive breaks paths on the new PC).
struct MachineInfo {
    std::wstring host;
    std::wstring user;
    std::wstring osCaption;      // "Windows 11 Pro 24H2"
    std::wstring osVersion;      // "10.0.26100"
    std::wstring model;
    std::wstring cpu;
    unsigned long long ramBytes = 0;
    std::vector<DriveInfo> drives;
};

struct CategoryCount {
    std::wstring id;             // category id, or the publisher name
    std::wstring label;
    size_t count = 0;
    unsigned long long bytes = 0;
};

struct InventorySnapshot {
    MachineInfo machine;
    std::vector<SoftwareEntry> entries;                 // category order, then name
    std::map<std::wstring, std::wstring> categories;    // id → label (incl. the user's custom ones)
    size_t arpCount = 0;                                // entries registered in any Uninstall root
    size_t appxCount = 0;                               // entries that are MSIX packages
    size_t uncategorized = 0;
    unsigned long long totalBytes = 0;
    std::vector<CategoryCount> byCategory;              // count, descending
    std::vector<CategoryCount> topPublishers;           // count, descending
    std::wstring generatedAt;                           // "yyyy-MM-dd HH:mm:ss"
    std::wstring toolVersion;                           // "v2.29 build 143"
};

struct InventoryConfig {
    bool includeHidden = false;   // SystemComponent entries, packages without an app entry
    bool includeAppx = true;      // enumerate MSIX packages (~1 s)
    bool collectRuntime = true;   // v2.30: processes, services, autostart, app data → hint tags
    std::wstring toolVersion;
};

namespace SoftwareInventory {

// ---- identity ----------------------------------------------------------------
// Lowercases `name` and drops what separates VERSIONS of one product, so the
// same product on two machines gets the same key: version tokens ("3.12.10"),
// the words version/版本/build/update and the number after them ("Java 8
// Update 391"), the parenthesised scope markers (user)/(current user), and a
// leading "microsoft". Years and architecture words stay ("visual studio
// community 2022" ≠ "… 2026"; "(x64)" ≠ "(x86)"). Never returns "".
std::wstring NormalizeMatchKey(const std::wstring& name);

// Accepts the registry's yyyyMMdd only when it is a real date; real-world
// values include "Wed Aug 19 01:38:03 2026" and month 54, which become "".
std::wstring ParseInstallDate(const std::wstring& raw);

// Version order for "1.2.10" vs "1.10": numeric runs compare numerically,
// letters lexicographically. -1 / 0 / 1, or 2 when the two cannot be ordered.
int CompareVersions(const std::wstring& a, const std::wstring& b);

// Display order for versions — a TOTAL order (numeric tokens first, then
// text, shorter first; "" last), so it is a strict weak ordering and safe
// for std::sort.
bool VersionLess(const std::wstring& a, const std::wstring& b);

// ---- categories ---------------------------------------------------------------
// id → label, in display order.
const std::vector<std::pair<std::wstring, std::wstring>>& BuiltinCategories();
// Keyword rules, first match wins (word-boundary matching, so "git" never
// hits "Logitech"). Returns "other" when nothing matches.
std::wstring Classify(const std::wstring& name, const std::wstring& publisher);
// Label for any id: built-in, "u_<label>" (user-defined) or the id itself.
std::wstring CategoryLabel(const std::wstring& id);

// User re-assignments, %LOCALAPPDATA%\MiniSys\software-categories.json:
// { "version": 1, "overrides": { "<matchKey>": "<categoryId>" } }
std::filesystem::path OverridesPath();
void SetOverridesPathForTesting(const std::filesystem::path& p);
std::map<std::wstring, std::wstring> LoadCategoryOverrides();
bool SaveCategoryOverride(const std::wstring& matchKey, const std::wstring& categoryId);

// Curated list of the package identities that ship with Windows (Calculator,
// Photos, Terminal, Xbox …): they are listed but never reported "missing".
bool IsInboxPackage(const std::wstring& identityName);

// ---- scan ---------------------------------------------------------------------
MachineInfo CollectMachineInfo();

// Throws nothing; a failed MSIX enumeration only drops that source (errorOut).
InventorySnapshot Scan(const InventoryConfig& cfg,
                       const std::atomic<bool>& cancel,
                       const ProgressFn& progress = nullptr,
                       std::wstring* errorOut = nullptr);

// ---- persistence (the file carried to the other PC) ----------------------------
Json SnapshotToJson(const InventorySnapshot& s);
bool SnapshotFromJson(const Json& j, InventorySnapshot& out, std::wstring& error);
bool SaveSnapshot(const InventorySnapshot& s, const std::filesystem::path& file,
                  std::wstring& error);
bool LoadSnapshot(const std::filesystem::path& file, InventorySnapshot& out,
                  std::wstring& error);

Json MachineToJson(const MachineInfo& m);
bool MachineFromJson(const Json& j, MachineInfo& m);

// Spelling of the two enums in every JSON this module writes (snapshots,
// compare payloads) — the report template keys on exactly these strings.
const wchar_t* SourceKey(SoftwareSource s);
const wchar_t* SizeKey(SizeSource s);

// "yyyy-MM-dd HH:mm:ss" local time — the format of every generatedAt.
std::wstring TimestampNow();

// ---- report files ----------------------------------------------------------------
// A name as a file-name part: "DESKTOP-OLD7" stays, "a/b" becomes "a_b".
std::wstring FileSafeName(const std::wstring& s);
// Where a report goes when the caller names no path: the Desktop (the
// working directory when the shell folder is unavailable), as
// "MiniSys-<what>-<yyyyMMdd-HHmmss><ext>".
std::filesystem::path DefaultReportPath(const std::wstring& what, const wchar_t* ext);

// Page payload for the single-machine analysis report (ReportHtml::Render):
// { kind: "inventory", machine, summary, entries[] }.
Json InventoryPageJson(const InventorySnapshot& s);

} // namespace SoftwareInventory
} // namespace minisys
