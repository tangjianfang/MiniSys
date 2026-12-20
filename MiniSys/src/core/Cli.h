#pragma once
#include <string>
#include <vector>

namespace minisys {
namespace cli {

// v2.27: the headless command line. Everything the GUI can do that an
// external AI / automation needs is reachable from here:
//
//   MiniSys.exe scan   [--tab junk|largefiles|apps|foldertree|software|all]
//   MiniSys.exe search <query> [--path]        (--path = match full path)
//   MiniSys.exe delete <request-file> [--dry-run]
//   MiniSys.exe inventory [--out 清单.json] [--html 报表.html]
//                         [--all] [--no-appx] [--no-components] [--open]
//   MiniSys.exe compare <旧机清单.json> [新机清单.json]
//                         [--html 报表.html] [--json 结果.json]
//                         [--include-inbox] [--include-updates] [--open]
//   MiniSys.exe status
//   MiniSys.exe help
//
// Legacy v2.26 flags stay as aliases: -ai-scan == scan, -ai-delete == delete.
// Anything else (or no arguments at all) launches the GUI.
// v2.29: inventory / compare are read-only — they read the registry and the
// package list and write report files, nothing else.
enum class Action { Gui, Scan, Search, Delete, Status, Help, Inventory, Compare };

struct Command {
    Action action = Action::Gui;
    std::wstring tab = L"all";       // scan: junk|largefiles|apps|foldertree|software|all
    std::wstring query;              // search
    bool matchPath = false;          // search --path
    std::wstring deleteFile;         // delete
    bool dryRun = false;             // delete --dry-run
    bool takeover = false;           // GUI mode: close a running instance

    // v2.29
    std::wstring oldFile;            // compare: the old PC's snapshot
    std::wstring newFile;            // compare: the new PC's snapshot ("" = scan this PC now)
    std::wstring outJson;            // inventory --out / compare --json
    std::wstring outHtml;            // inventory --html / compare --html
    bool includeHidden = false;      // inventory --all
    bool noAppx = false;             // inventory --no-appx
    bool noComponents = false;       // inventory --no-components (v2.31)
    bool includeInbox = false;       // compare --include-inbox
    bool includeUpdates = false;     // compare --include-updates
    bool openReport = false;         // --open

    // Action::Help was ASKED FOR (help / --help / -h / /?). A usage error
    // also maps to Help — but prints usage and exits 1, so a script that
    // mistypes `--tab junky` does not mistake it for a successful scan.
    bool explicitHelp = false;
};

// Parse argv (WITHOUT the program name). Unknown flags are ignored — the
// command word decides; malformed usage maps to Help so the caller prints
// usage instead of doing something surprising. inventory / compare are the
// exception: they are new, so an unknown flag there is a typo and maps to Help.
Command Parse(const std::vector<std::wstring>& args);

std::wstring Usage();   // the full help text (also the `help` command body)

// "junk" → TabId::Junk, … ; false for "all"/unknown.
bool TryTabFromName(const std::wstring& name, int& tabOut);

} // namespace cli
} // namespace minisys
