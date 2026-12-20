#pragma once
#include "core/SoftwareInventory.h"
#include "core/Scanner.h"   // ProgressFn
#include "platform/SystemSignals.h"

#include <vector>

namespace minisys {

// v2.30: the 参考 information of the 软件清单 page. Everything here is read
// only, and the matching is pure so the tests feed it a made-up snapshot.
namespace SoftwareSignals {

// Fills entry.signals from one system snapshot: processes whose image (or
// package family) belongs to the entry, services whose binary lives under its
// install location, Run / RunOnce entries pointing into it. When install
// locations nest, the longest match wins.
void Attach(std::vector<SoftwareEntry>& entries, const SystemSnapshot& sys);

// Days between "yyyy-MM-dd" and today; -1 when unknown. 0 = installed today.
int DaysSince(const std::wstring& isoDate);

// Size of a directory tree with a time limit. A package with tens of
// thousands of small files takes seconds on a cold cache, and the scan must
// not wait for it: `complete` is false when `deadline` (a GetTickCount64
// value) passed first. Reparse points are not followed.
unsigned long long SizeWithDeadline(const std::filesystem::path& root, ULONGLONG deadline,
                                    bool& complete);

// Measures %LOCALAPPDATA%\Packages\<family name> of every MSIX entry that has
// one (it is removed with the package). Blocks until done.
void MeasureAppData(std::vector<SoftwareEntry>& entries, const ProgressFn& progress = nullptr);

// v2.31: the folders of runtime components (packages and extensions), each
// with a 150 ms limit — a big one is reported without a size instead of
// stalling the scan. Blocks until done.
void MeasureComponents(std::vector<SoftwareEntry>& entries);

// installedDays and the hint tags, from what the scan gathered.
void Finalize(std::vector<SoftwareEntry>& entries);

} // namespace SoftwareSignals
} // namespace minisys
