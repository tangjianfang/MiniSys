// v2.31: packages and extensions installed at run time. Sources, the official
// reference for each and the reasons for what is left out are in
// docs/DESIGN-v2.31-install-dates-and-components.md.
#include "core/SoftwareComponents.h"

#include "platform/Registry.h"
#include "util/Json.h"
#include "util/Logger.h"
#include "util/Parallel.h"
#include "util/PathUtils.h"
#include "util/StringUtils.h"

#include <windows.h>

#include <algorithm>
#include <map>
#include <set>

namespace fs = std::filesystem;

namespace minisys {
namespace SoftwareComponents {
namespace {

constexpr unsigned long long kMaxJson = 64ull * 1024 * 1024;   // a browser's Secure Preferences

std::wstring Env(const wchar_t* name) {
    const DWORD n = GetEnvironmentVariableW(name, nullptr, 0);
    if (n == 0) return {};
    std::wstring v(n, L'\0');
    GetEnvironmentVariableW(name, v.data(), n);
    v.resize(n - 1);
    return v;
}

// The whole file as wide text (UTF-8, a BOM is skipped); false when it is
// missing or larger than `maxBytes`.
bool ReadText(const fs::path& file, unsigned long long maxBytes, std::wstring& out) {
    HANDLE h = CreateFileW(LongPath(file).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    BOOL ok = GetFileSizeEx(h, &size);
    if (!ok || size.QuadPart < 0 || static_cast<unsigned long long>(size.QuadPart) > maxBytes) {
        CloseHandle(h);
        return false;
    }
    std::string bytes(static_cast<size_t>(size.QuadPart), '\0');
    DWORD got = 0;
    ok = bytes.empty() ? TRUE : ReadFile(h, bytes.data(), static_cast<DWORD>(bytes.size()), &got, nullptr);
    CloseHandle(h);
    if (!ok) return false;
    bytes.resize(got);
    if (bytes.size() >= 3 && static_cast<unsigned char>(bytes[0]) == 0xEF &&
        static_cast<unsigned char>(bytes[1]) == 0xBB && static_cast<unsigned char>(bytes[2]) == 0xBF) {
        bytes.erase(0, 3);
    }
    out = Utf8ToWide(bytes);
    return true;
}

bool ReadJson(const fs::path& file, unsigned long long maxBytes, Json& out) {
    std::wstring text;
    if (!ReadText(file, maxBytes, text)) return false;
    std::wstring err;
    if (!Json::Parse(text, out, err)) {
        MS_LOG_WARN(L"Components: %s: %s", file.wstring().c_str(), err.c_str());
        return false;
    }
    return true;
}

std::wstring LocalDay(const FILETIME& ft) {
    if (ft.dwLowDateTime == 0 && ft.dwHighDateTime == 0) return {};
    FILETIME local{};
    SYSTEMTIME st{};
    if (!FileTimeToLocalFileTime(&ft, &local) || !FileTimeToSystemTime(&local, &st)) return {};
    return FormatW(L"%04u-%02u-%02u", static_cast<unsigned>(st.wYear), static_cast<unsigned>(st.wMonth),
                   static_cast<unsigned>(st.wDay));
}

std::wstring Trim(const std::wstring& s) {
    const size_t b = s.find_first_not_of(L" \t\r\n");
    if (b == std::wstring::npos) return {};
    const size_t e = s.find_last_not_of(L" \t\r\n");
    return s.substr(b, e - b + 1);
}

// A repository / homepage field: a string, or an object with an "url".
std::wstring UrlOf(const Json& v) {
    if (v.IsString()) return v.AsString();
    return v.Get(L"url").AsString();
}

// The value of "Key: value" in a mail-style header (a METADATA file).
std::wstring HeaderField(const std::wstring& text, const wchar_t* key) {
    size_t at = 0;
    while (at < text.size()) {
        const size_t eol = text.find(L'\n', at);
        const std::wstring line = text.substr(at, eol == std::wstring::npos ? std::wstring::npos : eol - at);
        const size_t colon = line.find(L':');
        if (colon != std::wstring::npos && IEquals(Trim(line.substr(0, colon)), key)) {
            return Trim(line.substr(colon + 1));
        }
        if (eol == std::wstring::npos) break;
        at = eol + 1;
    }
    return {};
}

// "Jane Doe <j@x>" → "Jane Doe"; a bare address stays as it is.
std::wstring NamePart(const std::wstring& v) {
    const size_t lt = v.find(L'<');
    if (lt == std::wstring::npos) return Trim(v);
    std::wstring name = Trim(v.substr(0, lt));
    // "Author-email: team@x.org, Jane <j@y>" names nobody: keep the first address.
    if (name.empty()) name = Trim(v.substr(0, v.find(L',')));
    return name;
}

// PEP 503: case-insensitive, and "-", "_" and "." are the same character.
std::wstring NormalizeDistName(const std::wstring& raw) {
    std::wstring out;
    for (wchar_t c : ToLower(raw)) {
        if (c == L'_' || c == L'.') c = L'-';
        if (c == L'-' && !out.empty() && out.back() == L'-') continue;
        out += c;
    }
    while (!out.empty() && out.back() == L'-') out.pop_back();
    return out;
}

// The first quoted string after `key`.
std::wstring QuotedAfter(const std::wstring& block, const wchar_t* key) {
    const size_t at = block.find(key);
    if (at == std::wstring::npos) return {};
    const size_t q1 = block.find(L'"', at);
    if (q1 == std::wstring::npos) return {};
    const size_t q2 = block.find(L'"', q1 + 1);
    if (q2 == std::wstring::npos) return {};
    return block.substr(q1 + 1, q2 - q1 - 1);
}

bool HasDir(const fs::path& p) {
    std::error_code ec;
    return fs::is_directory(p, ec);
}

// A VS Code manifest text that is a key into package.nls.json: "%displayName%".
bool IsMessageKey(const std::wstring& s) {
    return s.size() > 1 && s.front() == L'%' && s.back() == L'%';
}

// Every package folder directly under `root`, including the children of a
// scope ("@scope/name"). Dot folders are the manager's own (.bin, temp copies).
void CollectNodeDir(const fs::path& root, SoftwareSource src, const std::atomic<bool>& cancel,
                    std::vector<SoftwareEntry>& out) {
    std::error_code ec;
    for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        if (cancel.load()) return;
        const std::wstring name = it->path().filename().wstring();
        if (name.empty() || name[0] == L'.') continue;
        if (name[0] == L'@') {
            CollectNodeDir(it->path(), src, cancel, out);
            continue;
        }
        Json pkg;
        if (!ReadJson(it->path() / L"package.json", 8ull * 1024 * 1024, pkg) || !pkg.IsObject()) continue;
        SoftwareEntry e = FromNodePackage(pkg, it->path(), src);
        if (e.name.empty()) continue;
        out.push_back(std::move(e));
    }
}

// PEP 514: HKCU|HKLM\Software\Python\<company>\<tag>\InstallPath. Both views
// of HKLM, because a 32-bit Python registers under WOW6432Node.
void PythonInstalls(std::vector<std::pair<fs::path, std::wstring>>& out) {
    struct Hive {
        HKEY root;
        REGSAM view;
    };
    const Hive hives[] = { { HKEY_CURRENT_USER, 0 },
                           { HKEY_LOCAL_MACHINE, KEY_WOW64_64KEY },
                           { HKEY_LOCAL_MACHINE, KEY_WOW64_32KEY } };
    for (const Hive& h : hives) {
        HKEY py = nullptr;
        if (RegOpenKeyExW(h.root, L"Software\\Python", 0, KEY_READ | h.view, &py) != ERROR_SUCCESS) continue;
        for (DWORD c = 0;; ++c) {
            wchar_t company[256] = {};
            DWORD clen = 256;
            if (RegEnumKeyExW(py, c, company, &clen, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
            HKEY ck = nullptr;
            if (RegOpenKeyExW(py, company, 0, KEY_READ | h.view, &ck) != ERROR_SUCCESS) continue;
            for (DWORD t = 0;; ++t) {
                wchar_t tag[256] = {};
                DWORD tlen = 256;
                if (RegEnumKeyExW(ck, t, tag, &tlen, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
                HKEY tk = nullptr;
                if (RegOpenKeyExW(ck, tag, 0, KEY_READ | h.view, &tk) != ERROR_SUCCESS) continue;
                HKEY ip = nullptr;
                std::wstring label = RegReadString(tk, L"SysVersion");
                if (label.empty()) label = PythonVersionFromFolder(tag);
                if (label.empty()) label = tag;
                if (_wcsicmp(company, L"PythonCore") != 0) label = std::wstring(company) + L" " + label;
                if (RegOpenKeyExW(tk, L"InstallPath", 0, KEY_READ | h.view, &ip) == ERROR_SUCCESS) {
                    const std::wstring dir = RegReadString(ip, L"");
                    RegCloseKey(ip);
                    if (!dir.empty()) out.push_back({ fs::path(dir), label });
                }
                RegCloseKey(tk);
            }
            RegCloseKey(ck);
        }
        RegCloseKey(py);
    }
}

void ForEachDir(const fs::path& root, const std::function<void(const fs::path&)>& fn) {
    std::error_code ec;
    for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code ec2;
        if (it->is_directory(ec2)) fn(it->path());
    }
}

} // namespace

// ---- days ---------------------------------------------------------------------------

std::wstring DayFromUnixMs(long long ms) {
    if (ms <= 0) return {};
    ULARGE_INTEGER ul{};
    ul.QuadPart = static_cast<unsigned long long>((ms / 1000 + 11644473600LL) * 10000000LL);
    FILETIME ft{ ul.LowPart, ul.HighPart };
    return LocalDay(ft);
}

std::wstring DayFromWebkitUs(long long us) {
    if (us <= 0) return {};
    ULARGE_INTEGER ul{};
    ul.QuadPart = static_cast<unsigned long long>(us) * 10ULL;
    FILETIME ft{ ul.LowPart, ul.HighPart };
    return LocalDay(ft);
}

std::wstring FolderCreatedDay(const fs::path& dir) {
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(LongPath(dir).c_str(), GetFileExInfoStandard, &fad)) return {};
    return LocalDay(fad.ftCreationTime);
}

std::wstring NpmPrefixFromNpmrc(const std::wstring& text) {
    size_t at = 0;
    while (at < text.size()) {
        const size_t eol = text.find(L'\n', at);
        const bool last = eol == std::wstring::npos;
        std::wstring line = Trim(text.substr(at, last ? std::wstring::npos : eol - at));
        if (!line.empty() && line[0] != L'#' && line[0] != L';') {
            const size_t eq = line.find(L'=');
            if (eq != std::wstring::npos && IEquals(Trim(line.substr(0, eq)), L"prefix")) {
                line = Trim(line.substr(eq + 1));
                if (line.size() >= 2 && line.front() == line.back() &&
                    (line.front() == L'"' || line.front() == L'\'')) {
                    line = line.substr(1, line.size() - 2);
                }
                return line;
            }
        }
        if (last) break;
        at = eol + 1;
    }
    return {};
}

std::wstring PythonVersionFromFolder(const std::wstring& folderName) {
    // "Python313" → "3.13"; "Python313x64" → "3.13".
    const std::wstring kP = L"python";
    if (folderName.size() < kP.size() + 2 || !IEquals(folderName.substr(0, kP.size()), kP)) return {};
    size_t i = kP.size();
    if (folderName[i] < L'0' || folderName[i] > L'9') return {};
    std::wstring digits;
    while (i < folderName.size() && folderName[i] >= L'0' && folderName[i] <= L'9') digits += folderName[i++];
    return digits.substr(0, 1) + L"." + digits.substr(1);
}

// ---- parsers ------------------------------------------------------------------------

std::vector<SoftwareEntry> FromVscodeManifest(const Json& manifest, const fs::path& extDir,
                                              const PackageReader& readPackage) {
    std::vector<SoftwareEntry> out;
    if (!manifest.IsArray()) return out;
    for (const Json& x : manifest.Items()) {
        const std::wstring id = x.Get(L"identifier").Get(L"id").AsString();
        if (id.empty()) continue;
        SoftwareEntry e;
        e.uninstall.componentId = id;
        e.matchKey = ToLower(id);
        e.name = id;
        e.version = x.Get(L"version").AsString();
        const Json& meta = x.Get(L"metadata");
        e.publisher = meta.Get(L"publisherDisplayName").AsString();
        e.installDate = DayFromUnixMs(NumberValue(meta.Get(L"installedTimestamp")));
        e.installDateSource = e.installDate.empty() ? InstallDateSource::None : InstallDateSource::Package;
        // A language pack is part of the application, not something the user added.
        e.isHidden = meta.Get(L"isApplicationScoped").AsBool(false);
        e.sources = { SoftwareSource::VscodeExt };
        e.category = SoftwareInventory::kCatVscodeExt;
        const std::wstring rel = x.Get(L"relativeLocation").AsString();
        if (!rel.empty()) {
            const fs::path dir = extDir / rel;
            e.installLocation = dir.wstring();
            e.uninstall.verifyPath = e.installLocation;
            Json pkg;
            if (readPackage(dir, L"package.json", pkg)) {
                // The texts VS Code shows: "%displayName%" in package.json is
                // looked up in package.nls.json.
                Json nls;
                if (IsMessageKey(pkg.Get(L"displayName").AsString()) ||
                    IsMessageKey(pkg.Get(L"description").AsString())) {
                    readPackage(dir, L"package.nls.json", nls);
                }
                const std::wstring shown = ManifestText(pkg, L"displayName", nls);
                const std::wstring desc = ManifestText(pkg, L"description", nls);
                // The display name is what people know the extension by; the id
                // stays in the text, since that is what a reinstall command takes.
                e.name = shown.empty() || IsMessageKey(shown) ? id : shown;
                std::wstring text;
                if (e.name != id) text = id;
                if (!IsMessageKey(desc)) {
                    if (!text.empty()) text += L" — ";
                    text += desc;
                }
                e.description = text;
                e.urlInfo = UrlOf(pkg.Get(L"repository"));
            }
        }
        out.push_back(std::move(e));
    }
    return out;
}

SoftwareEntry FromNodePackage(const Json& pkg, const fs::path& dir, SoftwareSource src) {
    SoftwareEntry e;
    // For a scoped package the folder is "@scope\name": the name is both parts.
    const std::wstring folder = dir.filename().wstring();
    const std::wstring scope = dir.parent_path().filename().wstring();
    e.name = pkg.Get(L"name").AsString();
    if (e.name.empty() && !scope.empty() && scope[0] == L'@') e.name = scope + L"/" + folder;
    if (e.name.empty()) e.name = folder;
    e.matchKey = ToLower(e.name);
    e.version = pkg.Get(L"version").AsString();
    const Json& author = pkg.Get(L"author");
    e.publisher = author.IsString() ? author.AsString() : author.Get(L"name").AsString();
    e.description = pkg.Get(L"description").AsString();
    const Json& bin = pkg.Get(L"bin");
    if (bin.IsObject()) {
        std::wstring cmds;
        for (const auto& kv : bin.Fields()) {
            if (!cmds.empty()) cmds += L", ";
            cmds += kv.first;
        }
        if (!cmds.empty()) {
            e.description += std::wstring(e.description.empty() ? L"" : L"\n") + L"命令行工具: " + cmds;
        }
    } else if (bin.IsString()) {
        e.description += std::wstring(e.description.empty() ? L"" : L"\n") + L"命令行工具: " + bin.AsString();
    }
    std::wstring url = UrlOf(pkg.Get(L"homepage"));
    if (url.empty()) url = UrlOf(pkg.Get(L"repository"));
    e.urlInfo = url;
    e.installLocation = dir.wstring();
    e.uninstall.verifyPath = e.installLocation;
    // A package folder is created when the package is first installed.
    e.installDate = FolderCreatedDay(dir);
    e.installDateSource = e.installDate.empty() ? InstallDateSource::None : InstallDateSource::FolderCreated;
    e.sources = { src };
    e.category = SoftwareInventory::kCatNodePkg;
    return e;
}

bool ParseDistInfoDir(const std::wstring& dirName, std::wstring& name, std::wstring& version) {
    const std::wstring kSuffix = L".dist-info";
    if (dirName.size() <= kSuffix.size() || !IEndsWith(dirName, kSuffix)) return false;
    const std::wstring stem = dirName.substr(0, dirName.size() - kSuffix.size());
    // The version starts at the first "-" followed by a digit; a name may hold
    // hyphens of its own ("markdown_it_py-4.2.0", "zope-interface-7.0").
    for (size_t i = 1; i + 1 < stem.size(); ++i) {
        if (stem[i] == L'-' && stem[i + 1] >= L'0' && stem[i + 1] <= L'9') {
            name = stem.substr(0, i);
            version = stem.substr(i + 1);
            return true;
        }
    }
    return false;
}

SoftwareEntry FromPythonMetadata(const std::wstring& distInfoDirName, const std::wstring& metadata) {
    SoftwareEntry e;
    std::wstring dirName, dirVersion;
    ParseDistInfoDir(distInfoDirName, dirName, dirVersion);
    e.name = HeaderField(metadata, L"Name");
    if (e.name.empty()) e.name = dirName;
    e.version = HeaderField(metadata, L"Version");
    if (e.version.empty()) e.version = dirVersion;
    e.matchKey = NormalizeDistName(e.name);
    e.publisher = HeaderField(metadata, L"Author");
    if (e.publisher.empty()) e.publisher = NamePart(HeaderField(metadata, L"Author-email"));
    if (e.publisher.empty()) e.publisher = NamePart(HeaderField(metadata, L"Maintainer-email"));
    e.description = HeaderField(metadata, L"Summary");
    e.urlInfo = HeaderField(metadata, L"Home-page");
    // "Project-URL: Homepage, https://…"
    if (e.urlInfo.empty()) {
        size_t at = 0;
        while (at < metadata.size() && e.urlInfo.empty()) {
            const size_t eol = metadata.find(L'\n', at);
            const std::wstring line = metadata.substr(at, eol == std::wstring::npos ? std::wstring::npos : eol - at);
            const size_t colon = line.find(L':');
            if (colon != std::wstring::npos && IEquals(Trim(line.substr(0, colon)), L"Project-URL") &&
                line.find(L"Homepage") != std::wstring::npos) {
                const size_t comma = line.find(L',', colon);
                if (comma != std::wstring::npos) e.urlInfo = Trim(line.substr(comma + 1));
            }
            if (eol == std::wstring::npos) break;
            at = eol + 1;
        }
    }
    e.sources = { SoftwareSource::PythonPkg };
    e.category = SoftwareInventory::kCatPyPkg;
    return e;
}

std::vector<SoftwareEntry> FromBrowserPreferences(const Json& preferences, const fs::path& profileDir,
                                                  const wchar_t* browser) {
    std::vector<SoftwareEntry> out;
    const Json& settings = preferences.Get(L"extensions").Get(L"settings");
    if (!settings.IsObject()) return out;
    for (const auto& kv : settings.Fields()) {
        const std::wstring& id = kv.first;
        const Json& s = kv.second;
        // Chromium's ManifestLocation: 1 = installed by the user from the
        // store, 2-3 = another program's install, 4 = unpacked. From 5 on they
        // are the browser's own components, policy pushes and command-line loads.
        const double location = NumberValue(s.Get(L"location"));
        if (location < 1 || location > 4) continue;
        if (s.Get(L"was_installed_by_default").AsBool(false)) continue;
        if (s.Get(L"was_installed_by_oem").AsBool(false)) continue;
        const Json& m = s.Get(L"manifest");
        SoftwareEntry e;
        e.uninstall.componentId = id;
        e.matchKey = ToLower(id);
        e.name = m.Get(L"name").AsString();
        if (e.name.empty()) e.name = id;
        e.version = m.Get(L"version").AsString();
        e.publisher = m.Get(L"author").AsString();
        // The browser's own record of the day the user added it.
        e.installDate = DayFromWebkitUs(NumberValue(s.Get(L"first_install_time")));
        e.installDateSource = e.installDate.empty() ? InstallDateSource::None : InstallDateSource::Package;
        e.installLocation = (profileDir / L"Extensions" / id).wstring();
        e.uninstall.verifyPath = e.installLocation;
        const std::wstring desc = m.Get(L"description").AsString();
        e.description = std::wstring(browser) + (desc.empty() ? L"" : L" — " + desc);
        e.sources = { SoftwareSource::BrowserExt };
        e.category = SoftwareInventory::kCatBrowserExt;
        out.push_back(std::move(e));
    }
    return out;
}

bool ParseUvReceipt(const std::wstring& receipt, std::wstring& name, std::wstring& version) {
    const size_t at = receipt.find(L"requirements");
    if (at == std::wstring::npos) return false;
    const size_t end = receipt.find(L']', at);
    const std::wstring block = receipt.substr(at, end == std::wstring::npos ? std::wstring::npos : end - at);
    name = QuotedAfter(block, L"name");
    version = QuotedAfter(block, L"version");
    return !name.empty();
}

// ---- numbers and texts that come in two spellings ---------------------------------

long long NumberValue(const Json& v) {
    if (v.IsNumber()) return static_cast<long long>(v.AsNumber());
    const std::wstring s = v.AsString();
    if (!v.IsString() || s.empty()) return 0;
    const bool negative = s[0] == L'-';
    unsigned long long n = 0;
    for (size_t i = negative ? 1 : 0; i < s.size(); ++i) {
        if (s[i] < L'0' || s[i] > L'9') return 0;
        n = n * 10 + static_cast<unsigned long long>(s[i] - L'0');
    }
    return negative ? -static_cast<long long>(n) : static_cast<long long>(n);
}

// VS Code's rule (extensionNls.ts, replaceNLStrings): a string that begins and
// ends with "%" names a key of package.nls.json; its value is a string, or an
// object with a "message". A key that is not there leaves the text as it is.
std::wstring ManifestText(const Json& packageJson, const wchar_t* field, const Json& nls) {
    const std::wstring text = packageJson.Get(field).AsString();
    if (!IsMessageKey(text)) return text;
    const Json& t = nls.Get(text.substr(1, text.size() - 2));
    const std::wstring message = t.IsString() ? t.AsString() : t.Get(L"message").AsString();
    return message.empty() ? text : message;
}

// ---- RECORD ------------------------------------------------------------------------

// One line of a CSV file: comma-separated; a quoted field may hold commas,
// and a quote inside it is written twice.
void SplitCsv(const std::wstring& line, std::vector<std::wstring>& fields) {
    std::wstring field;
    bool quoted = false;
    for (size_t i = 0; i < line.size(); ++i) {
        const wchar_t c = line[i];
        if (quoted) {
            if (c != L'"') {
                field += c;
            } else if (i + 1 < line.size() && line[i + 1] == L'"') {
                field += L'"';
                ++i;
            } else {
                quoted = false;
            }
        } else if (c == L'"') {
            quoted = true;
        } else if (c == L',') {
            fields.push_back(field);
            field.clear();
        } else {
            field += c;
        }
    }
    fields.push_back(field);
}

unsigned long long ParseDigits(const std::wstring& s) {
    unsigned long long n = 0;
    for (wchar_t c : s) {
        if (c < L'0' || c > L'9') return 0;
        n = n * 10 + static_cast<unsigned long long>(c - L'0');
    }
    return n;
}

// The directory of a slash-separated path, with its closing slash; "" for a
// bare file name.
std::wstring ParentOf(const std::wstring& path) {
    const size_t slash = path.rfind(L'/');
    return slash == std::wstring::npos ? std::wstring() : path.substr(0, slash + 1);
}

// The directory both paths are in: whole segments, closing slash included.
std::wstring CommonDir(const std::wstring& a, const std::wstring& b) {
    size_t common = 0;
    for (size_t i = 0; i < a.size() && i < b.size() && a[i] == b[i]; ++i) {
        if (a[i] == L'/') common = i + 1;
    }
    return a.substr(0, common);
}

RecordInfo ReadRecord(const std::wstring& csv) {
    // The files of one top-level name ("numpy/", "numpy.libs/", "six.py").
    struct Group {
        std::wstring name;               // as first written (the folder's real case)
        unsigned long long bytes = 0;
        std::wstring dir;                // the deepest directory every file shares, closing slash included
        bool file = false;               // the name is one bare file
    };
    std::map<std::wstring, Group> groups;
    std::vector<std::wstring> order;
    RecordInfo r;
    size_t at = 0;
    while (at < csv.size()) {
        const size_t eol = csv.find(L'\n', at);
        std::wstring line = csv.substr(at, eol == std::wstring::npos ? std::wstring::npos : eol - at);
        if (!line.empty() && line.back() == L'\r') line.pop_back();
        at = eol == std::wstring::npos ? csv.size() : eol + 1;
        std::vector<std::wstring> fields;
        SplitCsv(line, fields);
        if (fields.empty() || fields[0].empty()) continue;
        std::wstring path = fields[0];
        std::replace(path.begin(), path.end(), L'\\', L'/');
        // "either absolute, or relative to the directory containing the
        // .dist-info directory". "../../Scripts/x.exe" leaves site-packages.
        bool outside = false;
        for (;;) {
            if (path.rfind(L"./", 0) == 0) {
                path.erase(0, 2);
            } else if (path.rfind(L"../", 0) == 0) {
                path.erase(0, 3);
                outside = true;
            } else {
                break;
            }
        }
        // "either or both of the hash and size fields may be left empty"
        unsigned long long size = 0;
        if (fields.size() >= 3) size = ParseDigits(Trim(fields[2]));
        if (size > 0) {
            r.bytes += size;
            r.hasSizes = true;
        }
        const bool absolute = path[0] == L'/' || (path.size() > 1 && path[1] == L':');
        if (outside || absolute) continue;
        const size_t slash = path.find(L'/');
        const std::wstring top = slash == std::wstring::npos ? path : path.substr(0, slash);
        // The .dist-info folder is the package's record of itself, not its code.
        if (IEndsWith(top, L".dist-info") || IEndsWith(top, L".egg-info")) continue;
        // The compiled copy of a top-level module lies in a __pycache__ that
        // every package writing such a module shares.
        if (IEquals(top, L"__pycache__")) continue;
        Group& g = groups[ToLower(top)];
        if (g.name.empty()) {
            g.name = top;
            order.push_back(ToLower(top));
        }
        g.bytes += size;
        if (slash == std::wstring::npos) {
            g.file = true;
        } else {
            const std::wstring dir = ParentOf(path);
            g.dir = g.dir.empty() ? dir : CommonDir(g.dir, dir);
        }
    }
    // The package is where most of it is: "numpy/" over "numpy.libs/".
    const Group* best = nullptr;
    for (const auto& key : order) {
        const Group& g = groups[key];
        if (!best || g.bytes > best->bytes) best = &g;
    }
    if (best) r.where = best->file ? best->name : best->dir;
    return r;
}

// ---- the collector ------------------------------------------------------------------

std::vector<SoftwareEntry> Collect(const InventoryConfig& cfg, const std::atomic<bool>& cancel,
                                   const ProgressFn& progress) {
    std::vector<SoftwareEntry> out;
    const fs::path home = UserProfileDir();
    const fs::path local = fs::path(Env(L"LOCALAPPDATA"));
    const fs::path roaming = fs::path(Env(L"APPDATA"));
    // What each group cost, for the log.
    ULONGLONG mark = GetTickCount64();
    unsigned long long took[4] = {};

    // ---- VS Code --------------------------------------------------------------
    // Default %USERPROFILE%\.vscode\extensions (and the Insiders twin);
    // VSCODE_EXTENSIONS replaces it for a machine that centralises extensions.
    if (progress) progress(0, 0, L"读取 VS Code 扩展…");
    {
        std::vector<fs::path> extDirs;
        const std::wstring custom = Env(L"VSCODE_EXTENSIONS");
        if (!custom.empty()) {
            extDirs.push_back(fs::path(custom));
        } else {
            extDirs.push_back(home / L".vscode" / L"extensions");
            extDirs.push_back(home / L".vscode-insiders" / L"extensions");
        }
        for (const fs::path& dir : extDirs) {
            if (cancel.load()) break;
            Json manifest;
            if (!ReadJson(dir / L"extensions.json", kMaxJson, manifest)) continue;
            // The manifests are read four at a time: on a cold machine the
            // first read of a file waits for the antivirus.
            std::vector<fs::path> folders;
            std::map<std::wstring, size_t> folderIndex;
            for (const Json& x : manifest.Items()) {
                const std::wstring rel = x.Get(L"relativeLocation").AsString();
                if (rel.empty()) continue;
                folderIndex[ToLower((dir / rel).wstring())] = folders.size();
                folders.push_back(dir / rel);
            }
            std::vector<Json> packages(folders.size());
            ParallelFor(folders.size(), [&](size_t k) {
                if (cancel.load()) return;
                Json pkg;
                if (ReadJson(folders[k] / L"package.json", 8ull * 1024 * 1024, pkg)) packages[k] = std::move(pkg);
            });
            // Only a manifest that uses message keys needs package.nls.json.
            std::vector<Json> messages(folders.size());
            ParallelFor(folders.size(), [&](size_t k) {
                const Json& pkg = packages[k];
                if (cancel.load() || pkg.IsNull() ||
                    (!IsMessageKey(pkg.Get(L"displayName").AsString()) &&
                     !IsMessageKey(pkg.Get(L"description").AsString()))) {
                    return;
                }
                Json nls;
                if (ReadJson(folders[k] / L"package.nls.json", 8ull * 1024 * 1024, nls)) messages[k] = std::move(nls);
            });
            const auto reader = [&](const fs::path& d, const wchar_t* file, Json& out) {
                const auto it = folderIndex.find(ToLower(d.wstring()));
                if (it == folderIndex.end()) return false;
                out = std::wcscmp(file, L"package.json") == 0 ? packages[it->second] : messages[it->second];
                return !out.IsNull();
            };
            for (auto& e : FromVscodeManifest(manifest, dir, reader)) {
                if (e.isHidden && !cfg.includeHidden) continue;
                out.push_back(std::move(e));
            }
        }
    }

    took[0] = GetTickCount64() - mark;
    mark = GetTickCount64();
    // ---- global Node packages -------------------------------------------------
    // npm: {prefix}\node_modules, the prefix being %APPDATA%\npm unless
    // ~/.npmrc says otherwise. The other managers each have one global folder.
    if (progress) progress(0, 0, L"读取 Node 全局包…");
    {
        struct NodeRoot {
            SoftwareSource src;
            fs::path root;
        };
        std::vector<NodeRoot> roots;
        std::wstring npmrc;
        ReadText(home / L".npmrc", 1024 * 1024, npmrc);
        const std::wstring prefix = NpmPrefixFromNpmrc(npmrc);
        roots.push_back({ SoftwareSource::NpmGlobal,
                          (prefix.empty() ? roaming / L"npm" : fs::path(prefix)) / L"node_modules" });
        // pnpm keeps each "global" major in its own directory (v10, v11, …).
        ForEachDir(local / L"pnpm" / L"global", [&](const fs::path& p) {
            const std::wstring n = p.filename().wstring();
            if (!n.empty() && n[0] == L'v') roots.push_back({ SoftwareSource::PnpmGlobal, p / L"node_modules" });
        });
        roots.push_back({ SoftwareSource::YarnGlobal,
                          local / L"Yarn" / L"Data" / L"global" / L"node_modules" });
        roots.push_back({ SoftwareSource::BunGlobal, home / L".bun" / L"install" / L"global" / L"node_modules" });
        for (const NodeRoot& r : roots) {
            if (cancel.load()) break;
            if (!HasDir(r.root)) continue;
            CollectNodeDir(r.root, r.src, cancel, out);
        }
    }

    took[1] = GetTickCount64() - mark;
    mark = GetTickCount64();
    // ---- Python packages and uv tools -----------------------------------------
    if (progress) progress(0, 0, L"读取 Python 包…");
    {
        struct PyItem {
            SoftwareEntry e;
            std::wstring label;    // which Python holds it
            fs::path site;         // …\Lib\site-packages
            fs::path distInfo;     // …\site-packages\<name>-<version>.dist-info
            RecordInfo record;     // what its RECORD says; empty without one
        };
        std::vector<PyItem> items;
        std::vector<std::pair<fs::path, std::wstring>> installs;
        PythonInstalls(installs);
        std::set<std::wstring> seen;
        auto addSite = [&](const fs::path& site, const std::wstring& label) {
            std::error_code ec;
            const std::wstring key = ToLower(fs::weakly_canonical(site, ec).wstring());
            if (!HasDir(site) || !seen.insert(key).second) return;
            std::vector<fs::path> found;
            for (fs::directory_iterator it(site, ec), end; !ec && it != end; it.increment(ec)) {
                std::wstring distName, distVersion;
                if (ParseDistInfoDir(it->path().filename().wstring(), distName, distVersion)) {
                    found.push_back(it->path());
                }
            }
            if (cancel.load()) return;
            // METADATA and RECORD are read four at a time: on a cold machine
            // the first read of a file waits for the antivirus.
            const size_t first = items.size();
            items.resize(first + found.size());
            ParallelFor(found.size(), [&](size_t k) {
                if (cancel.load()) return;
                PyItem& item = items[first + k];
                const fs::path& distInfo = found[k];
                item.label = label;
                item.site = site;
                item.distInfo = distInfo;
                std::wstring metadata, record;
                ReadText(distInfo / L"METADATA", 256 * 1024, metadata);
                if (ReadText(distInfo / L"RECORD", 16ull * 1024 * 1024, record)) item.record = ReadRecord(record);
                item.e = FromPythonMetadata(distInfo.filename().wstring(), metadata);
                item.e.installDate = FolderCreatedDay(distInfo);
                item.e.installDateSource =
                    item.e.installDate.empty() ? InstallDateSource::None : InstallDateSource::FolderCreated;
            });
        };
        for (const auto& py : installs) addSite(py.first / L"Lib" / L"site-packages", L"Python " + py.second);
        // The user site (site.USER_SITE): %APPDATA%\Python\PythonXY\site-packages.
        ForEachDir(roaming / L"Python", [&](const fs::path& p) {
            const std::wstring v = PythonVersionFromFolder(p.filename().wstring());
            if (!v.empty()) addSite(p / L"site-packages", L"Python " + v + L"（用户目录）");
        });
        // A python.org per-user install that is not in the registry.
        ForEachDir(local / L"Programs" / L"Python", [&](const fs::path& p) {
            const std::wstring v = PythonVersionFromFolder(p.filename().wstring());
            if (!v.empty()) addSite(p / L"Lib" / L"site-packages", L"Python " + v);
        });
        // Where a package lives and how big it is, from its RECORD: "it must
        // list all installed files of the project, except .pyc files". The sum
        // is that package's own — a folder it shares with others ("nvidia/")
        // would count the neighbours if it were measured — so a Python package
        // is never measured on disk; without a record it has no size.
        for (PyItem& item : items) {
            if (item.e.name.empty()) continue;   // cancelled mid-way
            std::wstring where = item.record.where;
            if (!where.empty() && where.back() == L'/') where.pop_back();
            std::error_code ec;
            const fs::path folder = item.site / where;
            item.e.installLocation = where.empty() || !fs::exists(folder, ec) ? item.distInfo.wstring()
                                                                               : folder.wstring();
            if (item.record.hasSizes) {
                item.e.sizeBytes = item.record.bytes;
                item.e.sizeSource = SizeSource::Estimated;
            }
        }
        // The same package in two Pythons is one row that names both.
        std::map<std::wstring, size_t> rowOf;
        std::map<size_t, std::vector<std::wstring>> labels;
        for (PyItem& item : items) {
            if (item.e.name.empty()) continue;
            const std::wstring key = item.e.matchKey + L"@" + item.e.version;
            const auto it = rowOf.find(key);
            if (it == rowOf.end()) {
                rowOf[key] = out.size();
                labels[out.size()].push_back(item.label);
                out.push_back(std::move(item.e));
            } else {
                labels[it->second].push_back(item.label);
            }
        }
        for (const auto& kv : labels) {
            if (kv.second.size() < 2) continue;
            std::wstring all;
            for (const auto& l : kv.second) {
                if (!all.empty()) all += L"、";
                all += l;
            }
            SoftwareEntry& e = out[kv.first];
            e.description += std::wstring(e.description.empty() ? L"" : L"\n") + L"同时装在：" + all;
        }
        // uv tool install keeps each tool in its own environment with a receipt.
        const fs::path uvTools = roaming / L"uv" / L"tools";
        ForEachDir(uvTools, [&](const fs::path& dir) {
            if (cancel.load()) return;
            std::wstring receipt;
            if (!ReadText(dir / L"uv-receipt.toml", 64 * 1024, receipt)) return;
            SoftwareEntry e;
            if (!ParseUvReceipt(receipt, e.name, e.version)) return;
            e.matchKey = NormalizeDistName(e.name);
            if (e.version.empty()) {
                // Older receipts carry the name only: the environment knows the version.
                std::error_code ec;
                for (fs::directory_iterator it(dir / L"Lib" / L"site-packages", ec), end; !ec && it != end;
                     it.increment(ec)) {
                    std::wstring n, v;
                    if (ParseDistInfoDir(it->path().filename().wstring(), n, v) &&
                        NormalizeDistName(n) == e.matchKey) {
                        e.version = v;
                        break;
                    }
                }
            }
            e.installLocation = dir.wstring();
            e.installDate = FolderCreatedDay(dir);
            e.installDateSource = e.installDate.empty() ? InstallDateSource::None : InstallDateSource::FolderCreated;
            e.sources = { SoftwareSource::UvTool };
            e.category = SoftwareInventory::kCatPyPkg;
            out.push_back(std::move(e));
        });
    }

    took[2] = GetTickCount64() - mark;
    mark = GetTickCount64();
    // ---- browser extensions ---------------------------------------------------
    if (progress) progress(0, 0, L"读取浏览器扩展…");
    {
        struct Browser {
            const wchar_t* name;
            fs::path userData;
        };
        const Browser browsers[] = { { L"Microsoft Edge", local / L"Microsoft" / L"Edge" / L"User Data" },
                                     { L"Google Chrome", local / L"Google" / L"Chrome" / L"User Data" } };
        for (const Browser& b : browsers) {
            ForEachDir(b.userData, [&](const fs::path& profile) {
                if (cancel.load()) return;
                const std::wstring prof = profile.filename().wstring();
                if (prof.rfind(L"System Profile", 0) == 0 || prof.rfind(L"Guest Profile", 0) == 0) return;
                Json prefs;
                if (!ReadJson(profile / L"Secure Preferences", kMaxJson, prefs)) return;
                for (auto& e : FromBrowserPreferences(prefs, profile, b.name)) {
                    std::error_code ec;
                    if (!fs::is_directory(fs::path(e.installLocation), ec)) continue;   // removed but remembered
                    e.description += L"（" + prof + L"）";
                    out.push_back(std::move(e));
                }
            });
        }
    }

    took[3] = GetTickCount64() - mark;
    MS_LOG_INFO(L"包与扩展: %zu 项；VS Code %llu ms，Node %llu ms，Python %llu ms，浏览器 %llu ms",
                out.size(), static_cast<unsigned long long>(took[0]),
                static_cast<unsigned long long>(took[1]), static_cast<unsigned long long>(took[2]),
                static_cast<unsigned long long>(took[3]));
    if (progress) progress(0, 0, L"包与扩展: " + std::to_wstring(out.size()) + L" 项");
    return out;
}

} // namespace SoftwareComponents
} // namespace minisys
