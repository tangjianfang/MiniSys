#pragma once
#include "core/Scanner.h"

#include <filesystem>
#include <string>
#include <vector>

namespace minisys {

// v2.26: the CONTROLLED cleanup entry for an external AI. The AI reads the
// AiCache JSONL files, decides which paths are deletable, writes a request
// file (one path per line, or JSON lines {"path":...}), and runs
// MiniSys.exe -ai-delete <file>. The tool — not the AI — owns the safety
// rails: every path must appear in the AI cache, must still match its
// scanned size/mtime, must not be a reparse point, must not sit in a
// protected system location, and a fully-requested duplicate group always
// keeps its newest member (F1). Survivors are then deleted with the same
// PermanentDeleteOp the GUI uses, audited into the operation history, and
// every per-path verdict is written to a JSONL report.
namespace AiDelete {

struct Request {
    std::wstring raw;                    // the line as written
    std::filesystem::path path;          // parsed (bare line or "path")
    unsigned long long sizeBytes = 0;    // optional AI-side cross-check
    uint64_t lastWriteFiletime = 0;      // optional AI-side cross-check
};

enum class Status {
    Delete,             // passed every gate, pending execution
    Deleted,            // permanently deleted (execute pass)
    SkippedNotInCache,  // path is not in any AI cache file
    SkippedProtected,   // canonicalized into a protected system location
    SkippedMissing,     // no longer on disk
    SkippedReparse,     // junction / symlink — never touched
    SkippedChanged,     // size or mtime differs from the scanned snapshot
    SkippedDupGroup,    // newest of a fully-requested duplicate group (F1)
    Failed,             // delete attempted, did not fully succeed
};

struct Decision {
    std::wstring rawPath;
    std::filesystem::path path;
    Status status = Status::Delete;
    std::wstring reason;
    unsigned long long sizeBytes = 0;    // universe estimate
};

struct Plan {
    std::vector<Decision> decisions;
    size_t deleteCount = 0;
    unsigned long long deleteBytes = 0;
};

// Parse the request file: bare paths one per line ('#' comments, surrounding
// quotes stripped) and/or JSON lines with "path" / optional "sizeBytes" /
// "lastWriteFiletime". Lines that yield no path are skipped (counted).
std::vector<Request> ParseRequestFile(const std::filesystem::path& file,
                                      size_t& skippedLines);

// Load every results-*.jsonl from the AI cache dir into one universe
// (duplicate paths: first tab wins — junk before large files etc.).
std::vector<ScanItem> LoadUniverse();

// Pure evaluation — no I/O beyond the attribute queries the gates need.
Plan Evaluate(const std::vector<Request>& requests,
              const std::vector<ScanItem>& universe);

// Status → report key ("DELETED", "SKIPPED_PROTECTED", ...).
std::wstring StatusKey(Status s);

// Full pipeline used by the -ai-delete CLI: parse → load universe →
// evaluate → (unless dryRun) execute via PermanentDeleteOp → write the
// JSONL report (ai-delete-report.jsonl in the AiCache dir; a `_meta` line
// first, then one line per request). Returns a process exit code:
//   0 everything deleted or legitimately skipped
//   1 usage error (unreadable request file)
//   2 at least one FAILED
//   3 the GUI instance is running (close it first / use -takeover)
//   4 the AI cache is empty — run -ai-scan first
int Run(const std::filesystem::path& requestFile, bool dryRun,
        std::wstring& summaryOut);

} // namespace AiDelete
} // namespace minisys
