#pragma once
#include "core/SoftwareUninstall.h"

#include <windows.h>

#include <functional>
#include <memory>
#include <vector>

namespace minisys {

// v2.30: the 卸载 dialog of the 软件清单 page — one window, three phases:
// confirm (per-item checkboxes, the exact command, warnings), running (a
// status per row, a progress bar, a log), result. Docs:
// docs/DESIGN-v2.30-software-uninstall.md, prototype:
// docs/prototype/v2.30-software-uninstall.html.
namespace uninstall_dlg {

// What the user ticked, with plans built for the chosen silent option.
struct Request {
    std::vector<SoftwareUninstall::Target> targets;
    bool silent = false;
};

// Starts the run on the SessionService worker. Returns false when another
// task holds the worker. The starter keeps the RunState alive as long as the
// worker needs it.
using Starter = std::function<bool(const Request& req,
                                   std::shared_ptr<SoftwareUninstall::RunState> run)>;

struct Result {
    bool ran = false;     // at least one uninstaller was started
    bool rescan = false;  // the user clicked 重新扫描
};

Result Show(HWND owner, HINSTANCE inst, std::vector<SoftwareUninstall::Target> targets,
            const Starter& start);

} // namespace uninstall_dlg
} // namespace minisys
