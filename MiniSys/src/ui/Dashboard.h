#pragma once
#include "core/Scanner.h"

#include <windows.h>

#include <string>
#include <vector>

namespace minisys {
namespace dashboard {

// v2.29: the 软件清单 page's summary strip — four KPI tiles on the left, the
// largest categories as bars on the right. It is an owner-drawn STATIC with
// the info card's look (MainWindow's WM_DRAWITEM calls Draw); the model is
// built from the page's rows, so it works for cached results too. A tile or
// bar is also a filter: clicking one narrows the list to that category.

struct Tile {
    std::wstring value;      // "165" / "70.41 GB"
    std::wstring label;      // 已安装软件（项）
    std::wstring category;   // click target — the filter to apply, "" = all
};

struct Bar {
    std::wstring id;         // category id
    std::wstring label;
    size_t count = 0;
    unsigned long long bytes = 0;
};

constexpr size_t kMaxBars = 7;

struct Model {
    std::vector<Tile> tiles;          // four, when there are rows
    std::vector<Bar> bars;            // the largest categories, ≤ kMaxBars
    size_t moreCategories = 0;        // categories that did not fit
    size_t moreItems = 0;             // … and how many rows they hold
    unsigned long long moreBytes = 0;
    unsigned long long barMaxBytes = 1;
    std::wstring activeCategory;      // the filter in force (drawn highlighted)
    std::wstring placeholder;         // drawn alone when there are no rows
};

// Summary of `rows` (the page's rows after its text filter). Pure.
// `filteredOut`: the page holds rows but none pass the filter — the strip
// then says so instead of the never-scanned placeholder.
Model Build(const std::vector<ScanItem>& rows, const std::wstring& activeCategory,
            bool filteredOut = false);

// Paints `model` into the owner-drawn static (DRAWITEMSTRUCT of
// IDC_LABEL_DASH). High-contrast themes use the system colours.
void Draw(const DRAWITEMSTRUCT& dis, const Model& model);

// The filter a click selects. False = nothing under the pointer; true and
// `categoryOut` = the category to show ("" = all of them).
bool HitTest(const Model& model, POINT pt, HWND ctl, std::wstring& categoryOut);

} // namespace dashboard
} // namespace minisys
