#pragma once
#include "core/Operation.h"
#include <filesystem>

namespace minisys {

// v2.25 (REVIEW-2026-11-13-irreversible-delete §2): the default execution
// strategy for junk/large-file/search/folder-tree items. Deletes the item
// in place — nothing is staged, cached or moved, and the space is released
// immediately. There is NO undo.
//
// Deletion goes through RemoveAllLongPath (\\?\-prefixed enumeration):
//   * survives Win32-illegal leaf names (trailing dots/spaces — r7-B1),
//   * clears read-only attributes,
//   * never follows junctions/symlinks (reparse children are removed as
//     LINKS only; r7 remove_all verified semantics).
//
// Defense in depth mirrors QuarantineOp::Execute — the op re-checks the
// essentials standalone so it is safe even if a future caller skips
// GuardRails: existence, reparse (r7-B5), protected path.
class PermanentDeleteOp : public Operation {
public:
    explicit PermanentDeleteOp(std::filesystem::path path,
                               unsigned long long sizeBytes = 0);

    bool Execute(std::wstring& errOut) override;
    bool Undo(std::wstring& errOut) override;
    const OpRecord& Record() const override { return rec_; }
    OpRecord& MutableRecord() override { return rec_; }

private:
    std::filesystem::path path_;
    OpRecord rec_;
};

} // namespace minisys
