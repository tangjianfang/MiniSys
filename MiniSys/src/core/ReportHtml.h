#pragma once
#include "util/Json.h"

#include <filesystem>
#include <string>

namespace minisys {

// v2.29: the self-contained HTML report — the page in
// core/report_template.inc, embedded in the exe, plus a page payload. One
// file, no external asset, no network: it opens on a new PC that has nothing
// installed. All text from the inventory is written through textContent in
// the page's script, and Render() escapes "<" in the payload, so a product
// name is never interpreted as markup.
namespace ReportHtml {

// `pageData` is what SoftwareInventory::InventoryPageJson or
// SoftwareCompare::ToJson return. UTF-8 HTML.
std::string Render(const Json& pageData);

// Writes UTF-8 without a BOM, through a "<file>.tmp" so an interrupted write
// never leaves a half report. `error` is a sentence for the user. A plain
// text writer — the CLI uses it for JSON snapshots too.
bool WriteTo(const std::filesystem::path& file, const std::string& utf8, std::wstring& error);

} // namespace ReportHtml
} // namespace minisys
