#include "core/SoftwareInventory.h"

#include "core/SoftwareComponents.h"
#include "core/SoftwareSignals.h"
#include "core/SoftwareUninstall.h"
#include "platform/AppxPackages.h"
#include "platform/Junction.h"
#include "platform/Registry.h"
#include "util/Json.h"
#include "util/Logger.h"
#include "util/PathUtils.h"
#include "util/StringUtils.h"

#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <fstream>
#include <iterator>
#include <set>

namespace fs = std::filesystem;

namespace minisys {
namespace SoftwareInventory {
namespace {

// ------------------------------------------------------------------------------------
// small text helpers (ASCII-only on purpose: names are Chinese/English mixes and
// only ASCII has a case that matters for identity)
// ------------------------------------------------------------------------------------

bool IsDigit(wchar_t c) { return c >= L'0' && c <= L'9'; }

// Test seam for OverridesPath() (empty = %LOCALAPPDATA%\MiniSys).
std::filesystem::path g_overridesOverride;

// Call on an already-lowercased string.
bool IsAlnum(wchar_t c) {
    return (c >= L'a' && c <= L'z') || IsDigit(c);
}

std::wstring TrimWs(const std::wstring& s) {
    const size_t b = s.find_first_not_of(L" \t\r\n");
    if (b == std::wstring::npos) return {};
    const size_t e = s.find_last_not_of(L" \t\r\n");
    return s.substr(b, e - b + 1);
}

// The organisation of a certificate subject: "CN=…, O=\"Anthropic, PBC\", L=…"
// → "Anthropic, PBC". Components are split on commas outside quotes, because
// a quoted value may contain commas.
std::wstring CertificateOrganization(const std::wstring& subject) {
    std::vector<std::wstring> parts;
    std::wstring cur;
    bool quoted = false;
    for (wchar_t c : subject) {
        if (c == L'"') { quoted = !quoted; continue; }
        if (c == L',' && !quoted) { parts.push_back(TrimWs(cur)); cur.clear(); continue; }
        cur += c;
    }
    parts.push_back(TrimWs(cur));
    for (const auto& p : parts) {
        if (p.size() > 2 && (p[0] == L'O' || p[0] == L'o') && p[1] == L'=') {
            return TrimWs(p.substr(2));
        }
    }
    return {};
}

std::wstring ReadMachineValue(const wchar_t* sub, const wchar_t* value) {
    HKEY k = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, sub, 0, KEY_READ | KEY_WOW64_64KEY, &k)
        != ERROR_SUCCESS) {
        return {};
    }
    std::wstring v = TrimWs(RegReadString(k, value));
    RegCloseKey(k);
    return v;
}

bool WriteTextAtomic(const fs::path& path, const std::string& utf8) {
    auto tmp = path;
    tmp += L".tmp";
    try {
        // A relative name ("--out 清单.json") has no parent directory — and
        // create_directories("") throws, which made every relative path fail.
        std::error_code ec;
        if (!path.parent_path().empty()) fs::create_directories(path.parent_path(), ec);
        {
            std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
            if (!f) return false;
            f << utf8;
            if (!f.good()) {
                f.close();
                DeleteFileW(tmp.c_str());   // never leave a half file behind
                return false;
            }
        }
        return MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
    } catch (const std::exception& ex) {
        MS_LOG_WARN(L"WriteTextAtomic failed (%s): %hs", path.c_str(), ex.what());
        DeleteFileW(tmp.c_str());
        return false;
    }
}

std::string ReadTextFile(const fs::path& path, bool& ok) {
    ok = false;
    std::error_code ec;
    if (!fs::exists(path, ec)) return {};
    std::ifstream f(path, std::ios::binary);
    if (!f) return {};
    std::string utf8((std::istreambuf_iterator<char>(f)), {});
    // A UTF-8 BOM (editors add one) would otherwise break the JSON parser.
    if (utf8.size() >= 3 && utf8.compare(0, 3, "\xEF\xBB\xBF") == 0) utf8.erase(0, 3);
    ok = true;
    return utf8;
}

// "Microsoft.MicrosoftEdge.Stable" → "Microsoft Edge Stable": used only for
// packages whose Start-menu name could not be resolved.
std::wstring PrettifyIdentity(const std::wstring& identity) {
    std::wstring out;
    out.reserve(identity.size() + 8);
    std::wstring name = identity;
    const std::wstring kMs = L"Microsoft.";
    if (name.size() > kMs.size() && _wcsnicmp(name.c_str(), kMs.c_str(), kMs.size()) == 0) {
        name.erase(0, kMs.size());
    }
    for (size_t i = 0; i < name.size(); ++i) {
        const wchar_t c = name[i];
        if (c == L'.' || c == L'_') {
            if (!out.empty() && out.back() != L' ') out += L' ';
            continue;
        }
        if (i > 0 && c >= L'A' && c <= L'Z') {
            const wchar_t prev = name[i - 1];
            const wchar_t next = i + 1 < name.size() ? name[i + 1] : L'\0';
            // lower→Upper ("plusPlus") and the last capital of an acronym run
            // ("MSTeams" → "MS Teams")
            const bool hump = (prev >= L'a' && prev <= L'z') || IsDigit(prev);
            const bool acronym = prev >= L'A' && prev <= L'Z' && next >= L'a' && next <= L'z';
            if ((hump || acronym) && !out.empty() && out.back() != L' ') out += L' ';
        }
        out += c;
    }
    return TrimWs(out);
}

// ------------------------------------------------------------------------------------
// identity: NormalizeMatchKey
// ------------------------------------------------------------------------------------

bool IsVersionCore(const std::wstring& c) {
    // ^v?\d+(\.\d+)+[a-z0-9]*([._-][0-9a-z]+)*$   2.52.0 · 2022.3.62f3c1 · 7.1.2-25 · 7.6.11.0-x64
    size_t i = 0;
    if (i < c.size() && c[i] == L'v') ++i;
    size_t n = 0;
    while (i < c.size() && IsDigit(c[i])) { ++i; ++n; }
    if (n == 0) return false;
    bool dotted = false;
    while (i < c.size() && c[i] == L'.') {
        ++i;
        n = 0;
        while (i < c.size() && IsDigit(c[i])) { ++i; ++n; }
        if (n == 0) return false;
        dotted = true;
    }
    if (!dotted) return false;
    while (i < c.size() && IsAlnum(c[i])) ++i;
    while (i < c.size() && (c[i] == L'.' || c[i] == L'_' || c[i] == L'-')) {
        ++i;
        n = 0;
        while (i < c.size() && IsAlnum(c[i])) { ++i; ++n; }
        if (n == 0) return false;
    }
    return i == c.size();
}

bool IsDateCore(const std::wstring& c) {
    // ^\d{4}-\d{2}-\d{2}$   "(2026-06-04)" in some display names
    if (c.size() != 10 || c[4] != L'-' || c[7] != L'-') return false;
    for (size_t i = 0; i < c.size(); ++i) {
        if (i == 4 || i == 7) continue;
        if (!IsDigit(c[i])) return false;
    }
    return true;
}

bool IsArchCore(const std::wstring& c) {
    static const wchar_t* const kArch[] = {
        L"x64", L"x86", L"64-bit", L"32-bit", L"arm64", L"arm", L"amd64", L"x86_64",
        L"win64", L"win32", L"wow64", L"64bit", L"32bit",
    };
    size_t pos = 0;
    bool any = false;
    while (pos <= c.size()) {
        const size_t sp = c.find(L' ', pos);
        const std::wstring w = c.substr(pos, sp == std::wstring::npos ? std::wstring::npos : sp - pos);
        if (!w.empty()) {
            bool found = false;
            for (const wchar_t* a : kArch) {
                if (w == a) { found = true; break; }
            }
            if (!found) return false;
            any = true;
        }
        if (sp == std::wstring::npos) break;
        pos = sp + 1;
    }
    return any;
}

bool IsDropWord(const std::wstring& c) {
    // "update": Oracle spells its JRE "Java 8 Update 391" — the number after
    // it is the version (the "8" before it is the product) — so "Update 391"
    // and "Update 411" on two PCs are one product, not a missing one plus an
    // extra one.
    return c == L"version" || c == L"版本" || c == L"build" || c == L"ver" ||
           c == L"v" || c == L"update";
}

bool IsScopeMarker(const std::wstring& c) {
    return c == L"user" || c == L"current user";
}

// ------------------------------------------------------------------------------------
// categories: the keyword rule table (first match wins)
// ------------------------------------------------------------------------------------

const wchar_t* const kDev      = L"dev";
const wchar_t* const kRuntime  = L"runtime";
const wchar_t* const kDriver   = L"driver";
const wchar_t* const kBrowser  = L"browser";
const wchar_t* const kIm       = L"im";
const wchar_t* const kMedia    = L"media";
const wchar_t* const kGame     = L"game";
const wchar_t* const kAi       = L"ai";
const wchar_t* const kNet      = L"net";
const wchar_t* const kCloud    = L"cloud";
const wchar_t* const kOffice   = L"office";
const wchar_t* const kSysutil  = L"sysutil";
const wchar_t* const kSecurity = L"security";
// v2.31: runtime components (SoftwareComponents.cpp); after the programs in
// display order, so the default view still starts with the programs.
const wchar_t* const kVscodeExt = L"vscodeext";
const wchar_t* const kNodePkg = L"nodepkg";
const wchar_t* const kPyPkg = L"pypkg";
const wchar_t* const kBrowserExt = L"browserext";

struct Rule {
    const wchar_t* needle;   // lowercase
    const wchar_t* cat;
    bool inPublisher;        // false: display name, true: publisher
    // false (default): the needle must sit on word boundaries, so "git" never
    // hits "Logitech". true: plain substring, for family names that vendors
    // glue into a product name ("AntiCheatExpert", "EdrawMax", "MarkdownPad").
    bool substr = false;
};

// ORDER MATTERS. Specific families come before the broad buckets they would
// otherwise fall into ("Windows Driver Kit" is a SDK, not a driver; "微信输入法"
// is an input method, not 微信; NVIDIA FrameView SDK is a SDK, not a driver).
const Rule kRules[] = {
    // ---- families that must win over a broader bucket below ----
    { L"windows driver kit", kDev, false },
    { L"driver kit", kDev, false },
    { L"software development kit", kDev, false },
    { L"windows sdk", kDev, false },
    { L".net sdk", kDev, false },
    { L"frameview sdk", kDev, false },
    { L"oneapi", kDev, false },
    { L"vs_core", kDev, false, true },
    { L"scratch", kDev, false },
    { L"application compatibility fix database", kRuntime, false },
    { L"webview", kRuntime, false },
    { L"system informer", kSysutil, false },
    { L"vs_core", kDev, false },

    // ---- AI tools ----
    { L"copilot", kAi, false },
    { L"claude", kAi, false },
    { L"chatgpt", kAi, false },
    { L"openai", kAi, false },
    { L"ollama", kAi, false },
    { L"lm studio", kAi, false },
    { L"cursor", kAi, false },
    { L"codex", kAi, false },
    { L"kimi", kAi, false },
    { L"豆包", kAi, false },
    { L"zcode", kAi, false },
    { L"qoder", kAi, false },
    { L"windsurf", kAi, false },
    { L"trae", kAi, false },
    { L"codeium", kAi, false },
    { L"gemini", kAi, false },
    { L"deepseek", kAi, false },
    { L"cherry studio", kAi, false },
    { L"chatbox", kAi, false },
    { L"anythingllm", kAi, false },
    { L"msty", kAi, false },
    { L"jan", kAi, false },
    { L"cc switch", kAi, false },
    { L"cowork", kAi, false },
    { L"gpt", kAi, false },
    { L"anthropic", kAi, true },
    { L"openai", kAi, true },
    { L"ollama", kAi, true },

    // ---- input methods (before 通讯: 微信输入法 is not WeChat) ----
    { L"输入法", kSysutil, false },
    { L"input method", kSysutil, false },
    { L"sogou", kSysutil, false },
    { L"rime", kSysutil, false },

    // ---- browsers ----
    { L"chrome", kBrowser, false },
    { L"microsoft edge", kBrowser, false },
    { L"edge", kBrowser, false },
    { L"firefox", kBrowser, false },
    { L"brave", kBrowser, false },
    { L"opera", kBrowser, false },
    { L"vivaldi", kBrowser, false },
    { L"chromium", kBrowser, false },
    { L"browser", kBrowser, false },
    { L"浏览器", kBrowser, false },
    { L"mozilla", kBrowser, true },

    // ---- communication ----
    { L"wechat", kIm, false },
    { L"微信", kIm, false },
    { L"weixin", kIm, false },
    { L"qq", kIm, false },
    { L"tim", kIm, false },
    { L"dingtalk", kIm, false },
    { L"钉钉", kIm, false },
    { L"feishu", kIm, false },
    { L"飞书", kIm, false },
    { L"lark", kIm, false },
    { L"wecom", kIm, false },
    { L"企业微信", kIm, false },
    { L"teams", kIm, false },
    { L"discord", kIm, false },
    { L"telegram", kIm, false },
    { L"whatsapp", kIm, false },
    { L"skype", kIm, false },
    { L"zoom", kIm, false },
    { L"webex", kIm, false },
    { L"snapchat", kIm, false },
    { L"messenger", kIm, false },
    { L"thunderbird", kIm, false },
    { L"foxmail", kIm, false },
    { L"mailbird", kIm, false },
    { L"mail", kIm, false },

    // ---- cloud drives ----
    { L"onedrive", kCloud, false },
    { L"dropbox", kCloud, false },
    { L"google drive", kCloud, false },
    { L"百度网盘", kCloud, false },
    { L"baidu netdisk", kCloud, false },
    { L"阿里云盘", kCloud, false },
    { L"alipan", kCloud, false },
    { L"aliyundrive", kCloud, false },
    { L"坚果云", kCloud, false },
    { L"nutstore", kCloud, false },
    { L"syncthing", kCloud, false },
    { L"synology", kCloud, false },
    { L"nextcloud", kCloud, false },
    { L"icloud", kCloud, false },
    { L"网盘", kCloud, false },
    { L"nas", kCloud, false },

    // ---- network & remote ----
    { L"clash", kNet, false },
    { L"v2ray", kNet, false },
    { L"shadowsocks", kNet, false },
    { L"sing-box", kNet, false },
    { L"wireguard", kNet, false },
    { L"openvpn", kNet, false },
    { L"tailscale", kNet, false },
    { L"zerotier", kNet, false },
    { L"vpn", kNet, false },
    { L"加速", kNet, false },
    { L"proxy", kNet, false },
    { L"putty", kNet, false },
    { L"xshell", kNet, false },
    { L"securecrt", kNet, false },
    { L"winscp", kNet, false },
    { L"filezilla", kNet, false },
    { L"mobaxterm", kNet, false },
    { L"termius", kNet, false },
    { L"anydesk", kNet, false },
    { L"teamviewer", kNet, false },
    { L"todesk", kNet, false },
    { L"向日葵", kNet, false },
    { L"sunlogin", kNet, false },
    { L"rustdesk", kNet, false },
    { L"parsec", kNet, false },
    { L"云电脑", kNet, false },
    { L"aria2", kNet, false },
    { L"迅雷", kNet, false },
    { L"internet download manager", kNet, false },
    { L"motrix", kNet, false },
    { L"wireshark", kNet, false },
    { L"npcap", kNet, false },
    { L"winpcap", kNet, false },
    { L"fiddler", kNet, false },
    { L"charles", kNet, false },
    { L"ngrok", kNet, false },
    { L"radmin", kNet, false },

    // ---- games & platforms ----
    { L"steam", kGame, false },
    { L"wegame", kGame, false },
    { L"epic games", kGame, false },
    { L"epic online services", kGame, false },
    { L"battle.net", kGame, false },
    { L"battlenet", kGame, false },
    { L"ubisoft", kGame, false },
    { L"uplay", kGame, false },
    { L"origin", kGame, false },
    { L"ea app", kGame, false },
    { L"riot", kGame, false },
    { L"gog", kGame, false },
    { L"galaxy client", kGame, false },
    { L"xbox", kGame, false },
    { L"game", kGame, false },
    { L"games", kGame, false },
    { L"游戏", kGame, false },
    { L"anti-cheat", kGame, false },
    { L"anticheat", kGame, false, true },
    { L"cncnet", kGame, false, true },
    { L"battleye", kGame, false },
    { L"easyanticheat", kGame, false },
    { L"vanguard", kGame, false },
    { L"simulator", kGame, false },
    { L"黑神话", kGame, false },
    { L"英雄联盟", kGame, false },
    { L"极品飞车", kGame, false },
    { L"ace combat", kGame, false },
    { L"valve", kGame, true },
    { L"bandai namco", kGame, true },
    { L"tencent wegame", kGame, true },

    // ---- development ----
    { L"visual studio", kDev, false },
    { L"vs code", kDev, false },
    { L"vscode", kDev, false },
    { L"python", kDev, false },
    { L"node.js", kDev, false },
    { L"nodejs", kDev, false },
    { L"nvm", kDev, false },
    { L"development kit", kDev, false },
    { L"openjdk", kDev, false },
    { L"jdk", kDev, false },
    { L"java", kDev, false },
    { L"jetbrains", kDev, false },
    { L"intellij", kDev, false },
    { L"pycharm", kDev, false },
    { L"webstorm", kDev, false },
    { L"rider", kDev, false },
    { L"goland", kDev, false },
    { L"clion", kDev, false },
    { L"datagrip", kDev, false },
    { L"rubymine", kDev, false },
    { L"android studio", kDev, false },
    { L"rustup", kDev, false },
    { L"cargo", kDev, false },
    { L"golang", kDev, false },
    { L"deno", kDev, false },
    { L"bun", kDev, false },
    { L"cmake", kDev, false },
    { L"msys2", kDev, false },
    { L"mingw", kDev, false },
    { L"cygwin", kDev, false },
    { L"llvm", kDev, false },
    { L"clang", kDev, false },
    { L"gcc", kDev, false },
    { L"make", kDev, false },
    { L"sdcc", kDev, false },
    { L"keil", kDev, false },
    { L"embedded workbench", kDev, false },
    { L"stm32", kDev, false },
    { L"mcu", kDev, false },
    { L"kicad", kDev, false },
    { L"altium", kDev, false },
    { L"eagle", kDev, false },
    { L"fritzing", kDev, false },
    { L"multisim", kDev, false },
    { L"ltspice", kDev, false },
    { L"easyeda", kDev, false },
    { L"立创eda", kDev, false },
    { L"unity", kDev, false },
    { L"unreal", kDev, false },
    { L"godot", kDev, false },
    { L"tuanjie hub", kDev, false },
    { L"docker", kDev, false },
    { L"podman", kDev, false },
    { L"wsl", kDev, false },
    { L"subsystem for linux", kDev, false },
    { L"rancher desktop", kDev, false },
    { L"postman", kDev, false },
    { L"apifox", kDev, false },
    { L"insomnia", kDev, false },
    { L"sourcetree", kDev, false },
    { L"github", kDev, false },
    { L"gitkraken", kDev, false },
    { L"tortoisegit", kDev, false },
    { L"smartgit", kDev, false },
    { L"gitlab", kDev, false },
    { L"gitee", kDev, false },
    { L"git", kDev, false },
    { L"beyond compare", kDev, false },
    { L"winmerge", kDev, false },
    { L"kdiff3", kDev, false },
    { L"araxis merge", kDev, false },
    { L"notepad++", kDev, false },
    { L"sublime", kDev, false },
    { L"neovim", kDev, false },
    { L"vim", kDev, false },
    { L"emacs", kDev, false },
    { L"inno setup", kDev, false },
    { L"nsis", kDev, false },
    { L"installshield", kDev, false },
    { L"advanced installer", kDev, false },
    { L"wix", kDev, false },
    { L"usbpcap", kDev, false },
    { L"bus hound", kDev, false },
    { L"usbip", kDev, false },
    { L"com0com", kDev, false },
    { L"opencppcoverage", kDev, false },
    { L"openocd", kDev, false },
    { L"jlink", kDev, false },
    { L"st-link", kDev, false },
    { L"stlink", kDev, false },
    { L"segger", kDev, false },
    { L"imagemagick", kDev, false },
    { L"ripgrep", kDev, false },
    { L"yt-dlp", kDev, false },
    { L"ytdlp", kDev, false },
    { L"graphviz", kDev, false },
    { L"pandoc", kDev, false },
    { L"sqlite", kDev, false },
    { L"gnupg", kDev, false },
    { L"azure cli", kDev, false },
    { L"azure powershell", kDev, false },
    { L"aws cli", kDev, false },
    { L"aws command line", kDev, false },
    { L"gcloud", kDev, false },
    { L"kubectl", kDev, false },
    { L"terraform", kDev, false },
    { L"ansible", kDev, false },
    { L"vagrant", kDev, false },
    { L"minikube", kDev, false },
    { L"powershell", kDev, false },
    { L"windows terminal", kDev, false },
    { L"终端", kDev, false },
    { L"magicsplat", kDev, false },
    { L"activetcl", kDev, false },
    { L"tcl", kDev, false },
    { L"perl", kDev, false },
    { L"php", kDev, false },
    { L"xampp", kDev, false },
    { L"wampserver", kDev, false },
    { L"laragon", kDev, false },
    { L"ide", kDev, false },
    { L"editor", kDev, false },
    { L"compiler", kDev, false },
    { L"interpreter", kDev, false },
    { L"toolchain", kDev, false },
    { L"sdk", kDev, false },
    { L"debugger", kDev, false },
    { L"profiler", kDev, false },
    { L"web deploy", kDev, false },
    { L"sql server", kDev, false },
    { L"ssms", kDev, false },
    { L"mysql", kDev, false },
    { L"postgresql", kDev, false },
    { L"mongodb", kDev, false },
    { L"dbeaver", kDev, false },
    { L"navicat", kDev, false },
    { L"python software foundation", kDev, true },
    { L"jetbrains", kDev, true },
    { L"kitware", kDev, true },
    { L"llvm", kDev, true },

    // ---- drivers & peripherals ----
    { L"nvidia corporation", kDriver, true },
    { L"intel corporation", kDriver, true },
    { L"realtek", kDriver, true },
    { L"razer", kDriver, true },
    { L"logitech", kDriver, true },
    { L"dolby", kDriver, true },
    { L"thx", kDriver, true },
    { L"advanced micro devices", kDriver, true },
    { L"amd", kDriver, true },
    { L"lenovo", kDriver, true },
    { L"dell", kDriver, true },
    { L"hewlett-packard", kDriver, true },
    { L"hewlett packard", kDriver, true },
    { L"asus", kDriver, true },
    { L"micro-star", kDriver, true },
    { L"msi", kDriver, true },
    { L"steelseries", kDriver, true },
    { L"corsair", kDriver, true },
    { L"ugreen", kDriver, true },
    { L"driver", kDriver, false },
    { L"驱动", kDriver, false },
    { L"geforce", kDriver, false },
    { L"radeon", kDriver, false },
    { L"chipset", kDriver, false },
    { L"control panel", kDriver, false },
    { L"control center", kDriver, false },
    { L"控制中心", kDriver, false },
    { L"dolby", kDriver, false },
    { L"thunderbolt", kDriver, false },
    { L"synapse", kDriver, false },
    { L"chroma", kDriver, false },
    { L"spatial audio", kDriver, false },
    { L"physx", kDriver, false },
    { L"audio", kDriver, false },
    { L"bluetooth", kDriver, false },
    { L"wireless", kDriver, false },
    { L"网卡", kDriver, false },
    { L"printer", kDriver, false },
    { L"打印机", kDriver, false },
    { L"webcam", kDriver, false },

    // ---- runtimes & updates ----
    { L"redistributable", kRuntime, false },
    { L"visual c++", kRuntime, false },
    { L"vc++", kRuntime, false },
    { L"vcredist", kRuntime, false },
    { L".net runtime", kRuntime, false },
    { L".net desktop runtime", kRuntime, false },
    { L".net framework", kRuntime, false },
    { L"asp.net core", kRuntime, false },
    { L"targeting pack", kRuntime, false },
    { L"hosting bundle", kRuntime, false },
    { L"se runtime environment", kRuntime, false },
    { L"universal crt", kRuntime, false },
    { L"directx", kRuntime, false },
    { L"opencl", kRuntime, false },
    { L"opengl", kRuntime, false },
    { L"vulkan", kRuntime, false },
    { L"cuda", kRuntime, false },
    { L"cudnn", kRuntime, false },
    { L"msxml", kRuntime, false },
    { L"visual j#", kRuntime, false },
    { L"compact framework", kRuntime, false },
    { L"flash player", kRuntime, false },
    { L"runtime", kRuntime, false },
    { L"更新", kRuntime, false },
    { L"update", kRuntime, false },
    { L"hotfix", kRuntime, false },
    { L"补丁", kRuntime, false },
    { L"service pack", kRuntime, false },

    // ---- office & documents ----
    { L"microsoft 365", kOffice, false },
    { L"office", kOffice, false },
    { L"wps", kOffice, false },
    { L"word", kOffice, false },
    { L"excel", kOffice, false },
    { L"powerpoint", kOffice, false },
    { L"outlook", kOffice, false },
    { L"onenote", kOffice, false },
    { L"visio", kOffice, false },
    { L"microsoft project", kOffice, false },
    { L"acrobat", kOffice, false },
    { L"pdf", kOffice, false },
    { L"foxit", kOffice, false },
    { L"sumatrapdf", kOffice, false },
    { L"draw.io", kOffice, false },
    { L"drawio", kOffice, false },
    { L"edraw", kOffice, false, true },
    { L"亿图", kOffice, false },
    { L"xmind", kOffice, false },
    { L"mindmaster", kOffice, false },
    { L"mindmanager", kOffice, false },
    { L"typora", kOffice, false },
    { L"markdown", kOffice, false, true },
    { L"notable", kOffice, false },
    { L"obsidian", kOffice, false },
    { L"logseq", kOffice, false },
    { L"notion", kOffice, false },
    { L"evernote", kOffice, false },
    { L"印象笔记", kOffice, false },
    { L"joplin", kOffice, false },
    { L"思源笔记", kOffice, false },

    // ---- media & creation ----
    { L"vlc", kMedia, false },
    { L"potplayer", kMedia, false },
    { L"mpv", kMedia, false },
    { L"media player", kMedia, false },
    { L"player", kMedia, false },
    { L"spotify", kMedia, false },
    { L"网易云音乐", kMedia, false },
    { L"netease cloud music", kMedia, false },
    { L"qq音乐", kMedia, false },
    { L"kugou", kMedia, false },
    { L"酷狗", kMedia, false },
    { L"kuwo", kMedia, false },
    { L"酷我", kMedia, false },
    { L"汽水音乐", kMedia, false },
    { L"music", kMedia, false },
    { L"音乐", kMedia, false },
    { L"foobar2000", kMedia, false },
    { L"audacity", kMedia, false },
    { L"photoshop", kMedia, false },
    { L"premiere", kMedia, false },
    { L"after effects", kMedia, false },
    { L"illustrator", kMedia, false },
    { L"lightroom", kMedia, false },
    { L"davinci", kMedia, false },
    { L"blender", kMedia, false },
    { L"krita", kMedia, false },
    { L"gimp", kMedia, false },
    { L"paint", kMedia, false },
    { L"画图", kMedia, false },
    { L"inkscape", kMedia, false },
    { L"sketchup", kMedia, false },
    { L"cinema 4d", kMedia, false },
    { L"3ds max", kMedia, false },
    { L"maya", kMedia, false },
    { L"autocad", kMedia, false },
    { L"obs", kMedia, false },
    { L"ffmpeg", kMedia, false },
    { L"imageglass", kMedia, false },
    { L"xnview", kMedia, false },
    { L"irfanview", kMedia, false },
    { L"honeyview", kMedia, false },
    { L"snapseed", kMedia, false },
    { L"剪映", kMedia, false },
    { L"capcut", kMedia, false },
    { L"jianying", kMedia, false },
    { L"dji", kMedia, false },
    { L"faststone", kMedia, false },
    { L"sharex", kMedia, false },
    { L"snipaste", kMedia, false },
    { L"picpick", kMedia, false },
    { L"截图", kMedia, false },
    { L"capture", kMedia, false },
    { L"爱奇艺", kMedia, false },
    { L"iqiyi", kMedia, false },
    { L"哔哩哔哩", kMedia, false },
    { L"bilibili", kMedia, false },
    { L"抖音", kMedia, false },
    { L"douyin", kMedia, false },
    { L"tiktok", kMedia, false },
    { L"kuaishou", kMedia, false },
    { L"快手", kMedia, false },
    { L"youku", kMedia, false },
    { L"优酷", kMedia, false },
    { L"芒果tv", kMedia, false },
    { L"mango tv", kMedia, false },
    { L"腾讯视频", kMedia, false },
    { L"youtube", kMedia, false },
    { L"netflix", kMedia, false },
    { L"disney", kMedia, false },
    { L"prime video", kMedia, false },
    { L"红果", kMedia, false },
    { L"video", kMedia, false },
    { L"视频", kMedia, false },
    { L"photos", kMedia, false },
    { L"照片", kMedia, false },
    { L"相册", kMedia, false },
    { L"corel", kMedia, true },

    // ---- system utilities ----
    { L"7-zip", kSysutil, false },
    { L"7zip", kSysutil, false },
    { L"winrar", kSysutil, false },
    { L"rar", kSysutil, false },
    { L"bandizip", kSysutil, false },
    { L"peazip", kSysutil, false },
    { L"nanazip", kSysutil, false },
    { L"zip", kSysutil, false },
    { L"压缩", kSysutil, false },
    { L"everything", kSysutil, false },
    { L"powertoys", kSysutil, false },
    { L"autohotkey", kSysutil, false },
    { L"rufus", kSysutil, false },
    { L"diskgenius", kSysutil, false },
    { L"partition", kSysutil, false },
    { L"easeus", kSysutil, false },
    { L"treesize", kSysutil, false },
    { L"wiztree", kSysutil, false },
    { L"windirstat", kSysutil, false },
    { L"space sniffer", kSysutil, false },
    { L"ccleaner", kSysutil, false },
    { L"geek uninstaller", kSysutil, false },
    { L"revo uninstaller", kSysutil, false },
    { L"uninstaller", kSysutil, false },
    { L"listary", kSysutil, false },
    { L"wox", kSysutil, false },
    { L"utools", kSysutil, false },
    { L"quicker", kSysutil, false },
    { L"ditto", kSysutil, false },
    { L"clipboard", kSysutil, false },
    { L"cpu-z", kSysutil, false },
    { L"gpu-z", kSysutil, false },
    { L"hwinfo", kSysutil, false },
    { L"aida64", kSysutil, false },
    { L"core temp", kSysutil, false },
    { L"afterburner", kSysutil, false },
    { L"fraps", kSysutil, false },
    { L"process explorer", kSysutil, false },
    { L"process lasso", kSysutil, false },
    { L"process monitor", kSysutil, false },
    { L"autoruns", kSysutil, false },
    { L"sysinternals", kSysutil, false },
    { L"translucenttb", kSysutil, false },
    { L"eartrumpet", kSysutil, false },
    { L"fences", kSysutil, false },
    { L"displayfusion", kSysutil, false },
    { L"sharemouse", kSysutil, false },
    { L"mouse without borders", kSysutil, false },
    { L"quicklaunch", kSysutil, false },
    { L"quick launch", kSysutil, false },
    { L"startallback", kSysutil, false },
    { L"start11", kSysutil, false },
    { L"windhawk", kSysutil, false },
    { L"rainmeter", kSysutil, false },
    { L"wallpaper engine", kSysutil, false },
    { L"ntlite", kSysutil, false },
    { L"ventoy", kSysutil, false },
    { L"微pe", kSysutil, false },
    { L"hotkey", kSysutil, false },
    { L"voidtools", kSysutil, true },

    // ---- security ----
    { L"360", kSecurity, false },
    { L"安全卫士", kSecurity, false },
    { L"total security", kSecurity, false },
    { L"火绒", kSecurity, false },
    { L"huorong", kSecurity, false },
    { L"sysdiag", kSecurity, false },
    { L"kaspersky", kSecurity, false },
    { L"卡巴斯基", kSecurity, false },
    { L"mcafee", kSecurity, false },
    { L"norton", kSecurity, false },
    { L"avast", kSecurity, false },
    { L"avg", kSecurity, false },
    { L"avira", kSecurity, false },
    { L"bitdefender", kSecurity, false },
    { L"eset", kSecurity, false },
    { L"trend micro", kSecurity, false },
    { L"malwarebytes", kSecurity, false },
    { L"defender", kSecurity, false },
    { L"腾讯电脑管家", kSecurity, false },
    { L"电脑管家", kSecurity, false },
    { L"金山毒霸", kSecurity, false },
    { L"毒霸", kSecurity, false },
    { L"crowdstrike", kSecurity, false },
    { L"sentinelone", kSecurity, false },
    { L"sangfor", kSecurity, false },
    { L"深信服", kSecurity, false },
    { L"antivirus", kSecurity, false },
    { L"杀毒", kSecurity, false },
    { L"security", kSecurity, false },
};

bool HasWord(const std::wstring& hay, const wchar_t* needle) {
    const std::wstring n(needle);
    if (n.empty() || hay.empty()) return false;
    size_t pos = 0;
    while ((pos = hay.find(n, pos)) != std::wstring::npos) {
        // The match must start and end at a token boundary, so "git" never
        // hits "Logitech" and "edge" never hits "Knowledge".
        const bool leftOk = pos == 0 || !IsAlnum(hay[pos - 1]) || !IsAlnum(n[0]);
        const size_t end = pos + n.size();
        const bool rightOk = end >= hay.size() || !IsAlnum(hay[end]) || !IsAlnum(n.back());
        if (leftOk && rightOk) return true;
        ++pos;
    }
    return false;
}

// Registry Uninstall roots. KEY_WOW64_64KEY on HKLM gives the 64-bit view;
// the 32-bit view lives under WOW6432Node (same as core/AppScanner.cpp).
struct HiveSpec {
    HKEY root;
    const wchar_t* sub;
    bool wow64_64Key;
    SoftwareSource source;
};

const HiveSpec kHives[] = {
    { HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall",              true,  SoftwareSource::Arp64 },
    { HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Uninstall", true,  SoftwareSource::Arp32 },
    { HKEY_CURRENT_USER,  L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall",              false, SoftwareSource::ArpUser },
};

std::wstring TrimLocation(const std::wstring& loc) {
    std::wstring s = TrimWs(loc);
    while (!s.empty() && (s.back() == L'\\' || s.back() == L'"' || s.back() == L' ')) s.pop_back();
    while (!s.empty() && s.front() == L'"') s.erase(s.begin());
    return s;
}

} // namespace

// ====================================================================================
// identity
// ====================================================================================

std::wstring NormalizeMatchKey(const std::wstring& name) {
    const std::wstring lower = ToLower(TrimWs(name));
    std::vector<std::wstring> out;
    bool dropDigits = false;   // the previous token was build/version/版本
    size_t pos = 0;
    while (pos <= lower.size()) {
        const size_t sp = lower.find(L' ', pos);
        std::wstring tok = lower.substr(pos, sp == std::wstring::npos ? std::wstring::npos : sp - pos);
        if (sp == std::wstring::npos) pos = lower.size() + 1; else pos = sp + 1;
        if (tok.empty()) continue;

        std::wstring core = tok;
        while (!core.empty() && core.front() == L'(') core.erase(core.begin());
        while (!core.empty() && (core.back() == L')' || core.back() == L',' ||
                                 core.back() == L';' || core.back() == L':')) {
            core.pop_back();
        }
        if (core.empty()) { dropDigits = false; continue; }

        if (IsVersionCore(core) || IsDateCore(core)) continue;     // dropDigits keeps its value
        // Only the parenthesised form is a scope marker; a bare word "user" can
        // be part of a product name.
        if (tok.front() == L'(' && IsScopeMarker(core)) continue;
        if (IsArchCore(core)) { out.push_back(tok); dropDigits = false; continue; }
        if (IsDropWord(core)) { dropDigits = true; continue; }
        bool allDigits = true;
        for (wchar_t c : core) {
            if (!IsDigit(c)) { allDigits = false; break; }
        }
        if (allDigits && dropDigits) continue;                    // "build 0000"
        out.push_back(core);
        dropDigits = false;
    }

    // "Microsoft Edge" / "Microsoft Visual Studio Code" are spelled without the
    // vendor by their MSIX registrations; drop it so both spellings are one key.
    if (out.size() >= 2 && out.front() == L"microsoft") out.erase(out.begin());

    if (out.empty()) return lower.empty() ? ToLower(name) : lower;
    std::wstring key;
    for (size_t i = 0; i < out.size(); ++i) {
        if (i) key += L' ';
        key += out[i];
    }
    return key;
}

std::wstring ParseInstallDate(const std::wstring& raw) {
    const std::wstring s = TrimWs(raw);
    if (s.size() != 8) return {};
    for (wchar_t c : s) {
        if (!IsDigit(c)) return {};
    }
    const int y = (s[0] - L'0') * 1000 + (s[1] - L'0') * 100 + (s[2] - L'0') * 10 + (s[3] - L'0');
    const int m = (s[4] - L'0') * 10 + (s[5] - L'0');
    const int d = (s[6] - L'0') * 10 + (s[7] - L'0');
    if (y < 1980 || y > 2200 || m < 1 || m > 12 || d < 1 || d > 31) return {};
    // "20240230" is not a date either: check the day against its month.
    static const int kDays[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    const bool leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
    if (d > kDays[m - 1] + (m == 2 && leap ? 1 : 0)) return {};
    return FormatW(L"%04d-%02d-%02d", y, m, d);
}

namespace {

struct VersionToken {
    bool isNum = false;
    unsigned long long num = 0;
    std::wstring str;
};

// Tokens for VersionLess's display order: digit runs and letter runs are
// separate tokens, so "12b4" is 12, b, 4 (CompareVersions keeps "b4" whole —
// its job is deciding, not sorting).
struct SortTok {
    bool num = false;
    unsigned long long n = 0;
    std::wstring s;
};

bool IsSortLetter(wchar_t c) { return (c >= L'a' && c <= L'z') || c >= 0x80; }

std::vector<SortTok> SortTokens(const std::wstring& v) {
    std::vector<SortTok> out;
    const std::wstring t = ToLower(TrimWs(v));
    for (size_t i = 0; i < t.size();) {
        if (IsDigit(t[i])) {
            SortTok k;
            k.num = true;
            while (i < t.size() && IsDigit(t[i])) {
                k.n = k.n * 10 + static_cast<unsigned>(t[i++] - L'0');
            }
            out.push_back(std::move(k));
        } else if (IsSortLetter(t[i])) {
            SortTok k;
            while (i < t.size() && IsSortLetter(t[i])) k.s += t[i++];
            out.push_back(std::move(k));
        } else {
            ++i;
        }
    }
    return out;
}

std::vector<VersionToken> VersionTokens(const std::wstring& v) {
    std::vector<VersionToken> out;
    const std::wstring s = ToLower(TrimWs(v));
    size_t i = 0;
    while (i < s.size()) {
        if (IsDigit(s[i])) {
            unsigned long long n = 0;
            while (i < s.size() && IsDigit(s[i])) {
                n = n * 10 + static_cast<unsigned>(s[i] - L'0');
                ++i;
            }
            out.push_back(VersionToken{ true, n, {} });
        } else if (IsAlnum(s[i])) {
            std::wstring t;
            while (i < s.size() && IsAlnum(s[i])) t += s[i++];
            out.push_back(VersionToken{ false, 0, t });
        } else {
            ++i;
        }
    }
    return out;
}

} // namespace

int CompareVersions(const std::wstring& a, const std::wstring& b) {
    const auto ta = VersionTokens(a);
    const auto tb = VersionTokens(b);
    const size_t n = std::max(ta.size(), tb.size());
    for (size_t i = 0; i < n; ++i) {
        const bool hasA = i < ta.size(), hasB = i < tb.size();
        if (!hasA || !hasB) {
            // A trailing 0 is not a difference ("1.0" == "1.0.0").
            const VersionToken& t = hasA ? ta[i] : tb[i];
            if (t.isNum && t.num == 0) continue;
            return hasA ? 1 : -1;
        }
        const VersionToken& x = ta[i];
        const VersionToken& y = tb[i];
        // "1.0" vs "v1.1": a number against a letter at the same position.
        if (x.isNum != y.isNum) return 2;
        if (x.isNum) {
            if (x.num != y.num) return x.num < y.num ? -1 : 1;
        } else {
            const int c = x.str.compare(y.str);
            if (c != 0) return c < 0 ? -1 : 1;
        }
    }
    return 0;
}

bool VersionLess(const std::wstring& a, const std::wstring& b) {
    if (a.empty() != b.empty()) return b.empty();
    const std::vector<SortTok> ta = SortTokens(a), tb = SortTokens(b);
    const size_t n = std::min(ta.size(), tb.size());
    for (size_t i = 0; i < n; ++i) {
        int c;
        if (ta[i].num != tb[i].num) c = ta[i].num ? -1 : 1;
        else if (ta[i].num) c = ta[i].n < tb[i].n ? -1 : ta[i].n > tb[i].n ? 1 : 0;
        else c = ta[i].s.compare(tb[i].s);
        if (c != 0) return c < 0;
    }
    if (ta.size() != tb.size()) return ta.size() < tb.size();
    return a < b;   // same tokens ("1.0.2" vs "1-0-2"): text order, still total
}

// ====================================================================================
// categories
// ====================================================================================

const wchar_t* const kCatVscodeExt = kVscodeExt;
const wchar_t* const kCatNodePkg = kNodePkg;
const wchar_t* const kCatPyPkg = kPyPkg;
const wchar_t* const kCatBrowserExt = kBrowserExt;

const std::vector<std::pair<std::wstring, std::wstring>>& BuiltinCategories() {
    static const std::vector<std::pair<std::wstring, std::wstring>> kCats = {
        { kDev, L"开发工具" }, { kRuntime, L"运行库与更新" }, { kBrowser, L"浏览器" },
        { kIm, L"通讯与协作" }, { kMedia, L"影音与创作" }, { kGame, L"游戏与平台" },
        { kAi, L"AI 工具" }, { kNet, L"网络与远程" }, { kCloud, L"云盘与网盘" },
        { kOffice, L"办公与文档" }, { kDriver, L"驱动与外设" }, { kSysutil, L"系统工具" },
        { kSecurity, L"安全与防护" },
        { kVscodeExt, L"VS Code 扩展" }, { kNodePkg, L"Node 全局包" },
        { kPyPkg, L"Python 包" }, { kBrowserExt, L"浏览器扩展" },
        { L"inbox", L"Windows 自带" }, { L"other", L"未分类" },
    };
    return kCats;
}

std::wstring Classify(const std::wstring& name, const std::wstring& publisher) {
    const std::wstring n = ToLower(name);
    const std::wstring p = ToLower(publisher);
    // "Java 8 Update 391" is the runtime; the JDK spells itself "Development Kit".
    if (HasWord(n, L"java") && HasWord(n, L"update")) return kRuntime;
    for (const Rule& r : kRules) {
        const std::wstring& hay = r.inPublisher ? p : n;
        if (r.substr ? hay.find(r.needle) != std::wstring::npos : HasWord(hay, r.needle)) {
            return r.cat;
        }
    }
    return L"other";
}

std::wstring CategoryLabel(const std::wstring& id) {
    for (const auto& c : BuiltinCategories()) {
        if (c.first == id) return c.second;
    }
    const std::wstring kUser = L"u_";
    if (id.size() > kUser.size() && id.compare(0, kUser.size(), kUser) == 0) {
        return id.substr(kUser.size());
    }
    return id;
}

std::filesystem::path OverridesPath() {
    return g_overridesOverride.empty() ? AppDataDir() / L"software-categories.json"
                                       : g_overridesOverride;
}

void SetOverridesPathForTesting(const std::filesystem::path& p) {
    g_overridesOverride = p;
}

std::map<std::wstring, std::wstring> LoadCategoryOverrides() {
    std::map<std::wstring, std::wstring> out;
    bool ok = false;
    const std::string utf8 = ReadTextFile(OverridesPath(), ok);
    if (!ok) return out;
    Json j;
    std::wstring err;
    if (!Json::Parse(Utf8ToWide(utf8), j, err) || !j.IsObject()) {
        MS_LOG_WARN(L"software-categories.json parse failed: %s — ignoring the file", err.c_str());
        return out;
    }
    const Json& ov = j.Get(L"overrides");
    if (!ov.IsObject()) return out;
    for (const auto& kv : ov.Fields()) {
        if (kv.second.IsString() && !kv.first.empty() && !kv.second.AsString().empty()) {
            out[kv.first] = kv.second.AsString();
        }
    }
    return out;
}

bool SaveCategoryOverride(const std::wstring& matchKey, const std::wstring& categoryId) {
    if (matchKey.empty() || categoryId.empty()) return false;
    auto overrides = LoadCategoryOverrides();
    overrides[matchKey] = categoryId;
    Json j = Json::Object();
    j.Set(L"version", Json(1.0));
    Json ov = Json::Object();
    for (const auto& kv : overrides) ov.Set(kv.first, Json(kv.second));
    j.Set(L"overrides", std::move(ov));
    return WriteTextAtomic(OverridesPath(), WideToUtf8(j.Dump()));
}

bool IsInboxPackage(const std::wstring& identityName) {
    const std::wstring id = ToLower(identityName);
    static const wchar_t* const kInbox[] = {
        L"microsoft.windows", L"microsoft.bing", L"microsoft.xbox", L"microsoft.zune",
        L"microsoft.onedrive.photos",
        L"microsoft.microsoftstickynotes", L"microsoft.windowsmaps",
        L"microsoft.microsoftsolitairecollection", L"microsoft.gethelp", L"microsoft.yourphone",
        L"microsoft.desktopappinstaller", L"microsoft.windowsstore", L"microsoft.storepurchaseapp",
        L"microsoft.sechealthui", L"microsoft.microsoftofficehub", L"microsoft.outlookforwindows",
        L"microsoft.paint", L"microsoft.screensketch", L"microsoft.windowsfeedbackhub",
        L"microsoft.skypeapp", L"microsoft.people", L"microsoft.mixedreality",
        L"microsoft.windows.devhome", L"microsoft.winget.", L"microsoftcorporationii.winappruntime.",
        L"microsoft.winappruntime.", L"microsoft.languageexperiencepack", L"microsoftwindows.client.",
        L"microsoft.applicationcompatibilityenhancements", L"microsoft.office.onenote",
        L"microsoft.549981c3f5f10", L"microsoft.microsoftedge.", L"microsoft.gamingapp",
        L"microsoft.startexperiencesapp", L"microsoft.windows.ai.", L"microsoft.copilot",
        L"windows.immersivecontrolpanel", L"windows.cbs", L"microsoftwindows.crossdevice",
    };
    for (const wchar_t* p : kInbox) {
        const std::wstring prefix(p);
        if (id.size() >= prefix.size() && id.compare(0, prefix.size(), prefix) == 0) return true;
    }
    return false;
}

// ====================================================================================
// machine profile
// ====================================================================================

MachineInfo CollectMachineInfo() {
    MachineInfo m;
    wchar_t buf[256] = {};
    DWORD n = 256;
    if (GetComputerNameExW(ComputerNameDnsHostname, buf, &n)) m.host = buf;
    n = 256;
    if (GetUserNameW(buf, &n)) m.user = buf;

    // RtlGetVersion is not affected by the compatibility manifest's lie.
    DWORD build = 0;
    RTL_OSVERSIONINFOW ov{};
    ov.dwOSVersionInfoSize = sizeof(ov);
    using RtlGetVersionFn = LONG(WINAPI*)(PRTL_OSVERSIONINFOW);
    if (auto fn = reinterpret_cast<RtlGetVersionFn>(
            GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion"))) {
        if (fn(&ov) == 0) {
            build = ov.dwBuildNumber;
            m.osVersion = FormatW(L"%lu.%lu.%lu", ov.dwMajorVersion, ov.dwMinorVersion, ov.dwBuildNumber);
        }
    }
    const wchar_t* const kNt = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion";
    std::wstring product = ReadMachineValue(kNt, L"ProductName");
    // On Windows 11 the registry still says "Windows 10 …"; build 22000+ is 11.
    if (build >= 22000 && product.rfind(L"Windows 10", 0) == 0) product.replace(0, 10, L"Windows 11");
    const std::wstring display = ReadMachineValue(kNt, L"DisplayVersion");
    m.osCaption = product;
    if (!display.empty()) m.osCaption += L" " + display;

    const wchar_t* const kBios = L"HARDWARE\\DESCRIPTION\\System\\BIOS";
    const std::wstring productName = ReadMachineValue(kBios, L"SystemProductName");
    m.model = (productName.empty() || IEquals(productName, L"System Product Name"))
                  ? ReadMachineValue(kBios, L"BaseBoardProduct")
                  : productName;
    m.cpu = ReadMachineValue(L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0",
                             L"ProcessorNameString");

    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof(ms);
    if (GlobalMemoryStatusEx(&ms)) m.ramBytes = ms.ullTotalPhys;

    for (const auto& root : EnumerateDrives()) {
        DiskSpace d{};
        if (!QueryDiskSpace(root, d)) continue;
        DriveInfo i;
        i.root = root;
        i.totalBytes = d.totalBytes;
        i.freeBytes = d.freeBytes;
        wchar_t label[MAX_PATH + 1] = {};
        wchar_t fsName[MAX_PATH + 1] = {};
        DWORD serial = 0, maxLen = 0, flags = 0;
        if (GetVolumeInformationW(root.c_str(), label, MAX_PATH + 1, &serial, &maxLen, &flags,
                                  fsName, MAX_PATH + 1)) {
            i.label = label;
            i.fileSystem = fsName;
        }
        m.drives.push_back(std::move(i));
    }
    return m;
}

// ====================================================================================
// scan
// ====================================================================================

namespace {

struct RawEntry {
    SoftwareEntry e;
    unsigned long long estimate = 0;   // EstimatedSize from the registry, bytes
};

// ---- v2.31: the install date when the registry registered none --------------------

std::wstring IsoDateFromFiletime(const FILETIME& ft) {
    if (ft.dwLowDateTime == 0 && ft.dwHighDateTime == 0) return {};
    FILETIME local{};
    SYSTEMTIME st{};
    if (!FileTimeToLocalFileTime(&ft, &local) || !FileTimeToSystemTime(&local, &st)) return {};
    return FormatW(L"%04u-%02u-%02u", static_cast<unsigned>(st.wYear),
                   static_cast<unsigned>(st.wMonth), static_cast<unsigned>(st.wDay));
}

// Too general to be anybody's install folder: a drive root or one of the
// shell's own roots. Its creation day would say nothing about the product.
bool IsVagueLocation(const std::wstring& loc) {
    std::wstring low = ToLower(loc);
    while (low.size() > 3 && (low.back() == L'\\' || low.back() == L'/')) low.pop_back();
    if (low.size() < 3) return true;
    if (low.size() == 3 && low[1] == L':') return true;   // a drive root
    std::vector<std::wstring> roots;
    auto add = [&roots](const wchar_t* env, const wchar_t* tail) {
        const DWORD n = GetEnvironmentVariableW(env, nullptr, 0);
        if (n == 0) return;
        std::wstring v(n, L'\0');
        GetEnvironmentVariableW(env, v.data(), n);
        v.resize(n - 1);
        if (tail) v += tail;
        roots.push_back(ToLower(v));
    };
    add(L"SystemDrive", L"\\Program Files");
    add(L"SystemDrive", L"\\Program Files (x86)");
    add(L"ProgramData", nullptr);
    add(L"SystemRoot", nullptr);
    add(L"USERPROFILE", nullptr);
    add(L"LOCALAPPDATA", nullptr);
    add(L"APPDATA", nullptr);
    for (const auto& r : roots) {
        if (low == r) return true;
    }
    return false;
}

std::wstring FolderCreatedDate(const std::wstring& loc) {
    if (loc.empty() || IsVagueLocation(loc)) return {};
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(LongPath(fs::path(loc)).c_str(), GetFileExInfoStandard, &fad)) return {};
    if (!(fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) return {};
    return IsoDateFromFiletime(fad.ftCreationTime);
}

// Which date to believe when two registrations of one product disagree.
int DateRank(InstallDateSource s) {
    switch (s) {
        case InstallDateSource::Registered:
        case InstallDateSource::Package:       return 3;
        case InstallDateSource::FolderCreated: return 2;
        case InstallDateSource::RegistryKey:   return 1;
        case InstallDateSource::None:          break;
    }
    return 0;
}

void EnumerateUninstall(const HiveSpec& spec, bool includeHidden, std::vector<RawEntry>& out) {
    const REGSAM sam = KEY_READ | (spec.wow64_64Key ? KEY_WOW64_64KEY : 0);
    HKEY hive = nullptr;
    if (RegOpenKeyExW(spec.root, spec.sub, 0, sam, &hive) != ERROR_SUCCESS) return;
    for (DWORD i = 0;; ++i) {
        wchar_t name[256] = {};
        DWORD nameLen = 256;
        const LSTATUS st = RegEnumKeyExW(hive, i, name, &nameLen, nullptr, nullptr, nullptr, nullptr);
        if (st == ERROR_NO_MORE_ITEMS) break;
        if (st != ERROR_SUCCESS || nameLen == 0) continue;
        HKEY k = nullptr;
        if (RegOpenKeyExW(hive, name, 0, sam, &k) != ERROR_SUCCESS) continue;

        SoftwareEntry e;
        e.name = TrimWs(RegReadString(k, L"DisplayName"));
        e.version = TrimWs(RegReadString(k, L"DisplayVersion"));
        e.publisher = TrimWs(RegReadString(k, L"Publisher"));
        e.installLocation = TrimLocation(RegReadString(k, L"InstallLocation"));
        e.urlInfo = TrimWs(RegReadString(k, L"URLInfoAbout"));
        e.installDate = ParseInstallDate(RegReadString(k, L"InstallDate"));
        const unsigned long long est = static_cast<unsigned long long>(
            RegReadDword(k, L"EstimatedSize")) * 1024ULL;
        // SystemComponent=1 is how Windows Installer hides a product from
        // "Programs and Features" (ARPSYSTEMCOMPONENT in Microsoft Learn).
        const bool systemComponent = RegReadDword(k, L"SystemComponent") == 1;
        const std::wstring releaseType = RegReadString(k, L"ReleaseType");
        const std::wstring parent = RegReadString(k, L"ParentKeyName");
        // v2.30: how the entry can be uninstalled (docs/DESIGN-v2.30).
        e.uninstall.keyPath = std::wstring(spec.source == SoftwareSource::ArpUser ? L"HKCU\\" : L"HKLM\\") +
                              spec.sub + L"\\" + name;
        e.uninstall.uninstallString = TrimWs(RegReadString(k, L"UninstallString"));
        e.uninstall.quietString = TrimWs(RegReadString(k, L"QuietUninstallString"));
        e.uninstall.helpLink = TrimWs(RegReadString(k, L"HelpLink"));
        e.uninstall.windowsInstaller = RegReadDword(k, L"WindowsInstaller") == 1;
        e.uninstall.noRemove = RegReadDword(k, L"NoRemove") == 1;
        e.uninstall.userScope = spec.source == SoftwareSource::ArpUser;
        // Inno Setup names its key "<AppId>_is1" and records its version
        // under a value of its own.
        e.uninstall.innoSetup = (nameLen > 4 && wcscmp(name + nameLen - 4, L"_is1") == 0) ||
                                !RegReadString(k, L"Inno Setup: Setup Version").empty();
        if (e.uninstall.windowsInstaller && name[0] == L'{' && nameLen > 2 && name[nameLen - 1] == L'}') {
            e.uninstall.productCode = name;
        }
        // v2.31: the day the key was last written — "the last time that the key
        // or any of its value entries is modified" (RegQueryInfoKeyW).
        FILETIME written{};
        if (RegQueryInfoKeyW(k, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                             nullptr, nullptr, &written) == ERROR_SUCCESS) {
            e.uninstall.keyWriteDate = IsoDateFromFiletime(written);
        }
        RegCloseKey(k);

        if (e.name.empty()) continue;
        // v2.31: InstallDate is optional — Windows Installer and Inno Setup
        // write it, most other installers do not. When it is missing, the
        // earlier of the install folder's creation day and the key's last
        // write is the best estimate of the first install: an application that
        // updates itself in place rewrites its key (and its files) but keeps
        // the folder it was first installed into.
        if (!e.installDate.empty()) {
            e.installDateSource = InstallDateSource::Registered;
        } else {
            const std::wstring folderDay = FolderCreatedDate(e.installLocation);
            const std::wstring& keyDay = e.uninstall.keyWriteDate;
            const bool folder = !folderDay.empty();
            const bool key = !keyDay.empty();
            if (folder && (!key || folderDay <= keyDay)) {
                e.installDate = folderDay;
                e.installDateSource = InstallDateSource::FolderCreated;
            } else if (key) {
                e.installDate = keyDay;
                e.installDateSource = InstallDateSource::RegistryKey;
            }
        }
        e.isUpdate = !parent.empty() || IEquals(releaseType, L"Update") ||
                     IEquals(releaseType, L"Hotfix") || IEquals(releaseType, L"Security Update");
        e.isHidden = systemComponent;
        if (e.isHidden && !includeHidden) continue;
        e.sources.push_back(spec.source);
        // The browser ships with every Windows; the ARP entry is the same product.
        if (IEquals(e.name, L"Microsoft Edge")) e.isInbox = true;
        out.push_back(RawEntry{ std::move(e), est });
    }
    RegCloseKey(hive);
}

bool HasSource(const SoftwareEntry& e, SoftwareSource s) {
    return std::find(e.sources.begin(), e.sources.end(), s) != e.sources.end();
}

void MergeInto(SoftwareEntry& m, SoftwareEntry& e) {
    // Registry data wins (processed first); fill the gaps from the package.
    if (m.publisher.empty()) m.publisher = e.publisher;
    if (m.installLocation.empty()) m.installLocation = e.installLocation;
    // v2.31: the better source wins — a registered date or the package's own
    // install time over either fallback.
    if (DateRank(e.installDateSource) > DateRank(m.installDateSource)) {
        m.installDate = e.installDate;
        m.installDateSource = e.installDateSource;
    }
    if (m.urlInfo.empty()) m.urlInfo = e.urlInfo;
    if (m.description.empty()) m.description = e.description;
    if (m.alias.empty()) m.alias = e.alias;
    m.isInbox = m.isInbox || e.isInbox;
    m.isUpdate = m.isUpdate || e.isUpdate;
    m.isHidden = m.isHidden && e.isHidden;
    for (SoftwareSource s : e.sources) {
        if (!HasSource(m, s)) m.sources.push_back(s);
    }
    // v2.30: the first registration's command stands; a package fills in what
    // a registry mirror does not have. "Per-user" has to hold for every
    // registration — a second one under HKLM makes the product machine-wide.
    UninstallInfo& mu = m.uninstall;
    const UninstallInfo& eu = e.uninstall;
    if (mu.uninstallString.empty()) mu.uninstallString = eu.uninstallString;
    if (mu.quietString.empty()) mu.quietString = eu.quietString;
    if (mu.keyPath.empty()) mu.keyPath = eu.keyPath;
    if (mu.helpLink.empty()) mu.helpLink = eu.helpLink;
    if (mu.productCode.empty()) mu.productCode = eu.productCode;
    if (mu.packageFullName.empty()) mu.packageFullName = eu.packageFullName;
    if (mu.packageFamilyName.empty()) mu.packageFamilyName = eu.packageFamilyName;
    if (mu.keyWriteDate.empty()) mu.keyWriteDate = eu.keyWriteDate;   // v2.31
    if (mu.componentId.empty()) mu.componentId = eu.componentId;
    if (mu.verifyPath.empty()) mu.verifyPath = eu.verifyPath;
    mu.windowsInstaller = mu.windowsInstaller || eu.windowsInstaller;
    mu.innoSetup = mu.innoSetup || eu.innoSetup;
    mu.noRemove = mu.noRemove || eu.noRemove;
    mu.userScope = mu.userScope && eu.userScope;
}

size_t CategoryRank(const std::wstring& id) {
    const auto& cats = BuiltinCategories();
    if (id == L"other") return 1000;   // 未分类 always last
    for (size_t i = 0; i < cats.size(); ++i) {
        if (cats[i].first == id) return i;
    }
    return 999;   // the user's own categories: after the built-ins, before 未分类
}

} // namespace

InventorySnapshot Scan(const InventoryConfig& cfg, const std::atomic<bool>& cancel,
                       const ProgressFn& progress, std::wstring* errorOut) {
    InventorySnapshot snap;
    snap.machine = CollectMachineInfo();
    snap.toolVersion = cfg.toolVersion;
    const auto overrides = LoadCategoryOverrides();

    std::vector<RawEntry> raw;
    if (progress) progress(0, 0, L"读取注册表卸载项…");
    for (const HiveSpec& h : kHives) {
        if (cancel.load()) break;
        EnumerateUninstall(h, cfg.includeHidden, raw);
    }

    if (cfg.includeAppx && !cancel.load()) {
        if (progress) progress(0, 0, L"枚举商店应用…");
        std::vector<AppxPackageInfo> packages;
        std::wstring err;
        if (EnumerateAppxPackages(packages, err)) {
            for (auto& p : packages) {
                SoftwareEntry e;
                // A package nothing can launch (runtime, codec extension, shell
                // extension) has no AppListEntry; it is a component.
                e.isHidden = p.isFramework || p.isResourcePackage || p.isBundle || !p.hasAppEntry;
                e.name = p.hasAppEntry && !p.displayName.empty() ? p.displayName
                                                                 : PrettifyIdentity(p.identityName);
                e.version = p.version;
                // "CN=…, O=AnthropicPBC, L=…": the organisation is the vendor.
                e.publisher = CertificateOrganization(p.publisher);
                e.installLocation = p.installLocation;
                e.alias = ToLower(p.identityName);
                // v2.30: what RemovePackageAsync needs, and the install day.
                e.uninstall.packageFullName = p.fullName;
                e.uninstall.packageFamilyName = p.familyName;
                e.installDate = p.installedDate;
                e.installDateSource = e.installDate.empty() ? InstallDateSource::None
                                                            : InstallDateSource::Package;
                e.isInbox = IsInboxPackage(p.identityName) || p.signatureKind == 4;
                e.sources.push_back(SoftwareSource::Appx);
                if (e.isHidden && !cfg.includeHidden) continue;
                raw.push_back(RawEntry{ std::move(e), 0 });
            }
        } else {
            MS_LOG_WARN(L"Appx enumeration unavailable: %s", err.c_str());
            if (errorOut) *errorOut = err;
        }
    }

    // One row per product version. The same version registered twice (WeGame
    // in two roots, a product listed both in ARP and as its MSIX package)
    // is one entry; two versions of one product stay two rows.
    std::vector<SoftwareEntry> entries;
    std::vector<unsigned long long> estimates;
    // matchKey → the rows already made for that product.
    std::map<std::wstring, std::vector<size_t>> perProduct;
    for (auto& r : raw) {
        SoftwareEntry& e = r.e;
        e.matchKey = NormalizeMatchKey(e.name);
        // "26.218.1108.6" and "26.218.1108.0006" are one version: a Store
        // app registers in ARP with one spelling and as its package with the
        // other. Same product AND same version (as numbers) = one row.
        std::vector<size_t>& rows = perProduct[e.matchKey];
        size_t at = entries.size();
        for (size_t idx : rows) {
            const std::wstring& v = entries[idx].version;
            const bool same = (v.empty() || e.version.empty()) ? v == e.version
                                                              : CompareVersions(v, e.version) == 0;
            if (same) { at = idx; break; }
        }
        if (at == entries.size()) {
            rows.push_back(at);
            entries.push_back(std::move(e));
            estimates.push_back(r.estimate);
        } else {
            MergeInto(entries[at], e);
            estimates[at] = std::max(estimates[at], r.estimate);
        }
    }

    // v2.31: packages and extensions installed at run time. They never merge
    // with a registered program (an npm package and a program may share a
    // name), and they keep the category their collector gave them.
    if (cfg.includeComponents && !cancel.load()) {
        if (progress) progress(0, 0, L"读取包与扩展…");
        std::vector<SoftwareEntry> comps = SoftwareComponents::Collect(cfg, cancel, progress);
        for (auto& c : comps) {
            entries.push_back(std::move(c));
            estimates.push_back(0);
        }
    }

    const size_t total = entries.size();
    for (size_t i = 0; i < entries.size(); ++i) {
        SoftwareEntry& e = entries[i];
        if (cancel.load()) break;

        auto ov = overrides.find(e.matchKey);
        if (ov != overrides.end()) {
            e.category = ov->second;
            e.categoryFromUser = true;
        } else if (IsComponent(e)) {
            // keeps its collector's category
        } else {
            e.category = Classify(e.name, e.publisher);
            if (e.category == L"other" && e.isUpdate) e.category = kRuntime;
        }
        if (e.isInbox && !e.categoryFromUser) e.category = L"inbox";

        if (estimates[i] > 0) {
            e.sizeBytes = estimates[i];
            e.sizeSource = SizeSource::Estimated;
        } else if (!e.installLocation.empty() && !IsComponent(e)) {
            // No registry estimate: measure what is really on disk. A junction
            // (this tool's own 迁移) holds no data itself — measure its target.
            fs::path loc(e.installLocation);
            std::wstring target;
            if (IsReparsePoint(loc) && ReadReparseTarget(loc, target)) {
                e.reparseTarget = target;
                loc = fs::path(target);
            }
            if (DirExists(loc)) {
                if (progress) progress(i, total, L"测量体积: " + e.name);
                const unsigned long long sz = DirectorySizeParallel(loc, 4);
                if (sz > 0) {
                    e.sizeBytes = sz;
                    e.sizeSource = SizeSource::Measured;
                }
            }
        }
        if (progress && i % 8 == 0) progress(i, total, e.name);
    }

    // v2.30: the 参考 information — what is running, registered as a service,
    // set to autostart, how much app data a package owns — then the hint tags
    // derived from all of it (plus the uninstall command found above).
    if (cfg.collectRuntime && !cancel.load()) {
        if (progress) progress(0, 0, L"读取进程、服务与自启动项…");
        const ULONGLONG t0 = GetTickCount64();
        const SystemSnapshot sys = CollectSystemSnapshot();
        const ULONGLONG t1 = GetTickCount64();
        SoftwareSignals::Attach(entries, sys);
        if (progress) progress(0, 0, L"测量应用数据…");
        const ULONGLONG t2 = GetTickCount64();
        SoftwareSignals::MeasureAppData(entries, [progress](unsigned long long, unsigned long long,
                                                           const std::wstring& msg) {
            if (progress) progress(0, 0, msg);
        });
        // How long the 参考 information cost (about half a second warm).
        MS_LOG_INFO(L"软件清单参考信息: 进程 %lu、服务/驱动 %lu；采集 %llu ms，匹配 %llu ms，应用数据 %llu ms",
                    static_cast<unsigned long>(sys.processes.size()),
                    static_cast<unsigned long>(sys.services.size()),
                    static_cast<unsigned long long>(t1 - t0),
                    static_cast<unsigned long long>(t2 - t1),
                    static_cast<unsigned long long>(GetTickCount64() - t2));
    }
    // v2.31: a component's folder is measured with a time limit per package —
    // a big one (a math package with thousands of files) would otherwise hold
    // the scan for seconds on a cold cache.
    if (!cancel.load()) {
        if (progress) progress(0, 0, L"测量包与扩展的体积…");
        SoftwareSignals::MeasureComponents(entries);
    }
    SoftwareSignals::Finalize(entries);

    // Category order, then name.
    std::stable_sort(entries.begin(), entries.end(), [](const SoftwareEntry& a, const SoftwareEntry& b) {
        const size_t ra = CategoryRank(a.category), rb = CategoryRank(b.category);
        if (ra != rb) return ra < rb;
        return ToLower(a.name) < ToLower(b.name);
    });

    // Summary.
    std::map<std::wstring, CategoryCount> cats;
    std::map<std::wstring, CategoryCount> pubs;
    for (const auto& e : entries) {
        if (HasSource(e, SoftwareSource::Arp64) || HasSource(e, SoftwareSource::Arp32) ||
            HasSource(e, SoftwareSource::ArpUser)) {
            ++snap.arpCount;
        }
        if (HasSource(e, SoftwareSource::Appx)) ++snap.appxCount;
        // v2.31: packages and extensions are counted and summed apart from the
        // programs, and their publishers stay out of the "top publishers".
        const bool component = IsComponent(e);
        if (component) {
            ++snap.componentCount;
            snap.componentBytes += e.sizeBytes;
        } else {
            snap.totalBytes += e.sizeBytes;
        }
        if (e.category == L"other") ++snap.uncategorized;
        snap.categories[e.category] = CategoryLabel(e.category);
        CategoryCount& c = cats[e.category];
        c.id = e.category;
        c.label = CategoryLabel(e.category);
        ++c.count;
        c.bytes += e.sizeBytes;
        if (!e.publisher.empty() && !component) {
            CategoryCount& p = pubs[e.publisher];
            p.id = e.publisher;
            p.label = e.publisher;
            ++p.count;
            p.bytes += e.sizeBytes;
        }
    }
    auto byCountDesc = [](const CategoryCount& a, const CategoryCount& b) {
        return a.count != b.count ? a.count > b.count : a.label < b.label;
    };
    for (const auto& kv : cats) snap.byCategory.push_back(kv.second);
    std::sort(snap.byCategory.begin(), snap.byCategory.end(), byCountDesc);
    for (const auto& kv : pubs) snap.topPublishers.push_back(kv.second);
    std::sort(snap.topPublishers.begin(), snap.topPublishers.end(), byCountDesc);
    if (snap.topPublishers.size() > 8) snap.topPublishers.resize(8);

    snap.entries = std::move(entries);
    snap.generatedAt = TimestampNow();
    return snap;
}

// ====================================================================================
// persistence
// ====================================================================================

namespace {

const wchar_t* const kSchema = L"minisys-software-inventory/1";

bool ParseSource(const std::wstring& k, SoftwareSource& out) {
    for (int i = 0; i <= static_cast<int>(SoftwareSource::BrowserExt); ++i) {
        const SoftwareSource s = static_cast<SoftwareSource>(i);
        if (k == SourceKey(s)) { out = s; return true; }
    }
    return false;
}

SizeSource ParseSize(const std::wstring& k) {
    if (k == L"Estimated") return SizeSource::Estimated;
    if (k == L"Measured") return SizeSource::Measured;
    return SizeSource::Unknown;
}

} // namespace

const wchar_t* SourceKey(SoftwareSource s) {
    switch (s) {
        case SoftwareSource::Arp64:  return L"Arp64";
        case SoftwareSource::Arp32:  return L"Arp32";
        case SoftwareSource::ArpUser: return L"ArpUser";
        case SoftwareSource::Appx:   return L"Appx";
        // v2.31
        case SoftwareSource::VscodeExt:   return L"VscodeExt";
        case SoftwareSource::NpmGlobal:   return L"NpmGlobal";
        case SoftwareSource::PnpmGlobal:  return L"PnpmGlobal";
        case SoftwareSource::YarnGlobal:  return L"YarnGlobal";
        case SoftwareSource::BunGlobal:   return L"BunGlobal";
        case SoftwareSource::PythonPkg:   return L"PythonPkg";
        case SoftwareSource::UvTool:      return L"UvTool";
        case SoftwareSource::BrowserExt:  return L"BrowserExt";
    }
    return L"Arp64";
}

bool IsComponentSource(SoftwareSource s) {
    return s >= SoftwareSource::VscodeExt;
}

bool IsComponent(const SoftwareEntry& e) {
    for (SoftwareSource s : e.sources) {
        if (IsComponentSource(s)) return true;
    }
    return false;
}

const wchar_t* DateSourceKey(InstallDateSource s) {
    switch (s) {
        case InstallDateSource::Registered:    return L"registered";
        case InstallDateSource::Package:       return L"package";
        case InstallDateSource::FolderCreated: return L"folder";
        case InstallDateSource::RegistryKey:   return L"registryKey";
        case InstallDateSource::None:          break;
    }
    return L"none";
}

std::wstring DateSourceLabel(InstallDateSource s) {
    switch (s) {
        case InstallDateSource::Registered:    return L"注册表登记的安装日期";
        case InstallDateSource::Package:       return L"软件包自己的安装时间";
        case InstallDateSource::FolderCreated: return L"安装目录的创建时间";
        case InstallDateSource::RegistryKey:   return L"注册表项最后写入的时间，即安装或最近一次更新";
        case InstallDateSource::None:          break;
    }
    return L"";
}

InstallDateSource ParseDateSource(const std::wstring& key) {
    if (key == L"registered") return InstallDateSource::Registered;
    if (key == L"package") return InstallDateSource::Package;
    if (key == L"folder") return InstallDateSource::FolderCreated;
    if (key == L"registryKey") return InstallDateSource::RegistryKey;
    return InstallDateSource::None;
}

std::wstring TimestampNow() {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    return FormatW(L"%04d-%02d-%02d %02d:%02d:%02d", st.wYear, st.wMonth, st.wDay,
                   st.wHour, st.wMinute, st.wSecond);
}

std::wstring FileSafeName(const std::wstring& s) {
    std::wstring out = s;
    for (wchar_t& c : out) {
        if (c < 0x20 || wcschr(L"\\/:*?\"<>|", c)) c = L'_';
    }
    return out.empty() ? L"PC" : out;
}

std::filesystem::path DefaultReportPath(const std::wstring& what, const wchar_t* ext) {
    // SHGetKnownFolderPath resolves the real (possibly redirected) Desktop.
    std::filesystem::path dir;
    PWSTR raw = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &raw)) && raw) {
        dir = raw;
        CoTaskMemFree(raw);
    }
    std::error_code ec;
    if (dir.empty() || !std::filesystem::is_directory(dir, ec)) {
        dir = std::filesystem::current_path(ec);
    }
    SYSTEMTIME st{};
    GetLocalTime(&st);
    return dir / FormatW(L"MiniSys-%s-%04u%02u%02u-%02u%02u%02u%s", what.c_str(),
                         static_cast<unsigned>(st.wYear), static_cast<unsigned>(st.wMonth),
                         static_cast<unsigned>(st.wDay), static_cast<unsigned>(st.wHour),
                         static_cast<unsigned>(st.wMinute), static_cast<unsigned>(st.wSecond),
                         ext);
}

const wchar_t* SizeKey(SizeSource s) {
    switch (s) {
        case SizeSource::Estimated: return L"Estimated";
        case SizeSource::Measured:  return L"Measured";
        default:                    return L"Unknown";
    }
}

Json MachineToJson(const MachineInfo& m) {
    Json j = Json::Object();
    j.Set(L"host", Json(m.host));
    j.Set(L"user", Json(m.user));
    j.Set(L"osCaption", Json(m.osCaption));
    j.Set(L"osVersion", Json(m.osVersion));
    j.Set(L"model", Json(m.model));
    j.Set(L"cpu", Json(m.cpu));
    j.Set(L"ramBytes", Json(static_cast<double>(m.ramBytes)));
    Json drives = Json::Array();
    for (const auto& d : m.drives) {
        Json x = Json::Object();
        x.Set(L"root", Json(d.root));
        x.Set(L"label", Json(d.label));
        x.Set(L"fileSystem", Json(d.fileSystem));
        x.Set(L"totalBytes", Json(static_cast<double>(d.totalBytes)));
        x.Set(L"freeBytes", Json(static_cast<double>(d.freeBytes)));
        drives.Push(std::move(x));
    }
    j.Set(L"drives", std::move(drives));
    return j;
}

bool MachineFromJson(const Json& j, MachineInfo& m) {
    m.host = j.Get(L"host").AsString();
    m.user = j.Get(L"user").AsString();
    m.osCaption = j.Get(L"osCaption").AsString();
    m.osVersion = j.Get(L"osVersion").AsString();
    m.model = j.Get(L"model").AsString();
    m.cpu = j.Get(L"cpu").AsString();
    m.ramBytes = static_cast<unsigned long long>(j.Get(L"ramBytes").AsNumber());
    const Json& drives = j.Get(L"drives");
    if (drives.IsArray()) {
        for (const auto& d : drives.Items()) {
            DriveInfo i;
            i.root = d.Get(L"root").AsString();
            i.label = d.Get(L"label").AsString();
            i.fileSystem = d.Get(L"fileSystem").AsString();
            i.totalBytes = static_cast<unsigned long long>(d.Get(L"totalBytes").AsNumber());
            i.freeBytes = static_cast<unsigned long long>(d.Get(L"freeBytes").AsNumber());
            m.drives.push_back(std::move(i));
        }
    }
    return true;
}

Json SnapshotToJson(const InventorySnapshot& s) {
    Json j = Json::Object();
    j.Set(L"schema", Json(kSchema));
    j.Set(L"tool", Json(L"MiniSys " + s.toolVersion));
    j.Set(L"generatedAt", Json(s.generatedAt));
    j.Set(L"machine", MachineToJson(s.machine));

    Json cats = Json::Object();
    for (const auto& kv : s.categories) cats.Set(kv.first, Json(kv.second));
    j.Set(L"categories", std::move(cats));

    Json summary = Json::Object();
    summary.Set(L"total", Json(static_cast<double>(s.entries.size())));
    summary.Set(L"totalBytes", Json(static_cast<double>(s.totalBytes)));
    summary.Set(L"arp", Json(static_cast<double>(s.arpCount)));
    summary.Set(L"appx", Json(static_cast<double>(s.appxCount)));
    summary.Set(L"uncategorized", Json(static_cast<double>(s.uncategorized)));
    // v2.31: packages and extensions installed at run time are counted apart
    // from the programs (the first KPI stays "installed software").
    summary.Set(L"components", Json(static_cast<double>(s.componentCount)));
    summary.Set(L"componentBytes", Json(static_cast<double>(s.componentBytes)));
    auto catList = [](const std::vector<CategoryCount>& v) {
        Json arr = Json::Array();
        for (const auto& c : v) {
            Json x = Json::Object();
            x.Set(L"id", Json(c.id));
            x.Set(L"label", Json(c.label));
            x.Set(L"count", Json(static_cast<double>(c.count)));
            x.Set(L"bytes", Json(static_cast<double>(c.bytes)));
            arr.Push(std::move(x));
        }
        return arr;
    };
    summary.Set(L"byCategory", catList(s.byCategory));
    summary.Set(L"topPublishers", catList(s.topPublishers));
    j.Set(L"summary", std::move(summary));

    Json entries = Json::Array();
    for (const auto& e : s.entries) {
        Json x = Json::Object();
        x.Set(L"matchKey", Json(e.matchKey));
        x.Set(L"alias", Json(e.alias));
        x.Set(L"name", Json(e.name));
        x.Set(L"version", Json(e.version));
        x.Set(L"publisher", Json(e.publisher));
        x.Set(L"category", Json(e.category));
        x.Set(L"categoryFromUser", Json(e.categoryFromUser));
        Json sources = Json::Array();
        for (SoftwareSource src : e.sources) sources.Push(Json(SourceKey(src)));
        x.Set(L"sources", std::move(sources));
        x.Set(L"installLocation", Json(e.installLocation));
        x.Set(L"reparseTarget", Json(e.reparseTarget));
        x.Set(L"sizeBytes", Json(static_cast<double>(e.sizeBytes)));
        x.Set(L"sizeSource", Json(SizeKey(e.sizeSource)));
        x.Set(L"installDate", Json(e.installDate));
        x.Set(L"installDateSource", Json(DateSourceKey(e.installDateSource)));
        if (!e.description.empty()) x.Set(L"description", Json(e.description));
        // v2.31: facts, not commands — the day the registration was last written
        // and the id a component's manager takes travel with the file.
        if (!e.uninstall.keyWriteDate.empty()) x.Set(L"keyWriteDate", Json(e.uninstall.keyWriteDate));
        if (!e.uninstall.componentId.empty()) x.Set(L"componentId", Json(e.uninstall.componentId));
        x.Set(L"isInbox", Json(e.isInbox));
        x.Set(L"isUpdate", Json(e.isUpdate));
        x.Set(L"isHidden", Json(e.isHidden));
        x.Set(L"urlInfo", Json(e.urlInfo));
        // v2.30: how it can be uninstalled, and the hint tags of the day. The
        // commands and the runtime signals stay on this machine; compare
        // never reads these.
        Json un = Json::Object();
        un.Set(L"method", Json(SoftwareUninstall::MethodKey(e.uninstallMethod)));
        x.Set(L"uninstall", std::move(un));
        Json hints = Json::Array();
        for (const auto& h : e.hints) hints.Push(Json(h));
        x.Set(L"hints", std::move(hints));
        x.Set(L"installedDays", Json(static_cast<double>(e.installedDays)));
        entries.Push(std::move(x));
    }
    j.Set(L"entries", std::move(entries));
    return j;
}

bool SnapshotFromJson(const Json& j, InventorySnapshot& out, std::wstring& error) {
    out = InventorySnapshot{};
    if (!j.IsObject()) { error = L"不是 JSON 对象"; return false; }
    const std::wstring schema = j.Get(L"schema").AsString();
    if (schema.rfind(L"minisys-software-inventory/", 0) != 0) {
        error = L"不是 MiniSys 软件清单文件（schema=\"" + schema + L"\"）";
        return false;
    }
    out.toolVersion = j.Get(L"tool").AsString();
    // The file says "MiniSys v2.29 …"; the struct holds the version alone, or
    // a loaded-and-saved snapshot would grow a second "MiniSys ".
    if (out.toolVersion.rfind(L"MiniSys ", 0) == 0) out.toolVersion.erase(0, 8);
    out.generatedAt = j.Get(L"generatedAt").AsString();
    MachineFromJson(j.Get(L"machine"), out.machine);

    const Json& cats = j.Get(L"categories");
    if (cats.IsObject()) {
        for (const auto& kv : cats.Fields()) {
            if (kv.second.IsString()) out.categories[kv.first] = kv.second.AsString();
        }
    }
    const Json& summary = j.Get(L"summary");
    out.arpCount = static_cast<size_t>(summary.Get(L"arp").AsNumber());
    out.appxCount = static_cast<size_t>(summary.Get(L"appx").AsNumber());
    out.uncategorized = static_cast<size_t>(summary.Get(L"uncategorized").AsNumber());
    out.totalBytes = static_cast<unsigned long long>(summary.Get(L"totalBytes").AsNumber());

    const Json& entries = j.Get(L"entries");
    if (!entries.IsArray()) { error = L"清单缺少 entries 数组"; return false; }
    out.entries.reserve(entries.Size());
    for (const auto& x : entries.Items()) {
        SoftwareEntry e;
        e.matchKey = x.Get(L"matchKey").AsString();
        e.alias = x.Get(L"alias").AsString();
        e.name = x.Get(L"name").AsString();
        e.version = x.Get(L"version").AsString();
        e.publisher = x.Get(L"publisher").AsString();
        e.category = x.Get(L"category").AsString();
        e.categoryFromUser = x.Get(L"categoryFromUser").AsBool(false);
        e.installLocation = x.Get(L"installLocation").AsString();
        e.reparseTarget = x.Get(L"reparseTarget").AsString();
        e.sizeBytes = static_cast<unsigned long long>(x.Get(L"sizeBytes").AsNumber());
        e.sizeSource = ParseSize(x.Get(L"sizeSource").AsString());
        e.installDate = x.Get(L"installDate").AsString();
        e.installDateSource = ParseDateSource(x.Get(L"installDateSource").AsString());
        // A file from before v2.31 has a date but no source: it was registered.
        if (e.installDateSource == InstallDateSource::None && !e.installDate.empty()) {
            e.installDateSource = InstallDateSource::Registered;
        }
        e.description = x.Get(L"description").AsString();
        e.uninstall.keyWriteDate = x.Get(L"keyWriteDate").AsString();
        e.uninstall.componentId = x.Get(L"componentId").AsString();
        e.isInbox = x.Get(L"isInbox").AsBool(false);
        e.isUpdate = x.Get(L"isUpdate").AsBool(false);
        e.isHidden = x.Get(L"isHidden").AsBool(false);
        e.urlInfo = x.Get(L"urlInfo").AsString();
        const Json& sources = x.Get(L"sources");
        if (sources.IsArray()) {
            for (const auto& s : sources.Items()) {
                SoftwareSource src;
                if (ParseSource(s.AsString(), src)) e.sources.push_back(src);
            }
        }
        if (e.name.empty() && e.matchKey.empty()) continue;   // a row with no identity is unusable
        if (e.matchKey.empty()) e.matchKey = NormalizeMatchKey(e.name);
        // v2.30: an older file has neither; both are display-only.
        const Json& hints = x.Get(L"hints");
        if (hints.IsArray()) {
            for (const auto& h : hints.Items()) {
                if (h.IsString() && !h.AsString().empty()) e.hints.push_back(h.AsString());
            }
        }
        e.installedDays = x.Get(L"installedDays").IsNumber()
                              ? static_cast<int>(x.Get(L"installedDays").AsNumber()) : -1;
        out.entries.push_back(std::move(e));
    }
    out.totalBytes = 0;
    out.componentBytes = 0;
    out.uncategorized = 0;
    out.arpCount = out.appxCount = out.componentCount = 0;
    out.byCategory.clear();
    out.categories.clear();
    std::map<std::wstring, CategoryCount> catsCount, pubs;
    for (const auto& e : out.entries) {
        // v2.31: the components' size is reported apart from the programs'.
        if (IsComponent(e)) {
            ++out.componentCount;
            out.componentBytes += e.sizeBytes;
        } else {
            out.totalBytes += e.sizeBytes;
        }
        if (e.category == L"other") ++out.uncategorized;
        if (HasSource(e, SoftwareSource::Arp64) || HasSource(e, SoftwareSource::Arp32) ||
            HasSource(e, SoftwareSource::ArpUser)) {
            ++out.arpCount;
        }
        if (HasSource(e, SoftwareSource::Appx)) ++out.appxCount;
        out.categories[e.category] = CategoryLabel(e.category);
        CategoryCount& c = catsCount[e.category];
        c.id = e.category;
        c.label = CategoryLabel(e.category);
        ++c.count;
        c.bytes += e.sizeBytes;
        if (!e.publisher.empty() && !IsComponent(e)) {
            CategoryCount& p = pubs[e.publisher];
            p.id = e.publisher;
            p.label = e.publisher;
            ++p.count;
            p.bytes += e.sizeBytes;
        }
    }
    auto byCountDesc = [](const CategoryCount& a, const CategoryCount& b) {
        return a.count != b.count ? a.count > b.count : a.label < b.label;
    };
    for (const auto& kv : catsCount) out.byCategory.push_back(kv.second);
    std::sort(out.byCategory.begin(), out.byCategory.end(), byCountDesc);
    for (const auto& kv : pubs) out.topPublishers.push_back(kv.second);
    std::sort(out.topPublishers.begin(), out.topPublishers.end(), byCountDesc);
    if (out.topPublishers.size() > 8) out.topPublishers.resize(8);
    return true;
}

bool SaveSnapshot(const InventorySnapshot& s, const std::filesystem::path& file,
                  std::wstring& error) {
    std::string utf8;
    {
        const Json j = SnapshotToJson(s);
        utf8 = WideToUtf8(j.Dump());
    }
    if (!WriteTextAtomic(file, utf8)) {
        // Name the full path: a relative one depends on where the shell was.
        std::error_code ec;
        const fs::path full = fs::absolute(file, ec);
        error = L"无法写入 " + (ec || full.empty() ? file.wstring() : full.wstring()) +
                L"（目录不存在、没有权限，或文件正被其他程序占用）";
        return false;
    }
    return true;
}

bool LoadSnapshot(const std::filesystem::path& file, InventorySnapshot& out,
                  std::wstring& error) {
    bool ok = false;
    const std::string utf8 = ReadTextFile(file, ok);
    if (!ok) {
        error = L"无法读取 " + file.wstring();
        return false;
    }
    Json j;
    std::wstring parseErr;
    if (!Json::Parse(Utf8ToWide(utf8), j, parseErr)) {
        error = L"JSON 解析失败: " + parseErr;
        return false;
    }
    return SnapshotFromJson(j, out, error);
}

Json InventoryPageJson(const InventorySnapshot& s) {
    // Field names are what report_template.inc reads (see the sample in
    // docs/prototype/). The report is self-contained: this object is the only
    // input the page's script receives.
    Json j = Json::Object();
    j.Set(L"kind", Json(L"inventory"));
    j.Set(L"generatedAt", Json(s.generatedAt));
    j.Set(L"tool", Json(L"MiniSys " + s.toolVersion));
    j.Set(L"machine", MachineToJson(s.machine));

    Json summary = Json::Object();
    summary.Set(L"total", Json(static_cast<double>(s.entries.size())));
    summary.Set(L"totalBytes", Json(static_cast<double>(s.totalBytes)));
    summary.Set(L"arp", Json(static_cast<double>(s.arpCount)));
    summary.Set(L"appx", Json(static_cast<double>(s.appxCount)));
    summary.Set(L"uncategorized", Json(static_cast<double>(s.uncategorized)));
    // v2.31: packages and extensions installed at run time are counted apart
    // from the programs (the first KPI stays "installed software").
    summary.Set(L"components", Json(static_cast<double>(s.componentCount)));
    summary.Set(L"componentBytes", Json(static_cast<double>(s.componentBytes)));
    auto catList = [](const std::vector<CategoryCount>& v) {
        Json arr = Json::Array();
        for (const auto& c : v) {
            Json x = Json::Object();
            x.Set(L"id", Json(c.id));
            x.Set(L"label", Json(c.label));
            x.Set(L"count", Json(static_cast<double>(c.count)));
            x.Set(L"bytes", Json(static_cast<double>(c.bytes)));
            arr.Push(std::move(x));
        }
        return arr;
    };
    summary.Set(L"byCategory", catList(s.byCategory));
    summary.Set(L"topPublishers", catList(s.topPublishers));
    j.Set(L"summary", std::move(summary));

    Json entries = Json::Array();
    for (const auto& e : s.entries) {
        Json x = Json::Object();
        x.Set(L"matchKey", Json(e.matchKey));
        x.Set(L"name", Json(e.name));
        x.Set(L"version", Json(e.version));
        x.Set(L"publisher", Json(e.publisher));
        x.Set(L"category", Json(e.category));
        x.Set(L"categoryLabel", Json(CategoryLabel(e.category)));
        Json sources = Json::Array();
        for (SoftwareSource src : e.sources) sources.Push(Json(SourceKey(src)));
        x.Set(L"sources", std::move(sources));
        x.Set(L"location", Json(e.installLocation));
        x.Set(L"sizeBytes", Json(static_cast<double>(e.sizeBytes)));
        x.Set(L"sizeSource", Json(SizeKey(e.sizeSource)));
        x.Set(L"installDate", Json(e.installDate));
        // v2.31: the report prints "≈" in front of a fallback date and names
        // the source in the cell's tooltip.
        x.Set(L"installDateSource", Json(DateSourceKey(e.installDateSource)));
        x.Set(L"dateNote", Json(DateSourceLabel(e.installDateSource)));
        x.Set(L"description", Json(e.description));
        x.Set(L"isInbox", Json(e.isInbox));
        x.Set(L"isUpdate", Json(e.isUpdate));
        x.Set(L"isHidden", Json(e.isHidden));
        x.Set(L"isJunction", Json(!e.reparseTarget.empty()));
        x.Set(L"reparseTarget", Json(e.reparseTarget));
        x.Set(L"url", Json(e.urlInfo));
        // v2.30: how it can be uninstalled and the 参考 tags (the report's
        // 卸载方式 / 参考 columns; the search box matches on the tags too).
        x.Set(L"uninstall", Json(SoftwareUninstall::MethodLabel(e.uninstallMethod)));
        Json hints = Json::Array();
        for (const auto& h : e.hints) hints.Push(Json(h));
        x.Set(L"hints", std::move(hints));
        x.Set(L"installedDays", Json(static_cast<double>(e.installedDays)));
        x.Set(L"helpLink", Json(e.uninstall.helpLink));
        entries.Push(std::move(x));
    }
    j.Set(L"entries", std::move(entries));
    return j;
}

} // namespace SoftwareInventory
} // namespace minisys
