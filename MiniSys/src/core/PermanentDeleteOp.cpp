#include "core/PermanentDeleteOp.h"

#include "core/GuardRails.h"
#include "core/OperationLog.h"
#include "util/Logger.h"
#include "util/PathUtils.h"
#include "util/StringUtils.h"

#include <windows.h>

namespace fs = std::filesystem;

namespace minisys {

PermanentDeleteOp::PermanentDeleteOp(fs::path path, unsigned long long sizeBytes)
    : path_(std::move(path)) {
    rec_.id = OperationLog::NewId();
    rec_.type = OpType::PermanentDelete;
    rec_.source = path_.wstring();
    rec_.sizeBytes = sizeBytes;
    rec_.isReversible = false;   // the whole point — no staging, no undo
}

bool PermanentDeleteOp::Execute(std::wstring& errOut) {
    auto fail = [&](const std::wstring& err) {
        rec_.status = OpStatus::Failed;
        rec_.note = err;
        OperationLog::Instance().Append(rec_);
        errOut = err;
        return false;
    };

    // Defense in depth (same standalone checks as QuarantineOp::Execute).
    if (!FileExists(path_) && !DirExists(path_)) {
        return fail(L"路径已不存在");
    }
    // r7-05 B5 pattern: a TOCTOU swap to a junction must never get its
    // target touched. RemoveAllLongPath would only remove the LINK anyway,
    // but refusing up front keeps the error message honest.
    if (IsReparsePoint(path_)) {
        return fail(L"路径已成为链接（junction/符号链接），拒绝操作");
    }
    if (GuardRails::IsProtectedPath(path_)) {
        return fail(L"受保护系统路径，拒绝操作");
    }

    // \\?\-prefixed recursive delete: poisoned leaf names, read-only
    // attributes and long paths all handled; reparse children never
    // followed (PathUtils RemoveAllLongPath, r7-verified).
    std::vector<std::wstring> survivors;
    size_t failed = RemoveAllLongPath(path_.wstring(), &survivors);
    bool gone = !FileExists(path_) && !DirExists(path_);
    if (failed > 0 || !survivors.empty() || !gone) {
        return fail(FormatW(
            L"永久删除失败：%zu 项无法删除（文件仍在，可稍后重试）",
            survivors.empty() ? failed : survivors.size()));
    }

    rec_.status = OpStatus::Success;
    rec_.note = L"已永久删除（未经过回收站，不可还原）";
    OperationLog::Instance().Append(rec_);
    return true;
}

bool PermanentDeleteOp::Undo(std::wstring& errOut) {
    errOut = L"永久删除不可还原（如需找回请使用文件恢复工具，成功率随时间降低）";
    return false;
}

} // namespace minisys
