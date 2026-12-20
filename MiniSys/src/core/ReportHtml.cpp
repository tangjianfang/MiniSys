#include "core/ReportHtml.h"

#include "util/Logger.h"
#include "util/StringUtils.h"

#include <windows.h>

#include <cstring>
#include <fstream>

namespace minisys {
namespace ReportHtml {
namespace {

// The whole report page as adjacent string literals. MSVC caps one literal at
// 16 KB (C2026) and the page is 27, so it is kept in three parts that each
// hold a whole section: shell + CSS + shared helpers, the migration compare
// page, the inventory page. tools/render_report_sample.py joins the same
// files for the design-time sample.
const char kTemplate[] =
#include "core/report_template.inc"
#include "core/report_compare.inc"
#include "core/report_inventory.inc"
;

const char kMarker[] = "/*__MINISYS_DATA__*/null";

} // namespace

std::string Render(const Json& pageData) {
    const std::wstring payload = pageData.Dump();
    // The payload sits inside a <script> block. "<" is escaped so a name like
    // "</script><img onerror=…>" cannot close it early; U+2028 / U+2029 end a
    // string literal in older JavaScript engines.
    std::wstring safe;
    safe.reserve(payload.size() + 64);
    for (wchar_t c : payload) {
        switch (c) {
            case L'<':   safe += L"\\u003c"; break;
            case 0x2028: safe += L"\\u2028"; break;
            case 0x2029: safe += L"\\u2029"; break;
            default:     safe += c; break;
        }
    }
    const std::string tpl(kTemplate);
    const size_t at = tpl.find(kMarker);
    if (at == std::string::npos) {
        // Pinned by ReportHtmlTests; the page then says 报告缺少数据。
        MS_LOG_WARN(L"ReportHtml: data marker missing from the template");
        return tpl;
    }
    return tpl.substr(0, at) + "/*__MINISYS_DATA__*/" + WideToUtf8(safe) +
           tpl.substr(at + std::strlen(kMarker));
}

bool WriteTo(const std::filesystem::path& file, const std::string& utf8, std::wstring& error) {
    error.clear();
    try {
        if (!file.parent_path().empty()) std::filesystem::create_directories(file.parent_path());
        std::filesystem::path tmp = file;
        tmp += L".tmp";
        {
            std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
            if (!f) {
                error = L"无法创建报表文件：" + file.wstring();
                return false;
            }
            f.write(utf8.data(), static_cast<std::streamsize>(utf8.size()));
            f.flush();
            if (!f.good()) {
                f.close();
                DeleteFileW(tmp.c_str());
                error = L"报表写入不完整（磁盘空间不足？）：" + file.wstring();
                return false;
            }
        }
        if (!MoveFileExW(tmp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            const DWORD rc = GetLastError();
            DeleteFileW(tmp.c_str());
            // 32 = the previous report is still open in another program.
            error = rc == ERROR_SHARING_VIOLATION
                        ? L"上一份报表正被其他程序占用，请先关闭它：" + file.wstring()
                        : FormatW(L"无法写入报表（错误 %lu）：%s", rc, file.c_str());
            return false;
        }
        return true;
    } catch (const std::exception& ex) {
        error = L"无法写入报表：" + file.wstring() + L"（" + Utf8ToWide(ex.what()) + L"）";
        return false;
    }
}

} // namespace ReportHtml
} // namespace minisys
