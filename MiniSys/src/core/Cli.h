#pragma once
#include <string>
#include <vector>

namespace minisys {
namespace cli {

// v2.27: the headless command line. Everything the GUI can do that an
// external AI / automation needs is reachable from here:
//
//   MiniSys.exe scan   [--tab junk|largefiles|apps|foldertree|all]
//   MiniSys.exe search <query> [--path]        (--path = match full path)
//   MiniSys.exe delete <request-file> [--dry-run]
//   MiniSys.exe status
//   MiniSys.exe help
//
// Legacy v2.26 flags stay as aliases: -ai-scan == scan, -ai-delete == delete.
// Anything else (or no arguments at all) launches the GUI.
enum class Action { Gui, Scan, Search, Delete, Status, Help };

struct Command {
    Action action = Action::Gui;
    std::wstring tab = L"all";       // scan: junk|largefiles|apps|foldertree|all
    std::wstring query;              // search
    bool matchPath = false;          // search --path
    std::wstring deleteFile;         // delete
    bool dryRun = false;             // delete --dry-run
    bool takeover = false;           // GUI mode: close a running instance
};

// Parse argv (WITHOUT the program name). Unknown flags are ignored — the
// command word decides; malformed usage maps to Help so the caller prints
// usage instead of doing something surprising.
Command Parse(const std::vector<std::wstring>& args);

std::wstring Usage();   // the full help text (also the `help` command body)

// "junk" → TabId::Junk, … ; false for "all"/unknown.
bool TryTabFromName(const std::wstring& name, int& tabOut);

} // namespace cli
} // namespace minisys
