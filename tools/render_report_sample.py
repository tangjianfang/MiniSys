# -*- coding: utf-8 -*-
"""Design-time helper: render the docs/prototype sample compare report from the
canonical template (MiniSys/src/core/report_*.inc) + sample data.

    python -X utf8 tools/render_report_sample.py     (run from the repo root)
"""
import io
import json
import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
GB, MB = 1 << 30, 1 << 20


def machine(host, os_caption, os_version, model, cpu, ram, drives):
    return {"host": host, "user": "tjf", "osCaption": os_caption, "osVersion": os_version,
            "model": model, "cpu": cpu, "ramBytes": ram,
            "drives": [{"root": r, "totalBytes": t, "freeBytes": f} for r, t, f in drives]}


OLD_MACHINE = machine("DESKTOP-OLD7", "Microsoft Windows 11 专业版", "10.0.26100",
                      "Lenovo 20YQ001BCD", "11th Gen Intel(R) Core(TM) i7-11800H", 32 * GB,
                      [("C:\\", 476 * GB, 49 * GB), ("D:\\", 953 * GB, 210 * GB)])
NEW_MACHINE = machine("DESKTOP-NEWX", "Microsoft Windows 11 专业版", "10.0.26200",
                      "Lenovo 21F6CTO1WW", "Intel(R) Core(TM) Ultra 9 285H", 64 * GB,
                      [("C:\\", 953 * GB, 640 * GB)])


def side(versions, size=0, date="", loc="", url="", size_source="Estimated", sources=None):
    return {"versions": versions, "sizeBytes": size, "sizeSource": size_source,
            "installDate": date, "location": loc, "url": url, "sources": sources or ["Arp64"]}


def row(key, name, cat, label, status, pub, old=None, new=None, note="", warn=False):
    return {"matchKey": key, "name": name, "category": cat, "categoryLabel": label,
            "publisher": pub, "status": status, "note": note, "noteWarn": warn,
            "old": old, "new": new}


MS = "Microsoft Corporation"
ROWS = [
    # ---- 缺失 ----
    row("git", "Git", "dev", "开发工具", "MISSING", "The Git Development Community",
        side(["2.52.0"], 354 * MB, "2025-12-04", "C:\\Program Files\\Git", "https://git-scm.com/")),
    row("beyond compare", "Beyond Compare", "dev", "开发工具", "MISSING", "Scooter Software",
        side(["5.1.7.31736"], 62 * MB, "2026-06-06", "", "https://www.scootersoftware.com/")),
    row("sourcetree", "SourceTree", "dev", "开发工具", "MISSING", "Atlassian",
        side(["3.4.28"], 24 * MB, "2026-01-17", "", "", "Estimated", ["ArpUser"])),
    row("kicad", "KiCad", "dev", "开发工具", "MISSING", "KiCad",
        side(["10.0.6"], 0, "2026-09-29"), None, note="旧机未登记体积"),
    row("7-zip (x64)", "7-Zip", "sysutil", "系统工具", "MISSING", "Igor Pavlov",
        side(["26.01"], 6 * MB, "")),
    row("vlc media player", "VLC media player", "media", "影音与创作", "MISSING", "VideoLAN",
        side(["3.0.21"], 0, "", "", "https://www.videolan.org/", "Unknown", ["Arp32"])),
    row("everything (x64)", "Everything", "sysutil", "系统工具", "MISSING", "voidtools",
        side(["1.4.1.1032"], 3 * MB, "")),
    row("msys2", "MSYS2", "dev", "开发工具", "MISSING", "The MSYS2 Developers",
        side(["20260611"], 325 * MB, "", "", "", "Estimated", ["ArpUser"])),
    row("rustup", "Rustup", "dev", "开发工具", "MISSING", "",
        side(["1.29.1"], 0, "", "", "", "Unknown", ["ArpUser"])),
    row("cmake", "CMake", "dev", "开发工具", "MISSING", "Kitware",
        side(["4.2.0"], 149 * MB, "2025-12-04")),
    row("sdcc", "SDCC", "dev", "开发工具", "MISSING", "sdcc.sourceforge.net",
        side([""], 0, ""), None, note="旧机未登记版本号", warn=True),
    row("faststone capture", "FastStone Capture", "media", "影音与创作", "MISSING",
        "FastStone Corporation", side(["11.0"], 0, "", "", "", "Unknown", ["Arp32"])),
    row("clash verge", "Clash Verge", "net", "网络与远程", "MISSING", "Clash Verge Rev",
        side(["2.5.10"], 216 * MB, "")),
    row("ollama", "Ollama", "ai", "AI 工具", "MISSING", "Ollama",
        side(["0.40.22"], 3 * GB + 420 * MB, "2026-12-13", "", "https://ollama.com/", "Estimated",
             ["ArpUser"]), None, note="模型数据在用户目录，需单独迁移"),
    # ---- 部分缺失 ----
    row("python (64-bit)", "Python", "dev", "开发工具", "PARTIAL", "Python Software Foundation",
        side(["3.12.10", "3.13.7"], 157 * MB + 164 * MB, "", "", "https://www.python.org/", "Estimated",
             ["ArpUser"]),
        side(["3.13.7"], 164 * MB, "", "", "", "Estimated", ["ArpUser"]),
        note="缺少版本：3.12.10（依赖 3.12 的虚拟环境需重建）", warn=True),
    row("windows software development kit - windows", "Windows Software Development Kit", "dev",
        "开发工具", "PARTIAL", MS,
        side(["10.1.26100.4654", "10.1.26100.7175", "10.1.26100.8249"], 5 * GB + 310 * MB, "2026-01-17",
             "", "", "Estimated", ["Arp32"]),
        side(["10.1.26200.1"], 2 * GB + 300 * MB, "2026-12-20", "", "", "Estimated", ["Arp32"]),
        note="缺少版本：10.1.26100.4654 / 10.1.26100.7175 / 10.1.26100.8249"),
    # ---- 版本不同 ----
    row("visual studio community 2026", "Visual Studio Community 2026", "dev", "开发工具", "VERSION", MS,
        side(["18.8.2"], 0, "2026-01-17", "", "", "Unknown", ["Arp32"]),
        side(["18.9.1"], 0, "2026-12-19", "", "", "Unknown", ["Arp32"]),
        note="新机版本更新（18.8.2 → 18.9.1）"),
    row("node.js", "Node.js", "dev", "开发工具", "VERSION", "Node.js Foundation",
        side(["26.1.0"], 112 * MB, "2026-05-15", "C:\\Program Files\\nodejs", "https://nodejs.org/"),
        side(["22.14.0"], 108 * MB, "2026-12-19", "C:\\Program Files\\nodejs", "https://nodejs.org/"),
        note="新机版本更旧（26.1.0 → 22.14.0）", warn=True),
    row("wechat", "WeChat", "im", "通讯与协作", "VERSION", "腾讯科技(深圳)有限公司",
        side(["4.1.15.13"], 889 * MB, "", "", "", "Estimated", ["Arp32"]),
        side(["4.1.12.2"], 870 * MB, "", "", "", "Estimated", ["Arp32"]),
        note="新机版本更旧（4.1.15.13 → 4.1.12.2）", warn=True),
    row("github cli", "GitHub CLI", "dev", "开发工具", "VERSION", "GitHub, Inc.",
        side(["2.94.0"], 40 * MB, "2026-06-15", "", "https://cli.github.com/"),
        side([""], 0, "", "", "https://cli.github.com/"),
        note="新机已安装但未登记版本号，请手动确认", warn=True),
    # ---- 新增 ----
    row("powertoys", "PowerToys", "sysutil", "系统工具", "EXTRA", MS, None,
        side(["0.95.0"], 0, "2026-12-20", "", "", "Unknown", ["Appx"]), note="新电脑预装"),
    row("autohotkey", "AutoHotkey", "sysutil", "系统工具", "EXTRA", "AutoHotkey Foundation LLC", None,
        side(["2.0.19"], 0, "2026-12-20", "", "", "Unknown", ["Arp64"])),
    row("adobe acrobat", "Adobe Acrobat Reader", "office", "办公与文档", "EXTRA", "Adobe", None,
        side(["25.001.20432"], 0, "2026-12-19", "", "", "Unknown", ["Arp64"])),
    # ---- 一致 ----
    row("microsoft visual studio code (user)", "Microsoft Visual Studio Code (User)", "dev", "开发工具",
        "MATCHED", MS,
        side(["1.151.1"], 992 * MB, "2026-12-19", "", "https://code.visualstudio.com/", "Estimated",
             ["ArpUser"]),
        side(["1.151.1"], 990 * MB, "2026-12-19", "", "https://code.visualstudio.com/", "Estimated",
             ["ArpUser"])),
    row("google chrome", "Google Chrome", "browser", "浏览器", "MATCHED", "Google LLC",
        side(["159.0.8154.108"], 538 * MB, "2026-12-19", "", "https://www.google.com/chrome/", "Estimated",
             ["Arp32"]),
        side(["159.0.8154.108"], 538 * MB, "2026-12-19", "", "https://www.google.com/chrome/", "Estimated",
             ["Arp32"])),
    row("qq", "QQ", "im", "通讯与协作", "MATCHED", "腾讯科技(深圳)有限公司",
        side(["9.9.36.53644"], 1 * GB + 149 * MB, "", "", "", "Estimated", ["Arp32"]),
        side(["9.9.36.53644"], 1 * GB + 149 * MB, "", "", "", "Estimated", ["Arp32"])),
    # ---- 不参与核对 ----
    row("appx:microsoft.windowscalculator", "计算器", "inbox", "Windows 自带", "SKIPPED", MS,
        side(["2025.2501.0.0"], 0, "", "", "", "Unknown", ["Appx"]),
        side(["2026.1201.0.0"], 0, "", "", "", "Unknown", ["Appx"])),
    row("appx:microsoft.windows.photos", "照片", "inbox", "Windows 自带", "SKIPPED", MS,
        side(["26.218.1108.0006"], 616 * MB, "", "", "", "Estimated", ["ArpUser", "Appx"]),
        side(["26.218.1108.0006"], 616 * MB, "", "", "", "Estimated", ["ArpUser", "Appx"])),
]


def build_summary():
    def cnt(st):
        return sum(1 for r in ROWS if r["status"] == st)

    summary = {"matched": cnt("MATCHED"), "version": cnt("VERSION"), "partial": cnt("PARTIAL"),
               "missing": cnt("MISSING"), "extra": cnt("EXTRA"), "skipped": cnt("SKIPPED"),
               "byCategory": []}
    cats = {}
    for r in ROWS:
        c = cats.setdefault(r["category"], {
            "id": r["category"], "label": r["categoryLabel"], "old": 0, "new": 0,
            "matched": 0, "version": 0, "partial": 0, "missing": 0, "extra": 0})
        c["old"] += 1 if r["old"] else 0
        c["new"] += 1 if r["new"] else 0
        k = r["status"].lower()
        if k in c:
            c[k] += 1
    summary["byCategory"] = sorted(
        cats.values(),
        key=lambda c: -(c["missing"] * 10 + c["partial"] * 5 + c["version"] + c["extra"]))
    return summary


# The page is three raw string literals, concatenated by ReportHtml.cpp — MSVC
# caps one string literal at 16 KB, and the page is 27.
TEMPLATE_PARTS = ("report_template.inc", "report_compare.inc", "report_inventory.inc")


def load_template():
    opener, closer = u'R"MINISYS_HTML(', u')MINISYS_HTML"'
    out = []
    for name in TEMPLATE_PARTS:
        path = os.path.join(ROOT, "MiniSys", "src", "core", name)
        tpl = io.open(path, encoding="utf-8", newline="").read()
        assert tpl.startswith(opener) and tpl.rstrip().endswith(closer), name + ": template wrapper damaged"
        out.append(tpl[len(opener):].rstrip()[:-len(closer)])
    return "\n".join(out) + "\n"


def embed(template, data):
    """Put the JSON payload where the template expects it (same rule as the C++ side)."""
    marker = u"/*__MINISYS_DATA__*/null"
    assert marker in template, "data marker missing from the template"
    payload = json.dumps(data, ensure_ascii=False)
    # "</script>" inside a string would end the inline script block early.
    return template.replace(marker, u"/*__MINISYS_DATA__*/" + payload.replace(u"<", u"\\u003c"))


def main():
    data = {
        "kind": "compare", "generatedAt": "2026-12-20 14:05:12",
        "tool": "MiniSys v2.29（原型样例数据）",
        "old": {"label": "旧电脑", "host": OLD_MACHINE["host"], "generatedAt": "2026-12-19 20:11:03",
                "live": False, "total": 130, "machine": OLD_MACHINE},
        "new": {"label": "新电脑", "host": NEW_MACHINE["host"], "generatedAt": "2026-12-20 14:05:10",
                "live": True, "total": 96, "machine": NEW_MACHINE},
        "summary": build_summary(), "rows": ROWS,
    }
    out_dir = os.path.join(ROOT, "docs", "prototype")
    with io.open(os.path.join(out_dir, "sample-compare-data.json"), "w", encoding="utf-8", newline="\n") as f:
        json.dump(data, f, ensure_ascii=False, indent=1)
    with io.open(os.path.join(out_dir, "v2.29-compare-report-sample.html"), "w", encoding="utf-8", newline="\n") as f:
        f.write(embed(load_template(), data))
    s = data["summary"]
    sys.stdout.write("rows=%d missing=%d partial=%d version=%d extra=%d matched=%d skipped=%d\n" % (
        len(ROWS), s["missing"], s["partial"], s["version"], s["extra"], s["matched"], s["skipped"]))


if __name__ == "__main__":
    main()
