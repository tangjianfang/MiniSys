#pragma once
#include "core/Scanner.h"
#include "core/TabId.h"

#include <filesystem>
#include <string>
#include <vector>

namespace minisys {

// v2.26 (user request): the AI-facing TEXT cache. Every scan / search /
// analysis result is mirrored to %LOCALAPPDATA%\MiniSys\ai as JSONL — one
// self-describing JSON object per line — so an external AI can read the
// files directly, judge which paths / file types are deletable, and feed
// paths back through the -ai-delete entry (core/AiDelete.h). MiniSys acts
// as the scanning middleware; the deletion DECISION belongs to the AI, the
// deletion SAFETY RAILS stay in the tool.
//
// Layout (all UTF-8, LF-terminated, human-and-machine readable):
//   ai/results-<tab>.jsonl   — _meta header line + one row per item
//   ai/README.txt            — pointer to docs/AI-INTERFACE.md
//   ai/ai-delete-report.jsonl — written by -ai-delete (see AiDelete.h)
namespace AiCache {

// Cache directory (created on demand). %LOCALAPPDATA%\MiniSys\ai.
std::filesystem::path Dir();
// Test seam: redirect the whole cache directory.
void SetDirForTesting(const std::filesystem::path& p);

// Stable file stem per tab ("junk", "search", "largefiles", "apps",
// "foldertree", and v2.29's read-only "software"). History is NOT exported
// (OperationLog is its own store).
std::wstring TabStem(TabId tab);

// Write one tab's current rows (tmp + atomic rename; empty list writes a
// header-only file so the AI can tell "scanned, nothing found" from
// "never scanned" — no file at all). `scanAt` is the SessionService
// LastScanAt FILETIME (0 = unknown). The 软件清单 rows carry their
// matchKey / version / publisher / sources as extra columns.
bool ExportTab(TabId tab, const std::vector<ScanItem>& items,
               uint64_t scanAt, bool fromCache);

// Parse results-<tab>.jsonl back into ScanItems (loads only the fields
// the delete gate needs: path / size / mtime / risk / strategy / group /
// ruleId / recommended — plus the 软件清单 columns when present). Returns
// false when the file is absent/broken. Loading a file is not permission
// to delete from it: AiDelete::LoadUniverse leaves results-software.jsonl
// out on purpose.
bool LoadTab(TabId tab, std::vector<ScanItem>& out, uint64_t& scanAtOut);

// The little orientation note dropped next to the JSONL files.
bool WriteReadme();

// v2.27 CLI: one multi-line status report over the current cache — scope,
// per-tab row counts + scan times (age), missing files flagged. Pure read.
std::wstring StatusText();

} // namespace AiCache
} // namespace minisys
