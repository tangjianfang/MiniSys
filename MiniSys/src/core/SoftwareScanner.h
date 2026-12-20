#pragma once
#include "core/Scanner.h"
#include "core/SoftwareInventory.h"

#include <mutex>

namespace minisys {

// v2.29: adapts SoftwareInventory to the tab pipeline (SessionService
// results, the list presenter, the result caches, the AI-cache mirror).
// Every row is display-only — RiskLevel::InfoOnly and CleanStrategy::InfoOnly
// — so no execution path can act on one (docs/DESIGN-v2.29 §只读).
class SoftwareScanner : public Scanner {
public:
    SoftwareScanner() = default;
    explicit SoftwareScanner(InventoryConfig cfg) : cfg_(std::move(cfg)) {}

    void Scan(std::vector<ScanItem>& out,
              ProgressFn progress,
              const std::atomic<bool>& cancel) override;

    // Rows for the generic list UI. `path` is the install location, or a
    // `software:<source>/<matchKey>@<version>` pseudo-path when the registry
    // has none — a string no file operation can resolve.
    static std::vector<ScanItem> ToItems(const std::vector<SoftwareEntry>& entries);

    // The last inventory this process produced (the GUI export buttons must
    // not rescan on the UI thread). `last` is empty before the first scan.
    static InventorySnapshot LastSnapshot();

    // v2.30: the inventory entry behind a list row (same product key and
    // version). False before the first scan in this process, and for a row
    // restored from an earlier session's cache — those carry no uninstall
    // command, which is why 卸载 asks for a fresh scan first.
    static bool FindEntry(const ScanItem& item, SoftwareEntry& out);

private:
    InventoryConfig cfg_;
    static std::mutex lastMu_;
    static InventorySnapshot last_;
};

} // namespace minisys
