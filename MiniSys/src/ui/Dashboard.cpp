#include "ui/Dashboard.h"

#include "core/SoftwareInventory.h"
#include "ui/Layout.h"
#include "util/StringUtils.h"

#include <algorithm>
#include <map>

namespace minisys {
namespace dashboard {

namespace {

// Metrics in logical px (96 dpi); everything scales with the control's DPI.
constexpr int kPad = 8;
constexpr int kTileW = 164, kTileH = 50, kTileGap = 6;
constexpr int kBarRowH = 14;
constexpr int kLabelW = 96, kCountW = 44, kBytesW = 72, kBarGap = 8;

// The page's light-theme tokens (same family as the tab strip / info card).
constexpr COLORREF kHairline = RGB(0xDC, 0xDC, 0xDE);
constexpr COLORREF kTileBg   = RGB(0xF6, 0xF8, 0xFA);
constexpr COLORREF kAccent   = RGB(0x00, 0x67, 0xC0);
constexpr COLORREF kAccentBg = RGB(0xE8, 0xF1, 0xFB);
constexpr COLORREF kInk      = RGB(0x1A, 0x1A, 0x1A);
constexpr COLORREF kMuted    = RGB(0x5A, 0x5A, 0x5A);
constexpr COLORREF kWarn     = RGB(0xB2, 0x50, 0x00);
constexpr COLORREF kTrack    = RGB(0xEE, 0xF0, 0xF3);
constexpr COLORREF kFill     = RGB(0x5A, 0xA2, 0xE8);

// REVIEW-UI P0/P1: the strip is painted on every click, so the brushes and
// the value font are made once.
HBRUSH Brush(COLORREF c) {
    static std::map<COLORREF, HBRUSH> cache;
    auto it = cache.find(c);
    if (it == cache.end()) it = cache.emplace(c, CreateSolidBrush(c)).first;
    return it->second;
}

HFONT ValueFont(HWND ctl) {
    static HFONT font = nullptr;
    if (!font) {
        HFONT base = reinterpret_cast<HFONT>(SendMessageW(ctl, WM_GETFONT, 0, 0));
        LOGFONTW lf{};
        if (base && GetObjectW(base, sizeof(lf), &lf) != 0) {
            lf.lfWeight = FW_BOLD;
            lf.lfHeight = lf.lfHeight * 3 / 2;   // negative → larger
            font = CreateFontIndirectW(&lf);
        }
    }
    return font;
}

int S(HWND ctl, int v) { return UiScale(ctl, v); }

struct Geometry {
    RECT tiles[4];
    RECT label, track, count, bytes;   // x-ranges of the bar columns (y unused)
    int rowH = 0;
};

Geometry Layout(HWND ctl, const RECT& rc) {
    Geometry g{};
    const int pad = S(ctl, kPad);
    const int tw = S(ctl, kTileW), th = S(ctl, kTileH), gap = S(ctl, kTileGap);
    for (int i = 0; i < 4; ++i) {
        const int x = rc.left + pad + (i % 2) * (tw + gap);
        const int y = rc.top + pad + (i / 2) * (th + gap);
        g.tiles[i] = RECT{ x, y, x + tw, y + th };
    }
    g.rowH = S(ctl, kBarRowH);
    const int bx = rc.left + pad + 2 * tw + gap + S(ctl, 18);
    const int right = rc.right - pad;
    g.bytes = RECT{ right - S(ctl, kBytesW), 0, right, 0 };
    g.count = RECT{ g.bytes.left - S(ctl, kBarGap) - S(ctl, kCountW), 0,
                    g.bytes.left - S(ctl, kBarGap), 0 };
    g.label = RECT{ bx, 0, bx + S(ctl, kLabelW), 0 };
    g.track = RECT{ g.label.right + S(ctl, kBarGap), 0,
                    g.count.left - S(ctl, kBarGap), 0 };
    return g;
}

// The bars block is vertically centred: one row per bar, plus the
// "还有 N 个分类" line when categories did not fit.
int BarsHeight(HWND ctl, const Model& m) {
    const size_t rows = m.bars.size() + (m.moreCategories ? 1 : 0);
    return static_cast<int>(rows) * S(ctl, kBarRowH);
}

// Palette: the light-theme token, or the system colour under high contrast.
struct Palette {
    bool hc;
    COLORREF ink, muted, accent, accentBg, tileBg, tileLine, track, fill;
};
Palette Colors() {
    HIGHCONTRASTW hc{ sizeof(hc) };
    Palette p;
    p.hc = SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(hc), &hc, 0) &&
           (hc.dwFlags & HCF_HIGHCONTRASTON);
    p.ink      = p.hc ? GetSysColor(COLOR_WINDOWTEXT) : kInk;
    p.muted    = p.hc ? GetSysColor(COLOR_GRAYTEXT)   : kMuted;
    p.accent   = p.hc ? GetSysColor(COLOR_HIGHLIGHT)  : kAccent;
    p.accentBg = p.hc ? GetSysColor(COLOR_WINDOW)     : kAccentBg;
    p.tileBg   = p.hc ? GetSysColor(COLOR_WINDOW)     : kTileBg;
    p.tileLine = p.hc ? GetSysColor(COLOR_WINDOWFRAME): kHairline;
    p.track    = p.hc ? GetSysColor(COLOR_3DFACE)     : kTrack;
    p.fill     = p.hc ? GetSysColor(COLOR_HIGHLIGHT)  : kFill;
    return p;
}

void Text(HDC dc, const RECT& rc, const std::wstring& s, COLORREF color, UINT fmt) {
    SetTextColor(dc, color);
    RECT r = rc;
    DrawTextW(dc, s.c_str(), -1, &r, fmt | DT_SINGLELINE | DT_NOPREFIX | DT_VCENTER |
                                        DT_END_ELLIPSIS);
}

} // namespace

Model Build(const std::vector<ScanItem>& rows, const std::wstring& activeCategory,
            bool filteredOut) {
    Model m;
    m.activeCategory = activeCategory;
    if (rows.empty()) {
        m.placeholder = filteredOut
            ? L"没有符合筛选条件的软件 —— 清空筛选框，或点上方「分类 ▾」选全部分类"
            : L"点「扫描」读取本机已安装软件 —— 这是只读清单，不会删除或修改任何东西";
        return m;
    }
    unsigned long long bytes = 0, arp = 0, appx = 0, other = 0, components = 0;
    std::map<std::wstring, Bar> byCat;
    for (const auto& it : rows) {
        Bar& b = byCat[it.category];
        b.id = it.category;
        b.label = SoftwareInventory::CategoryLabel(it.category);
        ++b.count;
        b.bytes += it.sizeBytes;
        m.barMaxBytes = std::max(m.barMaxBytes, b.bytes);
        if (it.category == L"other") ++other;
        // v2.31: packages and extensions installed at run time are in the
        // bars, but not in "已安装软件" or its size: they are not programs.
        if (SoftwareInventory::IsComponentCategory(it.category)) {
            ++components;
            continue;
        }
        bytes += it.sizeBytes;
        const bool isAppx = it.sources.find(L"Appx") != std::wstring::npos;
        if (isAppx) ++appx;
        if (it.sources.find(L"Arp") != std::wstring::npos) ++arp;
    }
    // Largest first; ties keep the category table's own order.
    std::vector<Bar> bars;
    bars.reserve(byCat.size());
    for (const auto& kv : byCat) bars.push_back(kv.second);
    auto rank = [](const Bar& b) {
        const auto& cats = SoftwareInventory::BuiltinCategories();
        for (size_t i = 0; i < cats.size(); ++i) {
            if (cats[i].first == b.id) return i;
        }
        return cats.size();
    };
    std::stable_sort(bars.begin(), bars.end(), [&](const Bar& a, const Bar& b) {
        return a.count != b.count ? a.count > b.count : rank(a) < rank(b);
    });
    if (bars.size() > kMaxBars) {
        m.moreCategories = bars.size() - kMaxBars;
        for (size_t i = kMaxBars; i < bars.size(); ++i) {
            m.moreItems += bars[i].count;
            m.moreBytes += bars[i].bytes;
        }
        bars.resize(kMaxBars);
    }
    m.bars = std::move(bars);
    m.tiles.push_back(Tile{ std::to_wstring(rows.size() - components), L"已安装软件（项）", L"" });
    m.tiles.push_back(Tile{ FormatSize(bytes), L"体积合计（估算 + 实测）", L"" });
    if (components) {
        // The third number is the packages and extensions, counted apart above.
        m.tiles.push_back(Tile{ std::to_wstring(arp) + L" / " + std::to_wstring(appx) + L" / " +
                                    std::to_wstring(components),
                                L"程序 / 商店 / 包与扩展", L"" });
    } else {
        m.tiles.push_back(Tile{ std::to_wstring(arp) + L" / " + std::to_wstring(appx),
                                L"传统程序 / 商店应用", L"" });
    }
    m.tiles.push_back(Tile{ std::to_wstring(other), L"未分类（点此只看）", L"other" });
    return m;
}

void Draw(const DRAWITEMSTRUCT& dis, const Model& model) {
    HDC dc = dis.hDC;
    const RECT rc = dis.rcItem;
    const Palette pal = Colors();

    // The card: white surface with a hairline border, like the info strip.
    if (pal.hc) {
        FillRect(dc, &rc, GetSysColorBrush(COLOR_WINDOW));
    } else {
        FillRect(dc, &rc, reinterpret_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));
        FrameRect(dc, &rc, Brush(kHairline));
    }

    HFONT base = reinterpret_cast<HFONT>(SendMessageW(dis.hwndItem, WM_GETFONT, 0, 0));
    HFONT big = ValueFont(dis.hwndItem);
    HGDIOBJ old = base ? SelectObject(dc, base) : nullptr;
    SetBkMode(dc, TRANSPARENT);

    if (!model.placeholder.empty()) {
        RECT r = rc;
        Text(dc, r, model.placeholder, pal.muted, DT_CENTER);
        if (old) SelectObject(dc, old);
        return;
    }

    const Geometry g = Layout(dis.hwndItem, rc);

    // ---- KPI tiles (2 × 2) ----
    for (size_t i = 0; i < model.tiles.size() && i < 4; ++i) {
        const auto& tile = model.tiles[i];
        const RECT& t = g.tiles[i];
        const bool on = !tile.category.empty() && tile.category == model.activeCategory;
        FillRect(dc, &t, Brush(on ? pal.accentBg : pal.tileBg));
        FrameRect(dc, &t, Brush(on ? pal.accent : pal.tileLine));
        // value (bold, larger) above, label below
        if (big) SelectObject(dc, big);
        RECT vr{ t.left + S(dis.hwndItem, 10), t.top + S(dis.hwndItem, 5),
                 t.right - S(dis.hwndItem, 6), t.top + S(dis.hwndItem, 30) };
        COLORREF vc = pal.ink;
        if (!pal.hc && i == 3 && tile.value != L"0") vc = kWarn;   // 未分类
        Text(dc, vr, tile.value, on ? pal.accent : vc, DT_LEFT);
        if (base) SelectObject(dc, base);
        RECT lr{ t.left + S(dis.hwndItem, 10), t.top + S(dis.hwndItem, 29),
                 t.right - S(dis.hwndItem, 6), t.bottom - S(dis.hwndItem, 3) };
        Text(dc, lr, tile.label, pal.muted, DT_LEFT);
    }

    // ---- category bars ----
    const int top = rc.top + ((rc.bottom - rc.top) - BarsHeight(dis.hwndItem, model)) / 2;
    const int rowH = g.rowH;
    for (size_t i = 0; i < model.bars.size(); ++i) {
        const auto& bar = model.bars[i];
        const int y = top + static_cast<int>(i) * rowH;
        const bool on = bar.id == model.activeCategory;
        RECT lr = g.label; lr.top = y; lr.bottom = y + rowH;
        Text(dc, lr, bar.label, on ? pal.accent : pal.ink, DT_LEFT);
        // track: full-width groove, fill proportional to the largest category
        RECT tr = g.track;
        tr.top = y + (rowH - S(dis.hwndItem, 9)) / 2;
        tr.bottom = tr.top + S(dis.hwndItem, 9);
        FillRect(dc, &tr, Brush(pal.track));
        const int trackW = tr.right - tr.left;
        const int fillW = static_cast<int>(static_cast<double>(bar.bytes) * trackW /
                                           static_cast<double>(model.barMaxBytes));
        if (fillW > 0) {
            RECT fr = tr;
            fr.right = tr.left + std::max(fillW, S(dis.hwndItem, 2));
            FillRect(dc, &fr, Brush(pal.fill));
        }
        RECT cr = g.count; cr.top = y; cr.bottom = y + rowH;
        Text(dc, cr, std::to_wstring(bar.count) + L" 项", pal.muted, DT_RIGHT);
        RECT br = g.bytes; br.top = y; br.bottom = y + rowH;
        Text(dc, br, bar.bytes ? FormatSize(bar.bytes) : L"—", pal.muted, DT_RIGHT);
    }
    if (model.moreCategories) {
        const int y = top + static_cast<int>(model.bars.size()) * rowH;
        RECT lr = g.label; lr.top = y; lr.bottom = y + rowH;
        Text(dc, lr, L"…还有 " + std::to_wstring(model.moreCategories) + L" 个分类",
             pal.muted, DT_LEFT);
        // What the folded categories add up to, in the bar columns.
        RECT cr = g.count; cr.top = y; cr.bottom = y + rowH;
        Text(dc, cr, std::to_wstring(model.moreItems) + L" 项", pal.muted, DT_RIGHT);
        RECT br = g.bytes; br.top = y; br.bottom = y + rowH;
        Text(dc, br, model.moreBytes ? FormatSize(model.moreBytes) : L"—", pal.muted, DT_RIGHT);
    }
    if (old) SelectObject(dc, old);
}

bool HitTest(const Model& model, POINT pt, HWND ctl, std::wstring& categoryOut) {
    if (model.tiles.empty()) return false;
    RECT rc{};
    GetClientRect(ctl, &rc);
    const Geometry g = Layout(ctl, rc);
    for (size_t i = 0; i < model.tiles.size() && i < 4; ++i) {
        if (PtInRect(&g.tiles[i], pt)) {
            categoryOut = model.tiles[i].category;
            return true;
        }
    }
    const int top = rc.top + ((rc.bottom - rc.top) - BarsHeight(ctl, model)) / 2;
    RECT area{ g.label.left, top, g.bytes.right, top + BarsHeight(ctl, model) };
    if (!PtInRect(&area, pt)) return false;
    const int row = (pt.y - top) / g.rowH;
    if (row < 0 || static_cast<size_t>(row) >= model.bars.size()) {
        return false;   // the "还有 N 个分类" line
    }
    categoryOut = model.bars[static_cast<size_t>(row)].id;
    return true;
}

} // namespace dashboard
} // namespace minisys
