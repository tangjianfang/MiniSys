#pragma once
#include "core/SoftwareInventory.h"

#include <string>
#include <vector>

namespace minisys {

class Json;

// v2.29: one-to-one verification of two inventories — the old PC's snapshot
// against the new PC's — for a PC migration (docs/DESIGN-v2.29 §迁移核对算法).
// Pure functions: no I/O, no registry.

enum class CompareStatus { Missing = 0, Partial, Version, Matched, Extra, Skipped };

// What one machine has for one product (several versions of one product are
// one row: "Python 3.12.10、3.13.7").
struct CompareSide {
    std::vector<std::wstring> versions;   // distinct, in version order
    unsigned long long sizeBytes = 0;
    SizeSource sizeSource = SizeSource::Unknown;
    std::wstring installDate;
    std::wstring location;
    std::wstring reparseTarget;
    std::wstring url;
    std::vector<SoftwareSource> sources;
};

struct CompareRow {
    std::wstring matchKey;
    std::wstring name;          // the old PC's spelling when both exist
    std::wstring publisher;
    std::wstring category;      // id
    std::wstring categoryLabel;
    CompareStatus status = CompareStatus::Matched;
    std::wstring note;          // what differs, in words
    bool noteWarn = false;      // the new PC is worse / needs a manual look
    bool hasOld = false;
    bool hasNew = false;
    CompareSide oldSide;
    CompareSide newSide;
};

struct CategoryDiff {
    std::wstring id;
    std::wstring label;
    size_t oldCount = 0, newCount = 0;
    size_t matched = 0, version = 0, partial = 0, missing = 0, extra = 0;
};

struct CompareOptions {
    bool includeInbox = false;    // false: Windows-preinstalled apps → SKIPPED
    bool includeUpdates = false;  // false: updates / hotfixes      → SKIPPED
};

struct CompareResult {
    MachineInfo oldMachine;
    MachineInfo newMachine;
    std::wstring oldHost;
    std::wstring newHost;
    std::wstring oldGeneratedAt;
    std::wstring newGeneratedAt;
    size_t oldTotal = 0;          // non-hidden entries on each side
    size_t newTotal = 0;
    bool newIsLive = false;       // the new side was scanned in this process
    size_t matched = 0;
    size_t version = 0;
    size_t partial = 0;
    size_t missing = 0;
    size_t extra = 0;
    size_t skipped = 0;
    std::vector<CategoryDiff> byCategory;
    std::vector<CompareRow> rows;   // actionable first, then category, then name

    // Rows the user still has to act on; `compare` exits with 2 when non-zero.
    size_t Actionable() const { return missing + partial; }
};

namespace SoftwareCompare {

// "MISSING" / "PARTIAL" / "VERSION" / "MATCHED" / "EXTRA" / "SKIPPED".
const wchar_t* StatusKey(CompareStatus s);

CompareResult Compare(const InventorySnapshot& oldSnap, const InventorySnapshot& newSnap,
                      const CompareOptions& opt, bool newIsLive);

// Page payload for ReportHtml::Render and for `compare --json`:
// { kind: "compare", old, new, summary, rows[] }.
Json ToJson(const CompareResult& r, const std::wstring& toolVersion,
            const std::wstring& generatedAt);

} // namespace SoftwareCompare
} // namespace minisys
