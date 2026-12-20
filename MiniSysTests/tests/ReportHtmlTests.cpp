// v2.29: the self-contained HTML report. One file, no external asset, and —
// because a product name is data from the registry — no way for that data to
// become markup: everything goes through one JSON payload inside one
// <script>, with "<" escaped.
#include <gtest/gtest.h>

#include "core/ReportHtml.h"
#include "core/SoftwareCompare.h"
#include "core/SoftwareInventory.h"
#include "util/Json.h"

#include <windows.h>

#include <filesystem>
#include <fstream>
#include <string>

namespace fs = std::filesystem;

namespace minisys {
namespace {

size_t Count(const std::string& text, const std::string& needle) {
    size_t n = 0;
    for (size_t at = text.find(needle); at != std::string::npos;
         at = text.find(needle, at + needle.size())) {
        ++n;
    }
    return n;
}

std::string ReadAll(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

SoftwareEntry Entry(const wchar_t* name, const wchar_t* version, const wchar_t* category) {
    SoftwareEntry e;
    e.matchKey = SoftwareInventory::NormalizeMatchKey(name);
    e.name = name;
    e.version = version;
    e.category = category;
    return e;
}

InventorySnapshot Snap(std::vector<SoftwareEntry> entries) {
    InventorySnapshot s;
    s.machine.host = L"HOST";
    s.generatedAt = L"2026-12-20 10:00:00";
    s.toolVersion = L"v2.29 build 160";
    s.entries = std::move(entries);
    return s;
}

TEST(ReportHtmlTests, PageIsSelfContainedAndCarriesThePayload) {
    InventorySnapshot s = Snap({ Entry(L"Git", L"2.45.1", L"dev") });
    const std::string html = ReportHtml::Render(SoftwareInventory::InventoryPageJson(s));

    EXPECT_EQ(html.rfind("<!DOCTYPE html>", 0), 0u);
    EXPECT_NE(html.find("<meta charset=\"utf-8\">"), std::string::npos);
    // The placeholder is gone and exactly one payload sits in its place.
    EXPECT_EQ(Count(html, "__MINISYS_DATA__"), 1u);
    EXPECT_EQ(Count(html, "/*__MINISYS_DATA__*/null"), 0u);
    EXPECT_NE(html.find("/*__MINISYS_DATA__*/{"), std::string::npos);
    // Nothing to fetch: one script block, no external reference.
    EXPECT_EQ(Count(html, "<script"), 1u);
    EXPECT_EQ(Count(html, "</script>"), 1u);
    EXPECT_EQ(Count(html, "<link "), 0u);
    EXPECT_EQ(Count(html, "src=\"http"), 0u);
    EXPECT_EQ(Count(html, "@import"), 0u);
    // Chinese text survives as UTF-8.
    EXPECT_NE(html.find("\xe6\x8a\xa5\xe8\xa1\xa8"), std::string::npos);   // 报表
    EXPECT_NE(html.find("\xe5\xbc\x80\xe5\x8f\x91\xe5\xb7\xa5\xe5\x85\xb7"), std::string::npos)
        << "the 开发工具 category label";   // the payload's categoryLabel
}

TEST(ReportHtmlTests, AProductNameCanNeverCloseTheScriptBlock) {
    // What a hostile or merely odd registry DisplayName must not be able to do.
    const wchar_t* hostile = L"</script><script>alert(1)</script><img src=x onerror=alert(2)>";
    InventorySnapshot s = Snap({ Entry(hostile, L"1.0", L"dev") });
    const std::string html = ReportHtml::Render(SoftwareInventory::InventoryPageJson(s));

    EXPECT_EQ(Count(html, "</script>"), 1u) << "the template's own closing tag only";
    EXPECT_EQ(Count(html, "<script"), 1u);
    EXPECT_EQ(html.find("<script>alert(1)"), std::string::npos);
    EXPECT_EQ(html.find("<img src=x"), std::string::npos);
    // The text is all there — as an escape the script reads back as "<".
    EXPECT_NE(html.find("\\u003c/script>\\u003cscript>alert(1)\\u003c/script>"),
              std::string::npos);
    EXPECT_NE(html.find("\\u003cimg src=x onerror=alert(2)>"), std::string::npos);
}

TEST(ReportHtmlTests, ComparePageRendersFromTheComparePayload) {
    InventorySnapshot o = Snap({ Entry(L"Old Only App", L"1.0", L"other"),
                                 Entry(L"Git", L"2.45.1", L"dev") });
    o.machine.host = L"OLD-PC";
    InventorySnapshot n = Snap({ Entry(L"Git", L"2.47.0", L"dev") });
    n.machine.host = L"NEW-PC";
    const CompareResult r = SoftwareCompare::Compare(o, n, CompareOptions{}, true);
    const std::string html = ReportHtml::Render(
        SoftwareCompare::ToJson(r, L"v2.29 build 160", L"2026-12-20 10:00:05"));

    EXPECT_EQ(Count(html, "/*__MINISYS_DATA__*/null"), 0u);
    EXPECT_EQ(Count(html, "</script>"), 1u);
    EXPECT_NE(html.find("\"kind\":\"compare\""), std::string::npos);
    EXPECT_NE(html.find("\"schema\":\"minisys-software-compare/1\""), std::string::npos);
    EXPECT_NE(html.find("OLD-PC"), std::string::npos);
    EXPECT_NE(html.find("\"status\":\"MISSING\""), std::string::npos);
    EXPECT_NE(html.find("\"status\":\"VERSION\""), std::string::npos);
    // U+2028 / U+2029 end a string literal in older JavaScript engines.
    InventorySnapshot weird = Snap({ Entry(L"a\u2028b\u2029c", L"1", L"dev") });
    const std::string w = ReportHtml::Render(SoftwareInventory::InventoryPageJson(weird));
    EXPECT_NE(w.find("\\u2028"), std::string::npos);
    EXPECT_NE(w.find("\\u2029"), std::string::npos);
    EXPECT_EQ(w.find("\xe2\x80\xa8"), std::string::npos);
    EXPECT_EQ(w.find("\xe2\x80\xa9"), std::string::npos);
}

TEST(ReportHtmlTests, WriteToWritesUtf8WithoutBomAndReplaces) {
    fs::path dir = fs::temp_directory_path() /
                   (L"minisys-report-" + std::to_wstring(::GetTickCount())) / L"nested";
    const fs::path file = dir / L"report.html";
    std::wstring err;
    const std::string html = ReportHtml::Render(SoftwareInventory::InventoryPageJson(
        Snap({ Entry(L"Git", L"2.45.1", L"dev") })));
    const bool written = ReportHtml::WriteTo(file, html, err);
    ASSERT_TRUE(written) << "WriteTo refused: see the error text below";
    EXPECT_TRUE(err.empty());

    const std::string first = ReadAll(file);
    EXPECT_EQ(first, html);
    const unsigned char b0 = static_cast<unsigned char>(first[0]);
    EXPECT_EQ(b0, '<') << "no BOM";
    EXPECT_FALSE(fs::exists(fs::path(file.wstring() + L".tmp")));

    // A second report takes its place whole.
    EXPECT_TRUE(ReportHtml::WriteTo(file, "<html>2</html>", err));
    EXPECT_EQ(ReadAll(file), "<html>2</html>");
    EXPECT_FALSE(fs::exists(fs::path(file.wstring() + L".tmp")));

    std::error_code ec;
    fs::remove_all(dir.parent_path(), ec);
}

TEST(ReportHtmlTests, WriteToRefusesInWordsInsteadOfFailingSilently) {
    fs::path base = fs::temp_directory_path() /
                    (L"minisys-report-" + std::to_wstring(::GetTickCount()));
    fs::create_directories(base);
    std::wstring err;

    // The parent is a file: no directory can be made there.
    const fs::path blocker = base / L"blocker";
    { std::ofstream f(blocker, std::ios::binary); f << "x"; }
    EXPECT_FALSE(ReportHtml::WriteTo(blocker / L"report.html", "x", err));
    EXPECT_FALSE(err.empty());

    // The previous report is open in another program (no sharing at all).
    const fs::path file = base / L"report.html";
    ASSERT_TRUE(ReportHtml::WriteTo(file, "first", err));
    HANDLE held = CreateFileW(file.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    ASSERT_NE(held, INVALID_HANDLE_VALUE);
    err.clear();
    const bool ok = ReportHtml::WriteTo(file, "second", err);
    const std::wstring whileHeld = err;
    CloseHandle(held);
    EXPECT_FALSE(ok);
    EXPECT_FALSE(whileHeld.empty());

    std::error_code ec;
    fs::remove_all(base, ec);
}

} // namespace
} // namespace minisys
