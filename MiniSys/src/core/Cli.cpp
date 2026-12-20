#include "core/Cli.h"

#include "core/TabId.h"
#include "util/StringUtils.h"

namespace minisys {
namespace cli {

bool TryTabFromName(const std::wstring& name, int& tabOut) {
    if (IEquals(name, L"junk"))        { tabOut = static_cast<int>(TabId::Junk); return true; }
    if (IEquals(name, L"largefiles"))  { tabOut = static_cast<int>(TabId::LargeFiles); return true; }
    if (IEquals(name, L"apps"))        { tabOut = static_cast<int>(TabId::Apps); return true; }
    if (IEquals(name, L"foldertree"))  { tabOut = static_cast<int>(TabId::FolderTree); return true; }
    if (IEquals(name, L"software"))    { tabOut = static_cast<int>(TabId::Software); return true; }
    return false;
}

Command Parse(const std::vector<std::wstring>& args) {
    Command c;
    bool haveCommand = false;

    for (size_t i = 0; i < args.size(); ++i) {
        const std::wstring& a = args[i];
        auto next = [&](std::wstring& out) -> bool {
            if (i + 1 >= args.size()) return false;
            out = args[++i];
            return true;
        };

        // ---- command words (first one wins; later ones are treated as
        // options so `scan search` doesn't silently do two things) ----
        if (!haveCommand) {
            if (IEquals(a, L"scan") || IEquals(a, L"-ai-scan")) {
                c.action = Action::Scan;
                haveCommand = true;
                continue;
            }
            if (IEquals(a, L"search")) {
                c.action = Action::Search;
                haveCommand = true;
                continue;
            }
            if (IEquals(a, L"delete") || IEquals(a, L"-ai-delete")) {
                c.action = Action::Delete;
                haveCommand = true;
                continue;
            }
            if (IEquals(a, L"status")) {
                c.action = Action::Status;
                haveCommand = true;
                continue;
            }
            if (IEquals(a, L"inventory")) {
                c.action = Action::Inventory;
                haveCommand = true;
                continue;
            }
            if (IEquals(a, L"compare")) {
                c.action = Action::Compare;
                haveCommand = true;
                continue;
            }
            if (IEquals(a, L"help") || IEquals(a, L"--help") || IEquals(a, L"-h") ||
                IEquals(a, L"/?")) {
                c.action = Action::Help;
                c.explicitHelp = true;
                haveCommand = true;
                continue;
            }
        }

        // ---- v2.29 options (inventory / compare only): `--opt value` and
        // `--opt=value`. The older commands keep their parsing unchanged —
        // `delete --json req.json` must still mean the request file. ----
        // A missing value is a usage error, never a silent default.
        auto optValue = [&](const wchar_t* name, std::wstring& out) -> bool {
            const std::wstring opt(name);
            if (IEquals(a, opt)) {
                if (!next(out) || out.empty() || out[0] == L'-') c.action = Action::Help;
                return true;
            }
            if (a.size() > opt.size() + 1 &&
                IEquals(a.substr(0, opt.size() + 1), opt + L"=")) {
                out = a.substr(opt.size() + 1);
                if (out.empty()) c.action = Action::Help;
                return true;
            }
            return false;
        };
        const bool newCommand = c.action == Action::Inventory || c.action == Action::Compare;

        if (newCommand &&
            (optValue(L"--out", c.outJson) || optValue(L"--html", c.outHtml) ||
             optValue(L"--json", c.outJson))) {
            if (c.action == Action::Help) return c;
        } else if (IEquals(a, L"--all") || IEquals(a, L"--include-hidden")) {
            c.includeHidden = true;
        } else if (IEquals(a, L"--no-appx")) {
            c.noAppx = true;
        } else if (IEquals(a, L"--no-components")) {
            c.noComponents = true;
        } else if (IEquals(a, L"--include-inbox")) {
            c.includeInbox = true;
        } else if (IEquals(a, L"--include-updates")) {
            c.includeUpdates = true;
        } else if (IEquals(a, L"--open")) {
            c.openReport = true;
        } else if (a.size() >= 2 && a[0] == L'-' && newCommand) {
            c.action = Action::Help;   // typo in a new command's flag
            return c;
        } else if (IEquals(a, L"--tab")) {
            if (!next(c.tab)) { c.action = Action::Help; return c; }
            if (!IEquals(c.tab, L"all")) {
                int t = 0;
                if (!TryTabFromName(c.tab, t)) { c.action = Action::Help; return c; }
            }
        } else if (IEquals(a, L"--path") || IEquals(a, L"--match-path")) {
            c.matchPath = true;
        } else if (IEquals(a, L"--dry-run") || IEquals(a, L"-dry-run")) {
            // v2.26 spelled it with a single dash — both accepted.
            c.dryRun = true;
        } else if (IEquals(a, L"-takeover") || IEquals(a, L"--takeover")) {
            c.takeover = true;
        } else if (IEquals(a, L"--query") || IEquals(a, L"-q")) {
            if (!next(c.query)) { c.action = Action::Help; return c; }
        } else if (a.size() >= 1 && a[0] != L'-' && a[0] != L'/') {
            // Bare value: the command's free operand (search query, the
            // delete request file, or compare's old / new snapshot).
            if (c.action == Action::Search && c.query.empty()) {
                c.query = a;
            } else if (c.action == Action::Delete && c.deleteFile.empty()) {
                c.deleteFile = a;
            } else if (c.action == Action::Compare && c.oldFile.empty()) {
                c.oldFile = a;
            } else if (c.action == Action::Compare && c.newFile.empty()) {
                c.newFile = a;
            } else if (newCommand) {
                // A third snapshot, or `inventory out.json`: not what the
                // command takes (the output is --out / --html) — say so.
                c.action = Action::Help;
                return c;
            }
            // Scan/status ignore bare operands (nothing meaningful to take).
        } else if (IEquals(a, L"-ai-scan")) {
            // legacy flag after a command word — already handled above when
            // it was the command; as an option it means nothing
        }
        // Unknown flags are ignored (forward compatibility).
    }

    // Postconditions.
    if (c.action == Action::Search && c.query.empty()) c.action = Action::Help;
    if (c.action == Action::Delete && c.deleteFile.empty()) c.action = Action::Help;
    if (c.action == Action::Compare && c.oldFile.empty()) c.action = Action::Help;
    // Legacy form: `-ai-delete <file>` arrives as command + operand ✓;
    // `-ai-scan` alone is complete ✓.
    return c;
}

std::wstring Usage() {
    return
        L"MiniSys CLI — 磁盘瘦身助手（无头模式，供 AI/自动化使用）\n"
        L"\n"
        L"用法: MiniSys.exe <命令> [选项]        （无参数 = 启动图形界面）\n"
        L"\n"
        L"命令:\n"
        L"  scan   [--tab junk|largefiles|apps|foldertree|software|all]\n"
        L"         扫描并刷新 AI 文本缓存（默认全部五页，含软件清单 software；\n"
        L"         results-software.jsonl 是只读清单，delete 不接受其中的路径）\n"
        L"  search <查询词> [--path]\n"
        L"         经文件索引搜索（--path 匹配完整路径；支持 folder:/file:/ext: 过滤词），\n"
        L"         结果写入 results-search.jsonl\n"
        L"  delete <请求文件> [--dry-run]\n"
        L"         按缓存路径受控永久删除（先 --dry-run 演练；逐项裁决见\n"
        L"         ai-delete-report.jsonl）\n"
        L"  inventory [--out 清单.json] [--html 报表.html] [--all] [--no-appx]\n"
        L"           [--no-components] [--open]\n"
        L"         读取本机已安装软件（注册表 + 商店应用）和运行时安装的包与扩展（VS Code\n"
        L"         扩展、npm 等全局包、Python 包、浏览器扩展），写出清单 JSON 和分析报表\n"
        L"         HTML（默认写到桌面）。--all 含隐藏组件；--no-appx 跳过商店应用；\n"
        L"         --no-components 跳过包与扩展；--open 生成后用浏览器打开报表。只读，不改系统\n"
        L"  compare <旧机清单.json> [新机清单.json]\n"
        L"          [--html 报表.html] [--json 结果.json] [--include-inbox]\n"
        L"          [--include-updates] [--open]\n"
        L"         换机迁移逐项核对：缺失 / 部分缺失 / 版本不同 / 新增 / 一致。\n"
        L"         省略新机清单 = 当场扫描本机；报表默认写到桌面\n"
        L"  status\n"
        L"         当前扫描范围、各页缓存快照行数/时间、磁盘剩余空间\n"
        L"  help   显示本帮助\n"
        L"\n"
        L"兼容: -ai-scan 等同 scan；-ai-delete <文件> 等同 delete <文件>。\n"
        L"AI 缓存目录: %LOCALAPPDATA%\\MiniSys\\ai   契约: docs/AI-INTERFACE.md\n"
        L"\n"
        L"退出码: 0 成功；1 用法/文件错误；2 有删除失败（compare: 有缺失或部分缺失，\n"
        L"        即还有待办）；3 GUI 正在运行；4 缓存为空；5 超时/worker 忙";
}

} // namespace cli
} // namespace minisys
